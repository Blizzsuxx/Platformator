#include "physics/colliderpair.h"

#include <cstddef>

ColliderPair::ColliderPair(Collider* a, Collider* b)
    : objectA(a->getHandle() < b->getHandle() ? a : b),
      objectB(a->getHandle() < b->getHandle() ? b : a) {
    static_assert(sizeof(ColliderPair) == 160,
                  "ColliderPair layout must not grow past 160 bytes");
    static_assert(alignof(ColliderPair) == 32, "ColliderPair must be 32-byte aligned");
    static_assert(sizeof(Collider) == 216, "Collider layout must not grow");
    static_assert(offsetof(ColliderPair, objectA) == 0, "objectA offset");
    static_assert(offsetof(ColliderPair, objectB) == 8, "objectB offset");
    static_assert(offsetof(ColliderPair, narrowPhaseQueueIndex) == 16,
                  "narrowPhaseQueueIndex offset");
    static_assert(offsetof(ColliderPair, witnessCount) == 20, "witnessCount offset");
    static_assert(offsetof(ColliderPair, solverColor) == 24, "solverColor offset");
    static_assert(offsetof(ColliderPair, hasCollision) == 25, "hasCollision offset");
    static_assert(offsetof(ColliderPair, isActiveContact) == 26, "isActiveContact offset");
    static_assert(offsetof(ColliderPair, hasDynamicResponse) == 27, "hasDynamicResponse offset");
    static_assert(offsetof(ColliderPair, geometryChangedMask) == 28,
                  "geometryChangedMask offset");
    static_assert(offsetof(ColliderPair, geometryChangedMask) + sizeof(uint8_t) <= 32,
                  "pair-queue header must fit in [0, 32)");
    static_assert(offsetof(ColliderPair, cachedRbA) == 32, "cachedRbA offset");
    static_assert(offsetof(ColliderPair, cachedRbB) == 40, "cachedRbB offset");
    static_assert(offsetof(ColliderPair, islandId) == 48, "islandId offset");
    static_assert(offsetof(ColliderPair, kinematicSolverIndex) == 52,
                  "kinematicSolverIndex offset");
    static_assert(offsetof(ColliderPair, collisionStorage) == 56, "collisionStorage offset");
}

ColliderPair::~ColliderPair() = default;

Collision* ColliderPair::getOrCreateCollisionNoEvent() {
    if (!hasCollision) {
        collisionStorage = Collision(objectA, objectB);
        hasCollision = true;
    }

    return &collisionStorage;
}

void ColliderPair::clearCollisionNoEvent() noexcept {
    hasCollision = false;
}
