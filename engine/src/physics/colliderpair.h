#pragma once

#include <cassert>
#include <cstdint>
#include "platformator/collider.h"
#include "platformator/collision.h"

class ColliderPair
{
    friend class Grid;
    friend class PhysicsManager;

  public:
    static constexpr uint32_t INVALID_INDEX = UINT32_MAX;
    static constexpr int32_t INVALID_ISLAND_ID = -1;
    static constexpr uint8_t UNCOLORED = 0xFFu;

    ColliderPair(Collider *a, Collider *b);
    ~ColliderPair();
    ColliderPair(const ColliderPair &) = delete;
    ColliderPair &operator=(const ColliderPair &) = delete;

    Collision *getCollision() noexcept
    {
        return hasCollision ? &collisionStorage : nullptr;
    }
    const Collision *getCollision() const noexcept
    {
        return hasCollision ? &collisionStorage : nullptr;
    }
    Collision *getOrCreateCollisionNoEvent();

    void updateCachedCollisionVersions() noexcept
    {
        objectAStateVersion = static_cast<uint32_t>(objectA->getStateVersion());
        objectBStateVersion = static_cast<uint32_t>(objectB->getStateVersion());
    }
    bool shouldUpdate() const noexcept
    {
        return static_cast<uint32_t>(objectA->getStateVersion()) != objectAStateVersion ||
               static_cast<uint32_t>(objectB->getStateVersion()) != objectBStateVersion;
    }
    void clearCollisionNoEvent() noexcept;

    bool getIsQueuedForNarrowPhase() const noexcept
    {
        return narrowPhaseQueueIndex != INVALID_INDEX;
    }
    size_t getNarrowPhaseQueueIndex() const noexcept
    {
        return narrowPhaseQueueIndex == INVALID_INDEX ? SIZE_MAX : static_cast<size_t>(narrowPhaseQueueIndex);
    }
    void setNarrowPhaseQueueIndex(size_t index) noexcept
    {
        narrowPhaseQueueIndex = index == SIZE_MAX ? INVALID_INDEX : static_cast<uint32_t>(index);
    }
    Collider *getObjectA() const noexcept
    {
        return objectA;
    }
    Collider *getObjectB() const noexcept
    {
        return objectB;
    }

    bool isInSolver() const noexcept
    {
        return solverIslandId != INVALID_ISLAND_ID || kinematicSolverIndex != INVALID_INDEX;
    }

    int getWitnessCount() const noexcept
    {
        return witnessCount;
    }
    void addToWitnessCount(int delta) noexcept
    {
        witnessCount += delta;
    }

  private:
    size_t getAdjacencyIndex(const Collider *endpoint) const noexcept
    {
        assert(endpoint == objectA || endpoint == objectB);
        const auto index = endpoint == objectA ? adjacencyIndexA : adjacencyIndexB;
        return index == INVALID_INDEX ? SIZE_MAX : static_cast<size_t>(index);
    }

    void setAdjacencyIndex(const Collider *endpoint, size_t index) noexcept
    {
        assert(endpoint == objectA || endpoint == objectB);
        auto &position = endpoint == objectA ? adjacencyIndexA : adjacencyIndexB;
        position = index == SIZE_MAX ? INVALID_INDEX : static_cast<uint32_t>(index);
    }

    void clearColorState() noexcept
    {
        solverColor = UNCOLORED;
        solverColorSlot = INVALID_INDEX;
        solverColoredMask = 0;
    }

    void clearIslandState() noexcept
    {
        solverIslandId = INVALID_ISLAND_ID;
        solverIslandContactIndex = INVALID_INDEX;
        cachedRbA = nullptr;
        cachedRbB = nullptr;
        clearColorState();
    }

    // Cache Line 0 (64 B): hot pair-queue, narrow-phase filter/dispatch, and island/solver endpoints.
    Collider *objectA;
    Collider *objectB;
    // Cached endpoints for island contacts (eliminates BoxCollider dereferences during solver packing).
    Rigidbody *cachedRbA = nullptr;
    Rigidbody *cachedRbB = nullptr;
    uint32_t objectAStateVersion;
    uint32_t objectBStateVersion;
    uint32_t narrowPhaseQueueIndex;
    uint32_t contactIndex = INVALID_INDEX;
    int32_t solverIslandId = INVALID_ISLAND_ID;
    uint32_t kinematicSolverIndex = INVALID_INDEX;
    uint32_t solverIslandContactIndex = INVALID_INDEX;
    uint8_t solverColor = UNCOLORED;
    bool hasCollision = false;
    bool resultHadContact = false;
#if PLATFORMATOR_ENABLE_WORK_PROBES
    bool resultTestedGeometry = false;
#endif

    // Cache Line 1+ (80 B collision + cold broadphase/support bookkeeping).
    Collision collisionStorage;
    // Exact recipients of this pair's applied-or-queued support credit, not current component caches.
    Rigidbody *contributedSupportBodyA = nullptr;
    Rigidbody *contributedSupportBodyB = nullptr;
    uint32_t adjacencyIndexA;
    uint32_t adjacencyIndexB;
    int32_t witnessCount;
    uint32_t solverColorSlot = INVALID_INDEX;
    uint8_t solverColoredMask = 0;
};
