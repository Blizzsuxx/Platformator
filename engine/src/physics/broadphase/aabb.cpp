#include "physics/broadphase/aabb.h"
#include "physics/broadphase/grid.h"

#include <algorithm>

AABB::AABB(Grid *owner)
    : bindingPool(), bindingMap(), intervalListX(this, true), intervalListY(this, false),
      pairsWithBothAxisOverlapping(), owner(owner)
{
}

AABB::~AABB()
{
    intervalListX.clearForTeardown();
    intervalListY.clearForTeardown();
    bindingMap.forEach([this](Collider *, ColliderBinding *binding) { bindingPool.destroy(binding); });
    bindingMap.clearAndRelease();
    bindingPool.clear();
}

void AABB::add(Collider *element)
{
    ColliderBinding *binding = bindingMap.emplaceIfAbsent(element, [&]() { return bindingPool.create(element); });
    if (binding == nullptr)
    {
        return;
    }
    addBinding(*binding);
}

void AABB::addBinding(ColliderBinding &binding)
{
    const Collider *collider = binding.getCollider();
    intervalListX.add(binding.xBinding, collider->getFatMinX(), collider->getFatMaxX());
    intervalListY.add(binding.yBinding, collider->getFatMinY(), collider->getFatMaxY());
}

void AABB::addBatch(const std::vector<Collider *> &colliders)
{
    if (colliders.size() < 32 || !getIsEmpty())
    {
        for (Collider *collider : colliders)
        {
            add(collider);
        }
        return;
    }

    std::vector<ColliderBinding *> added;
    added.reserve(colliders.size());
    for (Collider *collider : colliders)
    {
        auto *binding = bindingMap.emplaceIfAbsent(collider, [&]() { return bindingPool.create(collider); });
        if (binding)
            added.push_back(binding);
    }
    if (added.empty())
        return;

    std::vector<platformator_detail::ProjectionEndpoint> endpoints;
    endpoints.reserve(added.size() * 2);
    for (ColliderBinding *binding : added)
    {
        const Collider *collider = binding->getCollider();
        endpoints.push_back({&binding->xBinding.minProxy, collider->getFatMinX(), false});
        endpoints.push_back({&binding->xBinding.maxProxy, collider->getFatMaxX(), true});
    }
    std::sort(endpoints.begin(), endpoints.end());
    intervalListX.addBulkEmpty(endpoints);

    endpoints.clear();
    for (ColliderBinding *binding : added)
    {
        const Collider *collider = binding->getCollider();
        endpoints.push_back({&binding->yBinding.minProxy, collider->getFatMinY(), false});
        endpoints.push_back({&binding->yBinding.maxProxy, collider->getFatMaxY(), true});
    }
    std::sort(endpoints.begin(), endpoints.end());
    intervalListY.addBulkEmpty(endpoints);
}

void AABB::beginDeltaBatch()
{
    activeDeltaSink = owner ? &owner->getLocalPairDeltaSink() : nullptr;
}

void AABB::recordDelta(Collider *colliderA, Collider *colliderB, int delta)
{
    if (activeDeltaSink != nullptr)
    {
        PairDeltaCollector::recordTo(*activeDeltaSink, colliderA, colliderB, delta);
    }
    else if (owner != nullptr)
    {
        owner->recordPairDelta(colliderA, colliderB, delta);
    }
}

void AABB::remove(Collider *element)
{
    ColliderBinding *binding = getBinding(element);
    if (binding == nullptr)
    {
        return;
    }

    removeBinding(*binding);
}

void AABB::removeBinding(ColliderBinding &binding)
{
    intervalListX.remove(binding.xBinding);
    intervalListY.remove(binding.yBinding);
    bindingMap.erase(binding.getCollider());
    bindingPool.destroy(&binding);
}

void AABB::removeBatch(const std::vector<Collider *> &colliders)
{
    const size_t bindingCount = bindingMap.size();
    if (bindingCount >= 16 && colliders.size() >= bindingCount)
    {
        // A full reset requires a match for every binding, even if the batch has duplicates.
        FlatPointerSet<ColliderBinding> matched;
        matched.reserve(bindingCount);
        for (Collider *collider : colliders)
        {
            if (ColliderBinding *binding = getBinding(collider))
            {
                matched.insert(binding);
            }
        }

        if (matched.size() == bindingCount)
        {
            for (const PairKey &pair : pairsWithBothAxisOverlapping)
            {
                recordDelta(pair.a, pair.b, -1);
            }
            pairsWithBothAxisOverlapping.clear();
            intervalListX.resetToEmpty();
            intervalListY.resetToEmpty();
            bindingMap.clear();
            for (ColliderBinding *binding : matched)
            {
                bindingPool.destroy(binding);
            }
            return;
        }
    }

    for (Collider *collider : colliders)
    {
        remove(collider);
    }
}

void AABB::repair(Collider *element)
{
    ColliderBinding *binding = getBinding(element);
    if (binding == nullptr)
    {
        return;
    }

    repairBinding(*binding);
}

void AABB::repairBinding(ColliderBinding &binding)
{
    const Collider *collider = binding.getCollider();
    intervalListX.repair(binding.xBinding, collider->getFatMinX(), collider->getFatMaxX());
    intervalListY.repair(binding.yBinding, collider->getFatMinY(), collider->getFatMaxY());
}

AABB::ColliderBinding *AABB::getBinding(Collider *element)
{
    return bindingMap.find(element);
}

SegmentedIntervalList *AABB::getIntervalListX()
{
    return &intervalListX;
}

void AABB::axisOverlapBegin(Collider *colliderA, Collider *colliderB)
{
    if (!colliderA->getIsOwnerActive() || !colliderB->getIsOwnerActive())
    {
        return;
    }
    if (!colliderA->overlapsFatBounds(*colliderB))
    {
        return;
    }
    if ((colliderA->getCollisionGroup() & colliderB->getCollisionMask()) == 0 ||
        (colliderB->getCollisionGroup() & colliderA->getCollisionMask()) == 0)
    {
        return;
    }

    if (pairsWithBothAxisOverlapping.insert(PairKey(colliderA, colliderB)))
    {
        recordDelta(colliderA, colliderB, 1);
    }
}

void AABB::axisOverlapEnd(Collider *colliderA, Collider *colliderB)
{
    if (pairsWithBothAxisOverlapping.erase(PairKey(colliderA, colliderB)) == 0)
    {
        return;
    }

    recordDelta(colliderA, colliderB, -1);
}
