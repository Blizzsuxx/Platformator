#pragma once

#include <cassert>
#include <cstdint>
#include <span>
#include <vector>

#include "physics/broadphase/aabb.h"
#include "platformator/gridtypes.h"

class Grid;

struct GridCellPendingOps {
    std::vector<Collider*> collidersToAdd;
    std::vector<Collider*> collidersToRemove;
    std::vector<Collider*> collidersToSync;

    static bool hasParallelWork(std::span<const GridCellPendingOps> cells) noexcept;

    void clear() noexcept {
        collidersToAdd.clear();
        collidersToRemove.clear();
        collidersToSync.clear();
    }
};

class GridCell {
    friend class Grid;
    friend class FlatCellMap;

   public:
    static constexpr uint32_t INVALID_OP_INDEX = UINT32_MAX;

    GridCell(GridCellKey key, Grid* owner);
    ~GridCell();
    GridCell(const GridCell&) = delete;
    GridCell& operator=(const GridCell&) = delete;
    GridCell(GridCell&&) = delete;
    GridCell& operator=(GridCell&&) = delete;

    AABB* getAABB() noexcept {
        return &aabb;
    }

    const AABB* getAABB() const noexcept {
        return &aabb;
    }

    const GridCellKey& getCellKey() const noexcept {
        return key;
    }

   private:
    void resetKey(GridCellKey newKey) noexcept {
        assert(pendingOpIndex == INVALID_OP_INDEX && !queuedForEmpty);
        key = newKey;
    }

    void flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch);

    AABB aabb;
    GridCellKey key;
    uint32_t pendingOpIndex;
    bool queuedForEmpty;
};
