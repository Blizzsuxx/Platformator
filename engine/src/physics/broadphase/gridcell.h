#pragma once

#include "physics/broadphase/aabb.h"
#include "platformator/gridtypes.h"
#include <vector>

class Grid;

class GridCell
{
  public:
    GridCell(GridCellKey key, Grid *owner);
    ~GridCell();
    GridCell(const GridCell &) = delete;
    GridCell &operator=(const GridCell &) = delete;
    GridCell(GridCell &&) = delete;
    GridCell &operator=(GridCell &&) = delete;

    AABB *getAABB() noexcept { return &aabb; }
    const AABB *getAABB() const noexcept { return &aabb; }
    const GridCellKey &getCellKey() const noexcept { return key; }
    void resetKey(GridCellKey newKey) noexcept { key = newKey; }

    bool isQueuedForEmpty() const noexcept { return queuedForEmpty; }
    void markQueuedForEmpty() noexcept { queuedForEmpty = true; }
    void clearQueuedForEmpty() noexcept { queuedForEmpty = false; }

    bool isQueuedForOperations() const noexcept { return queuedForOperations; }
    void markQueuedForOperations() noexcept { queuedForOperations = true; }

    void queueRemoveCollider(Collider *collider)
    {
        if (collider != nullptr)
            collidersToRemove.push_back(collider);
    }
    void queueAddCollider(Collider *collider)
    {
        if (collider != nullptr)
            collidersToAdd.push_back(collider);
    }
    void queueSyncCollider(Collider *collider)
    {
        if (collider != nullptr)
            collidersToSync.push_back(collider);
    }
    void flushPendingOperations();

  private:
    void clearQueuedForOperations() noexcept { queuedForOperations = false; }
    AABB aabb;
    GridCellKey key;
    bool queuedForEmpty;
    bool queuedForOperations;

    std::vector<Collider *> collidersToAdd;
    std::vector<Collider *> collidersToRemove;
    std::vector<Collider *> collidersToSync;
};
