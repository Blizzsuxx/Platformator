#include "physics/broadphase/segmentedintervallist.h"

#include <algorithm>
#include <cassert>

#include "benchmark/workprobe.h"
#include "physics/broadphase/aabb.h"

using platformator_detail::ProjectionAxisBinding;
using platformator_detail::ProjectionEndpoint;
using platformator_detail::ProjectionProxy;

SegmentedIntervalList::SegmentedIntervalList(AABB* owner, AxisRole role)
    : chunks(), owner(owner), role(role) {
    chunks.push_back(std::make_unique<LocalSortArray>());
    PLATFORMATOR_WORK_ADD(gridIntervalChunkAllocations, 1);
    chunks.front()->chunkListIndex = 0;
}

void SegmentedIntervalList::addWithoutEmit(ProjectionAxisBinding& binding, float min, float max) {
    add({&binding.minProxy, min, false});
    add({&binding.maxProxy, max, true});

    if (role == AxisRole::Secondary) {
        return;
    }

    LocalSortArray* lowerChunk = binding.minProxy.getChunk();
    LocalSortArray* upperChunk = binding.maxProxy.getChunk();
    assert(lowerChunk != nullptr && upperChunk != nullptr);

    Collider* collider = binding.minProxy.getCollider();
    for (size_t c = lowerChunk->chunkListIndex; c < upperChunk->chunkListIndex; c++) {
        chunks[c]->addCheckpoint(collider);
    }
}

void SegmentedIntervalList::add(ProjectionAxisBinding& binding, float min, float max) {
    addWithoutEmit(binding, min, max);
    if (role == AxisRole::Secondary) {
        return;
    }

    processProjectionCollisions(
        binding, [this](Collider* a, Collider* b) { owner->axisOverlapBegin(a, b); });
}

void SegmentedIntervalList::addBulkEmpty(const std::vector<BulkEndpoint>& sortedEndpoints,
                                         std::vector<Collider*>& active) {
    assert(getIsEmpty());
    if (sortedEndpoints.empty()) {
        return;
    }

    const size_t total = sortedEndpoints.size();
    const size_t chunkCount = (total + BULK_CHUNK_FILL - 1) / BULK_CHUNK_FILL;
    chunks.reserve(chunkCount);

    for (size_t i = 1; i < chunkCount; ++i) {
        chunks.push_back(std::make_unique<LocalSortArray>());
        PLATFORMATOR_WORK_ADD(gridIntervalChunkAllocations, 1);
    }

    size_t cursor = 0;
    for (size_t c = 0; c < chunkCount; ++c) {
        LocalSortArray* chunk = chunks[c].get();
        chunk->chunkListIndex = static_cast<uint32_t>(c);
        const size_t end = std::min(total, cursor + BULK_CHUNK_FILL);
        for (; cursor < end; ++cursor) {
            chunk->appendSorted(sortedEndpoints[cursor].endpoint);
        }
    }

    if (role == AxisRole::Secondary) {
        return;
    }

    // One linear sweep populates chunk checkpoints and emits all overlapping
    // intervals.
    active.clear();
    active.reserve(total / 2);

    for (const auto& chunk : chunks) {
        const size_t sz = chunk->getSize();
        for (size_t i = 0; i < sz; ++i) {
            const auto& endpoint = chunk->getEndpoint(i);
            Collider* collider = endpoint.proxy->getCollider();
            if (!endpoint.maximum) {
                for (Collider* other : active) {
                    owner->axisOverlapBegin(collider, other);
                }
                active.push_back(collider);
            } else {
                for (size_t k = 0; k < active.size(); ++k) {
                    if (active[k] == collider) {
                        active[k] = active.back();
                        active.pop_back();
                        break;
                    }
                }
            }
        }
        for (Collider* collider : active) {
            chunk->checkpoints.insert(collider);
        }
    }
    assert(active.empty());
}

void SegmentedIntervalList::remove(ProjectionAxisBinding& binding) {
    if (role == AxisRole::Secondary) {
        removeEndpoint(binding.minProxy);
        removeEndpoint(binding.maxProxy);
        return;
    }

    LocalSortArray* lowerChunk = binding.minProxy.getChunk();
    const size_t lowerIndex = binding.minProxy.getChunkIndex();
    LocalSortArray* upperChunk = binding.maxProxy.getChunk();
    if (lowerChunk == nullptr || upperChunk == nullptr) {
        return;
    }

    Collider* collider = binding.minProxy.getCollider();
    if (!owner->pairsWithBothAxisOverlapping.empty()) {
        processProjectionCollisions(
            binding, [this](Collider* a, Collider* b) { owner->axisOverlapEnd(a, b); });
    }

    for (size_t c = lowerChunk->chunkListIndex; c < upperChunk->chunkListIndex; ++c) {
        chunks[c]->removeCheckpoint(collider);
    }

    removeAt(lowerChunk, lowerIndex);
    removeEndpoint(binding.maxProxy);
}

void SegmentedIntervalList::resetToEmpty() {
    assert(!chunks.empty());
    chunks.resize(1);
    chunks[0]->clear();
    chunks[0]->chunkListIndex = 0;
}

void SegmentedIntervalList::eraseChunkAt(size_t chunkIndex) {
    assert(chunkIndex < chunks.size());
    chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(chunkIndex));
    for (size_t i = chunkIndex; i < chunks.size(); ++i) {
        chunks[i]->chunkListIndex = static_cast<uint32_t>(i);
    }
}

// Tracy et al. §3.2.2 use a pending-removal set R when endpoints temporarily invert.
// Moving the maximum first on rightward expansion, otherwise the minimum first, keeps
// min <= max even mid-repair. Each checkpoint insertion therefore precedes its removal.
void SegmentedIntervalList::repair(ProjectionAxisBinding& binding, float newMin, float newMax) {
    assert(newMin <= newMax);
    LocalSortArray* minChunk = binding.minProxy.getChunk();
    LocalSortArray* maxChunk = binding.maxProxy.getChunk();
    if (minChunk == nullptr || maxChunk == nullptr) {
        return;
    }

    const float oldMin = minChunk->getEndpoint(binding.minProxy.getChunkIndex()).position;
    const float oldMax = maxChunk->getEndpoint(binding.maxProxy.getChunkIndex()).position;

    if (newMax > oldMax) {
        repairProjection(binding.maxProxy, newMax);
    }
    if (newMin != oldMin) {
        repairProjection(binding.minProxy, newMin);
    }
    if (newMax < oldMax) {
        repairProjection(binding.maxProxy, newMax);
    }
}

void SegmentedIntervalList::repairProjection(ProjectionProxy& proxy, float pos) {
    LocalSortArray* chunk = proxy.getChunk();
    size_t index = proxy.getChunkIndex();
    const bool moveRight = pos > chunk->getEndpoint(index).position;
    const ProjectionEndpoint moved{&proxy, pos, chunk->getEndpoint(index).maximum};
    chunk->setPosition(index, pos);

    while (true) {
        LocalSortArray* neighborChunk = chunk;
        size_t neighborIndex = index;
        if (moveRight) {
            if (++neighborIndex >= chunk->getSize()) {
                if (chunk->chunkListIndex + 1 >= chunks.size()) {
                    break;
                }
                neighborChunk = chunks[chunk->chunkListIndex + 1].get();
                neighborIndex = 0;
            }
            if (!(neighborChunk->getEndpoint(neighborIndex) < moved)) {
                break;
            }
            swap(chunk, index, neighborChunk, neighborIndex);
        } else {
            if (neighborIndex > 0) {
                --neighborIndex;
            } else if (chunk->chunkListIndex > 0) {
                neighborChunk = chunks[chunk->chunkListIndex - 1].get();
                neighborIndex = neighborChunk->getSize() - 1;
            } else {
                break;
            }
            if (!(moved < neighborChunk->getEndpoint(neighborIndex))) {
                break;
            }
            swap(neighborChunk, neighborIndex, chunk, index);
        }
        chunk = neighborChunk;
        index = neighborIndex;
    }
}

size_t SegmentedIntervalList::binarySearch(const ProjectionEndpoint& endpoint) const noexcept {
    if (chunks.size() <= 1) {
        return 0;
    }

    size_t low = 0;
    size_t high = chunks.size();

    while (low < high) {
        const size_t mid = low + ((high - low) >> 1);
        const auto& last = chunks[mid]->getLastEndpoint();
        if (last < endpoint) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }

    return low < chunks.size() ? low : chunks.size() - 1;
}

void SegmentedIntervalList::add(ProjectionEndpoint endpoint) {
    size_t chunkIndex = binarySearch(endpoint);
    if (chunks[chunkIndex]->add(endpoint) == SIZE_MAX) {
        auto newChunk = std::make_unique<LocalSortArray>();
        PLATFORMATOR_WORK_ADD(gridIntervalChunkAllocations, 1);
        newChunk->initFromSplit(chunks[chunkIndex].get(), role);
        chunks.insert(chunks.begin() + static_cast<std::ptrdiff_t>(chunkIndex + 1),
                      std::move(newChunk));
        for (size_t i = chunkIndex + 1; i < chunks.size(); ++i) {
            chunks[i]->chunkListIndex = static_cast<uint32_t>(i);
        }

        const auto& last = chunks[chunkIndex]->getLastEndpoint();
        if (last < endpoint) {
            chunkIndex++;
        }

        chunks[chunkIndex]->add(endpoint);
    }
}

void SegmentedIntervalList::removeEndpoint(ProjectionProxy& proxy) {
    LocalSortArray* chunk = proxy.getChunk();
    if (chunk != nullptr) {
        removeAt(chunk, proxy.getChunkIndex());
    }
}

void SegmentedIntervalList::removeAt(LocalSortArray* chunk, size_t index) {
    assert(chunk != nullptr);
    if (index >= chunk->getSize()) {
        return;
    }

    chunk->remove(index);
    size_t chunkIndex = chunk->chunkListIndex;

    if (chunk->getSize() == 0 && chunks.size() > 1) {
        eraseChunkAt(chunkIndex);
        return;
    }

    if (chunkIndex > 0 && chunks[chunkIndex - 1]->tryMergeWith(*chunk, role)) {
        eraseChunkAt(chunkIndex);
        --chunkIndex;
        chunk = chunks[chunkIndex].get();
    }
    if (chunkIndex + 1 < chunks.size() && chunk->tryMergeWith(*chunks[chunkIndex + 1], role)) {
        eraseChunkAt(chunkIndex + 1);
    }
}

void SegmentedIntervalList::swap(LocalSortArray* leftChunk, size_t leftIndex,
                                 LocalSortArray* rightChunk, size_t rightIndex) {
    const auto left = leftChunk->getEndpoint(leftIndex);
    const auto right = rightChunk->getEndpoint(rightIndex);
    leftChunk->swapSlots(leftIndex, left, *rightChunk, rightIndex, right);

    const bool changesOverlap = left.maximum != right.maximum;
    const bool updateCheckpoints = leftChunk != rightChunk && role == AxisRole::Primary;
    const bool needsColliders = changesOverlap || updateCheckpoints;
    Collider* colliderA = needsColliders ? left.proxy->getCollider() : nullptr;
    Collider* colliderB = needsColliders ? right.proxy->getCollider() : nullptr;

    if (updateCheckpoints) {
        if (left.maximum) {
            leftChunk->addCheckpoint(colliderA);
        } else {
            leftChunk->removeCheckpoint(colliderA);
        }

        if (right.maximum) {
            leftChunk->removeCheckpoint(colliderB);
        } else {
            leftChunk->addCheckpoint(colliderB);
        }
    }

    if (changesOverlap && colliderA != colliderB) {
        if (left.maximum) {
            owner->axisOverlapBegin(colliderA, colliderB);
        } else if (AABB::pairEligible(colliderA, colliderB)) {
            PLATFORMATOR_WORK_ADD(gridRepairEndSuppressions, 1);
        } else {
            owner->axisOverlapEnd(colliderA, colliderB);
        }
    }
}

template <typename EmitFn>
void SegmentedIntervalList::processProjectionCollisions(const ProjectionAxisBinding& binding,
                                                        EmitFn&& emit) {
    const LocalSortArray& lowerChunk = *binding.minProxy.getChunk();
    const LocalSortArray& upperChunk = *binding.maxProxy.getChunk();
    const size_t lowerIndex = binding.minProxy.getChunkIndex();
    const size_t upperIndex = binding.maxProxy.getChunkIndex();
    Collider* collider = binding.minProxy.getCollider();
    const bool sameChunk = &lowerChunk == &upperChunk;

    // A target that continues into a later chunk overlaps every other interval
    // crossing the starting chunk's right boundary.
    if (!sameChunk) {
        for (Collider* checkpoint : lowerChunk.checkpoints) {
            if (checkpoint != collider) {
                emit(collider, checkpoint);
            }
        }
    }

    // Report intervals that end inside the target in the starting chunk.
    const size_t firstChunkEnd = sameChunk ? upperIndex : lowerChunk.getSize();
    for (size_t i = lowerIndex + 1; i < firstChunkEnd; ++i) {
        const auto& endpoint = lowerChunk.getEndpoint(i);
        if (endpoint.maximum) {
            emit(collider, endpoint.proxy->getCollider());
        }
    }

    if (!sameChunk) {
        // In later chunks, scan minima up to the target's maximum endpoint.
        const size_t lastChunkIndex = upperChunk.chunkListIndex;
        for (size_t c = lowerChunk.chunkListIndex + 1; c <= lastChunkIndex; ++c) {
            const LocalSortArray& chunk = *chunks[c];
            const size_t end = c == lastChunkIndex ? upperIndex : chunk.getSize();
            for (size_t i = 0; i < end; ++i) {
                const auto& endpoint = chunk.getEndpoint(i);
                if (!endpoint.maximum) {
                    emit(collider, endpoint.proxy->getCollider());
                }
            }
        }
        return;
    }

    // Filter out intervals that start after the target's maximum.
    Collider* openMinimaAfterUpper[MAX_CHUNK_SIZE];
    size_t openCount = 0;

    const size_t chunkSize = upperChunk.getSize();
    for (size_t i = upperIndex + 1; i < chunkSize; ++i) {
        const auto& endpoint = upperChunk.getEndpoint(i);
        Collider* other = endpoint.proxy->getCollider();
        if (!endpoint.maximum) {
            openMinimaAfterUpper[openCount++] = other;
        } else if (auto* minimum = findOpenMinimum(openMinimaAfterUpper, openCount, other)) {
            *minimum = openMinimaAfterUpper[--openCount];
        } else {
            emit(collider, other);
        }
    }

    for (Collider* checkpoint : upperChunk.checkpoints) {
        if (checkpoint != collider &&
            findOpenMinimum(openMinimaAfterUpper, openCount, checkpoint) == nullptr) {
            emit(collider, checkpoint);
        }
    }
}

Collider** SegmentedIntervalList::findOpenMinimum(Collider** begin, size_t count,
                                                  Collider* other) noexcept {
    Collider** end = begin + count;
    Collider** minimum = std::find(begin, end, other);
    return minimum == end ? nullptr : minimum;
}
