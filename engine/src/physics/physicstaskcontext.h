#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task.h>
#include <oneapi/tbb/task_group.h>

namespace platformator_detail
{
inline std::pair<size_t, size_t> balancedChunkRange(size_t chunkIdx, size_t total, size_t chunkCount) noexcept
{
    const size_t base = total / chunkCount;
    const size_t rem = total % chunkCount;
    const size_t start = chunkIdx * base + std::min(chunkIdx, rem);
    return {start, start + base + (chunkIdx < rem ? 1 : 0)};
}

template <typename Range, typename Body>
void parallelForIsolated(const Range &range, const Body &body)
{
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::parallel_for(range, body, context);
}

template <typename Body>
void parallelForIndexIsolated(size_t begin, size_t end, const Body &body)
{
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::parallel_for(begin, end, body, context);
}
inline void prefetchRead(const void *ptr) noexcept
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(ptr, 0, 1);
#else
    (void)ptr;
#endif
}

inline void prefetchWrite(const void *ptr) noexcept
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(ptr, 1, 1);
#else
    (void)ptr;
#endif
}

// Prefetches both Cache Line 0 (filter/dispatch metadata) and Cache Line 1 (Collision storage) of a ColliderPair.
inline void prefetchColliderPair(const void *pair) noexcept
{
    prefetchRead(pair);
    prefetchRead(static_cast<const char *>(pair) + 64);
}

template <typename Work> void runPhysicsWork(const Work &work)
{
    if (tbb::task::current_context() == nullptr)
    {
        work();
        return;
    }

    // The owner thread commits these batches after the workers join. Caller cancellation cannot skip worker work.
    tbb::task_group_context context(tbb::task_group_context::isolated);
    tbb::task_group group(context);
    group.run_and_wait(work);
}
} // namespace platformator_detail
