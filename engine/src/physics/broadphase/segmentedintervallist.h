#pragma once

#include <cassert>
#include <functional>
#include <memory>
#include <vector>

#include "physics/broadphase/localsortarray.h"

class AABB;

class SegmentedIntervalList {
   public:
    struct BulkEndpoint {
        platformator_detail::ProjectionEndpoint endpoint;
        uint32_t handleSlot;
        const Collider* collider;

        bool operator<(const BulkEndpoint& other) const noexcept {
            if (endpoint.position != other.endpoint.position) {
                return endpoint.position < other.endpoint.position;
            }
            if (endpoint.maximum != other.endpoint.maximum) {
                return !endpoint.maximum;
            }
            if (handleSlot != other.handleSlot) {
                return handleSlot < other.handleSlot;
            }
            return std::less<const Collider*>{}(collider, other.collider);
        }
    };

    SegmentedIntervalList(AABB* owner, AxisRole role);
    SegmentedIntervalList(const SegmentedIntervalList&) = delete;
    SegmentedIntervalList& operator=(const SegmentedIntervalList&) = delete;

    void add(platformator_detail::ProjectionAxisBinding& binding, float min, float max);
    void addBulkEmpty(const std::vector<BulkEndpoint>& sortedEndpoints,
                      std::vector<Collider*>& active);
    void remove(platformator_detail::ProjectionAxisBinding& binding);
    void repair(platformator_detail::ProjectionAxisBinding& binding, float newMin, float newMax);

    bool getIsEmpty() const {
        return chunks.size() == 1 && chunks[0]->getSize() == 0;
    }

    size_t getChunkCount() const {
        return chunks.size();
    }

    // The checkpoint of the chunk preceding the scan supplies intervals that
    // started earlier. The visitor receives primary-axis candidates, which the
    // caller must check for exact AABB overlap.
    template <typename Visitor>
    void forEachOverlappingInterval(float minCoord, float maxCoord, Visitor&& visitor) const {
        assert(role == AxisRole::Primary);
        if (getIsEmpty()) {
            return;
        }

        size_t low = 0;
        size_t high = chunks.size();
        while (low < high) {
            const size_t mid = low + (high - low) / 2;
            if (chunks[mid]->getLastEndpoint().position < minCoord) {
                low = mid + 1;
            } else {
                high = mid;
            }
        }
        if (low >= chunks.size()) {
            return;
        }

        if (low > 0) {
            for (Collider* collider : chunks[low - 1]->getCheckpoints()) {
                visitor(collider);
            }
        }

        for (size_t c = low; c < chunks.size(); ++c) {
            const LocalSortArray* chunk = chunks[c].get();
            const size_t sz = chunk->getSize();

            for (size_t i = 0; i < sz; ++i) {
                const auto& endpoint = chunk->getEndpoint(i);
                if (endpoint.position > maxCoord) {
                    return;
                }
                if (!endpoint.maximum) {
                    visitor(endpoint.proxy->getCollider());
                }
            }
        }
    }

   private:
    friend class AABB;

    // Retains an empty chunk for reuse. AABB must discard the old bindings,
    // whose proxies still reference their previous locations.
    void resetToEmpty();

    static constexpr size_t BULK_CHUNK_FILL = 24;

    template <typename EmitFn>
    void processProjectionCollisions(const platformator_detail::ProjectionAxisBinding& binding,
                                     EmitFn&& emit);

    size_t binarySearch(const platformator_detail::ProjectionEndpoint& endpoint) const noexcept;

    void add(platformator_detail::ProjectionEndpoint endpoint);
    void addWithoutEmit(platformator_detail::ProjectionAxisBinding& binding, float min, float max);
    void removeEndpoint(platformator_detail::ProjectionProxy& proxy);
    void removeAt(LocalSortArray* chunk, size_t index);

    void repairProjection(platformator_detail::ProjectionProxy& proxy, float pos);
    static Collider** findOpenMinimum(Collider** begin, size_t count, Collider* other) noexcept;
    void swap(LocalSortArray* leftChunk, size_t leftIndex, LocalSortArray* rightChunk,
              size_t rightIndex);

    void eraseChunkAt(size_t chunkIndex);

    std::vector<std::unique_ptr<LocalSortArray>> chunks;
    AABB* owner;

    // Only the primary axis maintains checkpoints and emits overlap transitions
    // on add/remove.
    AxisRole role;
};
