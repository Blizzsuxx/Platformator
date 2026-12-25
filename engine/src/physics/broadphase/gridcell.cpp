#include "physics/broadphase/gridcell.h"

#include <bit>

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/broadphase/grid.h"
#include "physics/physicssolver_simd.h"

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

#if PLATFORMATOR_HAS_RUNTIME_AVX2
#if defined(__GNUC__) || defined(__clang__)
#define PLATFORMATOR_MEDIUM_AVX2_ENTRY __attribute__((target("avx2")))
#elif defined(_MSC_VER)
#define PLATFORMATOR_MEDIUM_AVX2_ENTRY __declspec(noinline)
#else
#define PLATFORMATOR_MEDIUM_AVX2_ENTRY
#endif

PLATFORMATOR_MEDIUM_AVX2_ENTRY MediumOverlapMasks computeMediumOverlapMasksAVX2(
    const MediumCellSoA& soa,
                                                                         uint8_t count,
                                                                         uint8_t i) noexcept {
    const __m256 bMinX = _mm256_broadcast_ss(&soa.minX[i]);
    const __m256 bMaxX = _mm256_broadcast_ss(&soa.maxX[i]);
    const __m256 bMinY = _mm256_broadcast_ss(&soa.minY[i]);
    const __m256 bMaxY = _mm256_broadcast_ss(&soa.maxY[i]);

    const __m256i zero = _mm256_setzero_si256();
    const __m256i bGroup = _mm256_set1_epi64x(static_cast<long long>(soa.group[i]));
    const __m256i bMask = _mm256_set1_epi64x(static_cast<long long>(soa.mask[i]));

    uint32_t fatMask = 0;
    uint32_t eligibleMask = 0;
    for (uint8_t base = 0; base < count; base = static_cast<uint8_t>(base + 8)) {
        const __m256 vMinX = _mm256_load_ps(&soa.minX[base]);
        const __m256 vMaxX = _mm256_load_ps(&soa.maxX[base]);
        const __m256 vMinY = _mm256_load_ps(&soa.minY[base]);
        const __m256 vMaxY = _mm256_load_ps(&soa.maxY[base]);

        const __m256 cmp1 = _mm256_cmp_ps(bMinX, vMaxX, _CMP_LE_OQ);
        const __m256 cmp2 = _mm256_cmp_ps(bMaxX, vMinX, _CMP_GE_OQ);
        const __m256 cmp3 = _mm256_cmp_ps(bMinY, vMaxY, _CMP_LE_OQ);
        const __m256 cmp4 = _mm256_cmp_ps(bMaxY, vMinY, _CMP_GE_OQ);
        const __m256 fatOverlap =
            _mm256_and_ps(_mm256_and_ps(cmp1, cmp2), _mm256_and_ps(cmp3, cmp4));
        const uint32_t blockFat = static_cast<uint32_t>(_mm256_movemask_ps(fatOverlap));

        const __m256i vGroupLo =
            _mm256_load_si256(reinterpret_cast<const __m256i*>(&soa.group[base]));
        const __m256i vMaskLo =
            _mm256_load_si256(reinterpret_cast<const __m256i*>(&soa.mask[base]));
        const __m256i eqZeroLo = _mm256_or_si256(
            _mm256_cmpeq_epi64(_mm256_and_si256(bGroup, vMaskLo), zero),
            _mm256_cmpeq_epi64(_mm256_and_si256(vGroupLo, bMask), zero));
        const uint32_t eligLo =
            (~static_cast<uint32_t>(_mm256_movemask_pd(_mm256_castsi256_pd(eqZeroLo)))) & 0xFu;

        const __m256i vGroupHi =
            _mm256_load_si256(reinterpret_cast<const __m256i*>(&soa.group[base + 4]));
        const __m256i vMaskHi =
            _mm256_load_si256(reinterpret_cast<const __m256i*>(&soa.mask[base + 4]));
        const __m256i eqZeroHi = _mm256_or_si256(
            _mm256_cmpeq_epi64(_mm256_and_si256(bGroup, vMaskHi), zero),
            _mm256_cmpeq_epi64(_mm256_and_si256(vGroupHi, bMask), zero));
        const uint32_t eligHi =
            (~static_cast<uint32_t>(_mm256_movemask_pd(_mm256_castsi256_pd(eqZeroHi)))) & 0xFu;

        const uint32_t blockEligible = eligLo | (eligHi << 4);
        fatMask |= (blockFat << base);
        eligibleMask |= (blockEligible << base);
    }

    const uint32_t validMask =
        ((count == MediumCell::CAPACITY) ? 0xFFFFFFFFu : ((uint32_t{1} << count) - 1u)) &
        ~(uint32_t{1} << i);
    return {fatMask & validMask, eligibleMask & validMask};
}
#endif
}  // namespace

MediumOverlapMasks GridCell::computeMediumOverlapMasksScalar(const MediumCellSoA& soa,
                                                             uint8_t count, uint8_t i) noexcept {
    const float iMinX = soa.minX[i];
    const float iMaxX = soa.maxX[i];
    const float iMinY = soa.minY[i];
    const float iMaxY = soa.maxY[i];
    const uint64_t iGroup = soa.group[i];
    const uint64_t iMask = soa.mask[i];

    uint32_t fatMask = 0;
    uint32_t eligibleMask = 0;
    for (uint8_t j = 0; j < count; ++j) {
        if (j == i) {
            continue;
        }
        const uint32_t bit = uint32_t{1} << j;
        if (iMinX <= soa.maxX[j] && iMaxX >= soa.minX[j] && iMinY <= soa.maxY[j] &&
            iMaxY >= soa.minY[j]) {
            fatMask |= bit;
        }
        if ((iGroup & soa.mask[j]) != 0 && (soa.group[j] & iMask) != 0) {
            eligibleMask |= bit;
        }
    }
    return {fatMask, eligibleMask};
}

MediumOverlapMasks GridCell::computeMediumOverlapMasks(const MediumCellSoA& soa, uint8_t count,
                                                       uint8_t i) noexcept {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    if (platformator_solver_simd::cpuSupportsAVX2()) {
        return computeMediumOverlapMasksAVX2(soa, count, i);
    }
#endif
    return computeMediumOverlapMasksScalar(soa, count, i);
}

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
      storage{nullptr},
      owner(owner),
      key(key),
      pendingOpIndex(INVALID_OP_INDEX),
      smallCount(0),
      smallOverlapMask(0),
      queuedForEmpty(false),
      storageMode(StorageMode::Small) {}

GridCell::~GridCell() {
    releaseStorage();
}

void GridCell::releaseStorage() noexcept {
    if (storageMode == StorageMode::Dense) {
        delete storage.dense;
        storage.dense = nullptr;
    } else if (storageMode == StorageMode::Medium) {
        assert(owner != nullptr);
        owner->destroyMediumCell(storage.medium);
        storage.medium = nullptr;
    }
    storageMode = StorageMode::Small;
    smallMembers.fill(nullptr);
    smallCount = 0;
    smallOverlapMask = 0;
}

void GridCell::releaseDenseStorage() noexcept {
    assert(isEmpty() && pendingOpIndex == INVALID_OP_INDEX && !queuedForEmpty);
    assert(!isMedium());
    releaseStorage();
}

bool GridCell::containsOverlappingPair(Collider* colliderA, Collider* colliderB) const noexcept {
    if (storageMode == StorageMode::Dense) {
        return storage.dense->containsOverlappingPair(colliderA, colliderB);
    }
    if (storageMode == StorageMode::Medium) {
        const MediumCell& mc = *storage.medium;
        uint8_t idxA = MEDIUM_CAPACITY;
        uint8_t idxB = MEDIUM_CAPACITY;
        for (uint8_t i = 0; i < mc.count; ++i) {
            if (mc.members[i] == colliderA) {
                idxA = i;
            } else if (mc.members[i] == colliderB) {
                idxB = i;
            }
        }
        return idxA < mc.count && idxB < mc.count &&
               (mc.overlapMask[idxA] & (uint32_t{1} << idxB)) != 0;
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

void GridCell::flushMediumOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                                     std::vector<PairDelta>& deltaSink,
                                     MediumCell*& mediumCellTransfer) {
    assert(storageMode == StorageMode::Medium && storage.medium != nullptr);
    MediumCell& mc = *storage.medium;

    // 1. Process removals via swap-remove, emitting -1 for removed overlaps and maintaining
    //    both row and column bits of the symmetric overlapMask.
    for (Collider* toRemove : ops.collidersToRemove) {
        for (uint8_t idx = 0; idx < mc.count; ++idx) {
            if (mc.members[idx] != toRemove) {
                continue;
            }
            const uint32_t idxBit = uint32_t{1} << idx;
            uint32_t partners = mc.overlapMask[idx];
            while (partners != 0) {
                const uint32_t p = static_cast<uint32_t>(std::countr_zero(partners));
                partners &= partners - 1;
                mc.overlapMask[p] &= ~idxBit;
                if (owner != nullptr) {
                    PairDeltaCollector::recordTo(deltaSink, mc.members[idx], mc.members[p], -1);
                }
            }
            mc.overlapMask[idx] = 0;

            const uint8_t last = static_cast<uint8_t>(mc.count - 1);
            if (idx != last) {
                mc.members[idx] = mc.members[last];
                const uint32_t lastMask = mc.overlapMask[last];
                mc.overlapMask[idx] = lastMask;
                const uint32_t lastBit = uint32_t{1} << last;
                uint32_t movedPartners = lastMask;
                while (movedPartners != 0) {
                    const uint32_t p = static_cast<uint32_t>(std::countr_zero(movedPartners));
                    movedPartners &= movedPartners - 1;
                    mc.overlapMask[p] = (mc.overlapMask[p] & ~lastBit) | idxBit;
                }
            }
            mc.members[last] = nullptr;
            mc.overlapMask[last] = 0;
            mc.count = last;
            break;
        }
    }

    // 2. Check whether deduplicated additions overflow MEDIUM_CAPACITY (Medium -> Dense).
    bool promoteToDense = false;
    if (static_cast<size_t>(mc.count) + ops.collidersToAdd.size() > MEDIUM_CAPACITY) {
        std::array<Collider*, MEDIUM_CAPACITY> preview{};
        uint8_t previewCount = mc.count;
        for (uint8_t i = 0; i < mc.count; ++i) {
            preview[i] = mc.members[i];
        }
        for (Collider* toAdd : ops.collidersToAdd) {
            bool exists = false;
            for (uint8_t i = 0; i < previewCount; ++i) {
                if (preview[i] == toAdd) {
                    exists = true;
                    break;
                }
            }
            if (exists) {
                continue;
            }
            if (previewCount < MEDIUM_CAPACITY) {
                preview[previewCount++] = toAdd;
            } else {
                promoteToDense = true;
                break;
            }
        }
    }

    if (promoteToDense) {
        using PairKey = platformator_detail::CanonicalColliderPairKey;
        std::vector<Collider*> survivors;
        survivors.reserve(mc.count);
        for (uint8_t i = 0; i < mc.count; ++i) {
            survivors.push_back(mc.members[i]);
        }

        std::vector<PairKey> oldPairs;
        for (uint8_t i = 0; i < mc.count; ++i) {
            uint32_t upper = (i + 1 < MEDIUM_CAPACITY)
                                 ? (mc.overlapMask[i] & (~uint32_t{0} << (i + 1)))
                                 : 0u;
            while (upper != 0) {
                const uint32_t j = static_cast<uint32_t>(std::countr_zero(upper));
                upper &= upper - 1;
                oldPairs.emplace_back(mc.members[i], mc.members[j]);
            }
        }

        auto promoted = std::make_unique<AABB>(owner);
        if (owner != nullptr) {
            for (const PairKey& pair : oldPairs) {
                PairDeltaCollector::recordTo(deltaSink, pair.a, pair.b, -1);
            }
        }
        PLATFORMATOR_WORK_ADD(gridCellPromotions, 1);
        PLATFORMATOR_WORK_ADD(gridDenseCellAllocations, 1);

        // Hand the retired MediumCell back through the per-cell transfer slot for serial recycling.
        assert(mediumCellTransfer == nullptr);
        mediumCellTransfer = storage.medium;
        storage.dense = promoted.release();
        storageMode = StorageMode::Dense;
        storage.dense->promoteFromSmall(survivors, ops.collidersToSync,
                                        std::span<const PairKey>(oldPairs), ops.collidersToAdd,
                                        batchScratch, deltaSink);
        return;
    }

    // 3. Append unique additions and build freshMask / syncedMask.
    uint32_t freshMask = 0;
    for (Collider* toAdd : ops.collidersToAdd) {
        bool exists = false;
        for (uint8_t i = 0; i < mc.count; ++i) {
            if (mc.members[i] == toAdd) {
                exists = true;
                break;
            }
        }
        if (exists) {
            continue;
        }
        const uint8_t newIdx = mc.count++;
        mc.members[newIdx] = toAdd;
        mc.overlapMask[newIdx] = 0;
        freshMask |= (uint32_t{1} << newIdx);
    }

    if (mc.count == 0) {
        assert(mediumCellTransfer == nullptr);
        mediumCellTransfer = storage.medium;
        storage.medium = nullptr;
        storageMode = StorageMode::Small;
        smallMembers.fill(nullptr);
        smallCount = 0;
        smallOverlapMask = 0;
        return;
    }

    if (mc.count < 2) {
        return;
    }

    uint32_t syncedMask = 0;
    for (Collider* toSync : ops.collidersToSync) {
        for (uint8_t i = 0; i < mc.count; ++i) {
            if (mc.members[i] == toSync) {
                const uint32_t bit = uint32_t{1} << i;
                if ((freshMask & bit) == 0) {
                    syncedMask |= bit;
                }
                break;
            }
        }
    }

    const uint32_t dirtyMask = freshMask | syncedMask;
    if (dirtyMask == 0) {
        return;
    }

    // 4. Gather stack-local 32-element aligned SoA bounds & 64-bit collision filters once per cell.
    MediumCellSoA soa{};
    for (uint8_t i = 0; i < mc.count; ++i) {
        const Collider* c = mc.members[i];
        soa.minX[i] = c->getFatMinX();
        soa.maxX[i] = c->getFatMaxX();
        soa.minY[i] = c->getFatMinY();
        soa.maxY[i] = c->getFatMaxY();
        soa.group[i] = c->getCollisionGroup();
        soa.mask[i] = c->getCollisionMask();
    }

    // 5. Evaluate dirty members once per pair using AVX2 (or scalar fallback) and emit net deltas.
    uint32_t processedMask = 0;
    uint32_t remaining = dirtyMask;
    while (remaining != 0) {
        const uint8_t i = static_cast<uint8_t>(std::countr_zero(remaining));
        remaining &= remaining - 1;
        const uint32_t iBit = uint32_t{1} << i;

        const MediumOverlapMasks masks = computeMediumOverlapMasks(soa, mc.count, i);
        const uint32_t oldMask = mc.overlapMask[i];
        // Match Dense/Small deferred-filter semantics: untouched surviving overlaps on synced
        // endpoints keep overlapping based on fat bounds without re-reading deferred filters.
        const uint32_t preserveMask = oldMask & ~freshMask;
        const uint32_t newMask = masks.fatMask & (masks.eligibleMask | preserveMask);

        const uint32_t compareMask = ~processedMask;
        uint32_t removed = (oldMask & ~newMask) & compareMask;
        uint32_t added = (newMask & ~oldMask) & compareMask;

        while (removed != 0) {
            const uint32_t j = static_cast<uint32_t>(std::countr_zero(removed));
            removed &= removed - 1;
            mc.overlapMask[j] &= ~iBit;
            if (owner != nullptr) {
                PairDeltaCollector::recordTo(deltaSink, mc.members[i], mc.members[j], -1);
            }
        }
        while (added != 0) {
            const uint32_t j = static_cast<uint32_t>(std::countr_zero(added));
            added &= added - 1;
            mc.overlapMask[j] |= iBit;
            if (owner != nullptr) {
                PairDeltaCollector::recordTo(deltaSink, mc.members[i], mc.members[j], 1);
            }
        }

        mc.overlapMask[i] = (oldMask & processedMask) | (newMask & compareMask);
        processedMask |= iBit;
    }
}

void GridCell::flushSmallOverflow(const std::array<Collider*, SMALL_CAPACITY>& survivors,
                                  uint8_t survivorCount, GridCellPendingOps& ops,
                                  AABB::BatchScratch& batchScratch,
                                  std::vector<PairDelta>& deltaSink,
                                  MediumCell*& mediumCellTransfer) {
    std::array<Collider*, MEDIUM_CAPACITY> nextMembers{};
    uint8_t nextCount = survivorCount;
    for (uint8_t i = 0; i < survivorCount; ++i) {
        nextMembers[i] = survivors[i];
    }
    bool promoteToDense = false;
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
        if (nextCount < MEDIUM_CAPACITY) {
            nextMembers[nextCount++] = toAdd;
        } else {
            promoteToDense = true;
            break;
        }
    }

    // Small -> Medium transition (5..32 members): unpack original Small state into the
    // pre-allocated MediumCell and delegate to flushMediumOperations for exact removals/adds/syncs.
    if (!promoteToDense) {
        assert(nextCount > SMALL_CAPACITY);
        assert(mediumCellTransfer != nullptr);
        MediumCell* mc = mediumCellTransfer;
        mediumCellTransfer = nullptr;
        mc->reset();
        mc->count = smallCount;
        for (uint8_t i = 0; i < smallCount; ++i) {
            mc->members[i] = smallMembers[i];
        }
        for (uint8_t i = 0; i < smallCount; ++i) {
            for (uint8_t j = static_cast<uint8_t>(i + 1); j < smallCount; ++j) {
                if ((smallOverlapMask & pairBit(i, j)) != 0) {
                    mc->overlapMask[i] |= (uint32_t{1} << j);
                    mc->overlapMask[j] |= (uint32_t{1} << i);
                }
            }
        }
        smallMembers.fill(nullptr);
        smallCount = 0;
        smallOverlapMask = 0;
        storage.medium = mc;
        storageMode = StorageMode::Medium;
        flushMediumOperations(ops, batchScratch, deltaSink, mediumCellTransfer);
        return;
    }

    // Small -> Dense direct promotion (> 32 members in one flush).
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

    std::vector<Collider*> survivorVec(survivors.begin(), survivors.begin() + survivorCount);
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
    storage.dense = promoted.release();
    storageMode = StorageMode::Dense;
    storage.dense->promoteFromSmall(survivorVec, ops.collidersToSync,
                                    std::span<const PairKey>(oldPairs.data(), oldPairCount),
                                    ops.collidersToAdd, batchScratch, deltaSink);
}

void GridCell::flushPendingOperations(GridCellPendingOps& ops, AABB::BatchScratch& batchScratch,
                                      std::vector<PairDelta>& deltaSink,
                                      MediumCell*& mediumCellTransfer) {
    struct FinishFlush {
        GridCell& cell;
        GridCellPendingOps& ops;

        ~FinishFlush() noexcept {
            if (cell.storageMode == StorageMode::Dense) {
                cell.storage.dense->endDeltaBatch();
            }
            ops.clear();
            cell.pendingOpIndex = INVALID_OP_INDEX;
        }
    } finishFlush{*this, ops};

    if (storageMode == StorageMode::Dense) {
        storage.dense->beginDeltaBatch();
        if (!ops.collidersToRemove.empty()) {
            storage.dense->removeBatch(ops.collidersToRemove);
        }
        // Bindings follow Grid membership until deferred removal.
        for (Collider* collider : ops.collidersToSync) {
            storage.dense->repair(collider);
        }
        if (!ops.collidersToAdd.empty()) {
            storage.dense->addBatch(ops.collidersToAdd, &batchScratch);
        }
        return;
    }

    if (storageMode == StorageMode::Medium) {
        flushMediumOperations(ops, batchScratch, deltaSink, mediumCellTransfer);
        return;
    }

    // Small path: determine surviving members and deduplicated additions before mutating slots.
    std::array<Collider*, SMALL_CAPACITY> survivors{};
    uint8_t survivorCount = 0;
    for (uint8_t i = 0; i < smallCount; ++i) {
        if (!containsCollider(ops.collidersToRemove, smallMembers[i])) {
            survivors[survivorCount++] = smallMembers[i];
        }
    }

    std::array<Collider*, SMALL_CAPACITY> nextMembers{};
    uint8_t nextCount = survivorCount;
    for (uint8_t i = 0; i < survivorCount; ++i) {
        nextMembers[i] = survivors[i];
    }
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
            flushSmallOverflow(survivors, survivorCount, ops, batchScratch, deltaSink,
                               mediumCellTransfer);
            return;
        }
    }

    // Decode previous overlap witnesses against the OLD slot order before mutating membership.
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

    // Small -> Small path (<= 4 members): match dense AABB semantics without reading deferred
    // masks/bounds on untouched surviving pairs.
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
