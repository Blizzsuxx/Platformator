#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>
#include <oneapi/tbb/task.h>
#include <oneapi/tbb/task_group.h>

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
void parallelOrSerialIndex(size_t count, size_t parallelThreshold, bool allowParallel, Fn&& fn) {
    if (!allowParallel || count < parallelThreshold) {
        for (size_t i = 0; i < count; ++i) {
            fn(i);
        }
        return;
    }
    tbb::parallel_for(size_t{0}, count, std::forward<Fn>(fn));
}

template <typename Fn>
void parallelOrSerialRange(size_t begin, size_t end, size_t parallelThreshold, size_t grain,
                           bool allowParallel, tbb::task_group_context& context, Fn&& fn) {
    if (!allowParallel || end - begin < parallelThreshold) {
        fn(begin, end);
        return;
    }
    tbb::parallel_for(
        tbb::blocked_range<size_t>(begin, end, grain),
        [&](const auto& range) { fn(range.begin(), range.end()); }, tbb::static_partitioner(),
        context);
}

template <typename Range, typename Body>
void parallelForIsolated(const Range& range, const Body& body) {
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::parallel_for(range, body, context);
}

template <typename Body>
void parallelForIndexIsolated(size_t begin, size_t end, const Body& body) {
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::parallel_for(begin, end, body, context);
}

template <typename Work>
void runPhysicsWork(const Work& work) {
    if (tbb::task::current_context() == nullptr) {
        work();
        return;
    }

    // The owner thread commits these batches after the workers join. Caller cancellation cannot
    // skip worker work.
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::task_group group(context);
    group.run_and_wait(work);
}
}  // namespace platformator_detail
