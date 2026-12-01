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

    AABB *getAABB();
    const AABB *getAABB() const;
    const GridCellKey &getCellKey() const;
    void resetKey(GridCellKey newKey) noexcept
    {
        key = newKey;
    }
    bool isQueuedForEmpty() const noexcept
    {
        return queuedForEmpty;
    }
    bool markQueuedForEmpty();
    void clearQueuedForEmpty();
    bool isQueuedForOperations() const noexcept
    {
        return queuedForOperations;
    }
    bool markQueuedForOperations();
    void queueRemoveCollider(Collider *collider);
    void queueAddCollider(Collider *collider);
    void queueSyncCollider(Collider *collider);
    void flushPendingOperations();

  private:
    void clearQueuedForOperations();
    AABB aabb;
    GridCellKey key;
    bool queuedForEmpty;
    bool queuedForOperations;

    std::vector<Collider *> collidersToAdd;
    std::vector<Collider *> collidersToRemove;
    std::vector<Collider *> collidersToSync;
};
