#pragma once

#include "core/constants.h"
#include "core/flatset.h"
#include "physics/broadphase/projectionproxy.h"

class SegmentedIntervalList;

class LocalSortArray {
public:
  explicit LocalSortArray(SegmentedIntervalList *owner);
  ~LocalSortArray() = default;
  LocalSortArray(const LocalSortArray &) = delete;
  LocalSortArray &operator=(const LocalSortArray &) = delete;

  size_t add(platformator_detail::ProjectionEndpoint endpoint);
  platformator_detail::ProjectionProxy *remove(size_t index);

  const platformator_detail::ProjectionEndpoint &
  getEndpoint(size_t index) const noexcept {
    return endpoints[index];
  }
  const platformator_detail::ProjectionEndpoint &
  getFirstEndpoint() const noexcept {
    return endpoints[0];
  }
  const platformator_detail::ProjectionEndpoint &
  getLastEndpoint() const noexcept {
    return endpoints[size - 1];
  }
  void setPosition(size_t index, float pos) noexcept {
    endpoints[index].position = pos;
  }
  void appendSorted(platformator_detail::ProjectionEndpoint endpoint) noexcept {
    placeEndpoint(size++, endpoint);
  }
  size_t getSize() const noexcept { return size; }
  void clear() {
    size = 0;
    checkpoints.clear();
  }
  void addCheckpoint(Collider *collider) { checkpoints.insert(collider); }
  void removeCheckpoint(Collider *collider) { checkpoints.erase(collider); }
  FlatPointerSet<Collider> *getCheckpoints() { return &checkpoints; }
  const FlatPointerSet<Collider> *getCheckpoints() const {
    return &checkpoints;
  }

  void initFromSplit(LocalSortArray *other);
  bool tryMergeWith(LocalSortArray &right);

private:
  void writeSlot(size_t index,
                 platformator_detail::ProjectionEndpoint endpoint) noexcept {
    endpoints[index] = endpoint;
    endpoint.proxy->setChunkIndex(index);
  }
  void
  placeEndpoint(size_t index,
                platformator_detail::ProjectionEndpoint endpoint) noexcept {
    endpoints[index] = endpoint;
    endpoint.proxy->setChunkLocation(this, index);
  }
  void copyEndpointsFrom(const LocalSortArray &source, size_t sourceStart,
                         size_t count, size_t destination) noexcept;
  void swapSlots(size_t index, platformator_detail::ProjectionEndpoint left,
                 LocalSortArray &other, size_t otherIndex,
                 platformator_detail::ProjectionEndpoint right) noexcept {

    if (this == &other) {
      writeSlot(index, right);
      writeSlot(otherIndex, left);
    } else {
      placeEndpoint(index, right);
      other.placeEndpoint(otherIndex, left);
    }
  }

  size_t binarySearch(float pos, bool maxFlag) const noexcept;

  alignas(64) platformator_detail::ProjectionEndpoint endpoints[MAX_CHUNK_SIZE];
  size_t size;
  size_t chunkListIndex = SIZE_MAX;

  // Colliders whose interval crosses the boundary between this chunk and the
  // next chunk (minima within this chunk or left, maxima in a chunk to the
  // right).
  FlatPointerSet<Collider> checkpoints;

  SegmentedIntervalList *owner;

  friend class SegmentedIntervalList;
};
