#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsgeometry.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

Rigidbody* PhysicsManager::sleeperAgainstStationaryCollider(const ColliderPair& pair,
                                                            uint8_t changedEndpoints) {
    const Collider* a = pair.getObjectA();
    const Collider* b = pair.getObjectB();
    if (a->getIsTrigger() || b->getIsTrigger()) {
        return nullptr;
    }
    auto* rbA = a->getAttachedRigidbody();
    auto* rbB = b->getAttachedRigidbody();
    const auto shouldWake = [](const Rigidbody* sleeper, const Rigidbody* other) {
        return sleeper != nullptr && sleeper->getIsSleeping() &&
               isActiveSolverBody(sleeper) && isActiveSolverBody(other) &&
               (other->getBodyType() == STATIC ||
                (other->getBodyType() == KINEMATIC && !other->isMovingKinematic()));
    };
    if ((changedEndpoints & ColliderPair::ENDPOINT_BIT_B) && shouldWake(rbA, rbB)) {
        return rbA;
    }
    if ((changedEndpoints & ColliderPair::ENDPOINT_BIT_A) && shouldWake(rbB, rbA)) {
        return rbB;
    }
    return nullptr;
}

// ============================================================================
// Broad-Phase & Narrow-Phase Pipeline
// ============================================================================

void PhysicsManager::broadPhase() {
    PLATFORMATOR_BENCH_SCOPE(BroadPhase);

    grid.flushPendingCellUpdates();
    flushColliderResponses();

    PLATFORMATOR_BENCH_SET_COUNTER(OccupiedCellCount, grid.getCells().size());
    PLATFORMATOR_BENCH_SET_COUNTER(CandidatePairCount, grid.getCandidatePairCount());
}

bool PhysicsManager::needsNarrowPhaseTransition(const ColliderPair* pair, bool hadContact,
                                                bool noPendingBodyChanges) const noexcept {
    const auto* collision = pair->getCollision();
    const bool hasContact = collision != nullptr;
    if (hadContact != hasContact) {
        return true;
    }
    if (!hasContact && !pair->isInSolver() && pair->contributedSupportMask == 0 &&
        !pair->isActiveContact) {
        return false;
    }
    if (hasContact && pair->isActiveContact) {
        const Collider* a = pair->getObjectA();
        const Collider* b = pair->getObjectB();
        const bool isTrigger = a->getIsTrigger() || b->getIsTrigger();
        if (!pair->isInSolver() && pair->contributedSupportMask == 0) {
            if (isTrigger || (noPendingBodyChanges && !a->hasNonStaticRigidbody() &&
                              !b->hasNonStaticRigidbody())) {
                return false;
            }
        }
        if (noPendingBodyChanges && pair->isInSolver() && !isTrigger) {
            if (pair->contributedSupportMask == pairSupportMask(pair, collision)) {
                return false;
            }
        }
    }
    return true;
}

void PhysicsManager::applyNarrowPhaseTransition(ColliderPair* pair, bool hadContact,
                                                Rigidbody* sleeper) {
    auto* collision = pair->getCollision();
    const bool hasContact = collision != nullptr;
    if (hadContact != hasContact) {
        const auto type = hasContact ? PhysicsEvent::COLLISION_ENTER : PhysicsEvent::COLLISION_EXIT;
        recordContactTransition(type, pair, collision);
    }
    reconcilePairSupport(pair);
    if (sleeper != nullptr) {
        sleeper->wakeUp();
    }
    refreshContactParticipation(pair, isLiveContact(pair));
}

void PhysicsManager::emitNarrowPhaseDebugDraw() const {
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    auto* window = platformator_detail::RuntimeAccess::gameManager().getWindow();
    if (window == nullptr) {
        return;
    }
    auto& debugDraw = window->getDebugDraw();
    for (int32_t islandId : activeIslandIds) {
        for (const ColliderPair* pair :
             scratch->persistentIslands[static_cast<size_t>(islandId)].contacts) {
            if (auto* collision = pair->getCollision()) {
                debugDraw.addCollisionDebugObject(*collision);
            }
        }
    }
    for (const ColliderPair* pair : kinematicSolverPairs) {
        if (auto* collision = pair->getCollision()) {
            debugDraw.addCollisionDebugObject(*collision);
        }
    }
#endif
}

template <typename OnTransition>
void PhysicsManager::processNarrowPhaseRange(const std::vector<ColliderPair*>& pendingPairs,
                                             size_t start, size_t end, bool noPendingBodyChanges,
                                             OnTransition&& onTransition) {
    for (size_t i = start; i < end; ++i) {
        ColliderPair* pair = pendingPairs[i];
        // Structural queue mutation/erasure cannot overlap this distinct-pair worker batch.
        pair->setNarrowPhaseQueueIndex(SIZE_MAX);
        const bool hadContact = pair->getCollision() != nullptr;
        const uint8_t changedEndpoints = std::exchange(pair->geometryChangedMask, 0);
        physics_geometry::updateContactGeometry(*pair, gravityVectorNormalized);
        const uint8_t incomingEndpoints =
            hadContact ? changedEndpoints
                       : ColliderPair::ENDPOINT_BIT_A | ColliderPair::ENDPOINT_BIT_B;
        Rigidbody* sleeper = incomingEndpoints != 0 && pair->getCollision() != nullptr
                                 ? sleeperAgainstStationaryCollider(*pair, incomingEndpoints)
                                 : nullptr;
        if (sleeper != nullptr || needsNarrowPhaseTransition(pair, hadContact, noPendingBodyChanges)) {
            onTransition(pair, hadContact, sleeper);
        }
    }
}

void PhysicsManager::narrowPhase() {
    PLATFORMATOR_BENCH_SCOPE(NarrowPhase);

    const auto& pendingPairs = *grid.getPendingNarrowPhasePairs();
    const size_t pairCount = pendingPairs.size();
    const bool noPendingBodyChanges = pendingBodyChanges.empty();

    if (pairCount != 0) {
        const bool runParallel =
            pairCount >= NARROW_PHASE_PARALLEL_THRESHOLD && hasParallelPhysicsWorkers();
        const size_t chunkCount = runParallel ? std::min<size_t>(32, (pairCount + 63) / 64) : 1;
        auto& transitionChunks = scratch->narrow.transitionChunks;
        if (transitionChunks.size() < chunkCount) {
            transitionChunks.resize(chunkCount);
        }
        const auto collectTransitions = [&](size_t chunkIdx) {
            auto& transitions = transitionChunks[chunkIdx];
            transitions.clear();
            const auto [start, end] =
                platformator_detail::balancedChunkRange(chunkIdx, pairCount, chunkCount);
            processNarrowPhaseRange(
                pendingPairs, start, end, noPendingBodyChanges,
                [&](ColliderPair* pair, bool hadContact, Rigidbody* sleeper) {
                    transitions.push_back(
                        platformator_detail::NarrowPhaseTransition{pair, sleeper, hadContact});
                });
        };
        // Collect geometry changes before any transition wakes a body, at every worker count.
        if (runParallel) {
            platformator_detail::parallelForIndexIsolated(size_t(0), chunkCount,
                                                          collectTransitions);
        } else {
            collectTransitions(0);
        }

        for (size_t c = 0; c < chunkCount; ++c) {
            for (const auto& entry : transitionChunks[c]) {
                applyNarrowPhaseTransition(entry.pair, entry.hadContact, entry.sleeper);
            }
        }
    }

    PLATFORMATOR_WORK_ADD(geometryPairs, pairCount);
    PLATFORMATOR_WORK_ADD(contactTransitionChecks, pairCount);

    reconcileChangedBodies();

#if PLATFORMATOR_ENABLE_BENCHMARKS
    PLATFORMATOR_BENCH_SET_COUNTER(PendingNarrowPhasePairCount, pairCount);
    PLATFORMATOR_BENCH_SET_COUNTER(ActiveCollisionCount, activeContactCount);
#endif

    grid.clearPendingNarrowPhasePairs();
}
