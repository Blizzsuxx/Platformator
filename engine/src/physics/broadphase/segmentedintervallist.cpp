#include "physics/broadphase/segmentedintervallist.h"

#include <cassert>

#include "physics/broadphase/aabb.h"

using platformator_detail::isProjectionKeyGreater;
using platformator_detail::isProjectionKeyLess;
using platformator_detail::ProjectionAxisBinding;
using platformator_detail::ProjectionEndpoint;
using platformator_detail::ProjectionProxy;

SegmentedIntervalList::SegmentedIntervalList(AABB *owner, bool isPrimary)
    : chunks(), owner(owner), isPrimary(isPrimary) {
  chunks.push_back(std::make_unique<LocalSortArray>(this));
  chunks.front()->chunkListIndex = 0;
}

void SegmentedIntervalList::add(ProjectionAxisBinding &binding, float min,
                                float max) {
  add({&binding.minProxy, min, false});
  add({&binding.maxProxy, max, true});

  if (!isPrimary) {
    return;
  }

  LocalSortArray *lowerChunk = binding.minProxy.getChunk();
  const size_t lowerIndex = binding.minProxy.getChunkIndex();
  LocalSortArray *upperChunk = binding.maxProxy.getChunk();
  const size_t upperIndex = binding.maxProxy.getChunkIndex();
  assert(lowerChunk != nullptr && upperChunk != nullptr);

  Collider *collider = binding.minProxy.getCollider();
  for (size_t c = lowerChunk->chunkListIndex; c < upperChunk->chunkListIndex;
       c++) {
    chunks[c]->addCheckpoint(collider);
  }

  processProjectionCollisions(
      lowerChunk, lowerIndex, upperChunk, upperIndex, collider,
      [this](Collider *a, Collider *b) { owner->axisOverlapBegin(a, b); });
}

void SegmentedIntervalList::addBulkEmpty(
    const std::vector<ProjectionEndpoint> &sortedEndpoints) {
  assert(getIsEmpty());
  if (sortedEndpoints.empty()) {
    return;
  }

  const size_t total = sortedEndpoints.size();
  const size_t chunkCount = (total + BULK_CHUNK_FILL - 1) / BULK_CHUNK_FILL;
  chunks.reserve(chunkCount);

  for (size_t i = 1; i < chunkCount; ++i) {
    chunks.push_back(std::make_unique<LocalSortArray>(this));
  }

  size_t cursor = 0;
  for (size_t c = 0; c < chunkCount; ++c) {
    LocalSortArray *chunk = chunks[c].get();
    chunk->chunkListIndex = c;
    const size_t end = std::min(total, cursor + BULK_CHUNK_FILL);
    for (; cursor < end; ++cursor) {
      chunk->appendSorted(sortedEndpoints[cursor]);
    }
  }

  if (!isPrimary) {
    return;
  }

  // One linear sweep populates chunk checkpoints and emits all overlapping
  // intervals.
  std::vector<Collider *> active;
  active.reserve(total / 2);

  for (const auto &chunk : chunks) {
    const size_t sz = chunk->getSize();
    for (size_t i = 0; i < sz; ++i) {
      const auto &endpoint = chunk->getEndpoint(i);
      Collider *collider = endpoint.proxy->getCollider();
      if (!endpoint.maximum) {
        for (Collider *other : active) {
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
    for (Collider *collider : active) {
      chunk->checkpoints.insert(collider);
    }
  }
  assert(active.empty());
}

void SegmentedIntervalList::remove(ProjectionAxisBinding &binding) {
  if (!isPrimary) {
    removeEndpoint(binding.minProxy);
    removeEndpoint(binding.maxProxy);
    return;
  }

  LocalSortArray *lowerChunk = binding.minProxy.getChunk();
  const size_t lowerIndex = binding.minProxy.getChunkIndex();
  LocalSortArray *upperChunk = binding.maxProxy.getChunk();
  const size_t upperIndex = binding.maxProxy.getChunkIndex();
  if (lowerChunk == nullptr || upperChunk == nullptr) {
    return;
  }

  Collider *collider = binding.minProxy.getCollider();
  if (!owner->pairsWithBothAxisOverlapping.empty()) {
    processProjectionCollisions(
        lowerChunk, lowerIndex, upperChunk, upperIndex, collider,
        [this](Collider *a, Collider *b) { owner->axisOverlapEnd(a, b); });
  }

  for (size_t c = lowerChunk->chunkListIndex; c < upperChunk->chunkListIndex;
       ++c) {
    chunks[c]->removeCheckpoint(collider);
  }

  removeAt(lowerChunk, lowerIndex);
  removeEndpoint(binding.maxProxy);
}

void SegmentedIntervalList::clear() { chunks.clear(); }

void SegmentedIntervalList::resetToEmpty() {
  if (chunks.empty()) {
    chunks.push_back(std::make_unique<LocalSortArray>(this));
    chunks.front()->chunkListIndex = 0;
    return;
  }
  chunks.resize(1);
  chunks[0]->clear();
  chunks[0]->chunkListIndex = 0;
}

void SegmentedIntervalList::eraseChunkAt(size_t chunkIndex) {
  assert(chunkIndex < chunks.size());
  chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(chunkIndex));
  for (size_t i = chunkIndex; i < chunks.size(); ++i) {
    chunks[i]->chunkListIndex = i;
  }
}

void SegmentedIntervalList::repair(ProjectionAxisBinding &binding, float newMin,
                                   float newMax) {
  assert(newMin <= newMax);
  LocalSortArray *minChunk = binding.minProxy.getChunk();
  LocalSortArray *maxChunk = binding.maxProxy.getChunk();
  if (minChunk == nullptr || maxChunk == nullptr) {
    return;
  }

  const float oldMin =
      minChunk->getEndpoint(binding.minProxy.getChunkIndex()).position;
  const float oldMax =
      maxChunk->getEndpoint(binding.maxProxy.getChunkIndex()).position;

  // Move the leading endpoint first so fast motion never inverts [min, max]
  // mid-repair.
  if (newMax > oldMax) {
    repairProjection(binding.maxProxy, newMax, true);
    if (newMin != oldMin)
      repairProjection(binding.minProxy, newMin, newMin > oldMin);
  } else {
    if (newMin != oldMin)
      repairProjection(binding.minProxy, newMin, newMin > oldMin);
    if (newMax != oldMax)
      repairProjection(binding.maxProxy, newMax, false);
  }
}

void SegmentedIntervalList::repairProjection(ProjectionProxy &proxy, float pos,
                                             bool moveRight) {
  LocalSortArray *chunk = proxy.getChunk();
  size_t arrayIndex = proxy.getChunkIndex();
  const bool maxFlag = chunk->getEndpoint(arrayIndex).maximum;
  chunk->setPosition(arrayIndex, pos);

  if (!moveRight) {
    while (true) {
      LocalSortArray *prevChunk = chunk;
      size_t prevIndex = arrayIndex;
      if (prevIndex > 0) {
        --prevIndex;
      } else if (chunk->chunkListIndex > 0) {
        prevChunk = chunks[chunk->chunkListIndex - 1].get();
        prevIndex = prevChunk->getSize() - 1;
      } else {
        break;
      }

      const auto &prev = prevChunk->getEndpoint(prevIndex);
      if (!isProjectionKeyGreater(prev.position, prev.maximum, pos, maxFlag)) {
        break;
      }

      swap(prevChunk, prevIndex, chunk, arrayIndex);
      chunk = prevChunk;
      arrayIndex = prevIndex;
    }
    return;
  }

  while (true) {
    LocalSortArray *nextChunk = chunk;
    size_t nextIndex = arrayIndex + 1;
    if (nextIndex >= chunk->getSize()) {
      if (chunk->chunkListIndex + 1 >= chunks.size()) {
        break;
      }
      nextChunk = chunks[chunk->chunkListIndex + 1].get();
      nextIndex = 0;
    }

    const auto &next = nextChunk->getEndpoint(nextIndex);
    if (!isProjectionKeyGreater(pos, maxFlag, next.position, next.maximum)) {
      break;
    }

    swap(chunk, arrayIndex, nextChunk, nextIndex);
    chunk = nextChunk;
    arrayIndex = nextIndex;
  }
}

size_t SegmentedIntervalList::binarySearch(float pos,
                                           bool maxFlag) const noexcept {
  if (chunks.size() <= 1) {
    return 0;
  }

  size_t low = 0;
  size_t high = chunks.size();

  while (low < high) {
    const size_t mid = low + ((high - low) >> 1);
    const auto &last = chunks[mid]->getLastEndpoint();
    if (isProjectionKeyLess(last.position, last.maximum, pos, maxFlag)) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }

  return low < chunks.size() ? low : chunks.size() - 1;
}

void SegmentedIntervalList::add(ProjectionEndpoint endpoint) {
  size_t chunkIndex = binarySearch(endpoint.position, endpoint.maximum);
  if (chunks[chunkIndex]->add(endpoint) == SIZE_MAX) {
    auto newChunk = std::make_unique<LocalSortArray>(this);
    newChunk->initFromSplit(chunks[chunkIndex].get());
    chunks.insert(chunks.begin() + static_cast<std::ptrdiff_t>(chunkIndex + 1),
                  std::move(newChunk));
    for (size_t i = chunkIndex + 1; i < chunks.size(); ++i) {
      chunks[i]->chunkListIndex = i;
    }

    const auto &last = chunks[chunkIndex]->getLastEndpoint();
    if (isProjectionKeyGreater(endpoint.position, endpoint.maximum,
                               last.position, last.maximum)) {
      chunkIndex++;
    }

    chunks[chunkIndex]->add(endpoint);
  }
}

void SegmentedIntervalList::removeEndpoint(ProjectionProxy &proxy) {
  LocalSortArray *chunk = proxy.getChunk();
  if (chunk != nullptr) {
    removeAt(chunk, proxy.getChunkIndex());
  }
}

void SegmentedIntervalList::removeAt(LocalSortArray *chunk, size_t index) {
  if (chunk == nullptr || index >= chunk->getSize()) {
    return;
  }

  chunk->remove(index);
  size_t chunkIndex = chunk->chunkListIndex;

  if (chunk->getSize() == 0 && chunks.size() > 1) {
    eraseChunkAt(chunkIndex);
    return;
  }

  if (chunkIndex > 0 && chunks[chunkIndex - 1]->tryMergeWith(*chunk)) {
    eraseChunkAt(chunkIndex);
    --chunkIndex;
    chunk = chunks[chunkIndex].get();
  }
  if (chunkIndex + 1 < chunks.size() &&
      chunk->tryMergeWith(*chunks[chunkIndex + 1])) {
    eraseChunkAt(chunkIndex + 1);
  }
}

void SegmentedIntervalList::swap(LocalSortArray *leftChunk, size_t leftIndex,
                                 LocalSortArray *rightChunk,
                                 size_t rightIndex) {
  const auto left = leftChunk->getEndpoint(leftIndex);
  const auto right = rightChunk->getEndpoint(rightIndex);
  leftChunk->swapSlots(leftIndex, left, *rightChunk, rightIndex, right);

  const bool changesOverlap = left.maximum != right.maximum;
  const bool updateCheckpoints = leftChunk != rightChunk && isPrimary;
  const bool needsColliders = changesOverlap || updateCheckpoints;
  Collider *colliderA = needsColliders ? left.proxy->getCollider() : nullptr;
  Collider *colliderB = needsColliders ? right.proxy->getCollider() : nullptr;

  if (updateCheckpoints) {
    if (left.maximum)
      leftChunk->addCheckpoint(colliderA);
    else
      leftChunk->removeCheckpoint(colliderA);

    if (right.maximum)
      leftChunk->removeCheckpoint(colliderB);
    else
      leftChunk->addCheckpoint(colliderB);
  }

  if (changesOverlap && colliderA != colliderB) {
    if (left.maximum)
      owner->axisOverlapBegin(colliderA, colliderB);
    else
      owner->axisOverlapEnd(colliderA, colliderB);
  }
}

template <typename EmitFn>
void SegmentedIntervalList::processProjectionCollisions(
    LocalSortArray *lowerChunk, size_t lowerIndex, LocalSortArray *upperChunk,
    size_t upperIndex, Collider *collider, EmitFn &&emit) {
  const size_t lowerSz = lowerChunk->getSize();

  if (lowerChunk == upperChunk) {
    for (size_t i = lowerIndex + 1; i < upperIndex; i++) {
      const auto &endpoint = lowerChunk->getEndpoint(i);
      if (endpoint.maximum) {
        emit(collider, endpoint.proxy->getCollider());
      }
    }

    Collider *openMinimaAfterUpper[MAX_CHUNK_SIZE];
    size_t openCount = 0;

    auto eraseOpenMinima = [&](Collider *target) {
      for (size_t k = 0; k < openCount; ++k) {
        if (openMinimaAfterUpper[k] == target) {
          openMinimaAfterUpper[k] = openMinimaAfterUpper[--openCount];
          return true;
        }
      }
      return false;
    };

    for (size_t i = upperIndex + 1; i < lowerSz; ++i) {
      const auto &endpoint = upperChunk->getEndpoint(i);
      Collider *other = endpoint.proxy->getCollider();
      if (!endpoint.maximum) {
        openMinimaAfterUpper[openCount++] = other;
      } else if (!eraseOpenMinima(other)) {
        emit(collider, other);
      }
    }

    for (Collider *checkpoint : lowerChunk->checkpoints) {
      if (checkpoint == collider) {
        continue;
      }
      bool seenAfterUpper = false;
      for (size_t k = 0; k < openCount; ++k) {
        if (openMinimaAfterUpper[k] == checkpoint) {
          seenAfterUpper = true;
          break;
        }
      }
      if (!seenAfterUpper) {
        emit(collider, checkpoint);
      }
    }
    return;
  }

  for (Collider *checkpoint : lowerChunk->checkpoints) {
    if (checkpoint != collider) {
      emit(collider, checkpoint);
    }
  }

  for (size_t i = lowerIndex + 1; i < lowerSz; ++i) {
    const auto &endpoint = lowerChunk->getEndpoint(i);
    if (endpoint.maximum) {
      emit(collider, endpoint.proxy->getCollider());
    }
  }

  for (size_t c = lowerChunk->chunkListIndex + 1;
       c < upperChunk->chunkListIndex; ++c) {
    const LocalSortArray *currentChunk = chunks[c].get();
    const size_t chunkSz = currentChunk->getSize();
    for (size_t i = 0; i < chunkSz; ++i) {
      const auto &endpoint = currentChunk->getEndpoint(i);
      if (!endpoint.maximum) {
        emit(collider, endpoint.proxy->getCollider());
      }
    }
  }

  for (size_t i = 0; i < upperIndex; ++i) {
    const auto &endpoint = upperChunk->getEndpoint(i);
    if (!endpoint.maximum) {
      emit(collider, endpoint.proxy->getCollider());
    }
  }
}
