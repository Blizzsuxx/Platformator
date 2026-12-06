#include "physics/broadphase/gridcell.h"

GridCell::GridCell(GridCellKey key, Grid *owner)
    : aabb(owner), key(key), pendingOpIndex(INVALID_OP_INDEX), queuedForEmpty(false) {}

GridCell::~GridCell() = default;

void GridCell::flushPendingOperations(GridCellPendingOps &ops, AABB::BatchScratch &batchScratch)
{
    aabb.beginDeltaBatch();
    struct FinishFlush
    {
        GridCell &cell;
        GridCellPendingOps &ops;
        ~FinishFlush() noexcept
        {
            cell.aabb.endDeltaBatch();
            ops.clear();
            cell.pendingOpIndex = INVALID_OP_INDEX;
        }
    } finishFlush{*this, ops};

    if (!ops.collidersToRemove.empty())
    {
        aabb.removeBatch(ops.collidersToRemove);
        ops.collidersToRemove.clear();
    }

    // Bindings follow Grid membership until deferred removal.
    for (Collider *collider : ops.collidersToSync)
    {
        aabb.repair(collider);
    }
    ops.collidersToSync.clear();

    if (!ops.collidersToAdd.empty())
    {
        aabb.addBatch(ops.collidersToAdd, &batchScratch);
        ops.collidersToAdd.clear();
    }
}
