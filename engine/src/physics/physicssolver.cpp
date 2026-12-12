#include <algorithm>
#include <cassert>
#include <cstdint>
#include <numbers>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
#include <xmmintrin.h>
#endif

// ============================================================================
// Soft-Step Parameters & Body Integration Helpers
// ============================================================================

PhysicsManager::SoftStepParams PhysicsManager::makeSoftStepParams(double timeDelta) const noexcept {
    SoftStepParams params;
    params.subSteps = COLLISION_SOLVER_SUBSTEPS;
    if (timeDelta > 0.0) {
        params.h = static_cast<float>(timeDelta) / static_cast<float>(params.subSteps);
        params.invH = 1.0f / params.h;
        const float contactHertz = std::min(CONTACT_HERTZ, 0.25f * params.invH);
        const float omega = 2.0f * static_cast<float>(std::numbers::pi) * contactHertz;
        const float a1 = 2.0f * CONTACT_DAMPING_RATIO + params.h * omega;
        const float a2 = params.h * omega * a1;
        params.biasRate = omega / a1;
        params.impulseScale = 1.0f / (1.0f + a2);
        params.massScale = a2 / (1.0f + a2);
    }

    params.negMaxPushSpeed = -std::max(30.0f, gravityVector.norm() * 0.35f);
    params.slop = COLLISION_ALLOWED_PENETRATION;
    params.restitutionThreshold = RESTITUTION_VELOCITY_THRESHOLD;
    return params;
}

uint32_t PhysicsManager::mapSolverBody([[maybe_unused]] const PersistentIsland& island,
                                       platformator_detail::SolverBodyBuffers& buffers,
                                       Rigidbody* body, size_t bodyOffset, bool withPrep,
                                       bool allowKinematic) {
    if (!body->isAwakeDynamic()) {
        return (allowKinematic && body->isMovingKinematic())
                   ? buffers.findOrAddKinematic(body, withPrep)
                   : STATIC_SOLVER_BODY_SLOT;
    }
    assert(body->solverIslandId == island.id && body->solverIslandBodyIndex < island.bodies.size());
    uint32_t& slot = buffers.localIndices[bodyOffset + body->solverIslandBodyIndex];
    if (slot == UNMAPPED_SOLVER_BODY) {
        slot = buffers.appendDynamic(body, gravityVector, withPrep);
    }
    return slot;
}

void PhysicsManager::commitWritableBodies(const std::vector<WritableSolverBody>& writable,
                                          const std::vector<SolverBodyState>& states,
                                          const uint8_t* touchedMask) noexcept {
    auto& solverBodyDeltas = scratch->solverBodyDeltas;
    for (const WritableSolverBody& entry : writable) {
        if (touchedMask != nullptr && touchedMask[entry.localIndex] == 0) {
            continue;
        }
        const SolverBodyState& state = states[entry.localIndex];
        entry.body->velocity = Eigen::Vector2f(state.vx, state.vy);
        entry.body->angularVelocity = state.w;
        assert(entry.body->isInAwakeDynamicList());
        solverBodyDeltas[entry.body->activeBodyIndex] =
            SolverBodyDelta{state.dpX, state.dpY, state.dAngle, solverStep};
    }
}

void PhysicsManager::integrateSolverVelocities(SolverBodyState* states,
                                               const SolverBodyForce* forces, size_t begin,
                                               size_t end, float h) noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
    const __m128 hVec = _mm_setr_ps(h, h, h, 0.0f);
    for (size_t i = begin; i < end; ++i) {
        const __m128 v = _mm_load_ps(&states[i].vx);
        const __m128 a = _mm_load_ps(&forces[i].accelX);
        _mm_store_ps(&states[i].vx, _mm_add_ps(v, _mm_mul_ps(a, hVec)));
    }
#else
    for (size_t i = begin; i < end; ++i) {
        states[i].vx += forces[i].accelX * h;
        states[i].vy += forces[i].accelY * h;
        states[i].w += forces[i].angAccel * h;
    }
#endif
}

void PhysicsManager::integrateSolverPositions(SolverBodyState* states, size_t begin, size_t end,
                                              float h) noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
    const __m128 hVec = _mm_setr_ps(h, h, h, 0.0f);
    for (size_t i = begin; i < end; ++i) {
        const __m128 v = _mm_load_ps(&states[i].vx);
        const __m128 dp = _mm_load_ps(&states[i].dpX);
        _mm_store_ps(&states[i].dpX, _mm_add_ps(dp, _mm_mul_ps(v, hVec)));
    }
#else
    for (size_t i = begin; i < end; ++i) {
        states[i].dpX += states[i].vx * h;
        states[i].dpY += states[i].vy * h;
        states[i].dAngle += states[i].w * h;
    }
#endif
}

// ============================================================================
// Dynamics Entry Points
// ============================================================================

void PhysicsManager::advanceBodies(double timeDelta) {
    solveDynamics(timeDelta);
    commitMovedBodies(timeDelta);
}

void PhysicsManager::finishStep(double timeDelta) {
    updateSleepingStates(timeDelta);
    emitNarrowPhaseDebugDraw();

#if PLATFORMATOR_ENABLE_BENCHMARKS
    PLATFORMATOR_BENCH_SET_COUNTER(AwakeDynamicBodyCount, awakeDynamicBodies.size());
#endif
}

void PhysicsManager::solveDynamics(double timeDelta) {
    if (resolveKinematicPairs()) {
        // Corrections can both create and separate dynamic contacts. Refresh only after
        // finishing the traversal, since a refresh can change kinematicSolverPairs itself.
        synchronizeCollisions(CollisionPhase::KinematicCorrection);
        advanceEventStage();
    } else {
        // A velocity-only change can still affect participation.
        reconcileChangedBodies();
    }

    PLATFORMATOR_BENCH_SCOPE(ResolveCollisions);
    splitDirtyIslands();
    wakePersistentIslandEndpoints();
    reconcileChangedBodies();

    PLATFORMATOR_WORK_ADD(forceBodies, awakeDynamicBodies.size());
    auto& solverBodyDeltas = scratch->solverBodyDeltas;
    // Only deltas written during this solve may be committed by the movement pass.
    // Contact loss and reused registration slots both fall back to fresh integration.
    if (++solverStep == 0) {
        for (auto& delta : solverBodyDeltas) {
            delta.step = 0;
        }
        ++solverStep;
    }
    if (!activeIslandIds.empty()) {
        if (solverBodyDeltas.size() < awakeDynamicBodies.size()) {
            PLATFORMATOR_WORK_ADD(solverDeltaSlotsInitialized,
                                  awakeDynamicBodies.size() - solverBodyDeltas.size());
            solverBodyDeltas.resize(awakeDynamicBodies.size());
        }
        solveConstraintIterations(makeSoftStepParams(timeDelta));
    }
}

// ============================================================================
// Island Work-Unit Bucketing & Dispatch
// ============================================================================

void PhysicsManager::buildIslandWorkUnits() {
    const auto& persistentIslands = scratch->persistentIslands;
    auto& bucketed = scratch->schedule.bucketedIslandIds;
    auto& workUnits = scratch->schedule.islandWorkUnits;
    const size_t n = activeIslandIds.size();
    assert(n > 0);
    bucketed.resize(n);
    workUnits.clear();

    const bool useAVX2 = platformator_solver_simd::cpuSupportsAVX2();
    if (!useAVX2 || n < 4) {
        workUnits.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const int32_t islandId = activeIslandIds[i];
            bucketed[i] = islandId;
            const size_t c = persistentIslands[static_cast<size_t>(islandId)].contacts.size();
            workUnits.push_back(platformator_detail::IslandWorkUnit{static_cast<uint32_t>(i), 1,
                                                                    static_cast<uint32_t>(c)});
        }
        return;
    }

    // O(N) stable counting sort by contact count (clamped to 128) so 8-wide SIMD island groups
    // have nearly identical lengths while preserving exact deterministic order within each bucket.
    constexpr size_t MAX_BUCKET = 128;
    uint32_t counts[MAX_BUCKET + 1] = {};
    for (int32_t islandId : activeIslandIds) {
        const size_t c = std::min<size_t>(
            persistentIslands[static_cast<size_t>(islandId)].contacts.size(), MAX_BUCKET);
        ++counts[c];
    }
    uint32_t offsets[MAX_BUCKET + 1];
    uint32_t running = 0;
    for (size_t b = 0; b <= MAX_BUCKET; ++b) {
        offsets[b] = running;
        running += counts[b];
    }
    for (int32_t islandId : activeIslandIds) {
        const size_t c = std::min<size_t>(
            persistentIslands[static_cast<size_t>(islandId)].contacts.size(), MAX_BUCKET);
        bucketed[offsets[c]++] = islandId;
    }

    workUnits.reserve(n);
    size_t idx = 0;
    while (idx < n) {
        const size_t remaining = n - idx;
        if (remaining >= 4) {
            const size_t maxGroupSize = std::min<size_t>(8, remaining);
            size_t groupSize = 0;
            size_t minCount = SIZE_MAX;
            size_t maxCount = 0;
            size_t sumCount = 0;
            for (; groupSize < maxGroupSize; ++groupSize) {
                const size_t c =
                    persistentIslands[static_cast<size_t>(bucketed[idx + groupSize])].contacts.size();
                minCount = std::min(minCount, c);
                maxCount = std::max(maxCount, c);
                // The range can only widen as this prefix grows.
                if (minCount < 2 || maxCount > minCount * 2 + 12) {
                    break;
                }
                sumCount += c;
            }
            if (groupSize >= 4) {
                workUnits.push_back(platformator_detail::IslandWorkUnit{
                    static_cast<uint32_t>(idx), static_cast<uint8_t>(groupSize),
                    static_cast<uint32_t>(sumCount)});
                idx += groupSize;
                continue;
            }
        }
        const size_t c = persistentIslands[static_cast<size_t>(bucketed[idx])].contacts.size();
        workUnits.push_back(platformator_detail::IslandWorkUnit{static_cast<uint32_t>(idx), 1,
                                                                static_cast<uint32_t>(c)});
        ++idx;
    }
}

void PhysicsManager::executeIslandWorkUnits(size_t beginUnit, size_t endUnit,
                                            const SoftStepParams& params,
                                            IslandSolverScratch& solverScratch) {
    const auto& persistentIslands = scratch->persistentIslands;
    const auto& bucketed = scratch->schedule.bucketedIslandIds;
    const auto& workUnits = scratch->schedule.islandWorkUnits;
    for (size_t u = beginUnit; u < endUnit; ++u) {
        const auto& unit = workUnits[u];
#if PLATFORMATOR_HAS_RUNTIME_AVX2
        if (unit.count > 1) {
            solvePersistentIslandGroup8(bucketed.data() + unit.begin, unit.count, params,
                                        solverScratch);
            continue;
        }
#endif
        assert(unit.count == 1);
        const int32_t islandId = bucketed[unit.begin];
        solvePersistentIsland(persistentIslands[static_cast<size_t>(islandId)], params,
                              solverScratch);
    }
}

void PhysicsManager::solveConstraintIterations(const SoftStepParams& params) {
    assert(!activeIslandIds.empty());

    auto& persistentIslands = scratch->persistentIslands;
    size_t totalContacts = 0;
    size_t largestIslandContacts = 0;
    for (int32_t islandId : activeIslandIds) {
        const size_t count = persistentIslands[static_cast<size_t>(islandId)].contacts.size();
        totalContacts += count;
        largestIslandContacts = std::max(largestIslandContacts, count);
    }

    constexpr size_t parallelConstraintThreshold = 256;
    constexpr size_t orderedConstraintThreshold = 256;
    const bool allowParallel =
        totalContacts >= parallelConstraintThreshold && hasParallelPhysicsWorkers();

    if (largestIslandContacts >= orderedConstraintThreshold &&
        largestIslandContacts > totalContacts / 2) {
        for (int32_t islandId : activeIslandIds) {
            PersistentIsland& island = persistentIslands[static_cast<size_t>(islandId)];
            if (island.contacts.size() >= orderedConstraintThreshold) {
                solveColoredIsland(island, params, allowParallel);
            } else {
                solvePersistentIsland(island, params, scratch->serialSolver);
            }
        }
        if (allowParallel) {
            PLATFORMATOR_WORK_ADD(solverOrderedBatchDispatches, 1);
        }
        return;
    }

    if (allowParallel) {
        solveIslands(params, totalContacts);
        return;
    }

    solveConstraintsSerial(params);
}

void PhysicsManager::solveConstraintsSerial(const SoftStepParams& params) {
    if (!platformator_solver_simd::cpuSupportsAVX2() || activeIslandIds.size() < 4) {
        const auto& persistentIslands = scratch->persistentIslands;
        for (int32_t islandId : activeIslandIds) {
            solvePersistentIsland(persistentIslands[static_cast<size_t>(islandId)], params,
                                  scratch->serialSolver);
        }
        return;
    }
    buildIslandWorkUnits();
    executeIslandWorkUnits(0, scratch->schedule.islandWorkUnits.size(), params,
                           scratch->serialSolver);
}

void PhysicsManager::solveIslands(const SoftStepParams& params, size_t totalContacts) {
    buildIslandWorkUnits();
    const size_t workers = parallelPhysicsWorkerCount();
    const size_t target = std::max(size_t{1}, totalContacts / workers / 4);

    auto& jobEnds = scratch->schedule.jobEnds;
    const auto& workUnits = scratch->schedule.islandWorkUnits;
    jobEnds.clear();
    size_t jobSize = 0;
    const size_t unitCount = workUnits.size();
    for (size_t i = 0; i < unitCount; ++i) {
        const size_t count = workUnits[i].contactWeight;
        if (jobSize != 0 && jobSize + count > target) {
            jobEnds.push_back(i);
            jobSize = 0;
        }
        jobSize += count;
        PLATFORMATOR_WORK_SET(solverLargestIslandJob,
                              std::max(platformator_test::work.solverLargestIslandJob, jobSize));
    }
    jobEnds.push_back(unitCount);
    PLATFORMATOR_WORK_ADD(solverIslandJobs, jobEnds.size());

    // A simulation step must finish applying impulses even if the caller's task group is cancelled.
    platformator_detail::parallelForIndexIsolated(size_t{0}, jobEnds.size(), [&](size_t job) {
        auto& localScratch = scratch->parallelSolver.local();
        const size_t begin = job == 0 ? 0 : jobEnds[job - 1];
        const size_t end = jobEnds[job];
        executeIslandWorkUnits(begin, end, params, localScratch);
    });
}

// ============================================================================
// Kinematic Collision Resolution
// ============================================================================

bool PhysicsManager::resolveKinematicPairs() {
    if (kinematicSolverPairs.empty()) {
        return false;
    }
    PLATFORMATOR_BENCH_SCOPE(ResolveCollisions);
    for (ColliderPair* pair : kinematicSolverPairs) {
        SolverContactPair contact;
        if (extractSolverContactPair(pair, contact)) {
            resolveKinematicCollision(contact.collision, contact.refBody, contact.incBody);
        }
    }
    // Pre-solve synchronization drained this queue. applyLocalPosition queues only real moves.
    return !platformator_detail::RuntimeAccess::gameManager().dirtyTransforms.empty();
}

void PhysicsManager::resolveKinematicCollision(const Collision* collision, Rigidbody* refBody,
                                               Rigidbody* incBody) {
    const bool referenceIsKinematic = refBody->getBodyType() == BodyType::KINEMATIC;
    const bool incidentIsKinematic = incBody->getBodyType() == BodyType::KINEMATIC;

    float maxPenetrationDepth = 0.0f;
    const ClipPointsWithData& contactPoints = collision->getContactPoints();
    for (size_t i = 0; i < contactPoints.count; ++i) {
        maxPenetrationDepth = std::max(maxPenetrationDepth, -contactPoints.points[i].separation);
    }

    const float share = (referenceIsKinematic && incidentIsKinematic) ? 0.5f : 1.0f;
    const Eigen::Vector2f& normal = collision->getNormal();
    const Eigen::Vector2f vRef =
        referenceIsKinematic ? refBody->getVelocity() : Eigen::Vector2f::Zero();
    const Eigen::Vector2f vInc =
        incidentIsKinematic ? incBody->getVelocity() : Eigen::Vector2f::Zero();
    const float relNormalSpeed = (vRef - vInc).dot(normal);
    if (relNormalSpeed > 0.0f) {
        const Eigen::Vector2f delta = (share * relNormalSpeed) * normal;
        if (referenceIsKinematic) {
            refBody->setVelocity(vRef - delta);
        }
        if (incidentIsKinematic) {
            incBody->setVelocity(vInc + delta);
        }
    }

    const float perBodyCorrection =
        share * std::max(0.0f, maxPenetrationDepth - COLLISION_ALLOWED_PENETRATION);
    if (perBodyCorrection > 0.0f) {
        const Eigen::Vector2f offset = perBodyCorrection * normal;
        if (referenceIsKinematic) {
            refBody->getGameObject()->applyLocalPosition(refBody->getGameObject()->position -
                                                         offset);
        }
        if (incidentIsKinematic) {
            incBody->getGameObject()->applyLocalPosition(incBody->getGameObject()->position +
                                                         offset);
        }
    }
}
