#include "physics/broadphase/localsortarray.h"

#include <algorithm>

#include "buildconfig.h"
#include "physics/broadphase/segmentedintervallist.h"

LocalSortArray::LocalSortArray(SegmentedIntervalList *owner)
    : endpoints(), size(0), chunkListIndex(SIZE_MAX), checkpoints(), pendingCheckpointRemovals(),
      leftChunk(nullptr), rightChunk(nullptr), owner(owner)
{
    checkpoints.reserve(MAX_CHUNK_SIZE);
}

void LocalSortArray::initFromSplit(LocalSortArray *other)
{
    const size_t oldSize = other->size;
    const size_t movedCount = oldSize / 2;
    const size_t splitIndex = oldSize - movedCount;
    const bool trackCheckpoints = other->owner->getIsPrimary();

    owner = other->owner;
    leftChunk = other;
    rightChunk = other->rightChunk;

    size = movedCount;
    copyEndpointsFrom(*other, splitIndex, movedCount, 0);
    other->size = splitIndex;

    other->rightChunk = this;

    if (rightChunk != nullptr)
    {
        rightChunk->leftChunk = this;
    }

    if (!trackCheckpoints)
    {
        return;
    }
    checkpoints = other->checkpoints;

    // Recompute the left chunk's checkpoints by walking the moved right half backwards:
    // encountering a maxima adds its collider; encountering a minima removes it.
    for (size_t i = size; i-- > 0;)
    {
        const auto &endpoint = endpoints[i];
        if (endpoint.maximum)
        {
            other->checkpoints.insert(endpoint.proxy->getCollider());
        }
        else
        {
            other->checkpoints.erase(endpoint.proxy->getCollider());
        }
    }
}

size_t LocalSortArray::add(platformator_detail::ProjectionEndpoint endpoint)
{
    if (size == MAX_CHUNK_SIZE)
    {
        return SIZE_MAX;
    }

    const size_t index = binarySearch(endpoint.position, endpoint.maximum);
    for (size_t i = size; i > index; i--)
    {
        writeSlot(i, endpoints[i - 1]);
    }
    placeEndpoint(index, endpoint);
    size++;

    return index;
}

platformator_detail::ProjectionProxy *LocalSortArray::remove(size_t index)
{
    if (index >= size)
    {
        return nullptr;
    }

    platformator_detail::ProjectionProxy *removed = endpoints[index].proxy;
    removed->setChunkLocation(nullptr, 0);

    for (size_t i = index; i < size - 1; i++)
    {
        writeSlot(i, endpoints[i + 1]);
    }
    size--;

    return removed;
}

void LocalSortArray::addCheckpoint(Collider *collider)
{
    if (!pendingCheckpointRemovals.empty() && pendingCheckpointRemovals.erase(collider) != 0)
    {
        return;
    }

    checkpoints.insert(collider);
}

void LocalSortArray::removeCheckpoint(Collider *collider)
{
    if (checkpoints.erase(collider) == 0)
    {
        pendingCheckpointRemovals.insert(collider);
    }
}

size_t LocalSortArray::binarySearch(float pos, bool maxFlag) const noexcept
{
    size_t low = 0;
    size_t high = size;

    while (low < high)
    {
        const size_t mid = low + ((high - low) >> 1);
        const auto &endpoint = endpoints[mid];
        if (platformator_detail::isProjectionKeyLess(endpoint.position, endpoint.maximum, pos, maxFlag))
        {
            low = mid + 1;
        }
        else
        {
            high = mid;
        }
    }

    return low;
}

size_t LocalSortArray::logInvalidFind()
{
    PLATFORMATOR_LOG("Warning: element's cached index is invalid for some reason\n");
    return SIZE_MAX;
}

void LocalSortArray::copyEndpointsFrom(const LocalSortArray &source, size_t sourceStart, size_t count,
                                       size_t destination) noexcept
{
    std::copy_n(source.endpoints + sourceStart, count, endpoints + destination);
    for (size_t i = destination; i < destination + count; ++i)
        endpoints[i].proxy->setChunkLocation(this, i);
}

LocalSortArray *LocalSortArray::tryMergeWithRightChunk()
{
    if (rightChunk != nullptr && size + rightChunk->size <= CHUNK_MERGE_THRESHOLD)
    {
        copyEndpointsFrom(*rightChunk, 0, rightChunk->size, size);
        size += rightChunk->size;
        if (owner->getIsPrimary())
        {
            checkpoints = std::move(rightChunk->checkpoints);
        }

        LocalSortArray *oldRightChunk = rightChunk;
        LocalSortArray *newRightChunk = rightChunk->getRightChunk();
        setRightChunk(newRightChunk);
        if (newRightChunk != nullptr)
        {
            newRightChunk->setLeftChunk(this);
        }

        return oldRightChunk;
    }

    return nullptr;
}

LocalSortArray *LocalSortArray::tryMergeWithLeftChunk()
{
    LocalSortArray *left = getLeftChunk();
    if (left != nullptr)
    {
        return left->tryMergeWithRightChunk();
    }

    return nullptr;
}
