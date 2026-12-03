#pragma once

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
        return endpoints[index].proxy;
    }
    const platformator_detail::ProjectionEndpoint &getEndpoint(size_t index) const noexcept
    {
        return endpoints[index];
    }
    float getPosition(size_t index) const noexcept
    {
        return endpoints[index].position;
    }
    bool getIsMaxima(size_t index) const noexcept
    {
        return endpoints[index].maximum;
    }
    float getMinPosition() const noexcept
    {
        return endpoints[0].position;
    }
    float getMaxPosition() const noexcept
    {
        return endpoints[size - 1].position;
    }
    bool getMaxIsMaxima() const noexcept
    {
        return endpoints[size - 1].maximum;
    }
    void setPosition(size_t index, float pos) noexcept
    {
        endpoints[index].position = pos;
    }
    void appendSorted(platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        placeEndpoint(size++, endpoint);
    }
    size_t getSize() const
    {
        return size;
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
        if (cachedIndex < size && endpoints[cachedIndex].proxy == element)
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
    void writeSlot(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        endpoints[index] = endpoint;
        endpoint.proxy->setChunkIndex(index);
    }
    void placeEndpoint(size_t index, platformator_detail::ProjectionEndpoint endpoint) noexcept
    {
        endpoints[index] = endpoint;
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

    alignas(64) platformator_detail::ProjectionEndpoint endpoints[MAX_CHUNK_SIZE];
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
