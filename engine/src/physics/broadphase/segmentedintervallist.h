#pragma once

#include <cassert>
#include <memory>
#include <vector>

#include "physics/broadphase/localsortarray.h"

class AABB;

class SegmentedIntervalList {
public:
  SegmentedIntervalList(AABB *owner, bool isPrimary);
  SegmentedIntervalList(const SegmentedIntervalList &) = delete;
  SegmentedIntervalList &operator=(const SegmentedIntervalList &) = delete;

  void clear();
  void resetToEmpty();
  void add(platformator_detail::ProjectionAxisBinding &binding, float min,
           float max);
  void addBulkEmpty(const std::vector<platformator_detail::ProjectionEndpoint>
                        &sortedEndpoints);
  void remove(platformator_detail::ProjectionAxisBinding &binding);
  void repair(platformator_detail::ProjectionAxisBinding &binding, float newMin,
              float newMax);

  bool getIsPrimary() const { return isPrimary; }
  bool getIsEmpty() const {
    return chunks.empty() || (chunks.size() == 1 && chunks[0]->getSize() == 0);
  }
  size_t getChunkCount() const { return chunks.size(); }

  // Primary-axis candidate superset query: relies on
  // leftChunk->getCheckpoints() (maintained only when isPrimary == true) and
  // may visit non-overlapping intervals in startChunk; callers must re-test
  // exact AABB overlap.
  template <typename Visitor>
  void forEachOverlappingInterval(float minCoord, float maxCoord,
                                  Visitor &&visitor) const {
    assert(isPrimary);
    if (getIsEmpty())
      return;

    size_t low = 0;
    size_t high = chunks.size();
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      if (chunks[mid]->getSize() == 0 ||
          chunks[mid]->getLastEndpoint().position < minCoord) {
        low = mid + 1;
      } else {
        high = mid;
      }
    }
    if (low >= chunks.size())
      return;

    if (low > 0) {
      for (Collider *collider : *chunks[low - 1]->getCheckpoints()) {
        if (collider != nullptr)
          visitor(collider);
      }
    }

    for (size_t c = low; c < chunks.size(); ++c) {
      const LocalSortArray *chunk = chunks[c].get();
      const size_t sz = chunk->getSize();

      for (size_t i = 0; i < sz; ++i) {
        const auto &endpoint = chunk->getEndpoint(i);
        if (endpoint.position > maxCoord)
          return;
        if (!endpoint.maximum) {
          if (Collider *collider = endpoint.proxy->getCollider())
            visitor(collider);
        }
      }
    }
  }

private:
  friend class AABB;

  static constexpr size_t BULK_CHUNK_FILL = 24;

  template <typename EmitFn>
  void
  processProjectionCollisions(LocalSortArray *lowerChunk, size_t lowerIndex,
                              LocalSortArray *upperChunk, size_t upperIndex,
                              Collider *collider, EmitFn &&emit);

  size_t binarySearch(float pos, bool maxFlag) const noexcept;

  void add(platformator_detail::ProjectionEndpoint endpoint);
  void removeEndpoint(platformator_detail::ProjectionProxy &proxy);
  void removeAt(LocalSortArray *chunk, size_t index);

  void repairProjection(platformator_detail::ProjectionProxy &proxy, float pos,
                        bool moveRight);
  void swap(LocalSortArray *leftChunk, size_t leftIndex,
            LocalSortArray *rightChunk, size_t rightIndex);

  void eraseChunkAt(size_t chunkIndex);

  std::vector<std::unique_ptr<LocalSortArray>> chunks;
  AABB *owner;

  // Only the primary axis maintains checkpoints and emits overlap transitions
  // on add/remove.
  bool isPrimary;
};
