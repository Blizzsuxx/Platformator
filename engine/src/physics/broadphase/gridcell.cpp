#include "physics/broadphase/gridcell.h"

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/broadphase/grid.h"

namespace {
bool smallPairOverlaps(const Collider& a, const Collider& b) noexcept {
    return a.overlapsFatBounds(b) && (a.getCollisionGroup() & b.getCollisionMask()) != 0 &&
           (b.getCollisionGroup() & a.getCollisionMask()) != 0;
}

bool containsPairKey(const std::array<platformator_detail::CanonicalColliderPairKey, 6>& pairs,
                     uint8_t count, const platformator_detail::CanonicalColliderPairKey& key) noexcept {
    for (uint8_t i = 0; i < count; ++i) {
        if (pairs[i] == key) {
            return true;
        }
    }
    return false;
}
bool containsCollider(const std::vector<Collider*>& list, const Collider* target) noexcept {
    for (const Collider* entry : list) {
        if (entry == target) {
            return true;
        }
    }
    return false;
}
}  // namespace

bool GridCellPendingOps::hasParallelWork(std::span<const GridCellPendingOps> cells) noexcept {
    if (cells.size() < GRID_CELL_FLUSH_MIN_CELLS) {
        return false;
    }
    size_t operations = 0;
    for (const auto& cell : cells) {
        operations += cell.collidersToAdd.size() + cell.collidersToRemove.size() +
                      cell.collidersToSync.size();
        if (operations >= GRID_CELL_FLUSH_MIN_OPERATIONS) {
            return true;
        }
    }
    return false;
}

GridCell::GridCell(GridCellKey key, Grid* owner)
    : smallMembers{},
      denseAabb(),
      owner(owner),
      key(key),
      pendingOpIndex(INVALID_OP_INDEX),
      smallCount(0),
      smallOverlapMask(0),
      queuedForEmpty(false) {}

GridCell::~GridCell() = default;

bool GridCell::containsOverlappingPair(Collider* colliderA, Collider* colliderB) const noexcept {
    if (denseAabb) {
        return denseAabb->containsOverlappingPair(colliderA, colliderB);
    }
    const platformator_detail::CanonicalColliderPairKey target(colliderA, colliderB);
    for (uint8_t i = 0; i < smallCount; ++i) {
        for (uint8_t j = static_cast<uint8_t>(i + 1); j < smallCount; ++j) {
            if ((smallOverlapMask & pairBit(i, j)) != 0 &&
                platformator_detail::CanonicalColliderPairKey(smallMembers[i], smallMembers[j]) ==
                    target) {
                return true;
            }
        }
    }
    return false;
}

void GridCell::flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                                      std::vector<PairDelta>& deltaSink) {
    struct FinishFlush {
        GridCell& cell;
        GridCellPendingOps& ops;

        ~FinishFlush() noexcept {
            if (cell.denseAabb) {
                cell.denseAabb->endDeltaBatch();
            }
            ops.clear();
            cell.pendingOpIndex = INVALID_OP_INDEX;
        }
    } finishFlush{*this, ops};

    if (denseAabb) {
        denseAabb->beginDeltaBatch();
        if (!ops.collidersToRemove.empty()) {
            denseAabb->removeBatch(ops.collidersToRemove);
        }
        // Bindings follow Grid membership until deferred removal.
        for (Collider* collider : ops.collidersToSync) {
            denseAabb->repair(collider);
        }
        if (!ops.collidersToAdd.empty()) {
            denseAabb->addBatch(ops.collidersToAdd, &batchScratch);
        }
        return;
    }

    // 1. Decode previous overlap witnesses against the OLD slot order before mutating membership.
    using PairKey = platformator_detail::CanonicalColliderPairKey;
    std::array<PairKey, 6> oldPairs{};
    uint8_t oldPairCount = 0;
    for (uint8_t i = 0; i < smallCount; ++i) {
        for (uint8_t j = static_cast<uint8_t>(i + 1); j < smallCount; ++j) {
            if ((smallOverlapMask & pairBit(i, j)) != 0) {
                oldPairs[oldPairCount++] = PairKey(smallMembers[i], smallMembers[j]);
            }
        }
    }

    // 2. Apply unique removals. Surviving sync members are already live pointers.
    for (Collider* toRemove : ops.collidersToRemove) {
        for (uint8_t i = 0; i < smallCount; ++i) {
            if (smallMembers[i] == toRemove) {
                smallMembers[i] = smallMembers[--smallCount];
                smallMembers[smallCount] = nullptr;
                break;
            }
        }
    }

    // Deduplicate additions against survivors and decide promotion without overflowing inline slots.
    std::array<Collider*, SMALL_CAPACITY> nextMembers{};
    uint8_t nextCount = smallCount;
    for (uint8_t i = 0; i < smallCount; ++i) {
        nextMembers[i] = smallMembers[i];
    }
    bool promote = false;
    for (Collider* toAdd : ops.collidersToAdd) {
        bool exists = false;
        for (uint8_t i = 0; i < nextCount; ++i) {
            if (nextMembers[i] == toAdd) {
                exists = true;
                break;
            }
        }
        if (exists) {
            continue;
        }
        if (nextCount < SMALL_CAPACITY) {
            nextMembers[nextCount++] = toAdd;
        } else {
            promote = true;
            break;
        }
    }

    // 3. Promotion path: emit -1 for old small witnesses, preserve untouched survivor pairs
    //    without reading deferred filters, and evaluate added/filter-rebuilt members in the
    //    same worker-local deferred reduction sink.
    if (promote) {
        std::vector<Collider*> survivors;
        survivors.reserve(smallCount);
        for (uint8_t i = 0; i < smallCount; ++i) {
            survivors.push_back(smallMembers[i]);
        }
        auto promoted = std::make_unique<AABB>(owner);

        if (owner != nullptr) {
            for (uint8_t p = 0; p < oldPairCount; ++p) {
                PairDeltaCollector::recordTo(deltaSink, oldPairs[p].a, oldPairs[p].b, -1);
            }
        }
        PLATFORMATOR_WORK_ADD(gridCellPromotions, 1);
        PLATFORMATOR_WORK_ADD(gridDenseCellAllocations, 1);

        smallMembers.fill(nullptr);
        smallCount = 0;
        smallOverlapMask = 0;
        denseAabb = std::move(promoted);
        denseAabb->promoteFromSmall(survivors, ops.collidersToSync,
                                    std::span<const PairKey>(oldPairs.data(), oldPairCount),
                                    ops.collidersToAdd, batchScratch, deltaSink);
        return;
    }

    // 4. Small path: match dense AABB semantics without reading deferred masks/bounds on
    //    untouched surviving pairs.
    std::array<bool, SMALL_CAPACITY> isFresh{};
    std::array<bool, SMALL_CAPACITY> isSynced{};
    for (uint8_t i = 0; i < nextCount; ++i) {
        isFresh[i] = containsCollider(ops.collidersToAdd, nextMembers[i]);
        isSynced[i] = !isFresh[i] && containsCollider(ops.collidersToSync, nextMembers[i]);
    }
    std::array<PairKey, 6> newPairs{};
    uint8_t newPairCount = 0;
    uint8_t newMask = 0;
    for (uint8_t i = 0; i < nextCount; ++i) {
        for (uint8_t j = static_cast<uint8_t>(i + 1); j < nextCount; ++j) {
            const PairKey key(nextMembers[i], nextMembers[j]);
            const bool wasPresent = containsPairKey(oldPairs, oldPairCount, key);
            bool overlaps = false;
            if (isFresh[i] || isFresh[j]) {
                overlaps = smallPairOverlaps(*nextMembers[i], *nextMembers[j]);
            } else if (isSynced[i] || isSynced[j]) {
                overlaps = wasPresent ? nextMembers[i]->overlapsFatBounds(*nextMembers[j])
                                      : smallPairOverlaps(*nextMembers[i], *nextMembers[j]);
            } else {
                overlaps = wasPresent;
            }
            if (overlaps) {
                newMask |= pairBit(i, j);
                newPairs[newPairCount++] = key;
            }
        }
    }

    if (owner != nullptr) {
        for (uint8_t p = 0; p < oldPairCount; ++p) {
            if (!containsPairKey(newPairs, newPairCount, oldPairs[p])) {
                PairDeltaCollector::recordTo(deltaSink, oldPairs[p].a, oldPairs[p].b, -1);
            }
        }
        for (uint8_t p = 0; p < newPairCount; ++p) {
            if (!containsPairKey(oldPairs, oldPairCount, newPairs[p])) {
                PairDeltaCollector::recordTo(deltaSink, newPairs[p].a, newPairs[p].b, 1);
            }
        }
    }

    smallMembers.fill(nullptr);
    for (uint8_t i = 0; i < nextCount; ++i) {
        smallMembers[i] = nextMembers[i];
    }
    smallCount = nextCount;
    smallOverlapMask = newMask;
}
