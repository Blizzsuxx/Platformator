#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <limits>

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"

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

void PhysicsManager::evaluateIslandSleep(const ContactIsland& island, double timeDelta,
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

    const auto& islands = scratch->islands;
    auto& bodiesToSleep = scratch->bodiesToSleep;
    bodiesToSleep.clear();
    const bool hasMovingKinematics = !movingKinematicBodies.empty();
    for (int32_t islandId : activeIslandIds) {
        evaluateIslandSleep(islands[static_cast<size_t>(islandId)], timeDelta, hasMovingKinematics,
                            bodiesToSleep);
    }

    for (Rigidbody* body : awakeDynamicBodies) {
        if (body->islandId == ColliderPair::INVALID_ISLAND_ID) {
            if (isBodyQuiet(body)) {
                advanceSleepTimer(body, body->getSleepTimer() + timeDelta, bodiesToSleep);
            } else if (body->getSleepTimer() != 0.0) {
                advanceSleepTimer(body, 0.0, bodiesToSleep);
            }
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
    reconcileBodyParticipationChanges();
}
