#pragma once

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <functional>
#include <limits>
#include <vector>

#include "core/flatmap.h"
#include "core/testfailpoints.h"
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
        const auto found = table.findSlot(key);
        if (!found) {
            return false;
        }

        GridCell* cell = found.value;
        if (recycledCells.size() < maxRecycled) {
            PLATFORMATOR_TEST_FAILPOINT(FlatCellMapBeforeRecycledPush);
            recycledCells.push_back(cell);
            table.eraseSlot(found.slot);
            cell->releaseDenseStorage();
        } else {
            table.eraseSlot(found.slot);
            cellPool.destroy(cell);
        }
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

template <size_t ShardCount = 32>
class ShardedCellMap {
    static_assert(ShardCount >= 1 && std::has_single_bit(ShardCount),
                  "ShardedCellMap ShardCount must be a power of two.");

   public:
    static constexpr size_t SHARD_COUNT = ShardCount;
    static constexpr size_t SHARD_MASK = ShardCount - 1;
    static constexpr unsigned SHARD_BITS = static_cast<unsigned>(std::countr_zero(ShardCount));
    static constexpr unsigned SHARD_SHIFT =
        static_cast<unsigned>(std::numeric_limits<size_t>::digits) - SHARD_BITS;

    ShardedCellMap() = default;
    ~ShardedCellMap() = default;

    ShardedCellMap(const ShardedCellMap&) = delete;
    ShardedCellMap& operator=(const ShardedCellMap&) = delete;
    ShardedCellMap(ShardedCellMap&&) = delete;
    ShardedCellMap& operator=(ShardedCellMap&&) = delete;

    // Top bits of the bijective 64-bit SplitMix64 hash select the shard; lower bits
    // index the shard's power-of-two FlatHashTable, keeping the bit ranges disjoint.
    static size_t shardIndex(const GridCellKey& key) noexcept {
        if constexpr (ShardCount == 1) {
            return 0;
        } else {
            return (GridCellKey::Hash{}(key) >> SHARD_SHIFT) & SHARD_MASK;
        }
    }

    FlatCellMap& shard(size_t index) noexcept {
        assert(index < ShardCount);
        return shards[index].map;
    }

    const FlatCellMap& shard(size_t index) const noexcept {
        assert(index < ShardCount);
        return shards[index].map;
    }

    size_t size() const noexcept {
        return totalSize;
    }

    bool empty() const noexcept {
        return totalSize == 0;
    }

    void refreshSize() noexcept {
        size_t total = 0;
        for (const auto& entry : shards) {
            total += entry.map.size();
        }
        totalSize = total;
    }

    template <typename Fn>
    void forEach(Fn&& fn) {
        for (auto& entry : shards) {
            entry.map.forEach(fn);
        }
    }

    template <typename Fn>
    void forEach(Fn&& fn) const {
        for (const auto& entry : shards) {
            entry.map.forEach(fn);
        }
    }

    GridCell* find(const GridCellKey& key) noexcept {
        return shards[shardIndex(key)].map.find(key);
    }

    const GridCell* find(const GridCellKey& key) const noexcept {
        return shards[shardIndex(key)].map.find(key);
    }

    GridCell& getOrCreate(const GridCellKey& key, Grid* owner) {
        auto& map = shards[shardIndex(key)].map;
        const size_t sizeBefore = map.size();
        GridCell& cell = map.getOrCreate(key, owner);
        if (map.size() != sizeBefore) {
            ++totalSize;
        }
        return cell;
    }

    GridCell& findOrCreate(const GridCellKey& key, Grid* owner) {
        return getOrCreate(key, owner);
    }

    bool erase(const GridCellKey& key) noexcept {
        const bool erased = shards[shardIndex(key)].map.eraseAndMaybeRecycle(key, 0);
        if (erased) {
            --totalSize;
        }
        return erased;
    }

    bool eraseAndMaybeRecycle(const GridCellKey& key, size_t maxRecycledPerShard) {
        const bool erased =
            shards[shardIndex(key)].map.eraseAndMaybeRecycle(key, maxRecycledPerShard);
        if (erased) {
            --totalSize;
        }
        return erased;
    }

    void clear() noexcept {
        for (auto& entry : shards) {
            entry.map.clear();
        }
        totalSize = 0;
    }

   private:
    struct alignas(64) AlignedShard {
        FlatCellMap map;
    };

    std::array<AlignedShard, ShardCount> shards;
    size_t totalSize = 0;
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
