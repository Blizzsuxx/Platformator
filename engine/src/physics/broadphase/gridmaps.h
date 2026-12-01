#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <type_traits>
#include <vector>

#include "core/flatmap.h"
#include "core/slotpool.h"
#include "physics/broadphase/gridcell.h"
#include "physics/broadphase/projectionproxy.h"
#include "physics/colliderpair.h"

class Grid;

class FlatCellMap
{
  public:
    using Table = FlatHashMap<GridCellKey, GridCell *, GridCellKey::Hash, std::equal_to<GridCellKey>, 32>;

    template <bool IsConst> struct EntryRef
    {
        const GridCellKey &first;
        std::conditional_t<IsConst, const GridCell &, GridCell &> second;
    };

    template <bool IsConst> class Iterator
    {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = EntryRef<IsConst>;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = EntryRef<IsConst>;

        Iterator(const Table::Entry *cursor = nullptr, const Table::Entry *end = nullptr) noexcept
            : cursor(cursor), end(end)
        {
            skipEmpty();
        }

        reference operator*() const noexcept
        {
            return {cursor->key, *cursor->value};
        }
        Iterator &operator++() noexcept
        {
            ++cursor;
            skipEmpty();
            return *this;
        }
        Iterator operator++(int) noexcept
        {
            Iterator copy = *this;
            ++(*this);
            return copy;
        }
        bool operator==(const Iterator &other) const noexcept
        {
            return cursor == other.cursor;
        }
        bool operator!=(const Iterator &other) const noexcept
        {
            return cursor != other.cursor;
        }

      private:
        void skipEmpty() noexcept
        {
            while (cursor != end && cursor->value == nullptr)
            {
                ++cursor;
            }
        }

        const Table::Entry *cursor;
        const Table::Entry *end;
    };

    using iterator = Iterator<false>;
    using const_iterator = Iterator<true>;

    FlatCellMap() = default;
    ~FlatCellMap()
    {
        clear();
    }
    FlatCellMap(const FlatCellMap &) = delete;
    FlatCellMap &operator=(const FlatCellMap &) = delete;
    FlatCellMap(FlatCellMap &&) = delete;
    FlatCellMap &operator=(FlatCellMap &&) = delete;

    size_t size() const noexcept
    {
        return table.size();
    }

    bool empty() const noexcept
    {
        return table.empty();
    }

    iterator begin() noexcept
    {
        return iterator(table.data(), table.data() + table.slotCount());
    }
    iterator end() noexcept
    {
        const auto *finish = table.data() + table.slotCount();
        return iterator(finish, finish);
    }
    const_iterator begin() const noexcept
    {
        return const_iterator(table.data(), table.data() + table.slotCount());
    }
    const_iterator end() const noexcept
    {
        const auto *finish = table.data() + table.slotCount();
        return const_iterator(finish, finish);
    }

    template <typename Fn>
    void forEach(Fn &&fn)
    {
        table.forEach([&](const GridCellKey &key, GridCell *cell) { fn(key, *cell); });
    }

    template <typename Fn>
    void forEach(Fn &&fn) const
    {
        table.forEach([&](const GridCellKey &key, GridCell *cell) { fn(key, static_cast<const GridCell &>(*cell)); });
    }

    GridCell *find(const GridCellKey &key) noexcept
    {
        return table.find(key);
    }

    const GridCell *find(const GridCellKey &key) const noexcept
    {
        return table.find(key);
    }

    GridCell &getOrCreate(const GridCellKey &key, Grid *owner)
    {
        return *table.findOrEmplace(key, [&]() {
            if (!recycledCells.empty())
            {
                GridCell *cell = recycledCells.back();
                recycledCells.pop_back();
                cell->resetKey(key);
                return cell;
            }
            return cellPool.create(key, owner);
        });
    }

    bool eraseAndMaybeRecycle(const GridCellKey &key, size_t maxRecycled) noexcept
    {
        GridCell *cell = table.extract(key);
        if (cell == nullptr)
        {
            return false;
        }

        if (recycledCells.size() < maxRecycled)
        {
            try
            {
                recycledCells.push_back(cell);
                return true;
            }
            catch (...)
            {
                // Fall back to releasing the cell to the slot pool if recycling storage cannot grow.
            }
        }

        cellPool.destroy(cell);
        return true;
    }

    void clear() noexcept
    {
        table.forEach([this](const GridCellKey &, GridCell *cell) { cellPool.destroy(cell); });
        for (GridCell *cell : recycledCells)
        {
            cellPool.destroy(cell);
        }
        recycledCells.clear();
        table.clearAndRelease();
        cellPool.clear();
    }

  private:
    platformator_detail::ChunkedSlotPool<GridCell, 16, 256> cellPool;
    std::vector<GridCell *> recycledCells;
    Table table;
};

class FlatCandidatePairPool
{
  public:
    FlatCandidatePairPool() = default;
    ~FlatCandidatePairPool()
    {
        clear();
    }
    FlatCandidatePairPool(const FlatCandidatePairPool &) = delete;
    FlatCandidatePairPool &operator=(const FlatCandidatePairPool &) = delete;
    FlatCandidatePairPool(FlatCandidatePairPool &&) = delete;
    FlatCandidatePairPool &operator=(FlatCandidatePairPool &&) = delete;

    size_t size() const noexcept
    {
        return table.size();
    }

    ColliderPair *find(Collider *a, Collider *b) const noexcept
    {
        return table.find(PairKey(a, b));
    }

    ColliderPair *findOrEmplace(Collider *origA, Collider *origB)
    {
        return table.findOrEmplace(PairKey(origA, origB), [&]() { return pairPool.create(origA, origB); });
    }

    bool erase(Collider *a, Collider *b) noexcept
    {
        ColliderPair *pair = table.extract(PairKey(a, b));
        if (pair == nullptr)
        {
            return false;
        }
        pairPool.destroy(pair);
        return true;
    }

    template <typename Fn>
    void forEach(Fn &&fn) const
    {
        table.forEach([&](const PairKey &, ColliderPair *pair) { fn(*pair); });
    }

    void clear() noexcept
    {
        table.forEach([this](const PairKey &, ColliderPair *pair) { pairPool.destroy(pair); });
        table.clearAndRelease();
        pairPool.clear();
    }

  private:
    using PairKey = platformator_detail::CanonicalColliderPairKey;

    platformator_detail::ChunkedSlotPool<ColliderPair, 64, 1024> pairPool;
    FlatHashMap<PairKey, ColliderPair *, PairKey::Hash, std::equal_to<PairKey>, 64> table;
};
