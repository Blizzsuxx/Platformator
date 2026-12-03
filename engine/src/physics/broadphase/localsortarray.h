#pragma once

#include <cassert>
#include <cstdint>

#include "core/constants.h"
#include "core/flatset.h"
#include "physics/broadphase/projectionproxy.h"

class SegmentedIntervalList;

class LocalSortArray
{
  public:
    LocalSortArray(SegmentedIntervalList *owner);
    LocalSortArray(const LocalSortArray &) = delete;
    LocalSortArray &operator=(const LocalSortArray &) = delete;

    size_t add(platformator_detail::ProjectionEndpoint endpoint);
    platformator_detail::ProjectionProxy *remove(size_t index);

    platformator_detail::ProjectionProxy *get(size_t index)
    {
        return array[index];
    }
    float getPosition(size_t index) const noexcept
    {
        return positions[index];
    }
    bool getIsMaxima(size_t index) const noexcept
    {
        return isMaxima[index];
    }
    float getMinPosition() const noexcept
    {
        return positions[0];
    }
    float getMaxPosition() const noexcept
    {
        return positions[size - 1];
    }
    bool getMaxIsMaxima() const noexcept
    {
        return isMaxima[size - 1];
    }
    void setPosition(size_t index, float pos) noexcept
    {
        positions[index] = pos;
    }
    void appendSorted(platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        placeEndpoint(size++, endpoint);
    }
    size_t getSize() const
    {
        return size;
    }
    platformator_detail::ProjectionProxy **getArray()
    {
        return array;
    }
    void clear()
    {
        size = 0;
        checkpoints.clear();
        pendingCheckpointRemovals.clear();
    }
    void addCheckpoint(Collider *element);
    void removeCheckpoint(Collider *element);
    FlatPointerSet<Collider> *getCheckpoints()
    {
        return &checkpoints;
    }

    size_t find(platformator_detail::ProjectionProxy *element)
    {
        const size_t cachedIndex = element->getChunkIndex();
        if (cachedIndex < size && array[cachedIndex] == element)
        {
            return cachedIndex;
        }
        return logInvalidFind();
    }

    LocalSortArray *getLeftChunk() const
    {
        return leftChunk;
    }
    LocalSortArray *getRightChunk() const
    {
        return rightChunk;
    }
    void setLeftChunk(LocalSortArray *leftChunk)
    {
        this->leftChunk = leftChunk;
    }
    void setRightChunk(LocalSortArray *rightChunk)
    {
        this->rightChunk = rightChunk;
    }

    void initFromSplit(LocalSortArray *other);
    LocalSortArray *tryMergeWithLeftChunk();
    LocalSortArray *tryMergeWithRightChunk();

  private:
    platformator_detail::ProjectionEndpoint readSlot(size_t index) const noexcept
    {
        return {array[index], positions[index], isMaxima[index]};
    }
    platformator_detail::ProjectionEndpoint readSlot(size_t index,
                                                     platformator_detail::ProjectionProxy *proxy) const noexcept
    {
        assert(array[index] == proxy);
        return {proxy, positions[index], isMaxima[index]};
    }
    void writeSlot(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        array[index] = endpoint.proxy;
        positions[index] = endpoint.position;
        isMaxima[index] = endpoint.maximum;
        endpoint.proxy->setChunkIndex(index);
    }
    void placeEndpoint(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        writeSlot(index, endpoint);
        endpoint.proxy->setChunkLocation(this, index);
    }
    void copyEndpointsFrom(const LocalSortArray &source, size_t sourceStart, size_t count, size_t destination) noexcept;
    void swapSlots(size_t index, platformator_detail::ProjectionEndpoint left, LocalSortArray &other,
                   size_t otherIndex, platformator_detail::ProjectionEndpoint right) noexcept
    {
        if (this == &other)
        {
            writeSlot(index, right);
            writeSlot(otherIndex, left);
        }
        else
        {
            placeEndpoint(index, right);
            other.placeEndpoint(otherIndex, left);
        }
    }

    size_t logInvalidFind();
    size_t binarySearch(float pos, bool maxFlag) const noexcept;

    // Store the sort keys contiguously for binary search and interval repair.
    static_assert(MAX_CHUNK_SIZE <= platformator_detail::ProjectionProxy::INVALID_CHUNK_INDEX);
    alignas(64) float positions[MAX_CHUNK_SIZE];
    bool isMaxima[MAX_CHUNK_SIZE];
    platformator_detail::ProjectionProxy *array[MAX_CHUNK_SIZE];
    size_t size;
    size_t chunkListIndex = SIZE_MAX;

    // Checkpoints store colliders overlapping the trailing edge of the chunk
    // (minima within this chunk or left, maxima in a chunk to the right).
    FlatPointerSet<Collider> checkpoints;
    // Defensive cancellation set for standalone LocalSortArray callers/tests where a remove can
    // precede its matching add across a chunk boundary (SegmentedIntervalList::repair moves the
    // leading endpoint first).
    FlatPointerSet<Collider> pendingCheckpointRemovals;

    LocalSortArray *leftChunk;
    LocalSortArray *rightChunk;
    SegmentedIntervalList *owner;

    friend class SegmentedIntervalList;
};
