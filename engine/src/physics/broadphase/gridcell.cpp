#include "physics/broadphase/gridcell.h"

GridCell::GridCell(GridCellKey key, Grid *owner)
    : aabb(owner), key(key), queuedForEmpty(false), queuedForOperations(false),
      collidersToAdd(), collidersToRemove(), collidersToSync() {}

GridCell::~GridCell() = default;

void GridCell::flushPendingOperations() {
  aabb.beginDeltaBatch();
  struct EndDeltaBatch {
    AABB &aabb;
    ~EndDeltaBatch() { aabb.endDeltaBatch(); }
  } endDeltaBatch{aabb};

  if (!collidersToRemove.empty()) {
    aabb.removeBatch(collidersToRemove);
    collidersToRemove.clear();
  }

  // Bindings follow Grid membership until deferred removal.
  for (Collider *collider : collidersToSync) {
    aabb.repair(collider);
  }
  collidersToSync.clear();

  if (!collidersToAdd.empty()) {
    aabb.addBatch(collidersToAdd);
    collidersToAdd.clear();
  }

  queuedForOperations = false;
}
