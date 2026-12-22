#pragma once

#include <cstddef>
#include <functional>
#include <span>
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

class AABB {
   public:
    struct ColliderBinding {
        Collider* collider;
        platformator_detail::ProjectionAxisBinding xBinding;
        platformator_detail::ProjectionAxisBinding yBinding;

        explicit ColliderBinding(Collider* collider) noexcept
            : collider(collider),
              xBinding(static_cast<uint8_t>(
                           offsetof(ColliderBinding, xBinding) +
                           offsetof(platformator_detail::ProjectionAxisBinding, minProxy)),
                       static_cast<uint8_t>(
                           offsetof(ColliderBinding, xBinding) +
                           offsetof(platformator_detail::ProjectionAxisBinding, maxProxy))),
              yBinding(static_cast<uint8_t>(
                           offsetof(ColliderBinding, yBinding) +
                           offsetof(platformator_detail::ProjectionAxisBinding, minProxy)),
                       static_cast<uint8_t>(
                           offsetof(ColliderBinding, yBinding) +
                           offsetof(platformator_detail::ProjectionAxisBinding, maxProxy))) {}

        ColliderBinding(const ColliderBinding&) = delete;
        ColliderBinding& operator=(const ColliderBinding&) = delete;
        ColliderBinding(ColliderBinding&&) = delete;
        ColliderBinding& operator=(ColliderBinding&&) = delete;

        Collider* getCollider() const noexcept {
            return collider;
        }
    };

    static_assert(std::is_standard_layout_v<ColliderBinding>,
                  "ColliderBinding must remain standard-layout");
    static_assert(sizeof(ColliderBinding) == 72, "ColliderBinding must stay compacted at 72 bytes");

    struct BatchScratch {
        std::vector<ColliderBinding*> added;
        std::vector<SegmentedIntervalList::BulkEndpoint> batchEndpoints;
        std::vector<Collider*> active;

        void clear() noexcept {
            added.clear();
            batchEndpoints.clear();
            active.clear();
        }
    };

    AABB(Grid* owner);
    ~AABB();
    AABB(const AABB&) = delete;
    AABB& operator=(const AABB&) = delete;
    AABB(AABB&&) = delete;
    AABB& operator=(AABB&&) = delete;

    void add(Collider* element);
    void addBatch(const std::vector<Collider*>& colliders, BatchScratch* scratch = nullptr);
    void remove(Collider* element);
    void repair(Collider* element);
    ColliderBinding* getBinding(Collider* element);

    const SegmentedIntervalList& getIntervalListX() const noexcept {
        return intervalListX;
    }

    template <typename Fn>
    void forEachRegisteredCollider(Fn&& fn) const {
        bindingMap.forEach([&](Collider* collider, ColliderBinding*) { fn(collider); });
    }

    template <typename Visitor>
    void forEachOverlappingAABB(float minX, float maxX, float minY, float maxY,
                                Visitor&& visitor) const {
        intervalListX.forEachOverlappingInterval(minX, maxX, [&](Collider* collider) {
            if (collider->overlapsTightBounds(minX, maxX, minY, maxY)) {
                visitor(collider, collider->getTightMinX(), collider->getTightMaxX(),
                        collider->getTightMinY(), collider->getTightMaxY());
            }
        });
    }

    void beginDeltaBatch();

    void endDeltaBatch() noexcept {
        activeDeltaSink = nullptr;
    }

    bool getIsEmpty() const noexcept {
        return bindingMap.empty();
    }

    size_t getBindingCount() const noexcept {
        return bindingMap.size();
    }

    bool containsOverlappingPair(Collider* colliderA, Collider* colliderB) const noexcept {
        return pairsWithBothAxisOverlapping.contains(PairKey(colliderA, colliderB));
    }

   private:
    using PairKey = platformator_detail::CanonicalColliderPairKey;

    enum class Axis { X, Y };
    void sortAndLoadAxis(Axis axis, BatchScratch& work);
    // Grid queues only existing bindings for removal, at most once per collider.
    void removeBatch(const std::vector<Collider*>& colliders);
    void promoteFromSmall(const std::vector<Collider*>& survivors,
                          const std::vector<Collider*>& synced,
                          std::span<const PairKey> oldPairs,
                          const std::vector<Collider*>& additions, BatchScratch& batchScratch,
                          std::vector<PairDelta>& deltaSink);
    void recordDelta(Collider* colliderA, Collider* colliderB, int delta);
    static bool pairEligible(const Collider* colliderA, const Collider* colliderB) noexcept {
        return colliderA->overlapsFatBounds(*colliderB) &&
               (colliderA->getCollisionGroup() & colliderB->getCollisionMask()) != 0 &&
               (colliderB->getCollisionGroup() & colliderA->getCollisionMask()) != 0;
    }
    void axisOverlapBegin(Collider* colliderA, Collider* colliderB);
    void axisOverlapEnd(Collider* colliderA, Collider* colliderB);

    // Declare binding storage before intervalLists so proxies outlive interval chunks if implicitly
    // torn down.
    platformator_detail::ChunkedSlotPool<ColliderBinding, 4, 64> bindingPool;
    FlatPointerMap<Collider, ColliderBinding, 8> bindingMap;
    SegmentedIntervalList intervalListX;
    SegmentedIntervalList intervalListY;
    FlatHashSet<PairKey, PairKey::Hash, std::equal_to<PairKey>, PairKey::IsEmpty>
        pairsWithBothAxisOverlapping;
    Grid* owner;
    std::vector<PairDelta>* activeDeltaSink = nullptr;

    friend class Grid;
    friend class GridCell;
    friend class SegmentedIntervalList;
};
