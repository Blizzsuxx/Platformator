#include "physics/broadphase/aabb.h"
#include "physics/broadphase/grid.h"

#include <algorithm>

namespace
{
bool endpointSortLess(const platformator_detail::ProjectionEndpoint &a,
                      const platformator_detail::ProjectionEndpoint &b) noexcept
{
    if (a.position != b.position)
    {
        return a.position < b.position;
    }
    if (a.maximum != b.maximum)
    {
        return !a.maximum;
    }
    const Collider *colA = a.proxy->getCollider();
    const Collider *colB = b.proxy->getCollider();
    const uint32_t slotA = colA->getHandle().slot;
    const uint32_t slotB = colB->getHandle().slot;
    if (slotA != slotB)
    {
        return slotA < slotB;
    }
    return colA < colB;
}
} // namespace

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
    const Collider *collider = binding.collider;
    intervalListX.add(binding.xBinding, collider->getFatMinX(), collider->getFatMaxX());
    intervalListY.add(binding.yBinding, collider->getFatMinY(), collider->getFatMaxY());
}

void AABB::addBatch(const std::vector<Collider *> &colliders)
{
    if (colliders.size() < 32)
    {
        for (Collider *collider : colliders)
        {
            add(collider);
        }
        return;
    }

    const bool wasEmpty = getIsEmpty();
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

    if (wasEmpty)
    {
        std::vector<platformator_detail::ProjectionEndpoint> endpoints;
        endpoints.reserve(added.size() * 2);
        for (ColliderBinding *binding : added)
        {
            endpoints.push_back({&binding->xBinding.minProxy, binding->collider->getFatMinX(), false});
            endpoints.push_back({&binding->xBinding.maxProxy, binding->collider->getFatMaxX(), true});
        }
        std::sort(endpoints.begin(), endpoints.end(), endpointSortLess);
        intervalListX.addBulkEmpty(endpoints);

        endpoints.clear();
        for (ColliderBinding *binding : added)
        {
            endpoints.push_back({&binding->yBinding.minProxy, binding->collider->getFatMinY(), false});
            endpoints.push_back({&binding->yBinding.maxProxy, binding->collider->getFatMaxY(), true});
        }
        std::sort(endpoints.begin(), endpoints.end(), endpointSortLess);
        intervalListY.addBulkEmpty(endpoints);
    }
    else
    {
        for (ColliderBinding *binding : added)
        {
            addBinding(*binding);
        }
    }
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

    remove(binding);
}

void AABB::remove(ColliderBinding *binding)
{
    if (binding == nullptr)
    {
        return;
    }

    intervalListX.remove(binding->xBinding);
    intervalListY.remove(binding->yBinding);
    bindingMap.erase(binding->collider);
    bindingPool.destroy(binding);
}

void AABB::clearAllMatchedBindings(std::vector<ColliderBinding *> &matched)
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
    matched.clear();
}

void AABB::removeBatch(const std::vector<Collider *> &colliders)
{
    if (colliders.empty())
    {
        return;
    }
    if (colliders.size() < 16 || (colliders.size() < 64 && colliders.size() < bindingMap.size()))
    {
        for (Collider *collider : colliders)
        {
            remove(collider);
        }
        return;
    }

    std::vector<ColliderBinding *> toRemove;
    toRemove.reserve(std::min(colliders.size(), bindingMap.size()));
    for (Collider *collider : colliders)
    {
        if (ColliderBinding *binding = bindingMap.find(collider); binding != nullptr && !binding->pendingRemoval)
        {
            binding->pendingRemoval = true;
            toRemove.push_back(binding);
        }
    }
    if (toRemove.empty())
    {
        return;
    }
    if (bindingMap.size() >= 16 && toRemove.size() == bindingMap.size())
    {
        clearAllMatchedBindings(toRemove);
        return;
    }
    for (ColliderBinding *binding : toRemove)
    {
        remove(binding);
    }
}

void AABB::repair(Collider *element)
{
    ColliderBinding *binding = getBinding(element);
    if (binding == nullptr)
    {
        return;
    }

    repair(binding);
}

void AABB::repair(ColliderBinding *binding)
{
    const Collider *collider = binding->collider;
    intervalListX.repair(binding->xBinding, collider->getFatMinX(), collider->getFatMaxX());
    intervalListY.repair(binding->yBinding, collider->getFatMinY(), collider->getFatMaxY());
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

bool AABB::getIsEmpty() const
{
    // checking just one is enough because if one is empty, the other one has to be empty as well
    return intervalListX.getIsEmpty();
}
