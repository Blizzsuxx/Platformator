#include "physics/broadphase/localsortarray.h"

#include <algorithm>

#include "buildconfig.h"
#include "physics/broadphase/segmentedintervallist.h"

LocalSortArray::LocalSortArray(SegmentedIntervalList *owner)
    : positions(), isMaxima(), array(), size(0), chunkListIndex(SIZE_MAX), checkpoints(), pendingCheckpointRemovals(),
      leftChunk(nullptr), rightChunk(nullptr), owner(owner)
{
}

void LocalSortArray::initFromSplit(LocalSortArray *other)
{
    const size_t oldSize = other->size;
    const size_t movedCount = oldSize / 2;
    const size_t splitIndex = oldSize - movedCount;
    const bool trackCheckpoints = other->owner->getIsPrimary();
    if (trackCheckpoints)
    {
        checkpoints = other->checkpoints;
        // Walking backwards can insert at most one checkpoint per maximum endpoint.
        const auto maxima = std::count(other->isMaxima + splitIndex, other->isMaxima + oldSize, 1);
        other->checkpoints.reserve(other->checkpoints.size() + static_cast<size_t>(maxima));
    }

    // Publish links, endpoints and checkpoint changes only after all allocations succeed.
    owner = other->owner;
    leftChunk = other;
    rightChunk = other->rightChunk;
    if (trackCheckpoints)
    {
        if (!other->pendingCheckpointRemovals.empty())
        {
            pendingCheckpointRemovals = std::move(other->pendingCheckpointRemovals);
            other->pendingCheckpointRemovals.clear();
        }
        else
        {
            pendingCheckpointRemovals.clear();
        }
    }
    else
    {
        checkpoints.clear();
        pendingCheckpointRemovals.clear();
    }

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
    // Recompute the left chunk's checkpoints by walking the moved right half backwards:
    // encountering a maxima adds its collider; encountering a minima removes it.
    for (size_t i = size; i-- > 0;)
    {
        if (isMaxima[i])
        {
            other->checkpoints.insert(array[i]->getCollider());
        }
        else
        {
            other->checkpoints.erase(array[i]->getCollider());
        }
    }
}

size_t LocalSortArray::add(platformator_detail::ProjectionProxy *element)
{
    if (size == MAX_CHUNK_SIZE)
    {
        return SIZE_MAX;
    }

    const float pos = element->getCachedProjectedPosition();
    const bool maxFlag = element->getIsMaxima();
    const size_t index = binarySearch(pos, maxFlag);
    for (size_t i = size; i > index; i--)
    {
        writeSlot(i, readSlot(i - 1));
    }
    placeEndpoint(index, {element, pos, maxFlag});
    size++;

    return index;
}

platformator_detail::ProjectionProxy *LocalSortArray::remove(size_t index)
{
    if (index >= size)
    {
        return nullptr;
    }

    platformator_detail::ProjectionProxy *removed = array[index];
    removed->setChunkLocation(nullptr, 0);

    for (size_t i = index; i < size - 1; i++)
    {
        writeSlot(i, readSlot(i + 1));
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
        if (platformator_detail::isProjectionKeyLess(positions[mid], isMaxima[mid] != 0, pos, maxFlag))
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
    std::copy_n(source.positions + sourceStart, count, positions + destination);
    std::copy_n(source.isMaxima + sourceStart, count, isMaxima + destination);
    std::copy_n(source.array + sourceStart, count, array + destination);
    for (size_t i = destination; i < destination + count; ++i)
        array[i]->setChunkLocation(this, i);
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
            pendingCheckpointRemovals = std::move(rightChunk->pendingCheckpointRemovals);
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
