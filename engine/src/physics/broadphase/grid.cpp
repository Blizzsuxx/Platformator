#include "physics/broadphase/grid.h"

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/inputvalidation.h"
#include "core/membership.h"
#include "physics/physicsmanager.h"
#include "physics/physicstaskcontext.h"

bool Grid::rangeFitsCellCache(const GridCellRange& range) noexcept {
    if (!range.getIsValid()) {
        return false;
    }
    const int64_t width = static_cast<int64_t>(range.maxX) - static_cast<int64_t>(range.minX) + 1;
    const int64_t height = static_cast<int64_t>(range.maxY) - static_cast<int64_t>(range.minY) + 1;
    constexpr int64_t maxCells = Collider::MAX_CACHED_GRID_CELLS;
    return width <= maxCells && height <= maxCells && width * height <= maxCells;
}

Grid::Grid(PhysicsManager* owner) : owner(owner) {}

float Grid::validateSceneColliders(const std::vector<Collider*>& colliders) {
    const float size = initialCellSize(colliders);
    for (auto* collider : colliders) {
        assert(collider->getLifecycle() == ObjectLifecycle::Staged);
        collider->syncFromCache(size);
    }
    return size;
}

void Grid::initializeCellSize(float size) noexcept {
    assert(!cellSize && cells.empty());
    cellSize = size;
}

float Grid::initialCellSize(std::span<Collider* const> colliders) {
    if (colliders.size() < 32) {
        return GRID_CELL_SIZE;
    }
    constexpr size_t maxSamples = 512;
    std::array<float, maxSamples> extents;
    const size_t sampleCount = std::min(colliders.size(), maxSamples);
    const size_t intervals = sampleCount - 1;
    const size_t stride = (colliders.size() - 1) / intervals;
    const size_t remainder = (colliders.size() - 1) % intervals;
    PLATFORMATOR_WORK_ADD(gridSizingSampleVisits, sampleCount);

    for (size_t sample = 0; sample < sampleCount; ++sample) {
        // Spread the samples across the entire collection, including both ends.
        const size_t i = sample * stride + sample * remainder / intervals;
        const Collider* c = colliders[i];
        assert(c->getIsRegisteredInPhysicsManager() ||
               c->getLifecycle() == ObjectLifecycle::Staged);
        extents[sample] = c->computeTightExtent();
        platformator_detail::finite(extents[sample], "collider extent");
    }

    const auto median = extents.begin() + sampleCount / 2;
    std::nth_element(extents.begin(), median, extents.begin() + sampleCount);
    const float target = *median * 7.1f;
    platformator_detail::finite(target, "grid cell size");
    return std::max(13.0f, std::ceil(target));
}

void Grid::updateDirtyCells() {
    if (cellsWithOperations.empty()) {
        return;
    }

    struct ClearDirtyCells {
        std::vector<GridCell*>& cells;

        ~ClearDirtyCells() noexcept {
            cells.clear();
        }
    } clearDirtyCells{cellsWithOperations};

    pairDeltasPending = true;
    // Scratch storage may retain slots from a larger batch.
    auto pending = std::span{scratch.cellPendingOps}.first(cellsWithOperations.size());
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    const size_t dirtyCount = cellsWithOperations.size();
    if (scratch.cellDiagSnapshots.size() < dirtyCount) {
        scratch.cellDiagSnapshots.resize(dirtyCount);
    }
    uint64_t syncOps = 0;
    uint64_t removeOps = 0;
    uint64_t addOps = 0;
    for (size_t i = 0; i < dirtyCount; ++i) {
        const auto& ops = pending[i];
        const uint64_t cellSync = ops.collidersToSync.size();
        const uint64_t cellRem = ops.collidersToRemove.size();
        const uint64_t cellAdd = ops.collidersToAdd.size();
        syncOps += cellSync;
        removeOps += cellRem;
        addOps += cellAdd;
        scratch.cellDiagSnapshots[i] = {cellSync + cellRem + cellAdd, 0,
                                        cellsWithOperations[i]->isDense()};
    }
    PLATFORMATOR_GRID_DIAG_ADD(DirtyCells, dirtyCount);
    PLATFORMATOR_GRID_DIAG_ADD(CellSyncOps, syncOps);
    PLATFORMATOR_GRID_DIAG_ADD(CellRemoveOps, removeOps);
    PLATFORMATOR_GRID_DIAG_ADD(CellAddOps, addOps);
#endif
    const size_t dirtyCellCount = cellsWithOperations.size();
    size_t preallocatedCount = 0;
    if (activeMediumCellCount != 0 && scratch.mediumCellTransfer.size() < dirtyCellCount) {
        scratch.mediumCellTransfer.resize(dirtyCellCount, nullptr);
    }
    for (uint32_t idx : scratch.mediumCheckIndices) {
        GridCell* cell = cellsWithOperations[idx];
        const size_t total =
            static_cast<size_t>(cell->smallCount) + pending[idx].collidersToAdd.size();
        const size_t rem = pending[idx].collidersToRemove.size();
        if (cell->isSmall() && total > GridCell::SMALL_CAPACITY + rem &&
            total <= MediumCell::CAPACITY + rem) {
            if (scratch.mediumCellTransfer.size() < dirtyCellCount) {
                scratch.mediumCellTransfer.resize(dirtyCellCount, nullptr);
            }
            scratch.mediumCellTransfer[idx] = createMediumCell();
            ++preallocatedCount;
        }
    }
    const bool hasMediumWork = activeMediumCellCount != 0 || preallocatedCount != 0;
    struct ReleaseMediumTransfers {
        Grid& grid;
        std::vector<MediumCell*>& transfers;
        std::vector<uint32_t>& checkIndices;
        size_t count;
        bool active;

        ~ReleaseMediumTransfers() noexcept {
            if (active) {
                for (size_t i = 0; i < count; ++i) {
                    if (transfers[i] != nullptr) {
                        grid.destroyMediumCell(transfers[i]);
                        transfers[i] = nullptr;
                    }
                }
            }
            checkIndices.clear();
        }
    } releaseMediumTransfers{*this, scratch.mediumCellTransfer, scratch.mediumCheckIndices,
                             dirtyCellCount, hasMediumWork};

    {
        PLATFORMATOR_GRID_DIAG_SCOPE(CellsNs);
        if (PhysicsManager::hasParallelPhysicsWorkers() &&
            GridCellPendingOps::hasParallelWork(pending)) {
            if (hasMediumWork) {
                tbb::parallel_for(size_t(0), dirtyCellCount, [&](size_t i) {
                    auto& deltaSink = getLocalPairDeltaSink();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    cellsWithOperations[i]->flushPendingOperations(
                        pending[i], scratch.batchAddScratch.local(), deltaSink,
                        scratch.mediumCellTransfer[i]);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                });
            } else {
                tbb::parallel_for(size_t(0), dirtyCellCount, [&](size_t i) {
                    auto& deltaSink = getLocalPairDeltaSink();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    MediumCell* nullTransfer = nullptr;
                    cellsWithOperations[i]->flushPendingOperations(
                        pending[i], scratch.batchAddScratch.local(), deltaSink, nullTransfer);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                });
            }
        } else {
            auto& batchScratch = scratch.batchAddScratch.local();
            auto& deltaSink = getLocalPairDeltaSink();
            if (hasMediumWork) {
                for (size_t i = 0; i < dirtyCellCount; ++i) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    cellsWithOperations[i]->flushPendingOperations(
                        pending[i], batchScratch, deltaSink, scratch.mediumCellTransfer[i]);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                }
            } else {
                for (size_t i = 0; i < dirtyCellCount; ++i) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    MediumCell* nullTransfer = nullptr;
                    cellsWithOperations[i]->flushPendingOperations(pending[i], batchScratch,
                                                                   deltaSink, nullTransfer);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                }
            }
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    // Touched-cell representation, final occupancy, pending-op attribution, and delta origins
    // before empty-cell reclamation.
    uint64_t occ0 = 0, occ1To4 = 0, occ5To8 = 0, occ9Plus = 0;
    uint64_t occ9To12 = 0, occ13To16 = 0, occ17To24 = 0, occ25To32 = 0, occ33Plus = 0;
    uint64_t ops0 = 0, ops1To4 = 0, ops5To8 = 0, ops9To12 = 0, ops13To16 = 0, ops17To24 = 0,
             ops25To32 = 0, ops33Plus = 0;
    uint64_t cellsSmall = 0, cellsAlreadyDense = 0, cellsPromoted = 0, cellsDenseLe4 = 0;
    uint64_t deltasSmall = 0, deltasDense = 0, deltasPromo = 0;
    for (size_t i = 0; i < dirtyCount; ++i) {
        const GridCell* cell = cellsWithOperations[i];
        const auto& snap = scratch.cellDiagSnapshots[i];
        const size_t occupancy = cell->getColliderCount();
        const bool isDenseNow = cell->isDense();
        if (!isDenseNow) {
            ++cellsSmall;
            deltasSmall += snap.emittedDeltas;
        } else if (snap.wasDense) {
            ++cellsAlreadyDense;
            deltasDense += snap.emittedDeltas;
        } else {
            ++cellsPromoted;
            deltasPromo += snap.emittedDeltas;
        }
        if (isDenseNow && occupancy <= 4) {
            ++cellsDenseLe4;
        }
        if (occupancy == 0) {
            ++occ0;
            ops0 += snap.pendingOps;
        } else if (occupancy <= 4) {
            ++occ1To4;
            ops1To4 += snap.pendingOps;
        } else if (occupancy <= 8) {
            ++occ5To8;
            ops5To8 += snap.pendingOps;
        } else {
            ++occ9Plus;
            if (occupancy <= 12) {
                ++occ9To12;
                ops9To12 += snap.pendingOps;
            } else if (occupancy <= 16) {
                ++occ13To16;
                ops13To16 += snap.pendingOps;
            } else if (occupancy <= 24) {
                ++occ17To24;
                ops17To24 += snap.pendingOps;
            } else if (occupancy <= 32) {
                ++occ25To32;
                ops25To32 += snap.pendingOps;
            } else {
                ++occ33Plus;
                ops33Plus += snap.pendingOps;
            }
        }
    }
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc0, occ0);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc1To4, occ1To4);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc5To8, occ5To8);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc9Plus, occ9Plus);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsSmall, cellsSmall);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsAlreadyDense, cellsAlreadyDense);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsPromoted, cellsPromoted);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsDenseLe4, cellsDenseLe4);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc9To12, occ9To12);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc13To16, occ13To16);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc17To24, occ17To24);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc25To32, occ25To32);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedCellsOcc33Plus, occ33Plus);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc0, ops0);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc1To4, ops1To4);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc5To8, ops5To8);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc9To12, ops9To12);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc13To16, ops13To16);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc17To24, ops17To24);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc25To32, ops25To32);
    PLATFORMATOR_GRID_DIAG_ADD(TouchedOpsOcc33Plus, ops33Plus);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaOriginSmall, deltasSmall);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaOriginDense, deltasDense);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaOriginPromotion, deltasPromo);
#endif
}

GridCellPendingOps& Grid::ensureCellPendingOps(GridCell& cell) {
    if (cell.pendingOpIndex == GridCell::INVALID_OP_INDEX) {
        const uint32_t index = static_cast<uint32_t>(cellsWithOperations.size());
        cell.pendingOpIndex = index;
        cellsWithOperations.push_back(&cell);
        if (scratch.cellPendingOps.size() <= index) {
            scratch.cellPendingOps.resize(index + 1);
        }
    }
    return scratch.cellPendingOps[cell.pendingOpIndex];
}

struct Grid::CellCache {
    explicit CellCache(const GridCellRange& range) : enabled(rangeFitsCellCache(range)) {}

    void add(GridCell& cell) noexcept {
        if (enabled) {
            cells[count++] = &cell;
        }
    }

    GridCell* cells[Collider::MAX_CACHED_GRID_CELLS];
    uint8_t count = 0;
    const bool enabled;
};

void Grid::publishColliderRange(Collider* collider, const GridCellRange& range,
                                const CellCache& cache) noexcept {
    std::copy_n(cache.cells, cache.count, collider->cachedCells);
    collider->cachedCellCount = cache.count;
    collider->gridCellRange = range;
    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
    collider->dirty &= ~Collider::Filter;
    expandActiveCellBounds(range);
}

void Grid::queueColliderCellAdd(Collider* collider, const GridCellKey& key, CellCache& cache) {
    auto& cell = cells.getOrCreate(key, this);
    auto& ops = ensureCellPendingOps(cell);
    ops.collidersToAdd.push_back(collider);
    if (cell.isSmall() && static_cast<size_t>(cell.smallCount) + ops.collidersToAdd.size() ==
                              GridCell::SMALL_CAPACITY + 1) {
        scratch.mediumCheckIndices.push_back(static_cast<uint32_t>(cell.pendingOpIndex));
    }
    cache.add(cell);
}

void Grid::addColliderToCells(Collider* collider, const GridCellRange& range) {
    CellCache cache(range);
    range.forEachCell([&](const GridCellKey& key) { queueColliderCellAdd(collider, key, cache); });
    publishColliderRange(collider, range, cache);
}

void Grid::removeColliderFromCells(Collider* collider) {
    const GridCellRange& range = collider->getGridCellRange();

    PLATFORMATOR_LOG("Removing collider %s from grid cells in range (%d, %d) to (%d, %d)\n",
                     collider->getGameObject()->getName().c_str(), range.minX, range.minY,
                     range.maxX, range.maxY);

    forEachCurrentCell(collider, range, [&](GridCell& cell) {
        queueForEmptyCheck(&cell);
        ensureCellPendingOps(cell).collidersToRemove.push_back(collider);
    });
    collider->cachedCellCount = 0;

    collider->invalidateFatBounds();
    collider->setIsRegisteredInGrid(false);
}

void Grid::expandActiveCellBounds(const GridCellRange& range) noexcept {
    activeCellBounds.minX = std::min(activeCellBounds.minX, range.minX);
    activeCellBounds.maxX = std::max(activeCellBounds.maxX, range.maxX);
    activeCellBounds.minY = std::min(activeCellBounds.minY, range.minY);
    activeCellBounds.maxY = std::max(activeCellBounds.maxY, range.maxY);
}

void Grid::recomputeActiveCellBounds() noexcept {
    activeCellBounds = GridCellRange{};
    cells.forEach([this](const GridCellKey& key, const GridCell&) {
        activeCellBounds.minX = std::min(activeCellBounds.minX, key.x);
        activeCellBounds.maxX = std::max(activeCellBounds.maxX, key.x);
        activeCellBounds.minY = std::min(activeCellBounds.minY, key.y);
        activeCellBounds.maxY = std::max(activeCellBounds.maxY, key.y);
    });
}

void Grid::recordGeometryChanges(ColliderPair* pair, uint8_t changedEndpoints) noexcept {
    // A second edit can affect an existing contact even if the pair is already queued.
    if (pair->getCollision()) {
        pair->geometryChangedMask |= changedEndpoints;
    }
}

template <typename Overlaps>
bool Grid::shouldQueueForNarrowPhase(const ColliderPair* pair, Overlaps&& overlaps) noexcept {
    return !pair->getIsQueuedForNarrowPhase() && (pair->getCollision() || overlaps());
}

void Grid::queuePairIfNeeded(ColliderPair* pair) {
    const auto overlaps = [pair] {
        return pair->getObjectA()->overlapsTightBounds(*pair->getObjectB());
    };
    if (shouldQueueForNarrowPhase(pair, overlaps)) {
        indexedAdd(pendingNarrowPhasePairs, pair, &ColliderPair::narrowPhaseQueueIndex);
    }
}

std::span<ColliderPair* const> Grid::adjacentPairs(const Collider* collider) const noexcept {
    if (collider == nullptr) {
        return {};
    }
    return collider->adjacentPairs;
}

void Grid::clearPendingNarrowPhasePairs() {
    // Workers consumed their own indices. Their fixed pointer batch lives through
    // the serial reduction.
    pendingNarrowPhasePairs.clear();
}

void Grid::recordPairDelta(Collider* colliderA, Collider* colliderB, int delta) {
    if (delta == 0) {
        return;
    }

    activePairDeltaCollector.record(colliderA, colliderB, delta);
    pairDeltasPending = true;
}

void Grid::applyPairWitnessDelta(Collider* colliderA, Collider* colliderB, int delta) {
    if (delta == 0) {
        return;
    }

    if (delta > 0) {
        ColliderPair* pair = candidateCollisions.findOrEmplace(colliderA, colliderB);
        const bool firstWitness = pair->getWitnessCount() == 0;
        pair->addToWitnessCount(delta);
        if (firstWitness) {
            PLATFORMATOR_GRID_DIAG_ADD(CandidatePairsAdded, 1);
            registerCandidatePair(pair);
        } else {
            PLATFORMATOR_GRID_DIAG_ADD(CandidatePairsWitnessChanged, 1);
        }
        return;
    }

    if (const auto found = candidateCollisions.findSlot(colliderA, colliderB)) {
        ColliderPair* pair = found.pair;
        pair->addToWitnessCount(delta);
        if (pair->getWitnessCount() <= 0) {
            PLATFORMATOR_GRID_DIAG_ADD(CandidatePairsRemoved, 1);
            unregisterCandidatePair(pair);
            candidateCollisions.eraseSlot(found.slot);
        } else {
            PLATFORMATOR_GRID_DIAG_ADD(CandidatePairsWitnessChanged, 1);
        }
    }
}

void Grid::registerCandidatePair(ColliderPair* pair) {
    for (Collider* endpoint : {pair->getObjectA(), pair->getObjectB()}) {
        auto& adjacency = endpoint->adjacentPairs;
        adjacency.push_back(pair);
        pair->setAdjacencyIndex(endpoint, adjacency.size() - 1);
    }

    queuePairIfNeeded(pair);
}

void Grid::unregisterCandidatePair(ColliderPair* pair) {
    indexedRemove(pendingNarrowPhasePairs, pair, &ColliderPair::narrowPhaseQueueIndex);
    for (Collider* endpoint : {pair->getObjectA(), pair->getObjectB()}) {
        auto& adjacency = endpoint->adjacentPairs;
        if (pair->getAdjacencyIndex(endpoint) < adjacency.size()) {
            swapRemoveIndexed(
                adjacency, pair,
                [endpoint](const ColliderPair* entry) {
                    return entry->getAdjacencyIndex(endpoint);
                },
                [endpoint](ColliderPair* entry, size_t index) {
                    entry->setAdjacencyIndex(endpoint, index);
                });
        }
    }

    if (owner) {
        owner->onCandidatePairRemoved(pair);
    }
}

void Grid::mergePairWitnessDeltas() {
    auto& deltas = scratch.pairDeltas;
    deltas.clear();
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceGatherNs);
        for (auto& local : activePairDeltaCollector.localPairDeltas) {
            deltas.insert(deltas.end(), local.begin(), local.end());
            local.clear();
        }
    }

    // Combine all cell changes first so a pair moving between cells survives the transfer.
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceSortNs);
        std::sort(deltas.begin(), deltas.end());
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t rawPos = 0, rawNeg = 0, rawAbsSum = 0;
    uint64_t uniquePairs = 0, groupsZero = 0, groupsPos = 0, groupsNeg = 0, netAbsSum = 0;
#endif
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceApplyNs);
        constexpr size_t PREFETCH_DIST = 8;
        for (size_t i = 0; i < deltas.size();) {
            if (i + PREFETCH_DIST < deltas.size()) {
                const auto& ahead = deltas[i + PREFETCH_DIST];
                candidateCollisions.prefetch(ahead.colliderA, ahead.colliderB);
            }
            const auto& first = deltas[i];
            int sum = 0;
            do {
                const int d = deltas[i++].delta;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                if (d > 0) {
                    ++rawPos;
                    rawAbsSum += static_cast<uint64_t>(d);
                } else if (d < 0) {
                    ++rawNeg;
                    rawAbsSum += static_cast<uint64_t>(-d);
                }
#endif
                sum += d;
            } while (i < deltas.size() && deltas[i].colliderA == first.colliderA &&
                     deltas[i].colliderB == first.colliderB);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            ++uniquePairs;
            if (sum == 0) {
                ++groupsZero;
            } else if (sum > 0) {
                ++groupsPos;
                netAbsSum += static_cast<uint64_t>(sum);
            } else {
                ++groupsNeg;
                netAbsSum += static_cast<uint64_t>(-sum);
            }
#endif
            applyPairWitnessDelta(first.colliderA, first.colliderB, sum);
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawPos, rawPos);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawNeg, rawNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawTotal, rawPos + rawNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawAbsSum, rawAbsSum);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaUniquePairs, uniquePairs);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsZero, groupsZero);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsPos, groupsPos);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsNeg, groupsNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaNetAbsSum, netAbsSum);
#endif
    pairDeltasPending = false;
}

bool Grid::containsCellPair(Collider* colliderA, Collider* colliderB) const {
    bool found = false;
    cells.forEach([&](const GridCellKey&, const GridCell& cell) {
        found = found || cell.containsOverlappingPair(colliderA, colliderB);
    });
    return found;
}

void Grid::syncCollider(Collider* collider, const GridCellRange& newRange) {
    if (collider->dirty & Collider::Filter) {
        rebuildColliderMembership(collider, newRange);
    } else if (collider->getGridCellRange() == newRange) {
        updateColliderInCurrentCells(collider);
    } else {
        migrateColliderBetweenCells(collider, newRange);
    }
}

void Grid::updateColliderInCurrentCells(Collider* collider) {
    forEachCurrentCell(collider, collider->getGridCellRange(), [&](GridCell& cell) {
        ensureCellPendingOps(cell).collidersToSync.push_back(collider);
    });
    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
}

void Grid::rebuildColliderMembership(Collider* collider, const GridCellRange& newRange) {
    // A filter change requires a fresh pair check even in cells the collider kept.
    forEachCurrentCell(collider, collider->getGridCellRange(), [&](GridCell& cell) {
        if (!newRange.contains(cell.getCellKey())) {
            queueForEmptyCheck(&cell);
        }
        ensureCellPendingOps(cell).collidersToRemove.push_back(collider);
    });
    addColliderToCells(collider, newRange);
}

void Grid::migrateColliderBetweenCells(Collider* collider, const GridCellRange& newRange) {
    const auto oldRange = collider->getGridCellRange();
    CellCache cache(newRange);
    forEachCurrentCell(collider, oldRange, [&](GridCell& cell) {
        if (newRange.contains(cell.getCellKey())) {
            ensureCellPendingOps(cell).collidersToSync.push_back(collider);
            cache.add(cell);
        } else {
            queueForEmptyCheck(&cell);
            ensureCellPendingOps(cell).collidersToRemove.push_back(collider);
        }
    });
    newRange.forEachDifference(
        oldRange, [&](const GridCellKey& key) { queueColliderCellAdd(collider, key, cache); });
    publishColliderRange(collider, newRange, cache);
}

void Grid::queueForEmptyCheck(GridCell* cell) {
    if (cell->queuedForEmpty) {
        return;
    }

    potentiallyEmptyCells.push_back(cell);
    cell->queuedForEmpty = true;
}

void Grid::stageColliderRemovals() {
    for (Collider* collider : pendingRetiredColliders) {
        if (!collider->getIsRegisteredInPhysicsManager() && collider->getIsRegisteredInGrid()) {
            removeColliderFromCells(collider);
        }
    }
    pendingRetiredColliders.clear();
}

// ============================================================================
// Grid Update Pipeline
// ============================================================================

void Grid::prepareGeometryRange(size_t start, size_t end, float activeCellSize) {
    const auto changes = colliderChanges.immediate();
    for (size_t i = start; i < end; ++i) {
        const Collider* collider = changes[i];
        assert(collider->getIsRegisteredInPhysicsManager());
        if (collider->needsGeometryUpdate()) {
            collider->prepareSyncFromCache(activeCellSize, scratch.geometry[i],
                                           scratch.structuralGeometry[i]);
        }
    }
}

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
void Grid::publishGeometryRange(size_t start, size_t end,
                                std::vector<StructuralWorkItem>& structuralOut,
                                GeometryDiagCounts& diagOut) {
    uint64_t localAdditions = 0;
    uint64_t localFatBoundReplacements = 0;
#else
void Grid::publishGeometryRange(size_t start, size_t end,
                                std::vector<StructuralWorkItem>& structuralOut) {
#endif
    structuralOut.clear();
    const auto changes = colliderChanges.immediate();
    for (size_t i = start; i < end; ++i) {
        Collider* collider = changes[i];
        const bool registered = collider->getIsRegisteredInGrid();
        const bool needsGeo = collider->needsGeometryUpdate();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        bool replacedFatBounds = false;
#endif
        if (needsGeo) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            replacedFatBounds = scratch.geometry[i].replaceFatBounds;
#endif
            collider->publishGeometry(scratch.geometry[i], scratch.structuralGeometry[i]);
        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        if (!registered) {
            ++localAdditions;
        } else if (replacedFatBounds) {
            ++localFatBoundReplacements;
        }
#endif
        if (!registered || collider->isBroadPhaseSyncNeeded()) {
            structuralOut.push_back({collider, scratch.structuralGeometry[i].range});
        } else if (collider->dirty & Collider::Filter) {
            structuralOut.push_back({collider, collider->getGridCellRange()});
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    diagOut = {localAdditions, localFatBoundReplacements};
#endif
}

size_t Grid::updateColliderGeometry() {
    const auto changes = colliderChanges.immediate();
    const size_t opCount = changes.size();
    if (opCount == 0) {
        return 0;
    }

    const bool runParallel = opCount >= GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD &&
                             PhysicsManager::hasParallelPhysicsWorkers();
    const size_t chunkCount = runParallel ? platformator_detail::balancedChunkCount(opCount) : 1;
    auto& chunks = scratch.structuralWorkChunks;
    if (chunks.size() < chunkCount) {
        chunks.resize(chunkCount);
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    if (scratch.geometryDiagChunks.size() < chunkCount) {
        scratch.geometryDiagChunks.resize(chunkCount);
    }
#endif
    if (scratch.geometry.size() < opCount) {
        scratch.geometry.resize(opCount);
    }
    if (scratch.structuralGeometry.size() < opCount) {
        scratch.structuralGeometry.resize(opCount);
    }

    const auto forEachChunk = [&](auto process) {
        if (!runParallel) {
            process(0, 0, opCount);
            return;
        }
        tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunk) {
            const auto [start, end] =
                platformator_detail::balancedChunkRange(chunk, opCount, chunkCount);
            process(chunk, start, end);
        });
    };

    // An invalid range must leave every raycast on the previous published geometry.
    const float activeCellSize = cellSize ? *cellSize : initialCellSize(changes);
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(PrepareNs);
        forEachChunk([&](size_t, size_t start, size_t end) {
            prepareGeometryRange(start, end, activeCellSize);
        });
    }
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(PublishNs);
        forEachChunk([&](size_t chunk, size_t start, size_t end) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            publishGeometryRange(start, end, chunks[chunk], scratch.geometryDiagChunks[chunk]);
#else
            publishGeometryRange(start, end, chunks[chunk]);
#endif
        });
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t additions = 0;
    uint64_t fatBoundReplacements = 0;
    for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
        additions += scratch.geometryDiagChunks[chunk].additions;
        fatBoundReplacements += scratch.geometryDiagChunks[chunk].fatBoundReplacements;
    }
    PLATFORMATOR_GRID_DIAG_ADD(Additions, additions);
    PLATFORMATOR_GRID_DIAG_ADD(FatBoundReplacements, fatBoundReplacements);
#endif
    cellSize = activeCellSize;
    return chunkCount;
}

void Grid::applyStructuralChanges(size_t prepChunkCount) {
    for (size_t c = 0; c < prepChunkCount; ++c) {
        for (const StructuralWorkItem& item : scratch.structuralWorkChunks[c]) {
            Collider* collider = item.collider;
            assert(collider->getIsRegisteredInPhysicsManager());
            if (!collider->getIsRegisteredInGrid()) {
                const auto& range = item.nextRange;
                PLATFORMATOR_LOG("Adding collider %s to grid cells in range (%d, %d) to (%d, %d)\n",
                                 collider->getGameObject()->getName().c_str(), range.minX,
                                 range.minY, range.maxX, range.maxY);
                addColliderToCells(collider, range);
                collider->setIsRegisteredInGrid(true);
            } else {
                assert(collider->isBroadPhaseSyncNeeded() || (collider->dirty & Collider::Filter));
                syncCollider(collider, item.nextRange);
            }
        }
    }
}

bool Grid::isBoundaryCell(const GridCellKey& key) const noexcept {
    return key.x <= activeCellBounds.minX || key.x >= activeCellBounds.maxX ||
           key.y <= activeCellBounds.minY || key.y >= activeCellBounds.maxY;
}

void Grid::reclaimEmptyCells() {
    bool boundsNeedRebuild = false;
    for (auto* cell : potentiallyEmptyCells) {
        cell->queuedForEmpty = false;
        if (!cell->isEmpty()) {
            continue;
        }

        const GridCellKey key = cell->getCellKey();
        if (!cells.eraseAndMaybeRecycle(key, MAX_RECYCLED_GRID_CELLS)) {
            continue;
        }
        if (isBoundaryCell(key)) {
            boundsNeedRebuild = true;
        }
    }
    potentiallyEmptyCells.clear();
    // Publish final bounds here for both movement and retirement so concurrent rays only read.
    if (boundsNeedRebuild) {
        recomputeActiveCellBounds();
    }
}

void Grid::queueNarrowPhasePairsSerial() {
    for (Collider* collider : colliderChanges.immediate()) {
        assert(collider->getIsRegisteredInPhysicsManager());
        if ((collider->dirty & Collider::Geometry) != 0) {
            for (ColliderPair* pair : adjacentPairs(collider)) {
                recordGeometryChanges(pair, pair->endpointBit(collider));
                queuePairIfNeeded(pair);
            }
        }
        ColliderChangeQueue::markConsumed(collider);
    }
}

void Grid::collectNarrowPhasePairs(size_t chunkCount) {
    if (scratch.pairQueueChunks.size() < chunkCount) {
        scratch.pairQueueChunks.resize(chunkCount);
    }

    const auto changes = colliderChanges.immediate();
    // The earliest eligible queued endpoint owns each pair.
    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
        auto& local = scratch.pairQueueChunks[chunkIdx];
        local.clear();
        const auto [start, end] =
            platformator_detail::balancedChunkRange(chunkIdx, changes.size(), chunkCount);
        for (size_t idx = start; idx < end; ++idx) {
            Collider* collider = changes[idx];
            assert(collider->getIsRegisteredInPhysicsManager());
            if ((collider->dirty & Collider::Geometry) == 0 || collider->adjacentPairs.empty()) {
                continue;
            }
            const auto& adj = collider->adjacentPairs;
            const size_t adjCount = adj.size();
            const float cMinX = collider->getTightMinX();
            const float cMaxX = collider->getTightMaxX();
            const float cMinY = collider->getTightMinY();
            const float cMaxY = collider->getTightMaxY();
            for (size_t j = 0; j < adjCount; ++j) {
                ColliderPair* pair = adj[j];
                const Collider* other =
                    pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
                const bool otherChanged =
                    (other->dirty & Collider::Geometry) != 0 && colliderChanges.isImmediate(other);
                if (otherChanged && other->gridQueueIndex < collider->gridQueueIndex) {
                    continue;
                }
                const auto overlaps = [&] {
                    return other->overlapsTightBounds(cMinX, cMaxX, cMinY, cMaxY);
                };
                const uint8_t changedEndpoints =
                    otherChanged ? ColliderPair::ENDPOINT_BIT_A | ColliderPair::ENDPOINT_BIT_B
                                 : pair->endpointBit(collider);
                recordGeometryChanges(pair, changedEndpoints);
                if (shouldQueueForNarrowPhase(pair, overlaps)) {
                    local.push_back(pair);
                }
            }
        }
    });
}

void Grid::publishNarrowPhasePairs(size_t chunkCount) {
    const auto changes = colliderChanges.immediate();
    // Prefix offsets publish the collected ranges in exact serial order.
    scratch.pairQueueOffsets.resize(chunkCount);
    size_t writeOffset = pendingNarrowPhasePairs.size();
    for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx) {
        scratch.pairQueueOffsets[chunkIdx] = writeOffset;
        writeOffset += scratch.pairQueueChunks[chunkIdx].size();
    }
    const bool hasWrites = writeOffset > pendingNarrowPhasePairs.size();
    if (hasWrites) {
        pendingNarrowPhasePairs.resize(writeOffset);
    }

    // All workers have finished reading collider indices before this pass clears
    // them.
    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
        if (hasWrites) {
            const auto& local = scratch.pairQueueChunks[chunkIdx];
            const size_t localCount = local.size();
            size_t outIdx = scratch.pairQueueOffsets[chunkIdx];
            for (size_t j = 0; j < localCount; ++j) {
                ColliderPair* pair = local[j];
                pair->setNarrowPhaseQueueIndex(outIdx);
                pendingNarrowPhasePairs[outIdx] = pair;
                ++outIdx;
            }
        }
        const auto [start, end] =
            platformator_detail::balancedChunkRange(chunkIdx, changes.size(), chunkCount);
        for (size_t idx = start; idx < end; ++idx) {
            Collider* collider = changes[idx];
            ColliderChangeQueue::markConsumed(collider);
        }
    });
}

void Grid::commitCellChanges() {
    updateDirtyCells();
    if (pairDeltasPending) {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceNs);
        mergePairWitnessDeltas();
    }
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReclaimNs);
        reclaimEmptyCells();
    }
}

void Grid::queuePairsForNarrowPhase() {
    const size_t opCount = colliderChanges.immediate().size();
    if (opCount == 0) {
        return;
    }

    if (candidateCollisions.empty()) {
        PLATFORMATOR_GRID_DIAG_ADD(PairQueueEmptyEntries, opCount);
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueEmptyNs);
            for (Collider* collider : colliderChanges.immediate()) {
                assert(collider->getIsRegisteredInPhysicsManager());
                ColliderChangeQueue::markConsumed(collider);
            }
        }
        return;
    }

    if (opCount >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD &&
        PhysicsManager::hasParallelPhysicsWorkers()) {
        PLATFORMATOR_GRID_DIAG_ADD(PairQueueParallelEntries, opCount);
        constexpr size_t operationsPerChunk = 128;
        const size_t chunkCount =
            platformator_detail::balancedChunkCount(opCount, operationsPerChunk);
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueParallelCollectNs);
            collectNarrowPhasePairs(chunkCount);
        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        const size_t pendingBefore = pendingNarrowPhasePairs.size();
#endif
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueParallelPublishNs);
            publishNarrowPhasePairs(chunkCount);
        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        PLATFORMATOR_GRID_DIAG_ADD(PairQueueParallelAppendedPairs,
                                   pendingNarrowPhasePairs.size() - pendingBefore);
#endif
    } else {
        PLATFORMATOR_GRID_DIAG_ADD(PairQueueSerialEntries, opCount);
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueSerialNs);
            queueNarrowPhasePairsSerial();
        }
    }
}

void Grid::applyPendingChanges() {
    colliderChanges.releaseDeferred();
    applyImmediateChanges();
}

void Grid::applyImmediateChanges() {
    if (colliderChanges.immediate().empty() && pendingRetiredColliders.empty() &&
        cellsWithOperations.empty() && potentiallyEmptyCells.empty() && !pairDeltasPending) {
        return;
    }

    const size_t prepChunkCount = updateColliderGeometry();
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(StructureNs);
        stageColliderRemovals();
        applyStructuralChanges(prepChunkCount);
    }
    commitCellChanges();
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueNs);
        queuePairsForNarrowPhase();
    }
    colliderChanges.finishImmediate();
}

void Grid::resetColliderState(Collider* collider) noexcept {
    collider->setIsRegisteredInGrid(false);
    collider->invalidateFatBounds();
    collider->dirty = 0;
    collider->cachedCellCount = 0;
    collider->adjacentPairs.clear();
}

void Grid::clearAll() {
    colliderChanges.clear();
    for (Collider* collider : pendingRetiredColliders) {
        resetColliderState(collider);
    }
    if (owner != nullptr) {
        for (Collider* collider : owner->getColliders()) {
            resetColliderState(collider);
        }
    } else {
        cells.forEach([](const GridCellKey&, GridCell& cell) {
            cell.forEachRegisteredCollider(&Grid::resetColliderState);
        });
        candidateCollisions.forEach([](const ColliderPair& pair) {
            pair.getObjectA()->adjacentPairs.clear();
            pair.getObjectB()->adjacentPairs.clear();
        });
    }
    cells.clear();
    mediumCellPool.clear();
    activeMediumCellCount = 0;
    candidateCollisions.clear();
    pendingNarrowPhasePairs.clear();
    potentiallyEmptyCells.clear();
    cellsWithOperations.clear();
    pendingRetiredColliders.clear();
    scratch.clear();
    for (auto& local : activePairDeltaCollector.localPairDeltas) {
        local.clear();
    }
    activeCellBounds = GridCellRange{};
    pairDeltasPending = false;
    cellSize.reset();
}

void Grid::queueAddCollider(Collider* collider) {
    colliderChanges.enqueue(collider);
    collider->dirty |= Collider::Geometry;
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedAddCount, 1);
}

bool Grid::ColliderChangeQueue::enqueue(Collider* collider) {
    return indexedAdd(entries, collider, &Collider::gridQueueIndex);
}

void Grid::ColliderChangeQueue::clear() {
    for (auto* collider : entries) {
        Grid::resetColliderState(collider);
        collider->gridQueueIndex = Collider::INVALID_INDEX;
    }
    entries.clear();
    deferredCount = 0;
}

void Grid::ColliderChangeQueue::cancel(Collider* collider) {
    // Move a deferred entry to the boundary before swap-removal. The last entry
    // may be an idle addition and must stay in the immediate part of the queue.
    const auto index = collider->gridQueueIndex;
    if (index < deferredCount) {
        auto* lastDeferred = entries[--deferredCount];
        std::swap(entries[index], entries[deferredCount]);
        std::swap(collider->gridQueueIndex, lastDeferred->gridQueueIndex);
    }
    indexedRemove(entries, collider, &Collider::gridQueueIndex);
}

void Grid::queueRemoveCollider(Collider* collider) {
    colliderChanges.cancel(collider);
    if (collider->getIsRegisteredInGrid()) {
        collider->dirty &= Collider::Filter;
        pendingRetiredColliders.push_back(collider);
    } else {
        collider->dirty = 0;
    }
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedRemoveCount, 1);
}

#if PLATFORMATOR_ENABLE_BENCHMARKS
bool Grid::queueSyncColliderUnrecorded(Collider* collider) {
    return colliderChanges.enqueue(collider);
}
#endif

void Grid::queueSyncCollider(Collider* collider) {
    if (colliderChanges.enqueue(collider)) {
        PLATFORMATOR_BENCH_ADD_COUNTER(QueuedSyncCount, 1);
    }
}
