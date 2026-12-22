#include "physics/broadphase/aabb.h"

#include <algorithm>
#include <cassert>

#include "physics/broadphase/grid.h"
#ifndef NDEBUG
#include <unordered_set>
#endif

AABB::AABB(Grid* owner)
    : bindingPool(),
      bindingMap(),
      intervalListX(this, AxisRole::Primary),
      intervalListY(this, AxisRole::Secondary),
      pairsWithBothAxisOverlapping(),
      owner(owner) {}

AABB::~AABB() {
    bindingMap.forEach(
        [this](Collider*, ColliderBinding* binding) { bindingPool.destroy(binding); });
}

void AABB::add(Collider* element) {
    ColliderBinding* binding =
        bindingMap.emplaceIfAbsent(element, [&]() { return bindingPool.create(element); });
    if (binding == nullptr) {
        return;
    }
    intervalListX.add(binding->xBinding, element->getFatMinX(), element->getFatMaxX());
    intervalListY.add(binding->yBinding, element->getFatMinY(), element->getFatMaxY());
}

void AABB::addBatch(const std::vector<Collider*>& colliders, BatchScratch* scratch) {
    if (colliders.size() < 32 || !getIsEmpty()) {
        for (Collider* collider : colliders) {
            add(collider);
        }
        return;
    }

    BatchScratch localScratch;
    BatchScratch& work = scratch != nullptr ? *scratch : localScratch;
    auto& added = work.added;

    added.clear();
    added.reserve(colliders.size());
    for (Collider* collider : colliders) {
        auto* binding =
            bindingMap.emplaceIfAbsent(collider, [&]() { return bindingPool.create(collider); });
        if (binding) {
            added.push_back(binding);
        }
    }
    assert(!added.empty());

    sortAndLoadAxis(Axis::X, work);
    sortAndLoadAxis(Axis::Y, work);
}

void AABB::sortAndLoadAxis(Axis coordinate, BatchScratch& work) {
    const bool isX = coordinate == Axis::X;
    auto& list = isX ? intervalListX : intervalListY;
    auto& batchEndpoints = work.batchEndpoints;
    batchEndpoints.clear();
    batchEndpoints.reserve(work.added.size() * 2);
    for (ColliderBinding* binding : work.added) {
        const Collider* collider = binding->getCollider();
        const uint32_t slot = collider->getHandle().slot;
        auto& axis = isX ? binding->xBinding : binding->yBinding;
        const float minCoord = isX ? collider->getFatMinX() : collider->getFatMinY();
        const float maxCoord = isX ? collider->getFatMaxX() : collider->getFatMaxY();
        batchEndpoints.push_back({{&axis.minProxy, minCoord, false}, slot, collider});
        batchEndpoints.push_back({{&axis.maxProxy, maxCoord, true}, slot, collider});
    }
    std::sort(batchEndpoints.begin(), batchEndpoints.end());
    list.addBulkEmpty(batchEndpoints, work.active);
}

void AABB::beginDeltaBatch() {
    activeDeltaSink = owner ? &owner->getLocalPairDeltaSink() : nullptr;
}

void AABB::recordDelta(Collider* colliderA, Collider* colliderB, int delta) {
    if (activeDeltaSink != nullptr) {
        PairDeltaCollector::recordTo(*activeDeltaSink, colliderA, colliderB, delta);
    } else if (owner != nullptr) {
        owner->recordPairDelta(colliderA, colliderB, delta);
    }
}

void AABB::remove(Collider* element) {
    ColliderBinding* binding = getBinding(element);
    if (binding == nullptr) {
        return;
    }
    intervalListX.remove(binding->xBinding);
    intervalListY.remove(binding->yBinding);
    bindingMap.erase(element);
    bindingPool.destroy(binding);
}

void AABB::removeBatch(const std::vector<Collider*>& colliders) {
    const size_t bindingCount = bindingMap.size();
    if (bindingCount >= 16 && colliders.size() == bindingCount) {
#ifndef NDEBUG
        std::unordered_set<Collider*> uniqueColliders;
        uniqueColliders.reserve(bindingCount);
        for (auto* collider : colliders) {
            assert(getBinding(collider) != nullptr);
            assert(uniqueColliders.insert(collider).second);
        }
#endif

        for (const PairKey& pair : pairsWithBothAxisOverlapping) {
            recordDelta(pair.a, pair.b, -1);
        }
        pairsWithBothAxisOverlapping.clear();
        intervalListX.resetToEmpty();
        intervalListY.resetToEmpty();
        bindingMap.forEach(
            [this](Collider*, ColliderBinding* binding) { bindingPool.destroy(binding); });
        bindingMap.clear();
        return;
    }

    for (Collider* collider : colliders) {
        remove(collider);
    }
}

void AABB::repair(Collider* element) {
    ColliderBinding* binding = getBinding(element);
    if (binding == nullptr) {
        return;
    }
    intervalListX.repair(binding->xBinding, element->getFatMinX(), element->getFatMaxX());
    intervalListY.repair(binding->yBinding, element->getFatMinY(), element->getFatMaxY());
}

AABB::ColliderBinding* AABB::getBinding(Collider* element) {
    return bindingMap.find(element);
}

void AABB::axisOverlapBegin(Collider* colliderA, Collider* colliderB) {
    if (!colliderA->overlapsFatBounds(*colliderB)) {
        return;
    }
    if ((colliderA->getCollisionGroup() & colliderB->getCollisionMask()) == 0 ||
        (colliderB->getCollisionGroup() & colliderA->getCollisionMask()) == 0) {
        return;
    }

    if (pairsWithBothAxisOverlapping.insert(PairKey(colliderA, colliderB))) {
        recordDelta(colliderA, colliderB, 1);
    }
}

void AABB::axisOverlapEnd(Collider* colliderA, Collider* colliderB) {
    if (pairsWithBothAxisOverlapping.erase(PairKey(colliderA, colliderB)) == 0) {
        return;
    }

    recordDelta(colliderA, colliderB, -1);
}

void AABB::promoteFromSmall(const std::vector<Collider*>& survivors,
                            const std::vector<Collider*>& synced,
                            std::span<const PairKey> oldPairs,
                            const std::vector<Collider*>& additions, BatchScratch& batchScratch,
                            std::vector<PairDelta>& deltaSink) {
    assert(getIsEmpty());
    activeDeltaSink = owner ? &deltaSink : nullptr;
    if (survivors.empty()) {
        addBatch(additions, &batchScratch);
        return;
    }

    for (Collider* survivor : survivors) {
        ColliderBinding* binding =
            bindingMap.emplaceIfAbsent(survivor, [&]() { return bindingPool.create(survivor); });
        if (binding == nullptr) {
            continue;
        }
        intervalListX.addWithoutEmit(binding->xBinding, survivor->getFatMinX(),
                                     survivor->getFatMaxX());
        intervalListY.addWithoutEmit(binding->yBinding, survivor->getFatMinY(),
                                     survivor->getFatMaxY());
    }

    // Seed preserved survivor pairs without reading deferred filters on untouched endpoints.
    for (size_t i = 0; i < survivors.size(); ++i) {
        Collider* u = survivors[i];
        const bool uSynced = std::find(synced.begin(), synced.end(), u) != synced.end();
        for (size_t j = i + 1; j < survivors.size(); ++j) {
            Collider* v = survivors[j];
            const bool vSynced = std::find(synced.begin(), synced.end(), v) != synced.end();
            const PairKey key(u, v);
            const bool wasPresent =
                std::find(oldPairs.begin(), oldPairs.end(), key) != oldPairs.end();
            bool keep = false;
            if (uSynced || vSynced) {
                keep = u->overlapsFatBounds(*v) &&
                       (wasPresent || ((u->getCollisionGroup() & v->getCollisionMask()) != 0 &&
                                       (v->getCollisionGroup() & u->getCollisionMask()) != 0));
            } else {
                keep = wasPresent;
            }
            if (keep && pairsWithBothAxisOverlapping.insert(key) && owner != nullptr) {
                PairDeltaCollector::recordTo(deltaSink, key.a, key.b, 1);
            }
        }
    }

    for (Collider* added : additions) {
        add(added);
    }
}
