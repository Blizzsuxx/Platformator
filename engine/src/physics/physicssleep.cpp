#include <oneapi/tbb/blocked_range.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <limits>

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

bool PhysicsManager::isBodyQuiet(const Rigidbody* body) noexcept {
    constexpr float linearThresholdSq = LINEAR_SLEEP_THRESHOLD * LINEAR_SLEEP_THRESHOLD;
    return body->getVelocity().squaredNorm() <= linearThresholdSq &&
           std::abs(body->getAngularVelocity()) <= ANGULAR_SLEEP_THRESHOLD;
}

void PhysicsManager::advanceSleepTimer(Rigidbody* body, double timer,
                                       std::vector<Rigidbody*>& toSleep) {
    if (timer >= SLEEP_DELAY) {
        toSleep.push_back(body);
    } else {
        body->setSleepTimer(timer);
    }
}

// ============================================================================
// Island & Isolated Body Sleep Evaluation
// ============================================================================

void PhysicsManager::evaluateIslandSleep(const PersistentIsland& island, double timeDelta,
                                         bool hasMovingKinematics,
                                         std::vector<Rigidbody*>& toSleep) {
    bool allQuiet = true;
    double minTimer = std::numeric_limits<double>::infinity();
    for (const Rigidbody* body : island.bodies) {
        if (body->isAwakeDynamic()) {
            allQuiet &= isBodyQuiet(body);
            minTimer = std::min(minTimer, body->getSleepTimer());
        }
    }

    if (allQuiet && hasMovingKinematics) {
        for (const ColliderPair* pair : island.contacts) {
            assert(pair->getCollision() != nullptr);
            const auto [rbA, rbB] = pairRigidbodies(pair);
            assert(rbA != nullptr && rbB != nullptr);
            if (rbA->isMovingKinematic() || rbB->isMovingKinematic()) {
                allQuiet = false;
                break;
            }
        }
    }

    const double timer = allQuiet ? minTimer + timeDelta : 0.0;
    for (Rigidbody* body : island.bodies) {
        if (body->isAwakeDynamic()) {
            advanceSleepTimer(body, timer, toSleep);
        }
    }
}

void PhysicsManager::updateSleepingStates(double timeDelta) {
#if PLATFORMATOR_ENABLE_BENCHMARKS
    if (benchmarkSleepingDisabled) {
        return;
    }
#endif
    PLATFORMATOR_WORK_ADD(sleepBodies, awakeDynamicBodies.size());
    if (awakeDynamicBodies.empty()) {
        return;
    }

    const auto& persistentIslands = scratch->persistentIslands;
    auto& bodiesToSleep = scratch->bodiesToSleep;
    bodiesToSleep.clear();
    const bool runParallel = activeIslandIds.size() >= 32 && hasParallelPhysicsWorkers();
    const bool hasMovingKinematics = !movingKinematicBodies.empty();

    if (!runParallel) {
        for (int32_t islandId : activeIslandIds) {
            evaluateIslandSleep(persistentIslands[static_cast<size_t>(islandId)], timeDelta,
                                hasMovingKinematics, bodiesToSleep);
        }
    } else {
        auto& parallelSleep = scratch->parallelSleep;
        for (auto& local : parallelSleep) {
            local.clear();
        }
        platformator_detail::parallelForIsolated(
            tbb::blocked_range<size_t>(0, activeIslandIds.size(), 16), [&](const auto& range) {
                auto& local = parallelSleep.local();
                for (size_t i = range.begin(); i != range.end(); ++i) {
                    evaluateIslandSleep(persistentIslands[static_cast<size_t>(activeIslandIds[i])],
                                        timeDelta, hasMovingKinematics, local);
                }
            });
        for (auto& local : parallelSleep) {
            bodiesToSleep.insert(bodiesToSleep.end(), local.begin(), local.end());
        }
    }

    for (Rigidbody* body : awakeDynamicBodies) {
        if (body->solverIslandId == ColliderPair::INVALID_ISLAND_ID) {
            advanceSleepTimer(body, isBodyQuiet(body) ? body->getSleepTimer() + timeDelta : 0.0,
                              bodiesToSleep);
        }
    }

    if (!bodiesToSleep.empty()) {
        std::sort(bodiesToSleep.begin(), bodiesToSleep.end(),
                  [](const Rigidbody* a, const Rigidbody* b) {
                      return a->getHandle().slot < b->getHandle().slot;
                  });
        for (Rigidbody* body : bodiesToSleep) {
            body->setIsSleeping(true);
        }
    }

    // Sleep decisions queue membership changes; drain only after all traversals finish.
    reconcileChangedBodies();
}
