#include "physics/broadphase/aabb.h"
#include "core/vectorcapacity.h"
#include "physics/broadphase/grid.h"
#include "physics/physicsmanager.h"

#include <algorithm>
#include <oneapi/tbb/parallel_invoke.h>

namespace
{
bool proxySortLess(platformator_detail::ProjectionProxy *a, platformator_detail::ProjectionProxy *b) noexcept
{
    const float posA = a->getCachedProjectedPosition();
    const float posB = b->getCachedProjectedPosition();
    if (posA != posB)
    {
        return posA < posB;
    }
    if (a->getIsMaxima() != b->getIsMaxima())
    {
        return !a->getIsMaxima();
    }
    const Collider *colA = a->getCollider();
    const Collider *colB = b->getCollider();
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
    intervalListX.clear();
    intervalListY.clear();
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
    std::vector<PairDelta> *sink = nullptr;
    size_t firstDelta = 0;
    try
    {
        sink = getPairDeltaSink();
        firstDelta = sink ? sink->size() : 0;
        intervalListX.add(&binding->xBinding);
        intervalListY.add(&binding->yBinding);
    }
    catch (...)
    {
        if (sink)
        {
            discardAddedPairs(std::span(*sink).subspan(firstDelta));
            sink->resize(firstDelta);
        }
        else
        {
            std::vector<PairKey> stalePairs;
            for (const auto &key : pairsWithBothAxisOverlapping)
            {
                if (key.a == binding->collider || key.b == binding->collider)
                {
                    stalePairs.push_back(key);
                }
            }
            for (const auto &key : stalePairs)
            {
                pairsWithBothAxisOverlapping.erase(key);
            }
        }
        discardFailedAdd(binding);
        throw;
    }
}

void AABB::discardFailedAdd(ColliderBinding *binding) noexcept
{
    intervalListX.discardFailedAdd(binding->xBinding);
    intervalListY.discardFailedAdd(binding->yBinding);
    bindingMap.erase(binding->collider);
    bindingPool.destroy(binding);
}

void AABB::discardAddedPairs(std::span<const PairDelta> deltas) noexcept
{
    for (const auto &delta : deltas)
        pairsWithBothAxisOverlapping.erase(PairKey(delta.colliderA, delta.colliderB));
}

template <typename FnX, typename FnY>
void AABB::runAxesInParallelOrSerial(bool parallel, std::vector<PairDelta> *overrideSink, FnX &&fnX, FnY &&fnY)
{
    auto *savedSink = activeDeltaSink;
    activeDeltaSink = overrideSink;
    struct RestoreSink
    {
        std::vector<PairDelta> *&slot;
        std::vector<PairDelta> *saved;
        ~RestoreSink() noexcept { slot = saved; }
    } restore{activeDeltaSink, savedSink};

    if (parallel && PhysicsManager::hasParallelPhysicsWorkers())
    {
        tbb::parallel_invoke(std::forward<FnX>(fnX), std::forward<FnY>(fnY));
    }
    else
    {
        fnX();
        fnY();
    }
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
    // Only X emits deltas. Stage them until both axes finish, even if X runs on another worker.
    std::vector<PairDelta> deltas;
    try
    {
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
            std::vector<platformator_detail::ProjectionProxy *> xProxies;
            std::vector<platformator_detail::ProjectionProxy *> yProxies;
            xProxies.reserve(added.size() * 2);
            yProxies.reserve(added.size() * 2);
            for (ColliderBinding *binding : added)
            {
                xProxies.push_back(&binding->xBinding.minProxy);
                xProxies.push_back(&binding->xBinding.maxProxy);
                yProxies.push_back(&binding->yBinding.minProxy);
                yProxies.push_back(&binding->yBinding.maxProxy);
            }

            runAxesInParallelOrSerial(
                added.size() >= 64, &deltas,
                [&] {
                    std::sort(xProxies.begin(), xProxies.end(), proxySortLess);
                    intervalListX.addBulkEmpty(xProxies);
                },
                [&] {
                    std::sort(yProxies.begin(), yProxies.end(), proxySortLess);
                    intervalListY.addBulkEmpty(yProxies);
                });
        }
        else
        {
            runAxesInParallelOrSerial(
                added.size() >= 64, &deltas,
                [&] {
                    for (auto *binding : added)
                        intervalListX.add(&binding->xBinding);
                },
                [&] {
                    for (auto *binding : added)
                        intervalListY.add(&binding->yBinding);
                });
        }

        if (!deltas.empty())
        {
            if (auto *sink = getPairDeltaSink())
            {
                platformator_detail::reserveForAppend(*sink, deltas.size());
                sink->insert(sink->end(), deltas.begin(), deltas.end());
            }
        }
    }
    catch (...)
    {
        discardAddedPairs(deltas);
        for (auto *binding : added)
            discardFailedAdd(binding);
        throw;
    }
}

std::vector<PairDelta> *AABB::getPairDeltaSink()
{
    return activeDeltaSink ? activeDeltaSink : owner ? &owner->getLocalPairDeltaSink() : nullptr;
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

    intervalListX.remove(&binding->xBinding);
    intervalListY.remove(&binding->yBinding);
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
    struct PendingRemovalResetGuard
    {
        std::vector<ColliderBinding *> &bindings;
        size_t startIndex = 0;
        bool active = true;
        ~PendingRemovalResetGuard() noexcept
        {
            if (!active)
                return;
            for (size_t i = startIndex; i < bindings.size(); ++i)
                bindings[i]->pendingRemoval = false;
        }
    } resetGuard{toRemove};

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
        resetGuard.active = false;
        return;
    }
    if (bindingMap.size() >= 16 && toRemove.size() == bindingMap.size())
    {
        clearAllMatchedBindings(toRemove);
        resetGuard.active = false;
        return;
    }
    if (toRemove.size() < 64)
    {
        for (size_t i = 0; i < toRemove.size(); ++i)
        {
            resetGuard.startIndex = i;
            remove(toRemove[i]);
        }
        resetGuard.active = false;
        return;
    }

    runAxesInParallelOrSerial(
        true, nullptr,
        [&]() {
            for (ColliderBinding *binding : toRemove)
            {
                intervalListX.remove(&binding->xBinding);
            }
        },
        [&]() {
            for (ColliderBinding *binding : toRemove)
            {
                intervalListY.remove(&binding->yBinding);
            }
        });

    resetGuard.active = false;
    for (ColliderBinding *binding : toRemove)
    {
        bindingMap.erase(binding->collider);
        bindingPool.destroy(binding);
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

void AABB::repairAxis(SegmentedIntervalList &list, platformator_detail::ProjectionAxisBinding &axisBinding)
{
    const float oldMin = axisBinding.minProxy.getCachedProjectedPosition();
    const float newMin = axisBinding.minProxy.getProjectedPosition();
    const float oldMax = axisBinding.maxProxy.getCachedProjectedPosition();
    const float newMax = axisBinding.maxProxy.getProjectedPosition();
    const bool minChanged = newMin != oldMin;
    const bool maxChanged = newMax != oldMax;
    if (!minChanged && !maxChanged)
    {
        return;
    }

    const auto move = [&](platformator_detail::ProjectionProxy &proxy, float position) {
        proxy.setCachedProjectedPosition(position);
        list.repairProjection(&proxy);
    };

    // Move the leading endpoint first so fast motion never inverts [min, max] mid-repair.
    if (newMax > oldMax)
    {
        move(axisBinding.maxProxy, newMax);
        if (minChanged)
            move(axisBinding.minProxy, newMin);
    }
    else
    {
        if (minChanged)
            move(axisBinding.minProxy, newMin);
        if (maxChanged)
            move(axisBinding.maxProxy, newMax);
    }
}

void AABB::repair(ColliderBinding *binding)
{
    repairAxis(intervalListX, binding->xBinding);
    repairAxis(intervalListY, binding->yBinding);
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

    const PairKey pair(colliderA, colliderB);
    if (pairsWithBothAxisOverlapping.insert(pair))
    {
        try
        {
            recordDelta(colliderA, colliderB, 1);
        }
        catch (...)
        {
            pairsWithBothAxisOverlapping.erase(pair);
            throw;
        }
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
