#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>
#include <oneapi/tbb/task_group.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

#include "benchmark/workprobe.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

static constexpr size_t PARALLEL_SOLVER_BATCH_SIZE = 128;
static constexpr size_t PARALLEL_PRESTEP_THRESHOLD = 256;
static constexpr size_t PARALLEL_BODY_SUBSTEP_THRESHOLD = 512;
static constexpr size_t PARALLEL_WIDE_COLOR_THRESHOLD = 32;

// ============================================================================
// Graph-Colored Large-Island Soft Step Solver (Deterministic w=1 == w=N on same ISA)
// ============================================================================

uint32_t PhysicsManager::lookupAwakeDynamicBodySlot(const Rigidbody* rb, int32_t islandId,
                                                    size_t islandBodyCount,
                                                    const uint32_t* islandLocalIndices) noexcept {
    if (!rb->isAwakeDynamic()) {
        return STATIC_SOLVER_BODY_SLOT;
    }
    if (rb->solverIslandId == islandId && rb->solverIslandBodyIndex < islandBodyCount) {
        return islandLocalIndices[rb->solverIslandBodyIndex];
    }
    return UNMAPPED_SOLVER_BODY;
}

void PhysicsManager::markSolverBodyTouched(uint8_t* touchedData, uint32_t slot) noexcept {
    if (slot == STATIC_SOLVER_BODY_SLOT) {
        return;
    }
    std::atomic_ref<uint8_t> flag(touchedData[slot]);
    if (flag.load(std::memory_order_relaxed) == 0) {
        flag.store(1, std::memory_order_relaxed);
    }
}

template <typename Fn>
void PhysicsManager::runColoredActiveBuckets(const uint8_t* activeColors, size_t activeColorCount,
                                             bool allowParallel, tbb::task_group_context& context,
                                             Fn&& fn) {
    if (allowParallel && activeColorCount >= 2) {
        tbb::parallel_for(
            size_t(0), activeColorCount, [&](size_t ac) { fn(activeColors[ac]); }, context);
        return;
    }
    for (size_t ac = 0; ac < activeColorCount; ++ac) {
        fn(activeColors[ac]);
    }
}

#if PLATFORMATOR_HAS_RUNTIME_AVX2
void PhysicsManager::emitColoredWideOrTailBatch(
    const SolverPreStepJob* batch, size_t count, const SoftStepParams& params,
    std::vector<platformator_solver_simd::WideConstraint8>& wideOut,
    std::vector<platformator_solver_simd::WideConstraint8Cold>& coldOut,
    std::vector<SolverConstraint>& tailOut, size_t& wideCount, bool& localRestitution) {
    using namespace platformator_solver_simd;
    auto& buf = scratch->colored.bodies;
    if (count == 0) {
        return;
    }
    if (count < 4) {
        for (size_t i = 0; i < count; ++i) {
            tailOut.emplace_back();
            localRestitution |= prepareSolverConstraint(batch[i], buf.states.data(),
                                                        buf.forces.data(), params, tailOut.back());
        }
        return;
    }
    assert(wideCount < wideOut.size());
    WideConstraint8& wide = wideOut[wideCount];
    WideConstraint8Cold& cold = coldOut[wideCount];
    ++wideCount;
    wide.resetMasks();
    for (size_t lane = 0; lane < 8; ++lane) {
        if (lane < count) {
            const SolverPreStepJob& job = batch[lane];
            localRestitution |= packWideContactLane(
                wide, cold, lane, job.collision, job.rbA, job.rbB, job.bodyIndexA, job.bodyIndexB,
                buf.states.data(), buf.forces.data(), buf.prep.data(), params);
        } else {
            clearWideLane(wide, cold, lane);
        }
    }
    finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
}

void PhysicsManager::packColoredWideBucket(const PersistentIsland& island, uint8_t color,
                                           const SoftStepParams& params,
                                           std::atomic<bool>& allMapped,
                                           std::atomic<uint32_t>& restitutionColorMask,
                                           uint8_t* touchedData) {
    const auto& pairs = island.colorGraph->buckets[color];
    auto& cs = scratch->colored;
    auto& buf = cs.bodies;
    auto& wideOut = cs.colorWideBlocks[color];
    auto& coldOut = cs.colorWideColdBlocks[color];
    auto& tailOut = cs.colorTailConstraints[color];
    const size_t islandBodyCount = island.bodies.size();
    const size_t maxWideBlocks = pairs.size() >= 4 ? (pairs.size() + 7) / 8 + 1 : 0;
    if (wideOut.size() < maxWideBlocks) {
        wideOut.resize(maxWideBlocks);
        coldOut.resize(maxWideBlocks);
    }
    size_t wideCount = 0;
    tailOut.clear();
    bool localRestitution = false;

    SolverPreStepJob twoPointBatch[8];
    SolverPreStepJob onePointBatch[8];
    size_t twoPointCount = 0;
    size_t onePointCount = 0;

    for (ColliderPair* pair : pairs) {
        SolverContactPair contact;
        if (!extractSolverContactPair(pair, contact)) {
            continue;
        }
        const size_t pointCount = contact.collision->getContactPoints().count;
        const uint32_t idxA = lookupAwakeDynamicBodySlot(contact.refBody, island.id,
                                                         islandBodyCount, buf.localIndices.data());
        const uint32_t idxB = lookupAwakeDynamicBodySlot(contact.incBody, island.id,
                                                         islandBodyCount, buf.localIndices.data());
        if (idxA == UNMAPPED_SOLVER_BODY || idxB == UNMAPPED_SOLVER_BODY) {
            allMapped.store(false, std::memory_order_relaxed);
            return;
        }
        markSolverBodyTouched(touchedData, idxA);
        markSolverBodyTouched(touchedData, idxB);
        const SolverPreStepJob job{contact.collision, contact.refBody, contact.incBody, idxA, idxB};
        auto& batch = pointCount >= 2 ? twoPointBatch : onePointBatch;
        size_t& batchCount = pointCount >= 2 ? twoPointCount : onePointCount;
        batch[batchCount++] = job;
        if (batchCount == 8) {
            emitColoredWideOrTailBatch(batch, 8, params, wideOut, coldOut, tailOut, wideCount,
                                       localRestitution);
            batchCount = 0;
        }
    }
    emitColoredWideOrTailBatch(twoPointBatch, twoPointCount, params, wideOut, coldOut, tailOut,
                               wideCount, localRestitution);
    emitColoredWideOrTailBatch(onePointBatch, onePointCount, params, wideOut, coldOut, tailOut,
                               wideCount, localRestitution);
    wideOut.resize(wideCount);
    coldOut.resize(wideCount);
    if (localRestitution) {
        restitutionColorMask.fetch_or(uint32_t{1} << color, std::memory_order_relaxed);
    }
}

void PhysicsManager::storeColoredWideBucket(uint8_t color) {
    auto& cs = scratch->colored;
    const auto& wides = cs.colorWideBlocks[color];
    const auto& colds = cs.colorWideColdBlocks[color];
    for (size_t w = 0; w < wides.size(); ++w) {
        platformator_solver_simd::storeWideImpulses(wides[w], colds[w]);
    }
    for (const SolverConstraint& sc : cs.colorTailConstraints[color]) {
        storeConstraintImpulses(sc);
    }
}

template <typename WideRangeFn, typename ScalarFn>
void PhysicsManager::runColoredWidePass(const uint8_t* activeColors, size_t activeColorCount,
                                        uint32_t colorFilterMask, bool allowParallel,
                                        tbb::task_group_context& context, WideRangeFn&& wideRangeFn,
                                        ScalarFn&& scalarFn) {
    auto& cs = scratch->colored;
    auto* wideBuckets = cs.colorWideBlocks.data();
    auto* coldBuckets = cs.colorWideColdBlocks.data();
    auto* tailBuckets = cs.colorTailConstraints.data();
    for (size_t ac = 0; ac < activeColorCount; ++ac) {
        const uint8_t c = activeColors[ac];
        if ((colorFilterMask & (uint32_t{1} << c)) == 0) {
            continue;
        }
        auto* wideData = wideBuckets[c].data();
        const auto* coldData = coldBuckets[c].data();
        const size_t wideCount = wideBuckets[c].size();
        if (wideCount > 0) {
            const size_t grain = std::max<size_t>(8, wideCount / 16);
            platformator_detail::parallelOrSerialRange(
                0, wideCount, PARALLEL_WIDE_COLOR_THRESHOLD, grain, allowParallel, context,
                [&](size_t begin, size_t end) { wideRangeFn(wideData, coldData, begin, end); });
        }
        for (SolverConstraint& sc : tailBuckets[c]) {
            scalarFn(sc);
        }
    }
    if ((colorFilterMask & (uint32_t{1} << IslandColorGraph::OVERFLOW_COLOR)) != 0) {
        for (SolverConstraint& sc : cs.overflowConstraints) {
            scalarFn(sc);
        }
    }
}
#endif

bool PhysicsManager::solveColoredIslandWideAVX2(const PersistentIsland& island,
                                                const SoftStepParams& params, bool allowParallel) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    using namespace platformator_solver_simd;
    const IslandColorGraph& graph = *island.colorGraph;
    auto& cs = scratch->colored;
    auto& buf = cs.bodies;
    const size_t islandBodyCount = island.bodies.size();

    std::array<uint8_t, IslandColorGraph::MAX_PARALLEL_COLORS> activeColors{};
    size_t activeColorCount = 0;
    for (uint8_t c = 0; c < IslandColorGraph::MAX_PARALLEL_COLORS; ++c) {
        if (!graph.buckets[c].empty()) {
            activeColors[activeColorCount++] = c;
        }
    }

    tbb::task_group_context context(tbb::task_group_context::isolated);
    std::atomic<bool> allMapped{true};
    std::atomic<uint32_t> restitutionColorMask{0};
    cs.bodyTouched.assign(buf.states.size(), 0);
    uint8_t* touchedData = cs.bodyTouched.data();

    runColoredActiveBuckets(
        activeColors.data(), activeColorCount, allowParallel, context, [&](uint8_t c) {
            packColoredWideBucket(island, c, params, allMapped, restitutionColorMask, touchedData);
        });

    cs.overflowConstraints.clear();
    const auto& overflowPairs = graph.buckets[IslandColorGraph::OVERFLOW_COLOR];
    if (!overflowPairs.empty() && allMapped.load(std::memory_order_relaxed)) {
        cs.overflowConstraints.reserve(overflowPairs.size());
        for (ColliderPair* pair : overflowPairs) {
            SolverContactPair contact;
            if (!extractSolverContactPair(pair, contact)) {
                continue;
            }
            const uint32_t idxA = lookupAwakeDynamicBodySlot(
                contact.refBody, island.id, islandBodyCount, buf.localIndices.data());
            const uint32_t idxB = lookupAwakeDynamicBodySlot(
                contact.incBody, island.id, islandBodyCount, buf.localIndices.data());
            if (idxA == UNMAPPED_SOLVER_BODY || idxB == UNMAPPED_SOLVER_BODY) {
                allMapped.store(false, std::memory_order_relaxed);
                break;
            }
            markSolverBodyTouched(touchedData, idxA);
            markSolverBodyTouched(touchedData, idxB);
            cs.overflowConstraints.emplace_back();
            if (prepareSolverConstraint(SolverPreStepJob{contact.collision, contact.refBody,
                                                         contact.incBody, idxA, idxB},
                                        buf.states.data(), buf.forces.data(), params,
                                        cs.overflowConstraints.back())) {
                restitutionColorMask.fetch_or(uint32_t{1} << IslandColorGraph::OVERFLOW_COLOR,
                                              std::memory_order_relaxed);
            }
        }
    }

    if (!allMapped.load(std::memory_order_relaxed)) {
        return false;
    }
    bool anyConstraint = !cs.overflowConstraints.empty();
    for (size_t ac = 0; !anyConstraint && ac < activeColorCount; ++ac) {
        const uint8_t c = activeColors[ac];
        anyConstraint = !cs.colorWideBlocks[c].empty() || !cs.colorTailConstraints[c].empty();
    }
    if (!anyConstraint) {
        return true;
    }

    SolverBodyState* bodyData = buf.states.data();
    const SolverBodyForce* forceData = buf.forces.data();
    const size_t bodyCount = buf.states.size();
    const float h = params.h;
    const uint32_t restMask = restitutionColorMask.load(std::memory_order_relaxed);
    const bool hasRestitution = restMask != 0;

    constexpr uint32_t allColorsMask = ~uint32_t{0};
    platformator_detail::runSoftSteps(
        params, hasRestitution,
        [&] {
            platformator_detail::parallelOrSerialRange(
                1, bodyCount, PARALLEL_BODY_SUBSTEP_THRESHOLD, 256, allowParallel, context,
                [=](size_t begin, size_t end) {
                    integrateSolverVelocities(bodyData, forceData, begin, end, h);
                });
        },
        [&] {
            runColoredWidePass(
                activeColors.data(), activeColorCount, allColorsMask, allowParallel, context,
                [=](WideConstraint8* wides, const WideConstraint8Cold*, size_t begin, size_t end) {
                    applyWarmStartWide8RangeAVX2(wides, begin, end, bodyData);
                },
                [=](SolverConstraint& sc) {
                    applyWarmStart(sc, bodyData[sc.bodyIndexA], bodyData[sc.bodyIndexB]);
                });
        },
        [&](auto useBias) {
            runColoredWidePass(
                activeColors.data(), activeColorCount, allColorsMask, allowParallel, context,
                [&](WideConstraint8* wides, const WideConstraint8Cold*, size_t begin, size_t end) {
                    solveWide8SoftRangeAVX2<decltype(useBias)::value>(wides, begin, end, bodyData,
                                                                      params);
                },
                [&](SolverConstraint& sc) {
                    solveConstraintSoft<decltype(useBias)::value>(sc, bodyData[sc.bodyIndexA],
                                                                  bodyData[sc.bodyIndexB], params);
                });
        },
        [&] {
            platformator_detail::parallelOrSerialRange(
                1, bodyCount, PARALLEL_BODY_SUBSTEP_THRESHOLD, 256, allowParallel, context,
                [=](size_t begin, size_t end) {
                    integrateSolverPositions(bodyData, begin, end, h);
                });
        },
        [&] {
            runColoredWidePass(
                activeColors.data(), activeColorCount, restMask, allowParallel, context,
                [&](WideConstraint8* wides, const WideConstraint8Cold* colds, size_t begin,
                    size_t end) {
                    applyRestitutionWide8RangeAVX2(wides, colds, begin, end, bodyData, params);
                },
                [&](SolverConstraint& sc) {
                    applyRestitutionSoft(sc, bodyData[sc.bodyIndexA], bodyData[sc.bodyIndexB],
                                         params);
                });
        });

    runColoredActiveBuckets(activeColors.data(), activeColorCount, allowParallel, context,
                            [this](uint8_t c) { storeColoredWideBucket(c); });
    for (const SolverConstraint& sc : cs.overflowConstraints) {
        storeConstraintImpulses(sc);
    }
    PLATFORMATOR_WORK_ADD(solverColoredWideDispatches, 1);
    commitWritableBodies(buf.writable, buf.states, touchedData);
    return true;
#else
    (void)island;
    (void)params;
    (void)allowParallel;
    return false;
#endif
}

template <typename ScalarFn>
void PhysicsManager::runColoredScalarPass(const size_t* colorBegin, const size_t* colorEnd,
                                          bool allowParallel, tbb::task_group_context& context,
                                          ScalarFn&& fn) {
    auto& constraints = scratch->colored.constraints;
    for (uint8_t c = 0; c < IslandColorGraph::MAX_PARALLEL_COLORS; ++c) {
        platformator_detail::parallelOrSerialRange(colorBegin[c], colorEnd[c],
                                                   PARALLEL_SOLVER_BATCH_SIZE, 32, allowParallel,
                                                   context, [&](size_t begin, size_t end) {
                                                       for (size_t i = begin; i < end; ++i) {
                                                           fn(constraints[i]);
                                                       }
                                                   });
    }
    for (size_t i = colorBegin[IslandColorGraph::OVERFLOW_COLOR];
         i < colorEnd[IslandColorGraph::OVERFLOW_COLOR]; ++i) {
        fn(constraints[i]);
    }
}

bool PhysicsManager::solveColoredIslandScalar(const PersistentIsland& island,
                                              const SoftStepParams& params, bool allowParallel,
                                              bool hasMovingKinematic) {
    const IslandColorGraph& graph = *island.colorGraph;
    auto& cs = scratch->colored;
    auto& buf = cs.bodies;
    const size_t expectedContacts = island.contacts.size();

    cs.preStepJobs.clear();
    cs.preStepJobs.reserve(expectedContacts);

    std::array<size_t, IslandColorGraph::TOTAL_BUCKETS> colorBegin{};
    std::array<size_t, IslandColorGraph::TOTAL_BUCKETS> colorEnd{};
    for (size_t c = 0; c < IslandColorGraph::TOTAL_BUCKETS; ++c) {
        colorBegin[c] = cs.preStepJobs.size();
        for (ColliderPair* pair : graph.buckets[c]) {
            SolverContactPair contact;
            if (!extractSolverContactPair(pair, contact)) {
                continue;
            }
            const uint32_t idxA =
                mapSolverBody(island, buf, contact.refBody, 0, false, hasMovingKinematic);
            const uint32_t idxB =
                mapSolverBody(island, buf, contact.incBody, 0, false, hasMovingKinematic);
            if (idxA == UNMAPPED_SOLVER_BODY || idxB == UNMAPPED_SOLVER_BODY) {
                return false;
            }
            cs.preStepJobs.push_back(
                SolverPreStepJob{contact.collision, contact.refBody, contact.incBody, idxA, idxB});
        }
        colorEnd[c] = cs.preStepJobs.size();
    }

    const size_t constraintCount = cs.preStepJobs.size();
    if (constraintCount == 0) {
        return true;
    }

    tbb::task_group_context context(tbb::task_group_context::isolated);
    auto* bodyData = buf.states.data();
    const auto* forceData = buf.forces.data();
    cs.constraints.resize(constraintCount);
    bool anyRestitution = false;
    if (!allowParallel || constraintCount < PARALLEL_PRESTEP_THRESHOLD) {
        for (size_t i = 0; i < constraintCount; ++i) {
            anyRestitution |= prepareSolverConstraint(cs.preStepJobs[i], bodyData, forceData,
                                                      params, cs.constraints[i]);
        }
    } else {
        std::atomic<bool> atomicRestitution{false};
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, constraintCount, 64),
            [&](const auto& range) {
                bool localRestitution = false;
                for (size_t i = range.begin(); i != range.end(); ++i) {
                    localRestitution |= prepareSolverConstraint(
                        cs.preStepJobs[i], bodyData, forceData, params, cs.constraints[i]);
                }
                if (localRestitution) {
                    atomicRestitution.store(true, std::memory_order_relaxed);
                }
            },
            tbb::static_partitioner(), context);
        anyRestitution = atomicRestitution.load(std::memory_order_relaxed);
    }

    const size_t bodyCount = buf.states.size();
    const float h = params.h;

    platformator_detail::runSoftSteps(
        params, anyRestitution,
        [&] {
            platformator_detail::parallelOrSerialRange(
                1, bodyCount, PARALLEL_BODY_SUBSTEP_THRESHOLD, 256, allowParallel, context,
                [=](size_t begin, size_t end) {
                    integrateSolverVelocities(bodyData, forceData, begin, end, h);
                });
        },
        [&] {
            runColoredScalarPass(colorBegin.data(), colorEnd.data(), allowParallel, context,
                                 [&](SolverConstraint& sc) {
                                     applyWarmStart(sc, bodyData[sc.bodyIndexA],
                                                    bodyData[sc.bodyIndexB]);
                                 });
        },
        [&](auto useBias) {
            runColoredScalarPass(colorBegin.data(), colorEnd.data(), allowParallel, context,
                                 [&](SolverConstraint& sc) {
                                     solveConstraintSoft<decltype(useBias)::value>(
                                         sc, bodyData[sc.bodyIndexA], bodyData[sc.bodyIndexB],
                                         params);
                                 });
        },
        [&] {
            platformator_detail::parallelOrSerialRange(
                1, bodyCount, PARALLEL_BODY_SUBSTEP_THRESHOLD, 256, allowParallel, context,
                [=](size_t begin, size_t end) {
                    integrateSolverPositions(bodyData, begin, end, h);
                });
        },
        [&] {
            runColoredScalarPass(colorBegin.data(), colorEnd.data(), false, context,
                                 [&](SolverConstraint& sc) {
                                     applyRestitutionSoft(sc, bodyData[sc.bodyIndexA],
                                                          bodyData[sc.bodyIndexB], params);
                                 });
        });

    for (size_t i = 0; i < constraintCount; ++i) {
        storeConstraintImpulses(cs.constraints[i]);
    }
    commitWritableBodies(buf.writable, buf.states);
    return true;
}

bool PhysicsManager::solveColoredIsland(PersistentIsland& island, const SoftStepParams& params,
                                        bool allowParallel) {
    ensureIslandColorGraph(island);

    const bool hasMovingKinematic = !movingKinematicBodies.empty();
    bool wideEligible = false;
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    wideEligible =
        platformator_solver_simd::cpuSupportsAVX2() &&
        (!hasMovingKinematic ||
         std::ranges::none_of(island.contacts, [&](const ColliderPair* pair) {
             PLATFORMATOR_WORK_ADD(solverColoredEligibilityContactVisits, 1);
             const auto [rbA, rbB] = pairRigidbodies(pair);
             return (rbA && rbA->isMovingKinematic()) || (rbB && rbB->isMovingKinematic());
         }));
#endif
    auto& buf = scratch->colored.bodies;
    const size_t bodyCount = island.bodies.size();
    buf.reset(bodyCount, bodyCount, wideEligible);
    if (wideEligible) {
        for (size_t bi = 0; bi < bodyCount; ++bi) {
            Rigidbody* rb = island.bodies[bi];
            if (rb->isAwakeDynamic()) {
                buf.localIndices[bi] = buf.appendDynamic(rb, gravityVector, true);
            }
        }
        return solveColoredIslandWideAVX2(island, params, allowParallel);
    }
    return solveColoredIslandScalar(island, params, allowParallel, hasMovingKinematic);
}
