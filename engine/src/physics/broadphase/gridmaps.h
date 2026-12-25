#pragma once

#include <cstddef>
#include <functional>
#include <vector>

#include "core/flatmap.h"
#include "core/slotpool.h"
#include "physics/broadphase/gridcell.h"
#include "physics/broadphase/projectionproxy.h"
#include "physics/colliderpair.h"

class Grid;

class FlatCellMap {
   public:
    using Table =
        FlatHashMap<GridCellKey, GridCell*, GridCellKey::Hash, std::equal_to<GridCellKey>, 32>;

    FlatCellMap() = default;

    ~FlatCellMap() {
        clear();
    }

    FlatCellMap(const FlatCellMap&) = delete;
    FlatCellMap& operator=(const FlatCellMap&) = delete;
    FlatCellMap(FlatCellMap&&) = delete;
    FlatCellMap& operator=(FlatCellMap&&) = delete;

    size_t size() const noexcept {
        return table.size();
    }

    bool empty() const noexcept {
        return table.empty();
    }

    template <typename Fn>
    void forEach(Fn&& fn) {
        table.forEach([&](const GridCellKey& key, GridCell* cell) { fn(key, *cell); });
    }

    template <typename Fn>
    void forEach(Fn&& fn) const {
        table.forEach([&](const GridCellKey& key, GridCell* cell) {
            fn(key, static_cast<const GridCell&>(*cell));
        });
    }

    GridCell* find(const GridCellKey& key) noexcept {
        return table.find(key);
    }

    const GridCell* find(const GridCellKey& key) const noexcept {
        return table.find(key);
    }

    GridCell& getOrCreate(const GridCellKey& key, Grid* owner) {
        return *table.findOrEmplace(key, [&]() {
            if (!recycledCells.empty()) {
                GridCell* cell = recycledCells.back();
                recycledCells.pop_back();
                cell->resetKey(key);
                return cell;
            }
            return cellPool.create(key, owner);
        });
    }

    bool eraseAndMaybeRecycle(const GridCellKey& key, size_t maxRecycled) {
        GridCell* cell = table.extract(key);
        if (cell == nullptr) {
            return false;
        }

        if (recycledCells.size() < maxRecycled) {
            cell->releaseDenseStorage();
            recycledCells.push_back(cell);
            return true;
        }

        cellPool.destroy(cell);
        return true;
    }

    void clear() noexcept {
        table.forEach([this](const GridCellKey&, GridCell* cell) { cellPool.destroy(cell); });
        for (GridCell* cell : recycledCells) {
            cellPool.destroy(cell);
        }
        recycledCells.clear();
        table.clearAndRelease();
        cellPool.clear();
    }

   private:
    platformator_detail::ChunkedSlotPool<GridCell, 16, 256> cellPool;
    std::vector<GridCell*> recycledCells;
    Table table;
};

class FlatCandidatePairPool {
   public:
    FlatCandidatePairPool() = default;

    ~FlatCandidatePairPool() {
        clear();
    }

    FlatCandidatePairPool(const FlatCandidatePairPool&) = delete;
    FlatCandidatePairPool& operator=(const FlatCandidatePairPool&) = delete;
    FlatCandidatePairPool(FlatCandidatePairPool&&) = delete;
    FlatCandidatePairPool& operator=(FlatCandidatePairPool&&) = delete;

    size_t size() const noexcept {
        return table.size();
    }

    bool empty() const noexcept {
        return size() == 0;
    }

    struct SlotLookup {
        size_t slot = SIZE_MAX;
        ColliderPair* pair = nullptr;

        explicit operator bool() const noexcept {
            return pair != nullptr;
        }
    };

    ColliderPair* find(Collider* a, Collider* b) const noexcept {
        return table.find(PairKey(a, b));
    }

    SlotLookup findSlot(Collider* a, Collider* b) const noexcept {
        const auto found = table.findSlot(PairKey(a, b));
        return {found.slot, found.value};
    }

#if defined(__GNUC__) || defined(__clang__)
    __attribute__((always_inline))
#endif
    inline void prefetch(Collider* a, Collider* b) const noexcept {
        table.prefetch(PairKey(a, b));
    }

    ColliderPair* findOrEmplace(Collider* origA, Collider* origB) {
        return table.findOrEmplace(PairKey(origA, origB),
                                   [&]() { return pairPool.create(origA, origB); });
    }

    bool erase(Collider* a, Collider* b) noexcept {
        ColliderPair* pair = table.extract(PairKey(a, b));
        if (pair == nullptr) {
            return false;
        }
        pairPool.destroy(pair);
        return true;
    }

    void eraseSlot(size_t slot) noexcept {
        ColliderPair* pair = table.extractSlot(slot);
        pairPool.destroy(pair);
    }

    template <typename Fn>
    void forEach(Fn&& fn) const {
        table.forEach([&](const PairKey&, ColliderPair* pair) { fn(*pair); });
    }

    void clear() noexcept {
        table.forEach([this](const PairKey&, ColliderPair* pair) { pairPool.destroy(pair); });
        table.clearAndRelease();
        pairPool.clear();
    }

   private:
    using PairKey = platformator_detail::CanonicalColliderPairKey;

    platformator_detail::ChunkedSlotPool<ColliderPair, 64, 1024> pairPool;
    FlatHashMap<PairKey, ColliderPair*, PairKey::Hash, std::equal_to<PairKey>, 64> table;
};
