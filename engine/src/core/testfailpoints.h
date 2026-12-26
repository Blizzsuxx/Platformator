#pragma once

#include <cstddef>

#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS

#include <array>
#include <atomic>
#include <cstdint>
#include <new>

namespace platformator::test_failpoints {

enum class FailpointId : size_t {
    GridRetireBeforeStepA = 0,
    GridMediumPreallocSerial,
    GridMediumPreallocParallel,
    GridEnsureCellPendingOpsBeforeDirtyPush,
    GridEnsureShardPendingOpsBeforeDirtyPush,
    GridStepBAfterPendingOps,
    GridCellFlushAfterFlushSerial,
    GridCellFlushAfterFlushParallel,
    FlatCellMapBeforeRecycledPush,
    GridReduceBeforeLifecycleDrain,
    PhysicsMoveAfterReserveKnownUnique,
    SolverGraphBeforeSecondEndpoint,
    SolverIslandSetActive,
    SolverIslandPartitionAfterSwap,
    Count
};

struct FailpointSlot {
    std::atomic<bool> armed{false};
    std::atomic<uint32_t> skipCount{0};
    std::atomic<uint32_t> hitCount{0};
    std::atomic<bool> fired{false};
};

inline std::array<FailpointSlot, static_cast<size_t>(FailpointId::Count)>& slots() noexcept {
    static std::array<FailpointSlot, static_cast<size_t>(FailpointId::Count)> instance{};
    return instance;
}

inline void hit(FailpointId id) {
    auto& slot = slots()[static_cast<size_t>(id)];
    if (!slot.armed.load(std::memory_order_acquire)) {
        return;
    }
    const uint32_t prev = slot.hitCount.fetch_add(1, std::memory_order_acq_rel);
    const uint32_t skip = slot.skipCount.load(std::memory_order_relaxed);
    if (prev >= skip && !slot.fired.exchange(true, std::memory_order_acq_rel)) {
        throw std::bad_alloc();
    }
}

class ScopedFailpoint {
   public:
    explicit ScopedFailpoint(FailpointId id, uint32_t skipCount = 0) noexcept : id_(id) {
        auto& slot = slots()[static_cast<size_t>(id_)];
        slot.hitCount.store(0, std::memory_order_relaxed);
        slot.fired.store(false, std::memory_order_relaxed);
        slot.skipCount.store(skipCount, std::memory_order_relaxed);
        slot.armed.store(true, std::memory_order_release);
    }

    ~ScopedFailpoint() noexcept {
        auto& slot = slots()[static_cast<size_t>(id_)];
        slot.armed.store(false, std::memory_order_release);
    }

    ScopedFailpoint(const ScopedFailpoint&) = delete;
    ScopedFailpoint& operator=(const ScopedFailpoint&) = delete;

    bool fired() const noexcept {
        return slots()[static_cast<size_t>(id_)].fired.load(std::memory_order_acquire);
    }

    uint32_t hits() const noexcept {
        return slots()[static_cast<size_t>(id_)].hitCount.load(std::memory_order_acquire);
    }

   private:
    FailpointId id_;
};

}  // namespace platformator::test_failpoints

#define PLATFORMATOR_TEST_FAILPOINT(id) \
    ::platformator::test_failpoints::hit(::platformator::test_failpoints::FailpointId::id)
#define PLATFORMATOR_TEST_FAILPOINT_IF(id, cond)                                            \
    do {                                                                                    \
        if (cond) {                                                                         \
            ::platformator::test_failpoints::hit(                                           \
                ::platformator::test_failpoints::FailpointId::id);                          \
        }                                                                                   \
    } while (0)

#else

#define PLATFORMATOR_TEST_FAILPOINT(id) ((void)0)
#define PLATFORMATOR_TEST_FAILPOINT_IF(id, cond) ((void)0)

#endif
