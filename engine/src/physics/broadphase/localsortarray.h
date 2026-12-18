#pragma once

#include <cstdint>

#include "core/constants.h"
#include "core/flatset.h"
#include "physics/broadphase/projectionproxy.h"

class SegmentedIntervalList;

// Only the primary axis maintains checkpoints for overlap discovery.
enum class AxisRole : uint8_t { Primary, Secondary };

class LocalSortArray {
   public:
    static constexpr uint32_t INVALID_CHUNK_LIST_INDEX = UINT32_MAX;

    LocalSortArray() noexcept = default;
    ~LocalSortArray() = default;
    LocalSortArray(const LocalSortArray&) = delete;
    LocalSortArray& operator=(const LocalSortArray&) = delete;

    size_t add(platformator_detail::ProjectionEndpoint endpoint);
    platformator_detail::ProjectionProxy* remove(size_t index);

    const platformator_detail::ProjectionEndpoint& getEndpoint(size_t index) const noexcept {
        return endpoints[index];
    }

    const platformator_detail::ProjectionEndpoint& getLastEndpoint() const noexcept {
        return endpoints[size - 1];
    }

    void setPosition(size_t index, float pos) noexcept {
        endpoints[index].position = pos;
    }

    void appendSorted(platformator_detail::ProjectionEndpoint endpoint) noexcept {
        placeEndpoint(size++, endpoint);
    }

    size_t getSize() const noexcept {
        return size;
    }

    void clear() noexcept {
        size = 0;
        checkpoints.clear();
    }

    void addCheckpoint(Collider* collider) {
        checkpoints.insert(collider);
    }

    void removeCheckpoint(Collider* collider) {
        checkpoints.erase(collider);
    }

    const FlatPointerSet<Collider>& getCheckpoints() const noexcept {
        return checkpoints;
    }

    void initFromSplit(LocalSortArray* other, AxisRole role);
    bool tryMergeWith(LocalSortArray& right, AxisRole role);

   private:
    void writeSlot(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept {
        endpoints[index] = endpoint;
        endpoint.proxy->setChunkIndex(index);
    }

    void placeEndpoint(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept {
        endpoints[index] = endpoint;
        endpoint.proxy->setChunkLocation(this, index);
    }

    void copyEndpointsFrom(const LocalSortArray& source, size_t sourceStart, size_t count,
                           size_t destination) noexcept;

    void swapSlots(size_t index, platformator_detail::ProjectionEndpoint left,
                   LocalSortArray& other, size_t otherIndex,
                   platformator_detail::ProjectionEndpoint right) noexcept {
        if (this == &other) {
            writeSlot(index, right);
            writeSlot(otherIndex, left);
        } else {
            placeEndpoint(index, right);
            other.placeEndpoint(otherIndex, left);
        }
    }

    size_t binarySearch(const platformator_detail::ProjectionEndpoint& endpoint) const noexcept;

    alignas(64) platformator_detail::ProjectionEndpoint endpoints[MAX_CHUNK_SIZE]{};
    // Fits in the trailing 64-byte alignment padding of endpoints[] alongside
    // chunkListIndex/size. Unused (zero heap allocation) on non-primary axes.
    FlatPointerSet<Collider> checkpoints;
    uint32_t chunkListIndex = INVALID_CHUNK_LIST_INDEX;
    uint8_t size = 0;

    friend class SegmentedIntervalList;
};
