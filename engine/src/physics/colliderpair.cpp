#include "physics/colliderpair.h"

ColliderPair::ColliderPair(Collider* a, Collider* b)
    : objectA(a->getHandle() < b->getHandle() ? a : b),
      objectB(a->getHandle() < b->getHandle() ? b : a) {}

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
