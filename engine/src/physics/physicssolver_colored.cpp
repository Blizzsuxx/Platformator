#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>

#include "benchmark/workprobe.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

void PhysicsManager::prepareSolverBatch(SolverBatch& batch, const SoftStepParams& params,
                                        bool useWide) {
    const auto& buf = scratch->solverBodies;
    const auto scalar = [&](const SolverPreStepJob& job) {
        batch.restitution |= prepareSolverConstraint(job, buf.states.data(), buf.forces.data(),
                                                     params, batch.scalar.emplace_back());
    };
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    if (useWide && batch.jobs.size() >= 4) {
        using namespace platformator_solver_simd;
        // Keep one- and two-point contacts together to avoid extra work on the second point.
        std::array<SolverPreStepJob, 8> lanes[2];
        size_t counts[2]{};
        const auto emit = [&](size_t group) {
            const size_t count = counts[group];
            counts[group] = 0;
            if (count < 4) {
                for (size_t i = 0; i < count; ++i) {
                    scalar(lanes[group][i]);
                }
                return;
            }
            auto& wide = batch.wide.emplace_back();
            auto& cold = batch.cold.emplace_back();
            for (size_t i = 0; i < count; ++i) {
                batch.restitution |=
                    packWideContactLane(wide, cold, i, lanes[group][i], buf, params);
            }
            finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
        };
        for (const auto& job : batch.jobs) {
            if (job.rbA->isMovingKinematic() || job.rbB->isMovingKinematic()) {
                scalar(job);
                continue;
            }
            const size_t group = job.collision->getContactPoints().count == 2 ? 1 : 0;
            lanes[group][counts[group]++] = job;
            if (counts[group] == 8) {
                emit(group);
            }
        }
        emit(1);
        emit(0);
        return;
    }
#else
    (void)useWide;
#endif
    batch.scalar.reserve(batch.jobs.size());
    for (const auto& job : batch.jobs) {
        scalar(job);
    }
}

void PhysicsManager::solveConstraintIterations(const SoftStepParams& params) {
    using namespace platformator_solver_simd;
    using platformator_detail::parallelOrSerialRange;
    const auto& graph = scratch->graph;
    auto& batches = scratch->batches;
    auto& buf = scratch->solverBodies;
    const bool allowParallel = graph.contactCount >= 256 && hasParallelPhysicsWorkers();
    const bool useWide = graph.contactCount >= 4 && cpuSupportsAVX2();
    buf.reset(awakeDynamicBodies.size() + movingKinematicBodies.size(), useWide);
    PLATFORMATOR_WORK_ADD(solverBodySlotsInitialized, buf.localIndices.size());

    // Map only endpoints with a usable contact. Other awake bodies keep the free integration path.
    std::array<size_t, ConstraintGraph::TOTAL_BUCKETS> colors;
    size_t count = 0;
    for (size_t c = 0; c < graph.buckets.size(); ++c) {
        const auto& pairs = graph.buckets[c];
        if (pairs.empty()) {
            continue;
        }
        auto& batch = batches[c];
        batch.clear();
        batch.jobs.reserve(pairs.size());
        for (auto* pair : pairs) {
            SolverContactPair contact;
            if (extractSolverContactPair(pair, contact)) {
                batch.jobs.push_back({contact.collision, contact.refBody, contact.incBody,
                                      mapSolverBody(contact.refBody, useWide),
                                      mapSolverBody(contact.incBody, useWide)});
            }
        }
        if (!batch.jobs.empty()) {
            colors[count++] = c;
        }
    }
    if (count == 0) {
        return;
    }

    tbb::task_group_context context(tbb::task_group_context::isolated);
    // Preparation and writeback only modify the individual constraints, so colors can overlap.
    const auto forEachBatch = [&](auto&& fn) {
        parallelOrSerialRange(0, count, 2, 1, allowParallel, context,
                              [&](size_t first, size_t last) {
                                  for (size_t i = first; i < last; ++i) {
                                      fn(batches[colors[i]], colors[i]);
                                  }
                              });
    };
    forEachBatch([&](SolverBatch& batch, size_t color) {
        prepareSolverBatch(batch, params, useWide && color != ConstraintGraph::OVERFLOW_COLOR);
    });
    bool restitution = false;
    for (size_t i = 0; i < count; ++i) {
        const auto& batch = batches[colors[i]];
        restitution |= batch.restitution;
        PLATFORMATOR_WORK_ADD(solverConstraints, batch.jobs.size());
        PLATFORMATOR_WORK_ADD(solverWideBlocks, batch.wide.size());
    }
    PLATFORMATOR_WORK_ADD(solverGraphDispatches, 1);
    PLATFORMATOR_WORK_ADD(solverOverflowContacts,
                          graph.buckets[ConstraintGraph::OVERFLOW_COLOR].size());

    auto* states = buf.states.data();
    // Each color must finish before the next reads the updated velocities. Overflow is serial.
    const auto pass = [&](auto&& scalar, auto&& wide, bool restitutionOnly = false) {
        for (size_t i = 0; i < count; ++i) {
            const size_t color = colors[i];
            auto& batch = batches[color];
            if (restitutionOnly && !batch.restitution) {
                continue;
            }
            if (!batch.wide.empty()) {
                const size_t n = batch.wide.size();
                parallelOrSerialRange(0, n, 32, std::max<size_t>(8, n / 16), allowParallel, context,
                                      [&](size_t first, size_t last) { wide(batch, first, last); });
            }
            if (!batch.scalar.empty()) {
                parallelOrSerialRange(0, batch.scalar.size(), 128, 32,
                                      allowParallel && color != ConstraintGraph::OVERFLOW_COLOR,
                                      context, [&](size_t first, size_t last) {
                                          for (size_t j = first; j < last; ++j) {
                                              auto& sc = batch.scalar[j];
                                              scalar(sc, states[sc.bodyIndexA],
                                                     states[sc.bodyIndexB]);
                                          }
                                      });
            }
        }
    };
    platformator_detail::runSoftSteps(
        params, restitution,
        [&] {
            parallelOrSerialRange(1, buf.states.size(), 512, 256, allowParallel, context,
                                  [&](size_t first, size_t last) {
                                      integrateSolverVelocities(states, buf.forces.data(), first,
                                                                last, params.h);
                                  });
        },
        [&] {
            pass(applyWarmStart, [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                applyWarmStartWide8RangeAVX2(batch.wide.data(), first, last, states);
#endif
            });
        },
        [&](auto useBias) {
            constexpr bool bias = decltype(useBias)::value;
            pass([&](SolverConstraint& sc, SolverBodyState& a,
                     SolverBodyState& b) { solveConstraintSoft<bias>(sc, a, b, params); },
                 [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                     solveWide8SoftRangeAVX2<bias>(batch.wide.data(), first, last, states, params);
#endif
                 });
        },
        [&] {
            parallelOrSerialRange(1, buf.states.size(), 512, 256, allowParallel, context,
                                  [&](size_t first, size_t last) {
                                      integrateSolverPositions(states, first, last, params.h);
                                  });
        },
        [&] {
            pass([&](SolverConstraint& sc, SolverBodyState& a,
                     SolverBodyState& b) { applyRestitutionSoft(sc, a, b, params); },
                 [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                     applyRestitutionWide8RangeAVX2(batch.wide.data(), batch.cold.data(), first,
                                                    last, states, params);
#endif
                 },
                 true);
        });
    forEachBatch([](SolverBatch& batch, size_t) {
        for (size_t i = 0; i < batch.wide.size(); ++i) {
            storeWideImpulses(batch.wide[i], batch.cold[i]);
        }
        for (const auto& sc : batch.scalar) {
            storeConstraintImpulses(sc);
        }
    });
    // Publish velocities even for a standalone solve. Movement reads the same states
    // before active body membership can change.
    for (size_t i = 0; i < awakeDynamicBodies.size(); ++i) {
        if (const auto* state = buf.stateFor(i)) {
            auto* body = awakeDynamicBodies[i];
            assert(body->isInAwakeDynamicList() && body->activeBodyIndex == i);
            body->velocity = Eigen::Vector2f(state->vx, state->vy);
            body->angularVelocity = state->w;
        }
    }
}
