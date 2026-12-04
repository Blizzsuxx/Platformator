#pragma once

#include <cstddef>
#include <functional>
#include <vector>

#include "core/flatmap.h"
#include "core/flatset.h"
#include "core/slotpool.h"
#include "physics/broadphase/projectionproxy.h"
#include "physics/broadphase/segmentedintervallist.h"
#include "platformator/collider.h"

class Grid;
struct PairDelta;

class AABB
{
  public:
    struct ColliderBinding
    {
        platformator_detail::ProjectionAxisBinding xBinding;
        platformator_detail::ProjectionAxisBinding yBinding;

        explicit ColliderBinding(Collider *collider) noexcept
            : xBinding(collider), yBinding(collider)
        {
        }

        Collider *getCollider() const noexcept
        {
            return xBinding.minProxy.getCollider();
        }
    };

    AABB(Grid *owner);
    ~AABB();
    AABB(const AABB &) = delete;
    AABB &operator=(const AABB &) = delete;
    AABB(AABB &&) = delete;
    AABB &operator=(AABB &&) = delete;

    void add(Collider *element);
    void addBatch(const std::vector<Collider *> &colliders);
    void remove(Collider *element);
    void repair(Collider *element);
    ColliderBinding *getBinding(Collider *element);
    SegmentedIntervalList *getIntervalListX();
    template <typename Fn> void forEachRegisteredCollider(Fn &&fn) const
    {
        bindingMap.forEach([&](Collider *collider, ColliderBinding *) { fn(collider); });
    }
    template <typename Visitor>
    void forEachOverlappingAABB(float minX, float maxX, float minY, float maxY, Visitor &&visitor) const
    {
        intervalListX.forEachOverlappingInterval(minX, maxX, [&](Collider *collider) {
            if (collider->overlapsTightBounds(minX, maxX, minY, maxY))
            {
                visitor(collider, collider->getTightMinX(), collider->getTightMaxX(), collider->getTightMinY(),
                        collider->getTightMaxY());
            }
        });
    }
    void beginDeltaBatch();
    void endDeltaBatch() noexcept
    {
        activeDeltaSink = nullptr;
    }
    bool getIsEmpty() const noexcept
    {
        return bindingMap.empty();
    }

  private:
    using PairKey = platformator_detail::CanonicalColliderPairKey;

    // Grid queues only existing bindings for removal, at most once per collider.
    void removeBatch(const std::vector<Collider *> &colliders);
    void addBinding(ColliderBinding &binding);
    void removeBinding(ColliderBinding &binding);
    void repairBinding(ColliderBinding &binding);
    void recordDelta(Collider *colliderA, Collider *colliderB, int delta);
    void axisOverlapBegin(Collider *colliderA, Collider *colliderB);
    void axisOverlapEnd(Collider *colliderA, Collider *colliderB);

    // Declare binding storage before intervalLists so proxies outlive interval chunks if implicitly torn down.
    platformator_detail::ChunkedSlotPool<ColliderBinding, 4, 64> bindingPool;
    FlatPointerMap<Collider, ColliderBinding, 8> bindingMap;
    SegmentedIntervalList intervalListX;
    SegmentedIntervalList intervalListY;
    FlatHashSet<PairKey, PairKey::Hash, std::equal_to<PairKey>, PairKey::IsEmpty> pairsWithBothAxisOverlapping;
    Grid *owner;
    std::vector<PairDelta> *activeDeltaSink = nullptr;

    friend class Grid;
    friend class GridCell;
    friend class SegmentedIntervalList;
};
