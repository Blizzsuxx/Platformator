#include "physics/broadphase/gridcell.h"

#include "core/constants.h"

bool GridCellPendingOps::hasParallelWork(std::span<const GridCellPendingOps> cells) noexcept {
    if (cells.size() < GRID_CELL_FLUSH_MIN_CELLS) {
        return false;
    }
    size_t operations = 0;
    for (const auto& cell : cells) {
        operations += cell.collidersToAdd.size() + cell.collidersToRemove.size() +
                      cell.collidersToSync.size();
        if (operations >= GRID_CELL_FLUSH_MIN_OPERATIONS) {
            return true;
        }
    }
    return false;
}

GridCell::GridCell(GridCellKey key, Grid* owner)
    : aabb(owner), key(key), pendingOpIndex(INVALID_OP_INDEX), queuedForEmpty(false) {}

GridCell::~GridCell() = default;

void GridCell::flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch) {
    aabb.beginDeltaBatch();

    struct FinishFlush {
        GridCell& cell;
        GridCellPendingOps& ops;

        ~FinishFlush() noexcept {
            cell.aabb.endDeltaBatch();
            ops.clear();
            cell.pendingOpIndex = INVALID_OP_INDEX;
        }
    } finishFlush{*this, ops};

    if (!ops.collidersToRemove.empty()) {
        aabb.removeBatch(ops.collidersToRemove);
    }

    // Bindings follow Grid membership until deferred removal.
    for (Collider* collider : ops.collidersToSync) {
        aabb.repair(collider);
    }

    if (!ops.collidersToAdd.empty()) {
        aabb.addBatch(ops.collidersToAdd, &batchScratch);
    }
}
