#include "physics/broadphase/grid.h"

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>

#include <algorithm>
#include <bit>
#include <array>
#include <cassert>
#include <cmath>
#include <stdexcept>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/testfailpoints.h"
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
    std::array<size_t, CellMap::SHARD_COUNT + 1> shardOffsets{};
    size_t dirtyCount = 0;
    if (usedParallelStructure) {
        for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
            shardOffsets[s] = dirtyCount;
            dirtyCount += scratch.shardWork[s].dirtyCells.size();
        }
        shardOffsets[CellMap::SHARD_COUNT] = dirtyCount;
    } else {
        dirtyCount = cellsWithOperations.size();
    }

    if (dirtyCount == 0) {
        return;
    }

    struct ClearDirtyCells {
        Grid* grid;

        ~ClearDirtyCells() noexcept {
            if (grid->usedParallelStructure) {
                for (auto& ws : grid->scratch.shardWork) {
                    ws.dirtyCells.clear();
                }
            } else {
                grid->cellsWithOperations.clear();
            }
        }
    } clearDirtyCells{this};

    auto hasParallelCellWork = [&]() noexcept -> bool {
        if (dirtyCount < GRID_CELL_FLUSH_MIN_CELLS) {
            return false;
        }
        if (!usedParallelStructure) {
            return GridCellPendingOps::hasParallelWork(
                std::span{scratch.cellPendingOps}.first(dirtyCount));
        }
        size_t operations = 0;
        for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
            const auto& ws = scratch.shardWork[s];
            const size_t count = ws.dirtyCells.size();
            for (size_t j = 0; j < count; ++j) {
                const auto& ops = ws.pendingOps[j];
                operations += ops.collidersToAdd.size() + ops.collidersToRemove.size() +
                              ops.collidersToSync.size();
                if (operations >= GRID_CELL_FLUSH_MIN_OPERATIONS) {
                    return true;
                }
            }
        }
        return false;
    };

    pairDeltasPending = true;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    if (scratch.cellDiagSnapshots.size() < dirtyCount) {
        scratch.cellDiagSnapshots.resize(dirtyCount);
    }
    uint64_t syncOps = 0;
    uint64_t removeOps = 0;
    uint64_t addOps = 0;
    if (usedParallelStructure) {
        size_t diagIdx = 0;
        for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
            const auto& ws = scratch.shardWork[s];
            const size_t count = ws.dirtyCells.size();
            for (size_t j = 0; j < count; ++j, ++diagIdx) {
                const auto& ops = ws.pendingOps[j];
                const uint64_t cellSync = ops.collidersToSync.size();
                const uint64_t cellRem = ops.collidersToRemove.size();
                const uint64_t cellAdd = ops.collidersToAdd.size();
                syncOps += cellSync;
                removeOps += cellRem;
                addOps += cellAdd;
                scratch.cellDiagSnapshots[diagIdx] = {cellSync + cellRem + cellAdd, 0,
                                                      ws.dirtyCells[j]->isDense()};
            }
        }
    } else {
        for (size_t i = 0; i < dirtyCount; ++i) {
            const auto& ops = scratch.cellPendingOps[i];
            const uint64_t cellSync = ops.collidersToSync.size();
            const uint64_t cellRem = ops.collidersToRemove.size();
            const uint64_t cellAdd = ops.collidersToAdd.size();
            syncOps += cellSync;
            removeOps += cellRem;
            addOps += cellAdd;
            scratch.cellDiagSnapshots[i] = {cellSync + cellRem + cellAdd, 0,
                                            cellsWithOperations[i]->isDense()};
        }
    }
    PLATFORMATOR_GRID_DIAG_ADD(DirtyCells, dirtyCount);
    PLATFORMATOR_GRID_DIAG_ADD(CellSyncOps, syncOps);
    PLATFORMATOR_GRID_DIAG_ADD(CellRemoveOps, removeOps);
    PLATFORMATOR_GRID_DIAG_ADD(CellAddOps, addOps);
#endif
    const bool hadActiveMedium = (activeMediumCellCount != 0);
    size_t preallocatedCount = 0;
    if (usedParallelStructure) {
        if (hadActiveMedium) {
            for (auto& ws : scratch.shardWork) {
                const size_t count = ws.dirtyCells.size();
                if (count != 0 && ws.mediumCellTransfer.size() < count) {
                    ws.mediumCellTransfer.resize(count, nullptr);
                }
            }
        }
        for (auto& ws : scratch.shardWork) {
            const size_t count = ws.dirtyCells.size();
            for (uint32_t idx : ws.mediumCheckIndices) {
                GridCell* cell = ws.dirtyCells[idx];
                const size_t total =
                    static_cast<size_t>(cell->smallCount) + ws.pendingOps[idx].collidersToAdd.size();
                const size_t rem = ws.pendingOps[idx].collidersToRemove.size();
                if (cell->isSmall() && total > GridCell::SMALL_CAPACITY + rem &&
                    total <= MediumCell::CAPACITY + rem) {
                    if (ws.mediumCellTransfer.size() < count) {
                        ws.mediumCellTransfer.resize(count, nullptr);
                    }
                    ws.mediumCellTransfer[idx] = createMediumCell();
                    ++preallocatedCount;
                    PLATFORMATOR_TEST_FAILPOINT(GridMediumPreallocParallel);
                }
            }
        }
        if (preallocatedCount != 0 && !hadActiveMedium) {
            // Ensure every non-empty shard transfer vector covers dirtyCells if a parallel flush
            // indexes into it; on pre-existing medium cells this was already done above.
            for (auto& ws : scratch.shardWork) {
                const size_t count = ws.dirtyCells.size();
                if (count != 0 && ws.mediumCellTransfer.size() < count) {
                    ws.mediumCellTransfer.resize(count, nullptr);
                }
            }
        }
    } else {
        if (hadActiveMedium && scratch.mediumCellTransfer.size() < dirtyCount) {
            scratch.mediumCellTransfer.resize(dirtyCount, nullptr);
        }
        for (uint32_t idx : scratch.mediumCheckIndices) {
            GridCell* cell = cellsWithOperations[idx];
            const size_t total =
                static_cast<size_t>(cell->smallCount) + scratch.cellPendingOps[idx].collidersToAdd.size();
            const size_t rem = scratch.cellPendingOps[idx].collidersToRemove.size();
            if (cell->isSmall() && total > GridCell::SMALL_CAPACITY + rem &&
                total <= MediumCell::CAPACITY + rem) {
                if (scratch.mediumCellTransfer.size() < dirtyCount) {
                    scratch.mediumCellTransfer.resize(dirtyCount, nullptr);
                }
                scratch.mediumCellTransfer[idx] = createMediumCell();
                ++preallocatedCount;
                PLATFORMATOR_TEST_FAILPOINT(GridMediumPreallocSerial);
            }
        }
    }
    const bool hasMediumWork = hadActiveMedium || preallocatedCount != 0;
    struct ReleaseMediumTransfers {
        Grid& grid;
        size_t serialDirtyCount;
        bool parallel;
        bool active;

        ~ReleaseMediumTransfers() noexcept {
            if (parallel) {
                for (auto& ws : grid.scratch.shardWork) {
                    if (active) {
                        const size_t count = ws.dirtyCells.size();
                        if (ws.mediumCellTransfer.size() >= count) {
                            for (size_t i = 0; i < count; ++i) {
                                if (ws.mediumCellTransfer[i] != nullptr) {
                                    grid.destroyMediumCell(ws.mediumCellTransfer[i]);
                                    ws.mediumCellTransfer[i] = nullptr;
                                }
                            }
                        }
                    }
                    ws.mediumCheckIndices.clear();
                }
            } else {
                if (active) {
                    for (size_t i = 0; i < serialDirtyCount; ++i) {
                        if (grid.scratch.mediumCellTransfer[i] != nullptr) {
                            grid.destroyMediumCell(grid.scratch.mediumCellTransfer[i]);
                            grid.scratch.mediumCellTransfer[i] = nullptr;
                        }
                    }
                }
                grid.scratch.mediumCheckIndices.clear();
            }
        }
    } releaseMediumTransfers{*this, dirtyCount, usedParallelStructure, hasMediumWork};

    {
        PLATFORMATOR_GRID_DIAG_SCOPE(CellsNs);
        if (PhysicsManager::hasParallelPhysicsWorkers() && hasParallelCellWork()) {
            if (usedParallelStructure) {
                if (hasMediumWork) {
                    tbb::parallel_for(
                        tbb::blocked_range<size_t>(0, dirtyCount),
                        [&](const tbb::blocked_range<size_t>& range) {
                            auto& batchScratch = scratch.batchAddScratch.local();
                            auto& deltaSink = getLocalPairDeltaSink();
                            size_t i = range.begin();
                            const auto it = std::upper_bound(shardOffsets.begin() + 1,
                                                             shardOffsets.end(), i);
                            size_t shardIdx = static_cast<size_t>(it - shardOffsets.begin() - 1);
                            size_t localIdx = i - shardOffsets[shardIdx];
                            for (; i < range.end(); ++i) {
                                while (localIdx >= scratch.shardWork[shardIdx].dirtyCells.size()) {
                                    ++shardIdx;
                                    localIdx = 0;
                                }
                                auto& ws = scratch.shardWork[shardIdx];
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                const size_t deltasBefore = deltaSink.size();
#endif
                                ws.dirtyCells[localIdx]->flushPendingOperations(
                                    ws.pendingOps[localIdx], batchScratch, deltaSink,
                                    ws.mediumCellTransfer[localIdx]);
                                PLATFORMATOR_TEST_FAILPOINT_IF(
                                    GridCellFlushAfterFlushParallel,
                                    ws.mediumCellTransfer[localIdx] != nullptr);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                scratch.cellDiagSnapshots[i].emittedDeltas =
                                    static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                                ++localIdx;
                            }
                        });
                } else {
                    tbb::parallel_for(
                        tbb::blocked_range<size_t>(0, dirtyCount),
                        [&](const tbb::blocked_range<size_t>& range) {
                            auto& batchScratch = scratch.batchAddScratch.local();
                            auto& deltaSink = getLocalPairDeltaSink();
                            size_t i = range.begin();
                            const auto it = std::upper_bound(shardOffsets.begin() + 1,
                                                             shardOffsets.end(), i);
                            size_t shardIdx = static_cast<size_t>(it - shardOffsets.begin() - 1);
                            size_t localIdx = i - shardOffsets[shardIdx];
                            for (; i < range.end(); ++i) {
                                while (localIdx >= scratch.shardWork[shardIdx].dirtyCells.size()) {
                                    ++shardIdx;
                                    localIdx = 0;
                                }
                                auto& ws = scratch.shardWork[shardIdx];
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                const size_t deltasBefore = deltaSink.size();
#endif
                                MediumCell* nullTransfer = nullptr;
                                ws.dirtyCells[localIdx]->flushPendingOperations(
                                    ws.pendingOps[localIdx], batchScratch, deltaSink, nullTransfer);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                scratch.cellDiagSnapshots[i].emittedDeltas =
                                    static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                                ++localIdx;
                            }
                        });
                }
            } else if (hasMediumWork) {
                tbb::parallel_for(size_t(0), dirtyCount, [&](size_t i) {
                    auto& deltaSink = getLocalPairDeltaSink();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    cellsWithOperations[i]->flushPendingOperations(
                        scratch.cellPendingOps[i], scratch.batchAddScratch.local(), deltaSink,
                        scratch.mediumCellTransfer[i]);
                    PLATFORMATOR_TEST_FAILPOINT_IF(GridCellFlushAfterFlushParallel,
                                                   scratch.mediumCellTransfer[i] != nullptr);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                });
            } else {
                tbb::parallel_for(size_t(0), dirtyCount, [&](size_t i) {
                    auto& deltaSink = getLocalPairDeltaSink();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    MediumCell* nullTransfer = nullptr;
                    cellsWithOperations[i]->flushPendingOperations(
                        scratch.cellPendingOps[i], scratch.batchAddScratch.local(), deltaSink,
                        nullTransfer);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                });
            }
        } else {
            auto& batchScratch = scratch.batchAddScratch.local();
            auto& deltaSink = getLocalPairDeltaSink();
            if (usedParallelStructure) {
                size_t diagIdx = 0;
                if (hasMediumWork) {
                    for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
                        auto& ws = scratch.shardWork[s];
                        const size_t count = ws.dirtyCells.size();
                        for (size_t j = 0; j < count; ++j, ++diagIdx) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            const size_t deltasBefore = deltaSink.size();
#endif
                            ws.dirtyCells[j]->flushPendingOperations(
                                ws.pendingOps[j], batchScratch, deltaSink,
                                ws.mediumCellTransfer[j]);
                            PLATFORMATOR_TEST_FAILPOINT_IF(GridCellFlushAfterFlushSerial,
                                                           ws.mediumCellTransfer[j] != nullptr);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            scratch.cellDiagSnapshots[diagIdx].emittedDeltas =
                                static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                        }
                    }
                } else {
                    for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
                        auto& ws = scratch.shardWork[s];
                        const size_t count = ws.dirtyCells.size();
                        for (size_t j = 0; j < count; ++j, ++diagIdx) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            const size_t deltasBefore = deltaSink.size();
#endif
                            MediumCell* nullTransfer = nullptr;
                            ws.dirtyCells[j]->flushPendingOperations(
                                ws.pendingOps[j], batchScratch, deltaSink, nullTransfer);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            scratch.cellDiagSnapshots[diagIdx].emittedDeltas =
                                static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                        }
                    }
                }
            } else if (hasMediumWork) {
                for (size_t i = 0; i < dirtyCount; ++i) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    cellsWithOperations[i]->flushPendingOperations(
                        scratch.cellPendingOps[i], batchScratch, deltaSink,
                        scratch.mediumCellTransfer[i]);
                    PLATFORMATOR_TEST_FAILPOINT_IF(GridCellFlushAfterFlushSerial,
                                                   scratch.mediumCellTransfer[i] != nullptr);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    scratch.cellDiagSnapshots[i].emittedDeltas =
                        static_cast<uint64_t>(deltaSink.size() - deltasBefore);
#endif
                }
            } else {
                for (size_t i = 0; i < dirtyCount; ++i) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    const size_t deltasBefore = deltaSink.size();
#endif
                    MediumCell* nullTransfer = nullptr;
                    cellsWithOperations[i]->flushPendingOperations(
                        scratch.cellPendingOps[i], batchScratch, deltaSink, nullTransfer);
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
    const auto recordCellDiag = [&](const GridCell* cell, size_t snapIdx) noexcept {
        const auto& snap = scratch.cellDiagSnapshots[snapIdx];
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
    };
    if (usedParallelStructure) {
        size_t diagIdx = 0;
        for (size_t s = 0; s < CellMap::SHARD_COUNT; ++s) {
            const auto& ws = scratch.shardWork[s];
            const size_t count = ws.dirtyCells.size();
            for (size_t j = 0; j < count; ++j, ++diagIdx) {
                recordCellDiag(ws.dirtyCells[j], diagIdx);
            }
        }
    } else {
        for (size_t i = 0; i < dirtyCount; ++i) {
            recordCellDiag(cellsWithOperations[i], i);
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
        if (scratch.cellPendingOps.size() <= index) {
            scratch.cellPendingOps.resize(index + 1);
        }
        PLATFORMATOR_TEST_FAILPOINT(GridEnsureCellPendingOpsBeforeDirtyPush);
        cellsWithOperations.push_back(&cell);
        cell.pendingOpIndex = index;
    }
    return scratch.cellPendingOps[cell.pendingOpIndex];
}

GridCellPendingOps& Grid::ensureShardPendingOps(ShardWorkState& state, GridCell& cell) {
    if (cell.pendingOpIndex == GridCell::INVALID_OP_INDEX) {
        const uint32_t index = static_cast<uint32_t>(state.dirtyCells.size());
        if (state.pendingOps.size() <= index) {
            state.pendingOps.resize(index + 1);
        }
        PLATFORMATOR_TEST_FAILPOINT(GridEnsureShardPendingOpsBeforeDirtyPush);
        state.dirtyCells.push_back(&cell);
        cell.pendingOpIndex = index;
    }
    return state.pendingOps[cell.pendingOpIndex];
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
        size_t totalDeltas = 0;
        for (const auto& local : activePairDeltaCollector.localPairDeltas) {
            totalDeltas += local.size();
        }
        deltas.reserve(totalDeltas);
        for (auto& local : activePairDeltaCollector.localPairDeltas) {
            deltas.insert(deltas.end(), local.begin(), local.end());
            local.clear();
        }
    }

    const bool runParallel = deltas.size() >= GRID_REDUCE_PARALLEL_THRESHOLD &&
                             PhysicsManager::hasParallelPhysicsWorkers();

    // Combine all cell changes first so a pair moving between cells survives the transfer.
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceSortNs);
        if (runParallel) {
            tbb::parallel_sort(deltas.begin(), deltas.end());
        } else {
            std::sort(deltas.begin(), deltas.end());
        }
    }

    if (!runParallel) {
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
        return;
    }

    constexpr size_t REDUCE_PARALLEL_GRAIN = 512;
    const size_t chunkCount =
        platformator_detail::balancedChunkCount(deltas.size(), REDUCE_PARALLEL_GRAIN);
    std::array<size_t, platformator_detail::MAX_BALANCED_CHUNKS + 1> chunkBounds{};
    chunkBounds[0] = 0;
    chunkBounds[chunkCount] = deltas.size();
    for (size_t c = 1; c < chunkCount; ++c) {
        size_t start =
            platformator_detail::balancedChunkRange(c, deltas.size(), chunkCount).first;
        while (start < deltas.size() && deltas[start].colliderA == deltas[start - 1].colliderA &&
               deltas[start].colliderB == deltas[start - 1].colliderB) {
            ++start;
        }
        chunkBounds[c] = start;
    }

    {
        PLATFORMATOR_GRID_DIAG_SCOPE(ReduceApplyNs);
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(ReduceExistingNs);
            tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
                auto& chunk = scratch.reduceChunks[chunkIdx];
                chunk.clear();
                const size_t start = chunkBounds[chunkIdx];
                const size_t end = chunkBounds[chunkIdx + 1];
                if (start >= end) {
                    return;
                }
                constexpr size_t PREFETCH_DIST = 8;
                for (size_t i = start; i < end;) {
                    if (i + PREFETCH_DIST < end) {
                        const auto& ahead = deltas[i + PREFETCH_DIST];
                        candidateCollisions.prefetch(ahead.colliderA, ahead.colliderB);
                    }
                    const auto& first = deltas[i];
                    int sum = 0;
                    do {
                        const int d = deltas[i++].delta;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                        if (d > 0) {
                            ++chunk.rawPos;
                            chunk.rawAbsSum += static_cast<uint64_t>(d);
                        } else if (d < 0) {
                            ++chunk.rawNeg;
                            chunk.rawAbsSum += static_cast<uint64_t>(-d);
                        }
#endif
                        sum += d;
                    } while (i < end && deltas[i].colliderA == first.colliderA &&
                             deltas[i].colliderB == first.colliderB);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    ++chunk.uniquePairs;
                    if (sum == 0) {
                        ++chunk.groupsZero;
                    } else if (sum > 0) {
                        ++chunk.groupsPos;
                        chunk.netAbsSum += static_cast<uint64_t>(sum);
                    } else {
                        ++chunk.groupsNeg;
                        chunk.netAbsSum += static_cast<uint64_t>(-sum);
                    }
#endif
                    if (sum == 0) {
                        continue;
                    }
                    const auto found =
                        candidateCollisions.findSlot(first.colliderA, first.colliderB);
                    if (found) {
                        ColliderPair* pair = found.pair;
                        if (pair->getWitnessCount() + sum > 0) {
                            pair->addToWitnessCount(sum);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            ++chunk.witnessChanged;
#endif
                        } else {
                            chunk.lifecycleDeltas.push_back(
                                LifecycleDelta{first.colliderA, first.colliderB, sum});
                        }
                    } else if (sum > 0) {
                        chunk.lifecycleDeltas.push_back(
                            LifecycleDelta{first.colliderA, first.colliderB, sum});
                    }
                }
            });
        }
        PLATFORMATOR_TEST_FAILPOINT(GridReduceBeforeLifecycleDrain);
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(ReduceLifecycleNs);
            for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx) {
                for (const auto& entry : scratch.reduceChunks[chunkIdx].lifecycleDeltas) {
                    applyPairWitnessDelta(entry.colliderA, entry.colliderB, entry.delta);
                }
            }
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t rawPos = 0, rawNeg = 0, rawAbsSum = 0;
    uint64_t uniquePairs = 0, groupsZero = 0, groupsPos = 0, groupsNeg = 0, netAbsSum = 0;
    uint64_t witnessChanged = 0;
    for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx) {
        const auto& chunk = scratch.reduceChunks[chunkIdx];
        rawPos += chunk.rawPos;
        rawNeg += chunk.rawNeg;
        rawAbsSum += chunk.rawAbsSum;
        uniquePairs += chunk.uniquePairs;
        groupsZero += chunk.groupsZero;
        groupsPos += chunk.groupsPos;
        groupsNeg += chunk.groupsNeg;
        netAbsSum += chunk.netAbsSum;
        witnessChanged += chunk.witnessChanged;
    }
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawPos, rawPos);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawNeg, rawNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawTotal, rawPos + rawNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaRawAbsSum, rawAbsSum);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaUniquePairs, uniquePairs);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsZero, groupsZero);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsPos, groupsPos);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaGroupsNeg, groupsNeg);
    PLATFORMATOR_GRID_DIAG_ADD(DeltaNetAbsSum, netAbsSum);
    PLATFORMATOR_GRID_DIAG_ADD(CandidatePairsWitnessChanged, witnessChanged);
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
}

// ============================================================================
// Grid Update Pipeline
// ============================================================================

void Grid::prepareGeometryRange(size_t start, size_t end, float activeCellSize,
                                uint8_t& hasStructuralOut) {
    const auto changes = colliderChanges.immediate();
    bool hasStructural = false;
    for (size_t i = start; i < end; ++i) {
        const Collider* collider = changes[i];
        assert(collider->getIsRegisteredInPhysicsManager());
        if (!collider->getIsRegisteredInGrid() || collider->isBroadPhaseSyncNeeded() ||
            (collider->dirty & Collider::Filter) != 0) {
            hasStructural = true;
        }
        if (collider->needsGeometryUpdate()) {
            collider->prepareSyncFromCache(activeCellSize, scratch.geometry[i],
                                           scratch.structuralGeometry[i]);
            if (scratch.geometry[i].replaceFatBounds) {
                hasStructural = true;
            }
        }
    }
    hasStructuralOut = hasStructural ? 1u : 0u;
}

void Grid::prepareGeometryRangeSpeculative(size_t start, size_t end, float activeCellSize,
                                           std::span<const uint64_t> preparedBits,
                                           uint8_t& hasStructuralOut) {
    if (start >= end) {
        hasStructuralOut = 0u;
        return;
    }
    const auto changes = colliderChanges.immediate();
    bool hasStructural = false;
    const size_t firstWord = start >> 6;
    const size_t lastWord = (end - 1) >> 6;
    for (size_t w = firstWord; w <= lastWord; ++w) {
        const unsigned startBit = (w == firstWord) ? static_cast<unsigned>(start & 63) : 0u;
        const unsigned endBit =
            (w == lastWord) ? static_cast<unsigned>(((end - 1) & 63) + 1) : 64u;
        const uint64_t hiMask = (endBit == 64u) ? ~uint64_t{0} : ((uint64_t{1} << endBit) - 1u);
        const uint64_t validMask = hiMask & ((~uint64_t{0}) << startBit);
        uint64_t unresolved = (~preparedBits[w]) & validMask;
        if (unresolved == 0) {
            continue;
        }
        const size_t wordBase = w << 6;
        if (unresolved == validMask) {
            const size_t elemEnd = wordBase + endBit;
            for (size_t i = wordBase + startBit; i < elemEnd; ++i) {
                const Collider* collider = changes[i];
                assert(collider->getIsRegisteredInPhysicsManager());
                if (!collider->getIsRegisteredInGrid() || collider->isBroadPhaseSyncNeeded() ||
                    (collider->dirty & Collider::Filter) != 0) {
                    hasStructural = true;
                }
                if (collider->needsGeometryUpdate()) {
                    collider->prepareSyncFromCache(activeCellSize, scratch.geometry[i],
                                                   scratch.structuralGeometry[i]);
                    if (scratch.geometry[i].replaceFatBounds) {
                        hasStructural = true;
                    }
                }
            }
            continue;
        }
        while (unresolved != 0) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(unresolved));
            const size_t i = wordBase + bit;
            const Collider* collider = changes[i];
            assert(collider->getIsRegisteredInPhysicsManager());
            if (!collider->getIsRegisteredInGrid() || collider->isBroadPhaseSyncNeeded() ||
                (collider->dirty & Collider::Filter) != 0) {
                hasStructural = true;
            }
            if (collider->needsGeometryUpdate()) {
                collider->prepareSyncFromCache(activeCellSize, scratch.geometry[i],
                                               scratch.structuralGeometry[i]);
                if (scratch.geometry[i].replaceFatBounds) {
                    hasStructural = true;
                }
            }
            unresolved &= (unresolved - 1);
        }
    }
    hasStructuralOut = hasStructural ? 1u : 0u;
}

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
void Grid::publishGeometryRange(size_t start, size_t end,
                                std::vector<StructuralWorkItem>& structuralOut,
                                GeometryDiagCounts& diagOut, bool consumeEntries) {
    uint64_t localAdditions = 0;
    uint64_t localFatBoundReplacements = 0;
#else
void Grid::publishGeometryRange(size_t start, size_t end,
                                std::vector<StructuralWorkItem>& structuralOut,
                                bool consumeEntries) {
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
        if (consumeEntries) {
            assert(registered && !collider->isBroadPhaseSyncNeeded() &&
                   (collider->dirty & Collider::Filter) == 0);
            ColliderChangeQueue::markConsumed(collider);
            continue;
        }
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

Grid::PreparedGeometryUpdate Grid::prepareColliderGeometry(
    const SpeculativePreparedGeometry* speculative) {
    const auto changes = colliderChanges.immediate();
    const size_t opCount = changes.size();
    if (opCount == 0) {
        return {};
    }

    const bool runParallel = opCount >= GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD &&
                             PhysicsManager::hasParallelPhysicsWorkers();
    const size_t chunkCount = runParallel ? platformator_detail::balancedChunkCount(opCount) : 1;
    auto& chunks = scratch.structuralWorkChunks;
    if (chunks.size() < chunkCount) {
        chunks.resize(chunkCount);
    }
    if (scratch.prepChunkHasStructural.size() < chunkCount) {
        scratch.prepChunkHasStructural.resize(chunkCount);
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

    const bool useSpeculative =
        speculative != nullptr && speculative->activeFor(opCount) && hasCellSize();
    // An invalid range must leave every raycast on the previous published geometry.
    const float activeCellSize = cellSize ? *cellSize : initialCellSize(changes);
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(PrepareNs);
        if (useSpeculative) {
            const auto preparedBits = speculative->preparedBits;
            const size_t fullWords = opCount >> 6;
            const unsigned remBits = static_cast<unsigned>(opCount & 63);
            bool allPrepared = true;
            for (size_t w = 0; w < fullWords; ++w) {
                if (preparedBits[w] != ~uint64_t{0}) {
                    allPrepared = false;
                    break;
                }
            }
            if (allPrepared && remBits > 0) {
                const uint64_t remMask = (uint64_t{1} << remBits) - 1u;
                if ((preparedBits[fullWords] & remMask) != remMask) {
                    allPrepared = false;
                }
            }
            if (allPrepared) {
                std::fill_n(scratch.prepChunkHasStructural.data(), chunkCount, uint8_t{0});
            } else if (!runParallel) {
                prepareGeometryRangeSpeculative(0, opCount, activeCellSize, preparedBits,
                                                scratch.prepChunkHasStructural[0]);
            } else {
                tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunk) {
                    const auto [start, end] =
                        platformator_detail::balancedChunkRange(chunk, opCount, chunkCount);
                    prepareGeometryRangeSpeculative(start, end, activeCellSize, preparedBits,
                                                    scratch.prepChunkHasStructural[chunk]);
                });
            }
        } else if (!runParallel) {
            prepareGeometryRange(0, opCount, activeCellSize, scratch.prepChunkHasStructural[0]);
        } else {
            tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunk) {
                const auto [start, end] =
                    platformator_detail::balancedChunkRange(chunk, opCount, chunkCount);
                prepareGeometryRange(start, end, activeCellSize,
                                     scratch.prepChunkHasStructural[chunk]);
            });
        }
    }

    bool anyStructuralWork = false;
    for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
        if (scratch.prepChunkHasStructural[chunk] != 0) {
            anyStructuralWork = true;
            break;
        }
    }
    const bool fuseEmptyClear = !anyStructuralWork && candidateCollisions.empty() &&
                                pendingRetiredColliders.empty() && cellsWithOperations.empty() &&
                                potentiallyEmptyCells.empty() && !pairDeltasPending &&
                                !hasShardPendingEmpty;

    return {opCount, chunkCount, activeCellSize, runParallel, fuseEmptyClear};
}

void Grid::publishColliderGeometry(const PreparedGeometryUpdate& prepared) {
    if (prepared.opCount == 0) {
        return;
    }

    auto& chunks = scratch.structuralWorkChunks;
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(PublishNs);
        if (!prepared.runParallel) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            publishGeometryRange(0, prepared.opCount, chunks[0], scratch.geometryDiagChunks[0],
                                 prepared.fusedEmptyClear);
#else
            publishGeometryRange(0, prepared.opCount, chunks[0], prepared.fusedEmptyClear);
#endif
        } else {
            tbb::parallel_for(size_t(0), prepared.chunkCount, [&](size_t chunk) {
                const auto [start, end] = platformator_detail::balancedChunkRange(
                    chunk, prepared.opCount, prepared.chunkCount);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                publishGeometryRange(start, end, chunks[chunk], scratch.geometryDiagChunks[chunk],
                                     prepared.fusedEmptyClear);
#else
                publishGeometryRange(start, end, chunks[chunk], prepared.fusedEmptyClear);
#endif
            });
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t additions = 0;
    uint64_t fatBoundReplacements = 0;
    for (size_t chunk = 0; chunk < prepared.chunkCount; ++chunk) {
        additions += scratch.geometryDiagChunks[chunk].additions;
        fatBoundReplacements += scratch.geometryDiagChunks[chunk].fatBoundReplacements;
    }
    PLATFORMATOR_GRID_DIAG_ADD(Additions, additions);
    PLATFORMATOR_GRID_DIAG_ADD(FatBoundReplacements, fatBoundReplacements);
#endif
    cellSize = prepared.activeCellSize;
}

void Grid::applyStructuralChanges(size_t prepChunkCount) {
    size_t totalOps = pendingRetiredColliders.size();
    for (size_t c = 0; c < prepChunkCount; ++c) {
        totalOps += scratch.structuralWorkChunks[c].size();
    }

    if (PhysicsManager::hasParallelPhysicsWorkers() &&
        totalOps >= GRID_STRUCTURAL_PARALLEL_THRESHOLD) {
        applyStructuralChangesParallel(prepChunkCount);
        return;
    }

    usedParallelStructure = false;
    stageColliderRemovals();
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

void Grid::applyStructuralChangesParallel(size_t prepChunkCount) {
    usedParallelStructure = true;

    // Pre-size staging vectors before clearing retirement registration flags so an OOM here
    // cannot leave retired colliders unregistered while still referenced in grid cells.
    const size_t maxRetiredCount = pendingRetiredColliders.size();
    const size_t maxRetireChunks =
        maxRetiredCount == 0
            ? 0
            : (maxRetiredCount < 256
                   ? 1
                   : platformator_detail::balancedChunkCount(maxRetiredCount, 128));
    const size_t maxTotalChunks = maxRetireChunks + prepChunkCount;
    if (maxTotalChunks == 0) {
        return;
    }
    if (scratch.shardStagingChunks.size() < maxTotalChunks) {
        scratch.shardStagingChunks.resize(maxTotalChunks);
    }
    if (scratch.chunkBounds.size() < maxTotalChunks) {
        scratch.chunkBounds.resize(maxTotalChunks);
    }

    // Compact eligible unique retired colliders while preserving exact retirement order.
    size_t retiredCount = 0;
    for (Collider* collider : pendingRetiredColliders) {
        if (!collider->getIsRegisteredInPhysicsManager() && collider->getIsRegisteredInGrid()) {
            collider->setIsRegisteredInGrid(false);
            pendingRetiredColliders[retiredCount++] = collider;
        }
    }
    pendingRetiredColliders.resize(retiredCount);

    const size_t retireChunkCount =
        retiredCount == 0
            ? 0
            : (retiredCount < 256 ? 1 : platformator_detail::balancedChunkCount(retiredCount, 128));
    const size_t totalChunks = retireChunkCount + prepChunkCount;
    if (totalChunks == 0) {
        return;
    }

    PLATFORMATOR_TEST_FAILPOINT(GridRetireBeforeStepA);

    // Step A: Parallel per-collider diff & shard bucket fan-out.
    tbb::parallel_for(size_t(0), totalChunks, [&](size_t chunkIdx) {
        auto& buckets = scratch.shardStagingChunks[chunkIdx];
        for (auto& bucket : buckets) {
            bucket.clear();
        }
        GridCellRange localBounds{};

        const auto emitOp = [&](const GridCellKey& key, GridCell* cell, Collider* collider,
                                StagedOpKind kind, uint8_t cacheSlot) {
            buckets[CellMap::shardIndex(key)].push_back(
                StagedCellOp{key, cell, collider, kind, cacheSlot});
        };

        const auto expandLocalBounds = [&](const GridCellRange& range) noexcept {
            localBounds.minX = std::min(localBounds.minX, range.minX);
            localBounds.maxX = std::max(localBounds.maxX, range.maxX);
            localBounds.minY = std::min(localBounds.minY, range.minY);
            localBounds.maxY = std::max(localBounds.maxY, range.maxY);
        };

        if (chunkIdx < retireChunkCount) {
            const auto [start, end] =
                platformator_detail::balancedChunkRange(chunkIdx, retiredCount, retireChunkCount);
            for (size_t i = start; i < end; ++i) {
                Collider* collider = pendingRetiredColliders[i];
                const GridCellRange& range = collider->getGridCellRange();
                if (collider->cachedCellCount > 0) {
                    for (uint8_t s = 0; s < collider->cachedCellCount; ++s) {
                        GridCell* cell = collider->cachedCells[s];
                        emitOp(cell->getCellKey(), cell, collider,
                               StagedOpKind::RemoveAndCheckEmpty, INVALID_CACHE_SLOT);
                    }
                } else {
                    range.forEachCell([&](const GridCellKey& key) {
                        emitOp(key, nullptr, collider, StagedOpKind::RemoveAndCheckEmpty,
                               INVALID_CACHE_SLOT);
                    });
                }
                collider->cachedCellCount = 0;
                collider->invalidateFatBounds();
            }
        } else {
            const size_t structChunk = chunkIdx - retireChunkCount;
            for (const StructuralWorkItem& item : scratch.structuralWorkChunks[structChunk]) {
                Collider* collider = item.collider;
                assert(collider->getIsRegisteredInPhysicsManager());
                const GridCellRange& nextRange = item.nextRange;

                if (!collider->getIsRegisteredInGrid()) {
                    const bool cacheFits = rangeFitsCellCache(nextRange);
                    uint8_t slot = 0;
                    nextRange.forEachCell([&](const GridCellKey& key) {
                        emitOp(key, nullptr, collider, StagedOpKind::Add,
                               cacheFits ? slot++ : INVALID_CACHE_SLOT);
                    });
                    collider->cachedCellCount = cacheFits ? slot : 0;
                    collider->gridCellRange = nextRange;
                    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
                    collider->dirty &= ~Collider::Filter;
                    collider->setIsRegisteredInGrid(true);
                    expandLocalBounds(nextRange);
                } else if (collider->dirty & Collider::Filter) {
                    const GridCellRange oldRange = collider->getGridCellRange();
                    if (collider->cachedCellCount > 0) {
                        for (uint8_t s = 0; s < collider->cachedCellCount; ++s) {
                            GridCell* cell = collider->cachedCells[s];
                            const GridCellKey key = cell->getCellKey();
                            const auto kind = nextRange.contains(key)
                                                  ? StagedOpKind::Remove
                                                  : StagedOpKind::RemoveAndCheckEmpty;
                            emitOp(key, cell, collider, kind, INVALID_CACHE_SLOT);
                        }
                    } else {
                        oldRange.forEachCell([&](const GridCellKey& key) {
                            const auto kind = nextRange.contains(key)
                                                  ? StagedOpKind::Remove
                                                  : StagedOpKind::RemoveAndCheckEmpty;
                            emitOp(key, nullptr, collider, kind, INVALID_CACHE_SLOT);
                        });
                    }
                    const bool cacheFits = rangeFitsCellCache(nextRange);
                    uint8_t slot = 0;
                    nextRange.forEachCell([&](const GridCellKey& key) {
                        emitOp(key, nullptr, collider, StagedOpKind::Add,
                               cacheFits ? slot++ : INVALID_CACHE_SLOT);
                    });
                    collider->cachedCellCount = cacheFits ? slot : 0;
                    collider->gridCellRange = nextRange;
                    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
                    collider->dirty &= ~Collider::Filter;
                    expandLocalBounds(nextRange);
                } else if (collider->getGridCellRange() == nextRange) {
                    if (collider->cachedCellCount > 0) {
                        for (uint8_t s = 0; s < collider->cachedCellCount; ++s) {
                            GridCell* cell = collider->cachedCells[s];
                            emitOp(cell->getCellKey(), cell, collider, StagedOpKind::Sync,
                                   INVALID_CACHE_SLOT);
                        }
                    } else {
                        nextRange.forEachCell([&](const GridCellKey& key) {
                            emitOp(key, nullptr, collider, StagedOpKind::Sync, INVALID_CACHE_SLOT);
                        });
                    }
                    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
                } else {
                    const GridCellRange oldRange = collider->getGridCellRange();
                    const bool cacheFits = rangeFitsCellCache(nextRange);
                    uint8_t slot = 0;
                    if (collider->cachedCellCount > 0) {
                        for (uint8_t s = 0; s < collider->cachedCellCount; ++s) {
                            GridCell* cell = collider->cachedCells[s];
                            const GridCellKey key = cell->getCellKey();
                            if (nextRange.contains(key)) {
                                emitOp(key, cell, collider, StagedOpKind::Sync,
                                       cacheFits ? slot++ : INVALID_CACHE_SLOT);
                            } else {
                                emitOp(key, cell, collider, StagedOpKind::RemoveAndCheckEmpty,
                                       INVALID_CACHE_SLOT);
                            }
                        }
                    } else {
                        oldRange.forEachCell([&](const GridCellKey& key) {
                            if (nextRange.contains(key)) {
                                emitOp(key, nullptr, collider, StagedOpKind::Sync,
                                       cacheFits ? slot++ : INVALID_CACHE_SLOT);
                            } else {
                                emitOp(key, nullptr, collider, StagedOpKind::RemoveAndCheckEmpty,
                                       INVALID_CACHE_SLOT);
                            }
                        });
                    }
                    nextRange.forEachDifference(oldRange, [&](const GridCellKey& key) {
                        emitOp(key, nullptr, collider, StagedOpKind::Add,
                               cacheFits ? slot++ : INVALID_CACHE_SLOT);
                    });
                    collider->cachedCellCount = cacheFits ? slot : 0;
                    collider->gridCellRange = nextRange;
                    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
                    collider->dirty &= ~Collider::Filter;
                    expandLocalBounds(nextRange);
                }
            }
        }
        scratch.chunkBounds[chunkIdx] = localBounds;
    });

    for (size_t chunkIdx = 0; chunkIdx < totalChunks; ++chunkIdx) {
        if (scratch.chunkBounds[chunkIdx].getIsValid()) {
            expandActiveCellBounds(scratch.chunkBounds[chunkIdx]);
        }
    }

    // Step B: Parallel per-shard commit.
    tbb::parallel_for(size_t(0), CellMap::SHARD_COUNT, [&](size_t shardIdx) {
        auto& shardMap = cells.shard(shardIdx);
        auto& ws = scratch.shardWork[shardIdx];
        for (size_t chunkIdx = 0; chunkIdx < totalChunks; ++chunkIdx) {
            const auto& ops = scratch.shardStagingChunks[chunkIdx][shardIdx];
            for (const StagedCellOp& op : ops) {
                switch (op.kind) {
                    case StagedOpKind::Add: {
                        GridCell& cell = shardMap.getOrCreate(op.key, this);
                        auto& cellOps = ensureShardPendingOps(ws, cell);
                        cellOps.collidersToAdd.push_back(op.collider);
                        PLATFORMATOR_TEST_FAILPOINT(GridStepBAfterPendingOps);
                        if (cell.isSmall() &&
                            static_cast<size_t>(cell.smallCount) + cellOps.collidersToAdd.size() ==
                                GridCell::SMALL_CAPACITY + 1) {
                            ws.mediumCheckIndices.push_back(
                                static_cast<uint32_t>(cell.pendingOpIndex));
                        }
                        if (op.cacheSlot != INVALID_CACHE_SLOT) {
                            op.collider->cachedCells[op.cacheSlot] = &cell;
                        }
                        break;
                    }
                    case StagedOpKind::Remove: {
                        GridCell* cell = op.cell != nullptr ? op.cell : shardMap.find(op.key);
                        if (cell != nullptr) {
                            ensureShardPendingOps(ws, *cell)
                                .collidersToRemove.push_back(op.collider);
                        }
                        break;
                    }
                    case StagedOpKind::RemoveAndCheckEmpty: {
                        GridCell* cell = op.cell != nullptr ? op.cell : shardMap.find(op.key);
                        if (cell != nullptr) {
                            if (!cell->queuedForEmpty) {
                                ws.potentiallyEmptyCells.push_back(cell);
                                cell->queuedForEmpty = true;
                            }
                            ensureShardPendingOps(ws, *cell)
                                .collidersToRemove.push_back(op.collider);
                        }
                        break;
                    }
                    case StagedOpKind::Sync: {
                        GridCell* cell = op.cell != nullptr ? op.cell : shardMap.find(op.key);
                        if (cell != nullptr) {
                            ensureShardPendingOps(ws, *cell)
                                .collidersToSync.push_back(op.collider);
                            if (op.cacheSlot != INVALID_CACHE_SLOT) {
                                op.collider->cachedCells[op.cacheSlot] = cell;
                            }
                        }
                        break;
                    }
                }
            }
        }
    });
    cells.refreshSize();
    for (const auto& ws : scratch.shardWork) {
        if (!ws.potentiallyEmptyCells.empty()) {
            hasShardPendingEmpty = true;
            break;
        }
    }
}

bool Grid::isBoundaryCell(const GridCellKey& key) const noexcept {
    return key.x <= activeCellBounds.minX || key.x >= activeCellBounds.maxX ||
           key.y <= activeCellBounds.minY || key.y >= activeCellBounds.maxY;
}

void Grid::reclaimEmptyCells() {
    constexpr size_t maxRecycledPerShard =
        std::max<size_t>(1, MAX_RECYCLED_GRID_CELLS / CellMap::SHARD_COUNT);
    bool boundsNeedRebuild = false;

    if (hasShardPendingEmpty) {
        tbb::parallel_for(size_t(0), CellMap::SHARD_COUNT, [&](size_t shardIdx) {
            auto& ws = scratch.shardWork[shardIdx];
            ws.boundsNeedRebuild = false;
            if (ws.potentiallyEmptyCells.empty()) {
                return;
            }
            auto& shardMap = cells.shard(shardIdx);
            for (GridCell* cell : ws.potentiallyEmptyCells) {
                cell->queuedForEmpty = false;
                if (!cell->isEmpty()) {
                    continue;
                }
                assert(!cell->isMedium());
                const GridCellKey key = cell->getCellKey();
                if (!shardMap.eraseAndMaybeRecycle(key, maxRecycledPerShard)) {
                    continue;
                }
                if (isBoundaryCell(key)) {
                    ws.boundsNeedRebuild = true;
                }
            }
            ws.potentiallyEmptyCells.clear();
        });
        cells.refreshSize();
        hasShardPendingEmpty = false;
        for (const auto& ws : scratch.shardWork) {
            if (ws.boundsNeedRebuild) {
                boundsNeedRebuild = true;
            }
        }
    }

    for (auto* cell : potentiallyEmptyCells) {
        cell->queuedForEmpty = false;
        if (!cell->isEmpty()) {
            continue;
        }
        assert(!cell->isMedium());

        const GridCellKey key = cell->getCellKey();
        if (!cells.eraseAndMaybeRecycle(key, maxRecycledPerShard)) {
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
    usedParallelStructure = false;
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
            const auto changes = colliderChanges.immediate();
            if (opCount >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD &&
                PhysicsManager::hasParallelPhysicsWorkers()) {
                constexpr size_t operationsPerChunk = 128;
                const size_t chunkCount =
                    platformator_detail::balancedChunkCount(opCount, operationsPerChunk);
                tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
                    const auto [start, end] =
                        platformator_detail::balancedChunkRange(chunkIdx, opCount, chunkCount);
                    for (size_t idx = start; idx < end; ++idx) {
                        Collider* collider = changes[idx];
                        assert(collider->getIsRegisteredInPhysicsManager());
                        ColliderChangeQueue::markConsumed(collider);
                    }
                });
            } else {
                for (Collider* collider : changes) {
                    assert(collider->getIsRegisteredInPhysicsManager());
                    ColliderChangeQueue::markConsumed(collider);
                }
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
    applyPendingChanges(nullptr);
}

void Grid::applyPendingChanges(SpeculativePreparedGeometry* speculative) {
    colliderChanges.releaseDeferred();
    applyImmediateChanges(speculative);
}

void Grid::abortFlush() noexcept {
    // 1. Mark the grid failed (fail-closed until coordinated clearScene() or shutdown).
    failed = true;

    // 2. Failure-only sweep: release all orphaned serial and shard MediumCell transfers.
    for (MediumCell*& slot : scratch.mediumCellTransfer) {
        if (slot != nullptr) {
            destroyMediumCell(slot);
            slot = nullptr;
        }
    }
    scratch.mediumCheckIndices.clear();
    for (auto& ws : scratch.shardWork) {
        for (MediumCell*& slot : ws.mediumCellTransfer) {
            if (slot != nullptr) {
                destroyMediumCell(slot);
                slot = nullptr;
            }
        }
        ws.mediumCheckIndices.clear();
    }

    // 3. Discard dirty, pending-op, empty-cell, and staged-op scratch without dereferencing
    //    potentially reclaimed GridCell pointers.
    cellsWithOperations.clear();
    potentiallyEmptyCells.clear();
    scratch.clear();

    // 4. Discard worker-local and gathered pair deltas.
    for (auto& local : activePairDeltaCollector.localPairDeltas) {
        local.clear();
    }

    // 5. Invalidate spatial caches on registered, queued, and pending-retirement colliders
    //    while keeping candidate-pair storage and entity owners alive for coordinated teardown.
    colliderChanges.clearPreservingPairs();
    for (Collider* collider : pendingRetiredColliders) {
        invalidateSpatialCache(collider);
    }
    pendingRetiredColliders.clear();
    if (owner != nullptr) {
        for (Collider* collider : owner->getColliders()) {
            invalidateSpatialCache(collider);
        }
    } else {
        cells.forEach([](const GridCellKey&, GridCell& cell) {
            cell.forEachRegisteredCollider(&Grid::invalidateSpatialCache);
        });
    }

    // 6. Destroy spatial cells before clearing mediumCellPool; assert zero leaked MediumCells.
    cells.clear();
    assert(activeMediumCellCount == 0);
    mediumCellPool.clear();

    // 7. Reset cached size, active bounds, and flush flags.
    activeCellBounds = GridCellRange{};
    hasShardPendingEmpty = false;
    usedParallelStructure = false;
    pairDeltasPending = false;
}

void Grid::applyImmediateChanges(SpeculativePreparedGeometry* speculative) {
    struct SpeculativeResetGuard {
        SpeculativePreparedGeometry* speculative;
        ~SpeculativeResetGuard() noexcept {
            if (speculative != nullptr) {
                speculative->reset();
            }
        }
    } speculativeGuard{speculative};

    if (failed) {
        throw std::logic_error(
            "Physics grid is in a failed state; clear the scene or shut down the runtime");
    }
    if (colliderChanges.immediate().empty() && pendingRetiredColliders.empty() &&
        cellsWithOperations.empty() && potentiallyEmptyCells.empty() && !pairDeltasPending &&
        !hasShardPendingEmpty) {
        return;
    }

    // Keep geometry preparation outside the transaction boundary so pre-publication
    // validation failures preserve existing grid state and retry semantics.
    const PreparedGeometryUpdate prepared = prepareColliderGeometry(speculative);

    try {
        publishColliderGeometry(prepared);
        if (prepared.fusedEmptyClear) {
            PLATFORMATOR_GRID_DIAG_ADD(PairQueueEmptyEntries, prepared.opCount);
            pendingRetiredColliders.clear();
            colliderChanges.finishImmediate();
            return;
        }
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(StructureNs);
            applyStructuralChanges(prepared.chunkCount);
        }
        commitCellChanges();
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(PairQueueNs);
            queuePairsForNarrowPhase();
        }
        pendingRetiredColliders.clear();
        colliderChanges.finishImmediate();
    } catch (...) {
        abortFlush();
        throw;
    }
}

void Grid::invalidateSpatialCache(Collider* collider) noexcept {
    collider->setIsRegisteredInGrid(false);
    collider->invalidateFatBounds();
    collider->dirty = 0;
    collider->cachedCellCount = 0;
}

void Grid::resetColliderState(Collider* collider) noexcept {
    invalidateSpatialCache(collider);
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
    usedParallelStructure = false;
    hasShardPendingEmpty = false;
    failed = false;
    cellSize.reset();
}

void Grid::queueAddCollider(Collider* collider) {
    colliderChanges.enqueue(collider);
    collider->dirty |= Collider::Geometry | Collider::ShapeOrRotation;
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

void Grid::ColliderChangeQueue::clearPreservingPairs() noexcept {
    for (auto* collider : entries) {
        if (collider != nullptr) {
            Grid::invalidateSpatialCache(collider);
            collider->gridQueueIndex = Collider::INVALID_INDEX;
        }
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
