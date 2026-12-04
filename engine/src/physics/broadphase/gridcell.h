#pragma once

#include "physics/broadphase/aabb.h"
#include "platformator/gridtypes.h"
#include <vector>

class Grid;

class GridCell
{
    friend class Grid;
    friend class FlatCellMap;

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

  private:
    void resetKey(GridCellKey newKey) noexcept { key = newKey; }
    void flushPendingOperations();

    AABB aabb;
    GridCellKey key;
    bool queuedForEmpty;
    bool queuedForOperations;

    std::vector<Collider *> collidersToAdd;
    std::vector<Collider *> collidersToRemove;
    std::vector<Collider *> collidersToSync;
};
