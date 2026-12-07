#include "physics/physicsmanager.h"

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/physicsgeometry.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"
#include "rendering/debugdraw.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

// ============================================================================
// Broad-Phase & Narrow-Phase Pipeline
// ============================================================================

void PhysicsManager::checkForCollisions()
{
    broadPhase();
    narrowPhase();
}

void PhysicsManager::broadPhase()
{
    PLATFORMATOR_BENCH_SCOPE(BroadPhase);

    grid.flushPendingCellUpdates();
    flushColliderResponses();

    PLATFORMATOR_BENCH_SET_COUNTER(OccupiedCellCount, grid.getCells().size());
    PLATFORMATOR_BENCH_SET_COUNTER(CandidatePairCount, grid.getCandidatePairCount());
}

bool PhysicsManager::needsNarrowPhaseTransition(const ColliderPair *pair, bool hadContact,
                                                bool noPendingBodyChanges) const noexcept
{
    const auto *collision = pair->getCollision();
    const bool hasContact = collision != nullptr;
    if (hadContact != hasContact)
    {
        return true;
    }
    if (!hasContact && !pair->isInSolver() && pair->contributedSupportMask == 0 && !pair->isActiveContact)
    {
        return false;
    }
    if (hasContact && pair->isActiveContact)
    {
        if (!pair->isInSolver() && pair->contributedSupportMask == 0)
        {
            const Collider *a = pair->getObjectA();
            const Collider *b = pair->getObjectB();
            if (a->getIsTrigger() || b->getIsTrigger() ||
                (noPendingBodyChanges && !a->hasNonStaticRigidbody() && !b->hasNonStaticRigidbody()))
            {
                return false;
            }
        }
        if (noPendingBodyChanges && pair->isInSolver())
        {
            if (pair->contributedSupportMask == pairSupportMask(pair, collision))
            {
                return false;
            }
        }
    }
    return true;
}

void PhysicsManager::applyNarrowPhaseTransition(ColliderPair *pair, bool hadContact)
{
    auto *collision = pair->getCollision();
    const bool hasContact = collision != nullptr;
    if (hadContact != hasContact)
    {
        const auto type = hasContact ? PhysicsEvent::COLLISION_ENTER : PhysicsEvent::COLLISION_EXIT;
        recordContactTransition(type, pair, collision);
    }
    reconcilePairSupport(pair);
    refreshContactParticipation(pair, isLiveContact(pair));
}

void PhysicsManager::emitNarrowPhaseDebugDraw() const
{
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    for (int32_t islandId : activeIslandIds)
    {
        for (const ColliderPair *pair : scratch->persistentIslands[static_cast<size_t>(islandId)].contacts)
        {
            if (auto *collision = pair->getCollision())
            {
                DebugDraw::getInstance().addCollisionDebugObject(*collision);
            }
        }
    }
    for (const ColliderPair *pair : kinematicSolverPairs)
    {
        if (auto *collision = pair->getCollision())
        {
            DebugDraw::getInstance().addCollisionDebugObject(*collision);
        }
    }
#endif
}

template <typename OnTransition>
void PhysicsManager::processNarrowPhaseRange(const std::vector<ColliderPair *> &pendingPairs, size_t start, size_t end,
                                             bool noPendingBodyChanges, OnTransition &&onTransition)
{
    for (size_t i = start; i < end; ++i)
    {
        ColliderPair *pair = pendingPairs[i];
        const bool hadContact = processNarrowPhasePair(pair);
        if (needsNarrowPhaseTransition(pair, hadContact, noPendingBodyChanges))
        {
            onTransition(pair, hadContact);
        }
    }
}

void PhysicsManager::narrowPhase()
{
    PLATFORMATOR_BENCH_SCOPE(NarrowPhase);

    const auto &pendingPairs = *grid.getPendingNarrowPhasePairs();
    const size_t pairCount = pendingPairs.size();
    const bool noPendingBodyChanges = pendingBodyChanges.empty();

    if (pairCount < NARROW_PHASE_PARALLEL_THRESHOLD || !hasParallelPhysicsWorkers())
    {
        processNarrowPhaseRange(pendingPairs, 0, pairCount, noPendingBodyChanges,
                                [this](ColliderPair *pair, bool hadContact) {
                                    applyNarrowPhaseTransition(pair, hadContact);
                                });
    }
    else
    {
        auto &narrowScratch = scratch->narrow;
        const size_t chunkCount = std::min<size_t>(32, (pairCount + 63) / 64);
        if (narrowScratch.transitionChunks.size() < chunkCount)
        {
            narrowScratch.transitionChunks.resize(chunkCount);
        }
        platformator_detail::parallelForIndexIsolated(size_t(0), chunkCount, [&](size_t chunkIdx) {
            auto &transitions = narrowScratch.transitionChunks[chunkIdx];
            transitions.clear();
            const auto [start, end] = platformator_detail::balancedChunkRange(chunkIdx, pairCount, chunkCount);
            processNarrowPhaseRange(pendingPairs, start, end, noPendingBodyChanges,
                                    [&](ColliderPair *pair, bool hadContact) {
                                        transitions.push_back(platformator_detail::NarrowPhaseTransition{pair, hadContact});
                                    });
        });

        for (size_t c = 0; c < chunkCount; ++c)
        {
            for (const auto &entry : narrowScratch.transitionChunks[c])
            {
                applyNarrowPhaseTransition(entry.pair, entry.hadContact);
            }
        }
    }

    PLATFORMATOR_WORK_ADD(geometryPairs, pairCount);
    PLATFORMATOR_WORK_ADD(contactTransitionChecks, pairCount);

    flushSupportDeltas();

#if PLATFORMATOR_ENABLE_BENCHMARKS
    PLATFORMATOR_BENCH_SET_COUNTER(PendingNarrowPhasePairCount, pairCount);
    PLATFORMATOR_BENCH_SET_COUNTER(ActiveCollisionCount, activeContactCount);
#endif

    grid.clearPendingNarrowPhasePairs();
}

bool PhysicsManager::processNarrowPhasePair(ColliderPair *pair)
{
    // Structural queue mutation/erasure cannot overlap this distinct-pair worker batch.
    pair->setNarrowPhaseQueueIndex(SIZE_MAX);
    const bool hadContact = pair->getCollision() != nullptr;
    physics_geometry::updateContactGeometry(*pair, gravityVectorNormalized);
    return hadContact;
}
