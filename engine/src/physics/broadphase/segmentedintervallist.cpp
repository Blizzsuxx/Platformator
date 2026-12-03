#include "physics/broadphase/segmentedintervallist.h"

#include <cassert>

#include "buildconfig.h"
#include "physics/broadphase/aabb.h"

using platformator_detail::ProjectionAxisBinding;
using platformator_detail::ProjectionEndpoint;
using platformator_detail::ProjectionProxy;
using platformator_detail::isProjectionKeyGreater;
using platformator_detail::isProjectionKeyLess;

SegmentedIntervalList::SegmentedIntervalList(AABB *owner, bool isPrimary)
    : chunks(), owner(owner), isPrimary(isPrimary)
{
    chunks.push_back(std::make_unique<LocalSortArray>(this));
    chunks.front()->chunkListIndex = 0;
}

void SegmentedIntervalList::add(ProjectionAxisBinding &binding, float min, float max)
{
    ProjectionProxy *lowerProxy = &binding.minProxy;
    ProjectionProxy *upperProxy = &binding.maxProxy;

    add({lowerProxy, min, false});
    add({upperProxy, max, true});

    if (!isPrimary)
    {
        return;
    }

    auto [lowerChunk, lowerIndex] = find(lowerProxy);
    auto [upperChunk, upperIndex] = find(upperProxy);

    if (lowerChunk == nullptr || upperChunk == nullptr || lowerIndex == SIZE_MAX || upperIndex == SIZE_MAX)
    {
        PLATFORMATOR_LOG("Error: trying to add a projection axis with stale proxy state, lowerChunk: %p, "
                         "upperChunk: %p, lowerIndex: %zu, upperIndex: %zu\n",
                         lowerChunk, upperChunk, lowerIndex, upperIndex);
        return;
    }

    Collider *collider = lowerProxy->getCollider();
    LocalSortArray *currentChunk = lowerChunk;
    while (currentChunk != upperChunk)
    {
        currentChunk->addCheckpoint(collider);
        currentChunk = currentChunk->getRightChunk();
    }

    processProjectionCollisions(lowerProxy, lowerIndex, upperProxy, upperIndex,
                                [this](Collider *a, Collider *b) { owner->axisOverlapBegin(a, b); });
}

void SegmentedIntervalList::addBulkEmpty(const std::vector<ProjectionEndpoint> &sortedEndpoints)
{
    assert(getIsEmpty());
    if (sortedEndpoints.empty())
    {
        return;
    }

    const size_t total = sortedEndpoints.size();
    const size_t chunkCount = (total + BULK_CHUNK_FILL - 1) / BULK_CHUNK_FILL;
    chunks.reserve(chunkCount);

    for (size_t i = 1; i < chunkCount; ++i)
    {
        chunks.push_back(std::make_unique<LocalSortArray>(this));
    }

    LocalSortArray *prevChunk = chunks[0].get();
    prevChunk->chunkListIndex = 0;
    size_t cursor = 0;

    for (size_t c = 0; c < chunkCount; ++c)
    {
        LocalSortArray *chunk = chunks[c].get();
        if (c > 0)
        {
            chunk->chunkListIndex = c;
            chunk->setLeftChunk(prevChunk);
            prevChunk->setRightChunk(chunk);
            prevChunk = chunk;
        }
        const size_t end = std::min(total, cursor + BULK_CHUNK_FILL);
        for (; cursor < end; ++cursor)
        {
            chunk->appendSorted(sortedEndpoints[cursor]);
        }
    }

    if (!isPrimary)
    {
        return;
    }

    // One linear sweep populates chunk checkpoints and emits all overlapping intervals.
    std::vector<Collider *> active;
    active.reserve(total / 2);

    for (const auto &chunk : chunks)
    {
        ProjectionProxy **arr = chunk->getArray();
        const size_t sz = chunk->getSize();
        for (size_t i = 0; i < sz; ++i)
        {
            Collider *collider = arr[i]->getCollider();
            if (!chunk->getIsMaxima(i))
            {
                for (Collider *other : active)
                {
                    owner->axisOverlapBegin(collider, other);
                }
                active.push_back(collider);
            }
            else
            {
                for (size_t k = 0; k < active.size(); ++k)
                {
                    if (active[k] == collider)
                    {
                        active[k] = active.back();
                        active.pop_back();
                        break;
                    }
                }
            }
        }
        for (Collider *collider : active)
        {
            chunk->checkpoints.insert(collider);
        }
    }
    assert(active.empty());
}

void SegmentedIntervalList::remove(ProjectionAxisBinding *binding)
{
    ProjectionProxy *lowerProxy = &binding->minProxy;
    ProjectionProxy *upperProxy = &binding->maxProxy;

    if (!isPrimary)
    {
        remove(lowerProxy);
        remove(upperProxy);
        return;
    }

    auto [currentChunk, lowerIndex] = find(lowerProxy);
    auto [upperChunk, upperIndex] = find(upperProxy);

    if (currentChunk == nullptr || upperChunk == nullptr || lowerIndex == SIZE_MAX || upperIndex == SIZE_MAX)
    {
        PLATFORMATOR_LOG("Error: trying to remove a projection axis with stale proxy state, currentChunk: %p, "
                         "upperChunk: %p, lowerIndex: %zu, upperIndex: %zu\n",
                         currentChunk, upperChunk, lowerIndex, upperIndex);
        return;
    }

    if (!owner->pairsWithBothAxisOverlapping.empty())
    {
        processProjectionCollisions(lowerProxy, lowerIndex, upperProxy, upperIndex,
                                    [this](Collider *a, Collider *b) { owner->axisOverlapEnd(a, b); });
    }

    if (currentChunk != upperChunk)
    {
        Collider *collider = lowerProxy->getCollider();
        LocalSortArray *chunk = currentChunk;
        while (chunk != upperChunk)
        {
            chunk->removeCheckpoint(collider);
            chunk = chunk->getRightChunk();
        }
    }

    remove(currentChunk, lowerIndex);
    remove(upperProxy);
}

void SegmentedIntervalList::clear()
{
    chunks.clear();
}

void SegmentedIntervalList::resetToEmpty()
{
    if (chunks.empty())
    {
        chunks.push_back(std::make_unique<LocalSortArray>(this));
        chunks.front()->chunkListIndex = 0;
        return;
    }
    chunks.resize(1);
    chunks[0]->clear();
    chunks[0]->setLeftChunk(nullptr);
    chunks[0]->setRightChunk(nullptr);
    chunks[0]->chunkListIndex = 0;
}

void SegmentedIntervalList::eraseChunkFromList(LocalSortArray *target)
{
    const size_t pos = target->chunkListIndex;
    assert(pos < chunks.size() && chunks[pos].get() == target);
    chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(pos));
    for (size_t i = pos; i < chunks.size(); ++i)
    {
        chunks[i]->chunkListIndex = i;
    }
}

void SegmentedIntervalList::repair(ProjectionAxisBinding &binding, float newMin, float newMax)
{
    const auto [minChunk, minIndex] = find(&binding.minProxy);
    const auto [maxChunk, maxIndex] = find(&binding.maxProxy);
    if (minChunk == nullptr || maxChunk == nullptr)
    {
        return;
    }

    const float oldMin = minChunk->getPosition(minIndex);
    const float oldMax = maxChunk->getPosition(maxIndex);

    // Move the leading endpoint first so fast motion never inverts [min, max] mid-repair.
    if (newMax > oldMax)
    {
        repairProjection(&binding.maxProxy, newMax);
        if (newMin != oldMin)
            repairProjection(&binding.minProxy, newMin);
    }
    else
    {
        if (newMin != oldMin)
            repairProjection(&binding.minProxy, newMin);
        if (newMax != oldMax)
            repairProjection(&binding.maxProxy, newMax);
    }
}

std::pair<LocalSortArray *, size_t> SegmentedIntervalList::getPreviousIndex(LocalSortArray *chunk, size_t index) const
{
    if (chunk == nullptr)
    {
        return {nullptr, SIZE_MAX};
    }

    if (index > 0)
    {
        return {chunk, index - 1};
    }

    LocalSortArray *leftChunk = chunk->getLeftChunk();
    if (leftChunk != nullptr)
    {
        assert(leftChunk->getSize() > 0);
        return {leftChunk, leftChunk->getSize() - 1};
    }

    return {nullptr, SIZE_MAX};
}

std::pair<LocalSortArray *, size_t> SegmentedIntervalList::getNextIndex(LocalSortArray *chunk, size_t index) const
{
    if (chunk == nullptr)
    {
        return {nullptr, SIZE_MAX};
    }

    if (index + 1 < chunk->getSize())
    {
        return {chunk, index + 1};
    }

    LocalSortArray *rightChunk = chunk->getRightChunk();
    if (rightChunk != nullptr)
    {
        assert(rightChunk->getSize() > 0);
        return {rightChunk, 0};
    }

    return {nullptr, SIZE_MAX};
}

void SegmentedIntervalList::repairProjection(ProjectionProxy *projection, float pos)
{
    LocalSortArray *chunk = projection->getChunk();
    size_t arrayIndex = projection->getChunkIndex();
    const bool maxFlag = chunk->getIsMaxima(arrayIndex);
    chunk->setPosition(arrayIndex, pos);
    bool movedLeft = false;

    while (true)
    {
        auto [previousChunk, previousIndex] = getPreviousIndex(chunk, arrayIndex);
        if (previousChunk == nullptr)
        {
            break;
        }

        if (isProjectionKeyGreater(previousChunk->getPosition(previousIndex), previousChunk->getIsMaxima(previousIndex),
                                   pos, maxFlag))
        {
            swap(previousChunk, previousChunk->get(previousIndex), previousIndex, chunk, projection, arrayIndex);
            chunk = previousChunk;
            arrayIndex = previousIndex;
            movedLeft = true;
            continue;
        }

        break;
    }

    if (movedLeft)
    {
        return;
    }

    while (true)
    {
        auto [nextChunk, nextIndex] = getNextIndex(chunk, arrayIndex);
        if (nextChunk == nullptr)
        {
            break;
        }

        if (isProjectionKeyGreater(pos, maxFlag, nextChunk->getPosition(nextIndex), nextChunk->getIsMaxima(nextIndex)))
        {
            swap(chunk, projection, arrayIndex, nextChunk, nextChunk->get(nextIndex), nextIndex);
            chunk = nextChunk;
            arrayIndex = nextIndex;
            continue;
        }

        break;
    }
}

size_t SegmentedIntervalList::binarySearch(float pos, bool maxFlag) const noexcept
{
    if (chunks.size() <= 1)
    {
        return 0;
    }

    size_t low = 0;
    size_t high = chunks.size();

    while (low < high)
    {
        const size_t mid = low + ((high - low) >> 1);
        if (isProjectionKeyLess(chunks[mid]->getMaxPosition(), chunks[mid]->getMaxIsMaxima(), pos, maxFlag))
        {
            low = mid + 1;
        }
        else
        {
            high = mid;
        }
    }

    return low < chunks.size() ? low : chunks.size() - 1;
}

void SegmentedIntervalList::add(ProjectionEndpoint endpoint)
{
    size_t chunkIndex = binarySearch(endpoint.position, endpoint.maximum);
    if (chunks[chunkIndex]->add(endpoint) == SIZE_MAX)
    {
        auto newChunk = std::make_unique<LocalSortArray>(this);
        newChunk->initFromSplit(chunks[chunkIndex].get());
        chunks.insert(chunks.begin() + static_cast<std::ptrdiff_t>(chunkIndex + 1), std::move(newChunk));
        for (size_t i = chunkIndex + 1; i < chunks.size(); ++i)
        {
            chunks[i]->chunkListIndex = i;
        }

        if (isProjectionKeyGreater(endpoint.position, endpoint.maximum,
                                   chunks[chunkIndex]->getMaxPosition(), chunks[chunkIndex]->getMaxIsMaxima()))
        {
            chunkIndex++;
        }

        chunks[chunkIndex]->add(endpoint);
    }
}

void SegmentedIntervalList::remove(ProjectionProxy *element)
{
    auto [array, index] = find(element);
    if (array != nullptr)
    {
        remove(array, index);
    }
}

void SegmentedIntervalList::remove(LocalSortArray *array, size_t index)
{
    if (array == nullptr || index == SIZE_MAX || index >= array->getSize())
    {
        return;
    }

    array->remove(index);
    const size_t chunkSize = array->getSize();

    if (chunkSize == 0 && chunks.size() > 1)
    {
        LocalSortArray *leftChunk = array->getLeftChunk();
        LocalSortArray *rightChunk = array->getRightChunk();

        if (leftChunk != nullptr)
        {
            leftChunk->setRightChunk(rightChunk);
        }
        if (rightChunk != nullptr)
        {
            rightChunk->setLeftChunk(leftChunk);
        }

        eraseChunkFromList(array);
        return;
    }

    LocalSortArray *leftChunk = array->getLeftChunk();
    LocalSortArray *chunkToDelete = array->tryMergeWithLeftChunk();
    if (chunkToDelete != nullptr)
    {
        array = leftChunk;
        eraseChunkFromList(chunkToDelete);
    }
    chunkToDelete = array->tryMergeWithRightChunk();
    if (chunkToDelete != nullptr)
    {
        eraseChunkFromList(chunkToDelete);
    }
}

std::pair<LocalSortArray *, size_t> SegmentedIntervalList::find(ProjectionProxy *element)
{
    LocalSortArray *chunk = element->getChunk();
    if (chunk != nullptr)
    {
        const size_t index = chunk->find(element);
        if (index != SIZE_MAX)
        {
            return {chunk, index};
        }
        PLATFORMATOR_LOG("Error: trying to find an element that is not in the chunk it should be in, chunk: %p, "
                         "element: %p\n",
                         chunk, element);
    }

    return {nullptr, SIZE_MAX};
}

void SegmentedIntervalList::swap(LocalSortArray *leftChunk, ProjectionProxy *leftProxy, size_t leftProxyIndex,
                                 LocalSortArray *rightChunk, ProjectionProxy *rightProxy, size_t rightProxyIndex)
{
    const auto left = leftChunk->readSlot(leftProxyIndex, leftProxy);
    const auto right = rightChunk->readSlot(rightProxyIndex, rightProxy);
    leftChunk->swapSlots(leftProxyIndex, left, *rightChunk, rightProxyIndex, right);

    const bool changesOverlap = left.maximum != right.maximum;
    const bool updateCheckpoints = leftChunk != rightChunk && isPrimary;
    const bool needsColliders = changesOverlap || updateCheckpoints;
    Collider *colliderA = needsColliders ? leftProxy->getCollider() : nullptr;
    Collider *colliderB = needsColliders ? rightProxy->getCollider() : nullptr;

    if (updateCheckpoints)
    {
        if (left.maximum)
            leftChunk->addCheckpoint(colliderA);
        else
            leftChunk->removeCheckpoint(colliderA);

        if (right.maximum)
            leftChunk->removeCheckpoint(colliderB);
        else
            leftChunk->addCheckpoint(colliderB);
    }

    if (changesOverlap && colliderA != colliderB)
    {
        if (left.maximum)
            owner->axisOverlapBegin(colliderA, colliderB);
        else
            owner->axisOverlapEnd(colliderA, colliderB);
    }
}

template <typename EmitFn>
void SegmentedIntervalList::processProjectionCollisions(ProjectionProxy *lowerProjection, size_t lowerIndexInsideChunk,
                                                        ProjectionProxy *upperProjection, size_t upperIndexInsideChunk,
                                                        EmitFn &&emit)
{
    LocalSortArray *lowerChunk = lowerProjection->getChunk();
    LocalSortArray *upperChunk = upperProjection->getChunk();
    Collider *collider = lowerProjection->getCollider();
    ProjectionProxy **lowerArr = lowerChunk->getArray();
    const size_t lowerSz = lowerChunk->getSize();

    if (lowerChunk == upperChunk)
    {
        for (size_t i = lowerIndexInsideChunk + 1; i < upperIndexInsideChunk; ++i)
        {
            if (lowerChunk->getIsMaxima(i))
            {
                emit(collider, lowerArr[i]->getCollider());
            }
        }

        Collider *openMinimaAfterUpper[MAX_CHUNK_SIZE];
        size_t openCount = 0;

        auto eraseOpenMinima = [&](Collider *target) {
            for (size_t k = 0; k < openCount; ++k)
            {
                if (openMinimaAfterUpper[k] == target)
                {
                    openMinimaAfterUpper[k] = openMinimaAfterUpper[--openCount];
                    return true;
                }
            }
            return false;
        };

        for (size_t i = upperIndexInsideChunk + 1; i < lowerSz; ++i)
        {
            Collider *other = lowerArr[i]->getCollider();
            if (!lowerChunk->getIsMaxima(i))
            {
                openMinimaAfterUpper[openCount++] = other;
            }
            else if (!eraseOpenMinima(other))
            {
                emit(collider, other);
            }
        }

        if (!lowerChunk->checkpoints.empty())
        {
            for (Collider *checkpoint : lowerChunk->checkpoints)
            {
                if (checkpoint == collider)
                {
                    continue;
                }
                bool seenAfterUpper = false;
                for (size_t k = 0; k < openCount; ++k)
                {
                    if (openMinimaAfterUpper[k] == checkpoint)
                    {
                        seenAfterUpper = true;
                        break;
                    }
                }
                if (!seenAfterUpper)
                {
                    emit(collider, checkpoint);
                }
            }
        }
        return;
    }

    if (!lowerChunk->checkpoints.empty())
    {
        for (Collider *checkpoint : lowerChunk->checkpoints)
        {
            if (checkpoint != collider)
            {
                emit(collider, checkpoint);
            }
        }
    }

    for (size_t i = lowerIndexInsideChunk + 1; i < lowerSz; ++i)
    {
        if (lowerChunk->getIsMaxima(i))
        {
            emit(collider, lowerArr[i]->getCollider());
        }
    }

    for (LocalSortArray *currentChunk = lowerChunk->getRightChunk();
         currentChunk != nullptr && currentChunk != upperChunk; currentChunk = currentChunk->getRightChunk())
    {
        ProjectionProxy **chunkArr = currentChunk->getArray();
        const size_t chunkSz = currentChunk->getSize();
        for (size_t i = 0; i < chunkSz; ++i)
        {
            if (!currentChunk->getIsMaxima(i))
            {
                emit(collider, chunkArr[i]->getCollider());
            }
        }
    }

    ProjectionProxy **upperArr = upperChunk->getArray();
    for (size_t i = 0; i < upperIndexInsideChunk; ++i)
    {
        if (!upperChunk->getIsMaxima(i))
        {
            emit(collider, upperArr[i]->getCollider());
        }
    }
}
