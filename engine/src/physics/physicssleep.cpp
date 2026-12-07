#include "physics/physicsmanager.h"

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

#include <oneapi/tbb/blocked_range.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

bool PhysicsManager::isBodyQuiet(const Rigidbody *body) noexcept
{
    constexpr float linearThresholdSq = LINEAR_SLEEP_THRESHOLD * LINEAR_SLEEP_THRESHOLD;
    return body->getVelocity().squaredNorm() <= linearThresholdSq &&
           std::abs(body->getAngularVelocity()) <= ANGULAR_SLEEP_THRESHOLD;
}

void PhysicsManager::advanceSleepTimer(Rigidbody *body, double timer, std::vector<Rigidbody *> &toSleep)
{
    if (timer >= SLEEP_DELAY)
    {
        toSleep.push_back(body);
    }
    else
    {
        body->setSleepTimer(timer);
    }
}

// ============================================================================
// Island & Isolated Body Sleep Evaluation
// ============================================================================

void PhysicsManager::evaluateMixedIslandSleep(const PersistentIsland &island, double timeDelta,
                                              bool checkNonCandidateWakeMotion, SleepScratch &scratch,
                                              std::vector<Rigidbody *> &toSleep)
{
    // Mixed island (some bodies unsupported or already sleeping): preserve exact sleep-candidate connectivity.
    const size_t bodyCount = island.bodies.size();
    scratch.dsu.reset(bodyCount);
    scratch.compQuiet.assign(bodyCount, 1);
    scratch.compTimer.resize(bodyCount);
    for (size_t i = 0; i < bodyCount; ++i)
    {
        scratch.compTimer[i] = island.bodies[i]->getSleepTimer();
    }

    for (const ColliderPair *pair : island.contacts)
    {
        if (pair->getCollision() == nullptr)
            continue;
        const auto [rbA, rbB] = pairRigidbodies(pair);
        if (rbA == nullptr || rbB == nullptr ||
            rbA->sleepCandidateIndex == Rigidbody::INVALID_INDEX ||
            rbB->sleepCandidateIndex == Rigidbody::INVALID_INDEX ||
            rbA->solverIslandId != island.id || rbB->solverIslandId != island.id)
        {
            continue;
        }
        scratch.dsu.unite(rbA->solverIslandBodyIndex, rbB->solverIslandBodyIndex);
    }

    for (size_t i = 0; i < bodyCount; ++i)
    {
        Rigidbody *body = island.bodies[i];
        if (body->sleepCandidateIndex == Rigidbody::INVALID_INDEX)
        {
            continue;
        }
        const uint32_t root = scratch.dsu.find(static_cast<uint32_t>(i));
        scratch.compQuiet[root] = static_cast<uint8_t>(scratch.compQuiet[root] && isBodyQuiet(body));
        scratch.compTimer[root] = std::min(scratch.compTimer[root], body->getSleepTimer());
    }

    if (checkNonCandidateWakeMotion)
    {
        for (const ColliderPair *pair : island.contacts)
        {
            if (pair->getCollision() == nullptr)
            {
                continue;
            }
            const auto [rbA, rbB] = pairRigidbodies(pair);
            if (rbA == nullptr || rbB == nullptr)
            {
                continue;
            }
            if (rbA->sleepCandidateIndex == Rigidbody::INVALID_INDEX && hasWakeMotion(rbA) &&
                rbB->solverIslandId == island.id && rbB->sleepCandidateIndex != Rigidbody::INVALID_INDEX)
            {
                scratch.compQuiet[scratch.dsu.find(rbB->solverIslandBodyIndex)] = 0;
            }
            if (rbB->sleepCandidateIndex == Rigidbody::INVALID_INDEX && hasWakeMotion(rbB) &&
                rbA->solverIslandId == island.id && rbA->sleepCandidateIndex != Rigidbody::INVALID_INDEX)
            {
                scratch.compQuiet[scratch.dsu.find(rbA->solverIslandBodyIndex)] = 0;
            }
        }
    }

    for (size_t i = 0; i < bodyCount; ++i)
    {
        Rigidbody *body = island.bodies[i];
        if (body->sleepCandidateIndex == Rigidbody::INVALID_INDEX)
        {
            continue;
        }
        const uint32_t root = scratch.dsu.find(static_cast<uint32_t>(i));
        advanceSleepTimer(body, scratch.compQuiet[root] ? scratch.compTimer[root] + timeDelta : 0.0, toSleep);
    }
}

size_t PhysicsManager::evaluateIslandSleep(const PersistentIsland &island, double timeDelta, bool hasMovingKinematics,
                                           SleepScratch &scratch, std::vector<Rigidbody *> &toSleep)
{
    size_t candidateCount = 0;
    bool allQuiet = true;
    bool anyQuiet = false;
    bool hasAwakeNonCandidate = false;
    double minTimer = std::numeric_limits<double>::infinity();
    for (Rigidbody *body : island.bodies)
    {
        if (body->sleepCandidateIndex != Rigidbody::INVALID_INDEX)
        {
            ++candidateCount;
            const bool bodyQuiet = isBodyQuiet(body);
            allQuiet &= bodyQuiet;
            anyQuiet |= bodyQuiet;
            minTimer = std::min(minTimer, body->getSleepTimer());
        }
        else if (!body->getIsSleeping())
        {
            hasAwakeNonCandidate = true;
        }
    }
    if (candidateCount == 0)
    {
        return 0;
    }

    if (!anyQuiet || (!hasAwakeNonCandidate && !allQuiet))
    {
        for (Rigidbody *body : island.bodies)
        {
            if (body->sleepCandidateIndex != Rigidbody::INVALID_INDEX)
            {
                body->setSleepTimer(0.0);
            }
        }
        return candidateCount;
    }

    if (candidateCount == island.bodies.size())
    {
        bool quiet = allQuiet;
        if (quiet && hasMovingKinematics)
        {
            for (const ColliderPair *pair : island.contacts)
            {
                if (pair->getCollision() == nullptr)
                {
                    continue;
                }
                const auto [rbA, rbB] = pairRigidbodies(pair);
                if ((rbA != nullptr && rbA->isMovingKinematic()) || (rbB != nullptr && rbB->isMovingKinematic()))
                {
                    quiet = false;
                    break;
                }
            }
        }
        const double timer = quiet ? minTimer + timeDelta : 0.0;
        for (Rigidbody *body : island.bodies)
        {
            advanceSleepTimer(body, timer, toSleep);
        }
        return candidateCount;
    }

    evaluateMixedIslandSleep(island, timeDelta, hasAwakeNonCandidate || hasMovingKinematics, scratch, toSleep);
    return candidateCount;
}

void PhysicsManager::updateSleepingStates(double timeDelta)
{
#if PLATFORMATOR_ENABLE_BENCHMARKS
    if (benchmarkSleepingDisabled)
    {
        return;
    }
#endif
    PLATFORMATOR_WORK_ADD(sleepBodies, sleepCandidates.size());
    if (sleepCandidates.empty())
    {
        return;
    }

    auto &persistentIslands = scratch->persistentIslands;
    auto &bodiesToSleep = scratch->bodiesToSleep;
    bodiesToSleep.clear();
    size_t visitedCandidates = 0;
    const bool runParallel = activeIslandIds.size() >= 32 && hasParallelPhysicsWorkers();
    const bool hasMovingKinematics = !movingKinematicBodies.empty();

    if (!runParallel)
    {
        for (int32_t islandId : activeIslandIds)
        {
            visitedCandidates += evaluateIslandSleep(persistentIslands[static_cast<size_t>(islandId)], timeDelta,
                                                     hasMovingKinematics, scratch->serialSleep, bodiesToSleep);
        }
    }
    else
    {
        auto &parallelSleepScratch = scratch->parallelSleep;
        for (auto &local : parallelSleepScratch)
        {
            local.toSleep.clear();
        }
        std::atomic<size_t> parallelVisited{0};
        platformator_detail::parallelForIsolated(
            tbb::blocked_range<size_t>(0, activeIslandIds.size(), 16), [&](const auto &range) {
                auto &localScratch = parallelSleepScratch.local();
                size_t localCount = 0;
                for (size_t i = range.begin(); i != range.end(); ++i)
                {
                    localCount += evaluateIslandSleep(persistentIslands[static_cast<size_t>(activeIslandIds[i])],
                                                      timeDelta, hasMovingKinematics, localScratch,
                                                      localScratch.toSleep);
                }
                if (localCount > 0)
                {
                    parallelVisited.fetch_add(localCount, std::memory_order_relaxed);
                }
            });
        visitedCandidates = parallelVisited.load(std::memory_order_relaxed);
        for (auto &local : parallelSleepScratch)
        {
            bodiesToSleep.insert(bodiesToSleep.end(), local.toSleep.begin(), local.toSleep.end());
            local.toSleep.clear();
        }
    }

    // Evaluate isolated sleep candidates (0 active dynamic contacts, e.g. zero-gravity bodies).
    if (visitedCandidates < sleepCandidates.size())
    {
        for (Rigidbody *body : sleepCandidates)
        {
            if (body->solverIslandId != ColliderPair::INVALID_ISLAND_ID)
            {
                continue;
            }
            advanceSleepTimer(body, isBodyQuiet(body) ? body->getSleepTimer() + timeDelta : 0.0,
                              bodiesToSleep);
        }
    }

    if (!bodiesToSleep.empty())
    {
        if (bodiesToSleep.size() > 1)
        {
            std::sort(bodiesToSleep.begin(), bodiesToSleep.end(), [](const Rigidbody *a, const Rigidbody *b) {
                return a->getHandle().slot < b->getHandle().slot;
            });
        }
        for (Rigidbody *body : bodiesToSleep)
        {
            body->setIsSleeping(true);
        }
    }

    // Sleep decisions queue membership changes; drain only after all traversals finish.
    reconcileChangedBodies();
}
