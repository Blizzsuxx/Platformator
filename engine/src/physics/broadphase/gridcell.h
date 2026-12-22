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
    static constexpr uint8_t SMALL_CAPACITY = 4;

    GridCell(GridCellKey key, Grid* owner);
    ~GridCell();
    GridCell(const GridCell&) = delete;
    GridCell& operator=(const GridCell&) = delete;
    GridCell(GridCell&&) = delete;
    GridCell& operator=(GridCell&&) = delete;

    bool isDense() const noexcept {
        return denseAabb != nullptr;
    }

    bool isEmpty() const noexcept {
        return denseAabb ? denseAabb->getIsEmpty() : smallCount == 0;
    }

    size_t getColliderCount() const noexcept {
        return denseAabb ? denseAabb->getBindingCount() : static_cast<size_t>(smallCount);
    }

    template <typename Fn>
    void forEachRegisteredCollider(Fn&& fn) const {
        if (denseAabb) {
            denseAabb->forEachRegisteredCollider(std::forward<Fn>(fn));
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
        if (denseAabb) {
            denseAabb->forEachOverlappingAABB(minX, maxX, minY, maxY,
                                              std::forward<Visitor>(visitor));
            return;
        }
        std::array<Collider*, SMALL_CAPACITY> matches{};
        uint8_t matchCount = 0;
        for (uint8_t i = 0; i < smallCount; ++i) {
            Collider* collider = smallMembers[i];
            if (collider->overlapsTightBounds(minX, maxX, minY, maxY)) {
                matches[matchCount++] = collider;
            }
        }
        // Match dense primary-axis visit order (fatMinX, handle.slot, pointer) for <= 4 entries.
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

   private:
    static constexpr uint8_t pairBit(uint8_t i, uint8_t j) noexcept {
        constexpr uint8_t bitIndex[4][4] = {
            {0, 0, 1, 2},
            {0, 0, 3, 4},
            {0, 0, 0, 5},
            {0, 0, 0, 0},
        };
        return static_cast<uint8_t>(1u << bitIndex[i][j]);
    }

    void releaseDenseStorage() noexcept {
        assert(isEmpty() && pendingOpIndex == INVALID_OP_INDEX && !queuedForEmpty);
        denseAabb.reset();
        smallMembers.fill(nullptr);
        smallCount = 0;
        smallOverlapMask = 0;
    }

    void resetKey(GridCellKey newKey) noexcept {
        releaseDenseStorage();
        key = newKey;
    }

    void flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                                std::vector<PairDelta>& deltaSink);

    std::array<Collider*, SMALL_CAPACITY> smallMembers{};
    std::unique_ptr<AABB> denseAabb;
    Grid* owner;
    GridCellKey key;
    uint32_t pendingOpIndex;
    uint8_t smallCount;
    uint8_t smallOverlapMask;
    bool queuedForEmpty;
};
