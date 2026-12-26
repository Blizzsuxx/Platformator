#pragma once

#include <cassert>
#include <cstdint>

#include "platformator/collider.h"
#include "platformator/collision.h"

class alignas(32) ColliderPair {
    friend class Grid;
    friend class PhysicsManager;
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    friend struct GridUnwindTestAccess;
#endif

   public:
    static constexpr uint32_t INVALID_INDEX = UINT32_MAX;
    static constexpr int32_t INVALID_ISLAND_ID = -1;
    static constexpr uint8_t UNCOLORED = 0xFFu;
    static constexpr uint8_t ENDPOINT_BIT_A = 1u << 0;
    static constexpr uint8_t ENDPOINT_BIT_B = 1u << 1;

    ColliderPair(Collider* a, Collider* b);
    ~ColliderPair();
    ColliderPair(const ColliderPair&) = delete;
    ColliderPair& operator=(const ColliderPair&) = delete;

    Collision* getCollision() noexcept {
        return hasCollision ? &collisionStorage : nullptr;
    }

    const Collision* getCollision() const noexcept {
        return hasCollision ? &collisionStorage : nullptr;
    }

    Collision* getOrCreateCollisionNoEvent();
    void clearCollisionNoEvent() noexcept;

    bool getIsQueuedForNarrowPhase() const noexcept {
        return narrowPhaseQueueIndex != INVALID_INDEX;
    }

    size_t getNarrowPhaseQueueIndex() const noexcept {
        return narrowPhaseQueueIndex == INVALID_INDEX ? SIZE_MAX
                                                      : static_cast<size_t>(narrowPhaseQueueIndex);
    }

    void setNarrowPhaseQueueIndex(size_t index) noexcept {
        narrowPhaseQueueIndex = index == SIZE_MAX ? INVALID_INDEX : static_cast<uint32_t>(index);
    }

    Collider* getObjectA() const noexcept {
        return objectA;
    }

    Collider* getObjectB() const noexcept {
        return objectB;
    }

    bool isInSolver() const noexcept {
        return islandId != INVALID_ISLAND_ID || kinematicSolverIndex != INVALID_INDEX;
    }

    int getWitnessCount() const noexcept {
        return witnessCount;
    }

    void addToWitnessCount(int delta) noexcept {
        witnessCount += delta;
    }

   private:
    uint8_t endpointBit(const Collider* endpoint) const noexcept {
        assert(endpoint == objectA || endpoint == objectB);
        return endpoint == objectA ? ENDPOINT_BIT_A : ENDPOINT_BIT_B;
    }

    size_t getAdjacencyIndex(const Collider* endpoint) const noexcept {
        assert(endpoint == objectA || endpoint == objectB);
        const auto index = endpoint == objectA ? adjacencyIndexA : adjacencyIndexB;
        return index == INVALID_INDEX ? SIZE_MAX : static_cast<size_t>(index);
    }

    void setAdjacencyIndex(const Collider* endpoint, size_t index) noexcept {
        assert(endpoint == objectA || endpoint == objectB);
        auto& position = endpoint == objectA ? adjacencyIndexA : adjacencyIndexB;
        position = index == SIZE_MAX ? INVALID_INDEX : static_cast<uint32_t>(index);
    }

    void clearColorState() noexcept {
        solverColor = UNCOLORED;
        solverColorSlot = INVALID_INDEX;
        solverColoredMask = 0;
    }

    void clearIslandState() noexcept {
        islandId = INVALID_ISLAND_ID;
        islandContactIndex = INVALID_INDEX;
        cachedRbA = nullptr;
        cachedRbB = nullptr;
        assert(solverColor == UNCOLORED);
    }

    // Offsets 0..31: hot pair-queue header (single 64-byte cache line for every 32-byte-aligned
    // pooled slot).
    Collider* objectA;
    Collider* objectB;
    uint32_t narrowPhaseQueueIndex = INVALID_INDEX;
    int32_t witnessCount = 0;
    uint8_t solverColor = UNCOLORED;
    bool hasCollision = false;
    bool isActiveContact = false;
    bool hasDynamicResponse = false;
    uint8_t geometryChangedMask = 0;
    // 3 bytes padding here (offsets 29..31) so cachedRbA starts at offset 32.

    // Offsets 32..55: cached endpoints for island contacts and solver IDs.
    Rigidbody* cachedRbA = nullptr;
    Rigidbody* cachedRbB = nullptr;
    int32_t islandId = INVALID_ISLAND_ID;
    uint32_t kinematicSolverIndex = INVALID_INDEX;

    // Offset 56: collision storage (80 B).
    Collision collisionStorage;

    // Offsets 136..159: cold broadphase/island/solver-color bookkeeping (24 B).
    uint32_t adjacencyIndexA = INVALID_INDEX;
    uint32_t adjacencyIndexB = INVALID_INDEX;
    uint32_t islandContactIndex = INVALID_INDEX;
    uint32_t solverColorSlot = INVALID_INDEX;
    uint8_t solverColoredMask = 0;
};
