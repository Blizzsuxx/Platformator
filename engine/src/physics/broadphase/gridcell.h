#pragma once

#include <array>
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "physics/broadphase/aabb.h"
#include "platformator/gridtypes.h"

class Grid;
struct PairDelta;

struct MediumCell {
    static constexpr uint8_t CAPACITY = 32;

    std::array<Collider*, CAPACITY> members{};
    std::array<uint32_t, CAPACITY> overlapMask{};
    uint8_t count = 0;

    void reset() noexcept {
        members.fill(nullptr);
        overlapMask.fill(0);
        count = 0;
    }
};

struct alignas(32) MediumCellSoA {
    alignas(32) float minX[MediumCell::CAPACITY]{};
    alignas(32) float maxX[MediumCell::CAPACITY]{};
    alignas(32) float minY[MediumCell::CAPACITY]{};
    alignas(32) float maxY[MediumCell::CAPACITY]{};
    alignas(32) uint64_t group[MediumCell::CAPACITY]{};
    alignas(32) uint64_t mask[MediumCell::CAPACITY]{};
};

struct MediumOverlapMasks {
    uint32_t fatMask = 0;
    uint32_t eligibleMask = 0;
};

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
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    friend struct GridUnwindTestAccess;
#endif
    friend class FlatCellMap;

   public:
    static constexpr uint32_t INVALID_OP_INDEX = UINT32_MAX;
    static constexpr uint8_t SMALL_CAPACITY = 4;
    static constexpr uint8_t MEDIUM_CAPACITY = MediumCell::CAPACITY;

    enum class StorageMode : uint8_t {
        Small = 0,
        Medium = 1,
        Dense = 2,
    };

    GridCell(GridCellKey key, Grid* owner);
    ~GridCell();
    GridCell(const GridCell&) = delete;
    GridCell& operator=(const GridCell&) = delete;
    GridCell(GridCell&&) = delete;
    GridCell& operator=(GridCell&&) = delete;

    bool isSmall() const noexcept {
        return storageMode == StorageMode::Small;
    }

    bool isMedium() const noexcept {
        return storageMode == StorageMode::Medium;
    }

    bool isDense() const noexcept {
        return storageMode == StorageMode::Dense;
    }

    bool isEmpty() const noexcept {
        if (storageMode == StorageMode::Small) {
            return smallCount == 0;
        }
        if (storageMode == StorageMode::Medium) {
            return storage.medium->count == 0;
        }
        return storage.dense->getIsEmpty();
    }

    size_t getColliderCount() const noexcept {
        if (storageMode == StorageMode::Small) {
            return static_cast<size_t>(smallCount);
        }
        if (storageMode == StorageMode::Medium) {
            return static_cast<size_t>(storage.medium->count);
        }
        return storage.dense->getBindingCount();
    }

    template <typename Fn>
    void forEachRegisteredCollider(Fn&& fn) const {
        if (storageMode == StorageMode::Dense) {
            storage.dense->forEachRegisteredCollider(std::forward<Fn>(fn));
            return;
        }
        if (storageMode == StorageMode::Medium) {
            const MediumCell& mc = *storage.medium;
            for (uint8_t i = 0; i < mc.count; ++i) {
                fn(mc.members[i]);
            }
            return;
        }
        for (uint8_t i = 0; i < smallCount; ++i) {
            fn(smallMembers[i]);
        }
    }

    bool containsOverlappingPair(Collider* colliderA, Collider* colliderB) const noexcept;

    template <typename Visitor>
    void forEachOverlappingAABB(float minX, float maxX, float minY, float maxY,
                                Visitor&& visitor) const {
        if (storageMode == StorageMode::Dense) {
            storage.dense->forEachOverlappingAABB(minX, maxX, minY, maxY,
                                                  std::forward<Visitor>(visitor));
            return;
        }
        std::array<Collider*, MEDIUM_CAPACITY> matches{};
        uint8_t matchCount = 0;
        if (storageMode == StorageMode::Medium) {
            const MediumCell& mc = *storage.medium;
            for (uint8_t i = 0; i < mc.count; ++i) {
                Collider* collider = mc.members[i];
                if (collider->overlapsTightBounds(minX, maxX, minY, maxY)) {
                    matches[matchCount++] = collider;
                }
            }
        } else {
            for (uint8_t i = 0; i < smallCount; ++i) {
                Collider* collider = smallMembers[i];
                if (collider->overlapsTightBounds(minX, maxX, minY, maxY)) {
                    matches[matchCount++] = collider;
                }
            }
        }
        // Match dense primary-axis visit order (fatMinX, handle.slot, pointer).
        for (uint8_t i = 1; i < matchCount; ++i) {
            Collider* current = matches[i];
            const float currentX = current->getFatMinX();
            const uint32_t currentSlot = current->getHandle().slot;
            uint8_t j = i;
            while (j > 0) {
                Collider* prev = matches[j - 1];
                const float prevX = prev->getFatMinX();
                const uint32_t prevSlot = prev->getHandle().slot;
                const bool prevAfter =
                    prevX > currentX ||
                    (prevX == currentX &&
                     (prevSlot > currentSlot ||
                      (prevSlot == currentSlot && std::less<const Collider*>{}(current, prev))));
                if (!prevAfter) {
                    break;
                }
                matches[j] = prev;
                --j;
            }
            matches[j] = current;
        }
        for (uint8_t i = 0; i < matchCount; ++i) {
            Collider* c = matches[i];
            visitor(c, c->getTightMinX(), c->getTightMaxX(), c->getTightMinY(), c->getTightMaxY());
        }
    }

    const GridCellKey& getCellKey() const noexcept {
        return key;
    }

    static MediumOverlapMasks computeMediumOverlapMasksScalar(const MediumCellSoA& soa,
                                                              uint8_t count, uint8_t i) noexcept;
    static MediumOverlapMasks computeMediumOverlapMasks(const MediumCellSoA& soa, uint8_t count,
                                                        uint8_t i) noexcept;

   private:
    union StoragePtr {
        MediumCell* medium;
        AABB* dense;
    };

    static constexpr uint8_t pairBit(uint8_t i, uint8_t j) noexcept {
        constexpr uint8_t bitIndex[4][4] = {
            {0, 0, 1, 2},
            {0, 0, 3, 4},
            {0, 0, 0, 5},
            {0, 0, 0, 0},
        };
        return static_cast<uint8_t>(1u << bitIndex[i][j]);
    }

    void releaseStorage() noexcept;
    void releaseDenseStorage() noexcept;

    void resetKey(GridCellKey newKey) noexcept {
        releaseDenseStorage();
        key = newKey;
    }

#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    void flushMediumOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                               std::vector<PairDelta>& deltaSink,
                               MediumCell*& mediumCellTransfer);

#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    void flushSmallOverflow(const std::array<Collider*, SMALL_CAPACITY>& survivors,
                            uint8_t survivorCount, GridCellPendingOps& ops,
                            AABB::BatchScratch& batchScratch, std::vector<PairDelta>& deltaSink,
                            MediumCell*& mediumCellTransfer);

    void flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                                std::vector<PairDelta>& deltaSink,
                                MediumCell*& mediumCellTransfer);

    std::array<Collider*, SMALL_CAPACITY> smallMembers{};
    StoragePtr storage{nullptr};
    Grid* owner;
    GridCellKey key;
    uint32_t pendingOpIndex;
    uint8_t smallCount;
    uint8_t smallOverlapMask;
    bool queuedForEmpty;
    StorageMode storageMode;
};

static_assert(sizeof(GridCell) == 64, "GridCell must stay 64 bytes");
