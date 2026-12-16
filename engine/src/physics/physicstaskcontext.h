#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace platformator_detail {
inline constexpr size_t MAX_BALANCED_CHUNKS = 32;

inline size_t balancedChunkCount(size_t total, size_t grain = 64) noexcept {
    return std::min(MAX_BALANCED_CHUNKS, (total + grain - 1) / grain);
}

inline std::pair<size_t, size_t> balancedChunkRange(size_t chunkIdx, size_t total,
                                                    size_t chunkCount) noexcept {
    const size_t base = total / chunkCount;
    const size_t rem = total % chunkCount;
    const size_t start = chunkIdx * base + std::min(chunkIdx, rem);
    return {start, start + base + (chunkIdx < rem ? 1 : 0)};
}

template <typename Fn>
void parallelOrSerialRange(size_t begin, size_t end, size_t parallelThreshold, size_t grain,
                           bool allowParallel, Fn&& fn) {
    if (!allowParallel || end - begin < parallelThreshold) {
        fn(begin, end);
        return;
    }
    tbb::parallel_for(
        tbb::blocked_range<size_t>(begin, end, grain),
        [&](const auto& range) { fn(range.begin(), range.end()); }, tbb::static_partitioner());
}
}  // namespace platformator_detail
