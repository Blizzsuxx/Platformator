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

    size_t add(platformator_detail::ProjectionProxy *element);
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
        return isMaxima[index] != 0;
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
        return isMaxima[size - 1] != 0;
    }
    void setPosition(size_t index, float pos) noexcept
    {
        positions[index] = pos;
    }
    void appendSorted(platformator_detail::ProjectionProxy *proxy) noexcept
    {
        placeEndpoint(size++, {proxy, proxy->getCachedProjectedPosition(), proxy->getIsMaxima()});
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
    struct Slot
    {
        platformator_detail::ProjectionProxy *proxy;
        float position;
        uint8_t maximum;
    };

    Slot readSlot(size_t index) const noexcept
    {
        return {array[index], positions[index], isMaxima[index]};
    }
    Slot readSlot(size_t index, platformator_detail::ProjectionProxy *proxy) const noexcept
    {
        assert(array[index] == proxy);
        return {proxy, positions[index], isMaxima[index]};
    }
    void writeSlot(size_t index, Slot slot) noexcept
    {
        array[index] = slot.proxy;
        positions[index] = slot.position;
        isMaxima[index] = slot.maximum;
        slot.proxy->setChunkIndex(index);
    }
    void placeEndpoint(size_t index, Slot slot) noexcept
    {
        writeSlot(index, slot);
        slot.proxy->setChunkLocation(this, index);
    }
    void copyEndpointsFrom(const LocalSortArray &source, size_t sourceStart, size_t count, size_t destination) noexcept;
    void swapSlots(size_t index, Slot left, LocalSortArray &other, size_t otherIndex, Slot right) noexcept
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

    // Cache-line-aligned SoA keys eliminate pointer chasing during binary search and interval repair.
    static_assert(MAX_CHUNK_SIZE <= platformator_detail::ProjectionProxy::INVALID_CHUNK_INDEX);
    alignas(64) float positions[MAX_CHUNK_SIZE];
    uint8_t isMaxima[MAX_CHUNK_SIZE];
    platformator_detail::ProjectionProxy *array[MAX_CHUNK_SIZE];
    size_t size;
    size_t chunkListIndex = SIZE_MAX;

    // Checkpoints store colliders overlapping the trailing edge of the chunk
    // (minima within this chunk or left, maxima in a chunk to the right).
    FlatPointerSet<Collider> checkpoints;
    // Defensive cancellation set for standalone LocalSortArray callers/tests where a remove can
    // precede its matching add across a chunk boundary (AABB::repairAxis avoids this by moving the
    // leading endpoint first).
    FlatPointerSet<Collider> pendingCheckpointRemovals;

    LocalSortArray *leftChunk;
    LocalSortArray *rightChunk;
    SegmentedIntervalList *owner;

    friend class SegmentedIntervalList;
};
