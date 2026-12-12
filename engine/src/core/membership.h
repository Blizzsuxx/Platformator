#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

// Indexed dense-list membership helper.
template <typename T, typename IndexT>
inline bool membership(std::vector<T*>& list, T* item, IndexT T::* index, bool desired) {
    constexpr IndexT invalid = std::numeric_limits<IndexT>::max();
    auto& position = item->*index;
    if (desired == (position != invalid)) {
        return false;
    }
    if (desired) {
        const auto indexToInsert = static_cast<IndexT>(list.size());
        list.push_back(item);
        position = indexToInsert;
    } else {
        assert(static_cast<size_t>(position) < list.size() && list[position] == item);
        auto* moved = list.back();
        list[position] = moved;
        moved->*index = position;
        list.pop_back();
        position = invalid;
    }
    return true;
}

template <typename T, typename GetIndex, typename SetIndex>
inline void swapRemoveIndexed(std::vector<T>& list, T item, GetIndex&& getIndex,
                              SetIndex&& setIndex) {
    const size_t removeIndex = getIndex(item);
    if (removeIndex == SIZE_MAX) {
        return;
    }
    const size_t lastIndex = list.size() - 1;
    if (removeIndex != lastIndex) {
        T moved = list.back();
        list[removeIndex] = moved;
        setIndex(moved, removeIndex);
    }
    list.pop_back();
    setIndex(item, SIZE_MAX);
}
