#pragma once

#include <cstddef>
#include <functional>
#include <type_traits>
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
        Collider *collider;
        platformator_detail::ProjectionAxisBinding xBinding;
        platformator_detail::ProjectionAxisBinding yBinding;

        explicit ColliderBinding(Collider *collider) noexcept
            : collider(collider),
              xBinding(static_cast<uint8_t>(offsetof(ColliderBinding, xBinding) +
                                            offsetof(platformator_detail::ProjectionAxisBinding, minProxy)),
                       static_cast<uint8_t>(offsetof(ColliderBinding, xBinding) +
                                            offsetof(platformator_detail::ProjectionAxisBinding, maxProxy))),
              yBinding(static_cast<uint8_t>(offsetof(ColliderBinding, yBinding) +
                                            offsetof(platformator_detail::ProjectionAxisBinding, minProxy)),
                       static_cast<uint8_t>(offsetof(ColliderBinding, yBinding) +
                                            offsetof(platformator_detail::ProjectionAxisBinding, maxProxy)))
        {
        }

        ColliderBinding(const ColliderBinding &) = delete;
        ColliderBinding &operator=(const ColliderBinding &) = delete;
        ColliderBinding(ColliderBinding &&) = delete;
        ColliderBinding &operator=(ColliderBinding &&) = delete;

        Collider *getCollider() const noexcept
        {
            return collider;
        }
    };
    static_assert(std::is_standard_layout_v<ColliderBinding>, "ColliderBinding must remain standard-layout");
    static_assert(sizeof(ColliderBinding) == 72, "ColliderBinding must stay compacted at 72 bytes");

    struct BatchScratch
    {
        struct Endpoint
        {
            platformator_detail::ProjectionEndpoint endpoint;
            uint32_t handleSlot;
            const Collider *collider;

            bool operator<(const Endpoint &other) const noexcept
            {
                if (endpoint.position != other.endpoint.position)
                {
                    return endpoint.position < other.endpoint.position;
                }
                if (endpoint.maximum != other.endpoint.maximum)
                {
                    return !endpoint.maximum;
                }
                if (handleSlot != other.handleSlot)
                {
                    return handleSlot < other.handleSlot;
                }
                return std::less<const Collider *>{}(collider, other.collider);
            }
        };

        std::vector<ColliderBinding *> added;
        std::vector<Endpoint> batchEndpoints;
        std::vector<platformator_detail::ProjectionEndpoint> endpoints;

        void clear() noexcept
        {
            added.clear();
            batchEndpoints.clear();
            endpoints.clear();
        }
    };

    AABB(Grid *owner);
    ~AABB();
    AABB(const AABB &) = delete;
    AABB &operator=(const AABB &) = delete;
    AABB(AABB &&) = delete;
    AABB &operator=(AABB &&) = delete;

    void add(Collider *element);
    void addBatch(const std::vector<Collider *> &colliders, BatchScratch *scratch = nullptr);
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
