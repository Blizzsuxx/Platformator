#include "physics/colliderpair.h"

ColliderPair::ColliderPair(Collider *a, Collider *b)
    : objectA(nullptr), objectB(nullptr), narrowPhaseQueueIndex(INVALID_INDEX), hasCollision(false),
      collisionStorage(), adjacencyIndexA(INVALID_INDEX), adjacencyIndexB(INVALID_INDEX), witnessCount(0)
{
    if (a->getHandle() < b->getHandle())
    {
        objectA = a;
        objectB = b;
    }
    else
    {
        objectA = b;
        objectB = a;
    }
}

ColliderPair::~ColliderPair() = default;

Collision *ColliderPair::getOrCreateCollisionNoEvent()
{
    if (!hasCollision)
    {
        collisionStorage = Collision(objectA, objectB);
        hasCollision = true;
    }

    return &collisionStorage;
}

void ColliderPair::clearCollisionNoEvent() noexcept
{
    hasCollision = false;
}
