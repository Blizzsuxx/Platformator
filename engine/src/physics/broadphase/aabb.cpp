#include "physics/broadphase/aabb.h"
#include "physics/broadphase/grid.h"

#include <algorithm>
#include <cassert>
#ifndef NDEBUG
#include <unordered_set>
#endif

AABB::AABB(Grid *owner)
    : bindingPool(), bindingMap(), intervalListX(this, true),
      intervalListY(this, false), pairsWithBothAxisOverlapping(), owner(owner) {
}

AABB::~AABB() {
  intervalListX.clearForTeardown();
  intervalListY.clearForTeardown();
  bindingMap.forEach([this](Collider *, ColliderBinding *binding) {
    bindingPool.destroy(binding);
  });
  bindingMap.clearAndRelease();
  bindingPool.clear();
}

void AABB::add(Collider *element) {
  ColliderBinding *binding = bindingMap.emplaceIfAbsent(
      element, [&]() { return bindingPool.create(element); });
  if (binding == nullptr) {
    return;
  }
  addBinding(*binding);
}

void AABB::addBinding(ColliderBinding &binding) {
  const Collider *collider = binding.getCollider();
  intervalListX.add(binding.xBinding, collider->getFatMinX(),
                    collider->getFatMaxX());
  intervalListY.add(binding.yBinding, collider->getFatMinY(),
                    collider->getFatMaxY());
}

void AABB::addBatch(const std::vector<Collider *> &colliders,
                    BatchScratch *scratch) {
  if (colliders.size() < 32 || !getIsEmpty()) {
    for (Collider *collider : colliders) {
      add(collider);
    }
    return;
  }

  BatchScratch localScratch;
  BatchScratch &work = scratch != nullptr ? *scratch : localScratch;
  auto &added = work.added;
  auto &batchEndpoints = work.batchEndpoints;
  auto &endpoints = work.endpoints;

  added.clear();
  if (added.capacity() < colliders.size())
    added.reserve(colliders.size());
  for (Collider *collider : colliders) {
    auto *binding = bindingMap.emplaceIfAbsent(
        collider, [&]() { return bindingPool.create(collider); });
    if (binding)
      added.push_back(binding);
  }
  if (added.empty())
    return;

  const auto sortAndLoad = [&](SegmentedIntervalList &list, bool isX) {
    const size_t endpointCount = added.size() * 2;
    batchEndpoints.clear();
    if (batchEndpoints.capacity() < endpointCount)
      batchEndpoints.reserve(endpointCount);
    for (ColliderBinding *binding : added) {
      const Collider *collider = binding->getCollider();
      const uint32_t slot = collider->getHandle().slot;
      auto &axis = isX ? binding->xBinding : binding->yBinding;
      const float minCoord =
          isX ? collider->getFatMinX() : collider->getFatMinY();
      const float maxCoord =
          isX ? collider->getFatMaxX() : collider->getFatMaxY();
      batchEndpoints.push_back(
          {{&axis.minProxy, minCoord, false}, slot, collider});
      batchEndpoints.push_back(
          {{&axis.maxProxy, maxCoord, true}, slot, collider});
    }
    std::sort(batchEndpoints.begin(), batchEndpoints.end());
    endpoints.clear();
    if (endpoints.capacity() < endpointCount)
      endpoints.reserve(endpointCount);
    for (const BatchScratch::Endpoint &entry : batchEndpoints) {
      endpoints.push_back(entry.endpoint);
    }
    list.addBulkEmpty(endpoints);
  };

  sortAndLoad(intervalListX, true);
  sortAndLoad(intervalListY, false);
}

void AABB::beginDeltaBatch() {
  activeDeltaSink = owner ? &owner->getLocalPairDeltaSink() : nullptr;
}

void AABB::recordDelta(Collider *colliderA, Collider *colliderB, int delta) {
  if (activeDeltaSink != nullptr) {
    PairDeltaCollector::recordTo(*activeDeltaSink, colliderA, colliderB, delta);
  } else if (owner != nullptr) {
    owner->recordPairDelta(colliderA, colliderB, delta);
  }
}

void AABB::remove(Collider *element) {
  ColliderBinding *binding = getBinding(element);
  if (binding == nullptr) {
    return;
  }

  removeBinding(*binding);
}

void AABB::removeBinding(ColliderBinding &binding) {
  intervalListX.remove(binding.xBinding);
  intervalListY.remove(binding.yBinding);
  bindingMap.erase(binding.getCollider());
  bindingPool.destroy(&binding);
}

void AABB::removeBatch(const std::vector<Collider *> &colliders) {
  const size_t bindingCount = bindingMap.size();
  if (bindingCount >= 16 && colliders.size() == bindingCount) {

#ifndef NDEBUG
    std::unordered_set<Collider *> uniqueColliders;
    uniqueColliders.reserve(bindingCount);
    for (auto *collider : colliders) {
      assert(getBinding(collider) != nullptr);
      assert(uniqueColliders.insert(collider).second);
    }
#endif

    for (const PairKey &pair : pairsWithBothAxisOverlapping) {
      recordDelta(pair.a, pair.b, -1);
    }
    pairsWithBothAxisOverlapping.clear();
    intervalListX.resetToEmpty();
    intervalListY.resetToEmpty();
    bindingMap.forEach([this](Collider *, ColliderBinding *binding) {
      bindingPool.destroy(binding);
    });
    bindingMap.clear();
    return;
  }

  for (Collider *collider : colliders) {
    remove(collider);
  }
}

void AABB::repair(Collider *element) {
  ColliderBinding *binding = getBinding(element);
  if (binding == nullptr) {
    return;
  }

  repairBinding(*binding);
}

void AABB::repairBinding(ColliderBinding &binding) {
  const Collider *collider = binding.getCollider();
  intervalListX.repair(binding.xBinding, collider->getFatMinX(),
                       collider->getFatMaxX());
  intervalListY.repair(binding.yBinding, collider->getFatMinY(),
                       collider->getFatMaxY());
}

AABB::ColliderBinding *AABB::getBinding(Collider *element) {
  return bindingMap.find(element);
}

SegmentedIntervalList *AABB::getIntervalListX() { return &intervalListX; }

void AABB::axisOverlapBegin(Collider *colliderA, Collider *colliderB) {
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

void AABB::axisOverlapEnd(Collider *colliderA, Collider *colliderB) {
  if (pairsWithBothAxisOverlapping.erase(PairKey(colliderA, colliderB)) == 0) {
    return;
  }

  recordDelta(colliderA, colliderB, -1);
}
