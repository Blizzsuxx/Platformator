#include "physics/broadphase/grid.h"

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <cassert>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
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
    constexpr std::array<float, 7> allowedCellSizes{12.5f,  25.0f,  50.0f, 100.0f,
                                                    200.0f, 400.0f, 800.0f};
    constexpr size_t maxSamples = 512;

    std::array<float, maxSamples> dynamicExtents;
    std::array<float, maxSamples> allExtents;
    size_t dynamicCount = 0;
    size_t allCount = 0;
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
        const float extent = c->computeTightExtent();
        allExtents[allCount++] = extent;
        if (c->hasNonStaticRigidbody()) {
            dynamicExtents[dynamicCount++] = extent;
        }
    }

    float* sampleData = dynamicCount >= 16 ? dynamicExtents.data() : allExtents.data();
    const size_t count = dynamicCount >= 16 ? dynamicCount : allCount;
    if (count < 16) {
        return GRID_CELL_SIZE;
    }

    const size_t mid = count / 2;
    std::nth_element(sampleData, sampleData + mid, sampleData + count);
    const float target = sampleData[mid] * 7.1f;

    constexpr float halfOctave = 1.41421356f;
    for (size_t i = 0; i + 1 < allowedCellSizes.size(); ++i) {
        if (target < allowedCellSizes[i] * halfOctave) {
            return allowedCellSizes[i];
        }
    }
    return allowedCellSizes.back();
}

void Grid::updateDirtyCells(size_t operationWeight) {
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
    const bool runCellsParallel =
        PhysicsManager::hasParallelPhysicsWorkers() &&
        (cellsWithOperations.size() >= GRID_CELL_FLUSH_PARALLEL_THRESHOLD ||
         (cellsWithOperations.size() >= GRID_CELL_FLUSH_DENSE_MIN_CELLS &&
          operationWeight >= GRID_UPDATE_PARALLEL_THRESHOLD));
    if (runCellsParallel) {
        tbb::parallel_for(size_t(0), cellsWithOperations.size(), [&](size_t i) {
            cellsWithOperations[i]->flushPendingOperations(scratch.cellPendingOps[i],
                                                           scratch.batchAddScratch.local());
        });
    } else {
        auto& batchScratch = scratch.batchAddScratch.local();
        for (size_t i = 0; i < cellsWithOperations.size(); ++i) {
            cellsWithOperations[i]->flushPendingOperations(scratch.cellPendingOps[i], batchScratch);
        }
    }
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
    ensureCellPendingOps(cell).collidersToAdd.push_back(collider);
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
            registerCandidatePair(pair);
        }
        return;
    }

    if (ColliderPair* pair = candidateCollisions.find(colliderA, colliderB)) {
        pair->addToWitnessCount(delta);
        if (pair->getWitnessCount() <= 0) {
            unregisterCandidatePair(pair);
            candidateCollisions.erase(colliderA, colliderB);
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
    for (auto& local : activePairDeltaCollector.localPairDeltas) {
        deltas.insert(deltas.end(), local.begin(), local.end());
        local.clear();
    }

    // Combine all cell changes first so a pair moving between cells survives the transfer.
    std::sort(deltas.begin(), deltas.end());
    for (size_t i = 0; i < deltas.size();) {
        const auto& first = deltas[i];
        int sum = 0;
        do {
            sum += deltas[i++].delta;
        } while (i < deltas.size() && deltas[i].colliderA == first.colliderA &&
                 deltas[i].colliderB == first.colliderB);
        applyPairWitnessDelta(first.colliderA, first.colliderB, sum);
    }
    pairDeltasPending = false;
}

bool Grid::containsCellPair(Collider* colliderA, Collider* colliderB) const {
    const platformator_detail::CanonicalColliderPairKey pair(colliderA, colliderB);

    bool found = false;
    cells.forEach([&](const GridCellKey&, const GridCell& cell) {
        found = found || cell.getAABB()->pairsWithBothAxisOverlapping.contains(pair);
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
    const auto changes = immediateChanges();
    for (size_t i = start; i < end; ++i) {
        const Collider* collider = changes[i];
        assert(collider->getIsRegisteredInPhysicsManager());
        if (collider->needsGeometryUpdate()) {
            collider->prepareSyncFromCache(activeCellSize, scratch.geometry[i]);
        }
    }
}

void Grid::publishGeometryRange(size_t start, size_t end,
                                std::vector<StructuralWorkItem>& structuralOut) {
    structuralOut.clear();
    const auto changes = immediateChanges();
    for (size_t i = start; i < end; ++i) {
        Collider* collider = changes[i];
        const bool registered = collider->getIsRegisteredInGrid();
        GridCellRange nextRange = collider->getGridCellRange();
        if (collider->needsGeometryUpdate()) {
            collider->publishGeometry(scratch.geometry[i]);
            nextRange = scratch.geometry[i].range;
        }
        if (!registered || collider->isBroadPhaseSyncNeeded() ||
            (collider->dirty & Collider::Filter)) {
            structuralOut.push_back({collider, nextRange});
        }
    }
}

size_t Grid::updateColliderGeometry() {
    const auto changes = immediateChanges();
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
    if (scratch.geometry.size() < opCount) {
        scratch.geometry.resize(opCount);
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
    forEachChunk([&](size_t, size_t start, size_t end) {
        prepareGeometryRange(start, end, activeCellSize);
    });
    forEachChunk([&](size_t chunk, size_t start, size_t end) {
        publishGeometryRange(start, end, chunks[chunk]);
    });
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
        if (!cell->getAABB()->getIsEmpty()) {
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
    for (Collider* collider : immediateChanges()) {
        assert(collider->getIsRegisteredInPhysicsManager());
        if ((collider->dirty & Collider::Geometry) != 0) {
            for (ColliderPair* pair : adjacentPairs(collider)) {
                recordGeometryChanges(pair, pair->endpointBit(collider));
                queuePairIfNeeded(pair);
            }
        }
        collider->gridQueueIndex = Collider::INVALID_INDEX;
        collider->dirty = 0;
    }
}

void Grid::collectNarrowPhasePairs(size_t chunkCount) {
    if (scratch.pairQueueChunks.size() < chunkCount) {
        scratch.pairQueueChunks.resize(chunkCount);
    }

    const auto changes = immediateChanges();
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
                const bool otherChanged = (other->dirty & Collider::Geometry) != 0 &&
                                          other->gridQueueIndex != Collider::INVALID_INDEX &&
                                          other->gridQueueIndex >= deferredCount;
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
    const auto changes = immediateChanges();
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
            collider->gridQueueIndex = Collider::INVALID_INDEX;
            collider->dirty = 0;
        }
    });
}

void Grid::commitCellChanges(size_t operationWeight) {
    updateDirtyCells(operationWeight);
    if (pairDeltasPending) {
        mergePairWitnessDeltas();
    }
    reclaimEmptyCells();
}

void Grid::queuePairsForNarrowPhase() {
    const size_t opCount = immediateChanges().size();
    if (opCount == 0) {
        return;
    }

    if (opCount >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD && !candidateCollisions.empty() &&
        PhysicsManager::hasParallelPhysicsWorkers()) {
        constexpr size_t operationsPerChunk = 128;
        const size_t chunkCount =
            platformator_detail::balancedChunkCount(opCount, operationsPerChunk);
        collectNarrowPhasePairs(chunkCount);
        publishNarrowPhasePairs(chunkCount);
    } else {
        queueNarrowPhasePairsSerial();
    }
}

void Grid::applyPendingChanges() {
    deferredCount = 0;
    applyImmediateChanges();
}

void Grid::applyImmediateChanges() {
    const size_t operationWeight = immediateChanges().size() + pendingRetiredColliders.size();
    if (operationWeight == 0 && cellsWithOperations.empty() && potentiallyEmptyCells.empty() &&
        !pairDeltasPending) {
        return;
    }

    const size_t prepChunkCount = updateColliderGeometry();
    stageColliderRemovals();
    applyStructuralChanges(prepChunkCount);
    commitCellChanges(operationWeight);
    queuePairsForNarrowPhase();
    pendingColliderOperations.resize(deferredCount);
}

void Grid::resetColliderState(Collider* collider) noexcept {
    collider->setIsRegisteredInGrid(false);
    collider->invalidateFatBounds();
    collider->dirty = 0;
    collider->cachedCellCount = 0;
    collider->adjacentPairs.clear();
}

void Grid::clearAll() {
    for (Collider* collider : pendingColliderOperations) {
        resetColliderState(collider);
        collider->gridQueueIndex = Collider::INVALID_INDEX;
    }
    for (Collider* collider : pendingRetiredColliders) {
        resetColliderState(collider);
    }
    if (owner != nullptr) {
        for (Collider* collider : owner->getColliders()) {
            resetColliderState(collider);
        }
    } else {
        cells.forEach([](const GridCellKey&, GridCell& cell) {
            cell.getAABB()->forEachRegisteredCollider(&Grid::resetColliderState);
        });
        candidateCollisions.forEach([](const ColliderPair& pair) {
            pair.getObjectA()->adjacentPairs.clear();
            pair.getObjectB()->adjacentPairs.clear();
        });
    }
    cells.clear();
    candidateCollisions.clear();
    pendingNarrowPhasePairs.clear();
    potentiallyEmptyCells.clear();
    cellsWithOperations.clear();
    pendingColliderOperations.clear();
    deferredCount = 0;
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
    indexedAdd(pendingColliderOperations, collider, &Collider::gridQueueIndex);
    collider->dirty |= Collider::Geometry;
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedAddCount, 1);
}

void Grid::cancelColliderChange(Collider* collider) {
    // Move a deferred entry to the boundary before swap-removal. The last entry
    // may be an idle addition and must stay in the immediate part of the queue.
    const auto index = collider->gridQueueIndex;
    if (index < deferredCount) {
        auto* lastDeferred = pendingColliderOperations[--deferredCount];
        std::swap(pendingColliderOperations[index], pendingColliderOperations[deferredCount]);
        std::swap(collider->gridQueueIndex, lastDeferred->gridQueueIndex);
    }
    indexedRemove(pendingColliderOperations, collider, &Collider::gridQueueIndex);
}

void Grid::queueRemoveCollider(Collider* collider) {
    cancelColliderChange(collider);
    if (collider->getIsRegisteredInGrid()) {
        collider->dirty &= Collider::Filter;
        pendingRetiredColliders.push_back(collider);
    } else {
        collider->dirty = 0;
    }
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedRemoveCount, 1);
}

void Grid::queueSyncCollider(Collider* collider) {
    if (indexedAdd(pendingColliderOperations, collider, &Collider::gridQueueIndex)) {
        PLATFORMATOR_BENCH_ADD_COUNTER(QueuedSyncCount, 1);
    }
}
