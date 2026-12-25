#include "physics/colliderpair.h"

#include <cstddef>

ColliderPair::ColliderPair(Collider* a, Collider* b)
    : objectA(a->getHandle() < b->getHandle() ? a : b),
      objectB(a->getHandle() < b->getHandle() ? b : a) {
    static_assert(offsetof(ColliderPair, witnessCount) + sizeof(int32_t) <= 64,
                  "witnessCount must stay on Cache Line 0");
    static_assert(sizeof(ColliderPair) == 160,
                  "ColliderPair layout must not grow past 160 bytes");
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
