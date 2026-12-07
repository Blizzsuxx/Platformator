#include "physics/broadphase/grid.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <oneapi/tbb/parallel_for.h>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/membership.h"
#include "physics/physicsmanager.h"
#include "physics/physicstaskcontext.h"

namespace
{
template <typename Fn> void forEachIndexParallelOrSerial(size_t count, size_t parallelThreshold, Fn &&fn)
{
    if (count < parallelThreshold || !PhysicsManager::hasParallelPhysicsWorkers())
    {
        for (size_t i = 0; i < count; ++i)
        {
            fn(i);
        }
    }
    else
    {
        tbb::parallel_for(size_t(0), count, std::forward<Fn>(fn));
    }
}
} // namespace

bool Grid::rangeFitsCellCache(const GridCellRange &range) noexcept
{
    if (!range.getIsValid())
    {
        return false;
    }
    const int64_t width = static_cast<int64_t>(range.maxX) - static_cast<int64_t>(range.minX) + 1;
    const int64_t height = static_cast<int64_t>(range.maxY) - static_cast<int64_t>(range.minY) + 1;
    constexpr int64_t maxCells = Collider::MAX_CACHED_GRID_CELLS;
    return width <= maxCells && height <= maxCells && width * height <= maxCells;
}

Grid::Grid(PhysicsManager *owner)
    : owner(owner), cells(), candidateCollisions(), pendingNarrowPhasePairs(), potentiallyEmptyCells(),
      cellsWithOperations(), pendingColliderOperations(), activePairDeltaCollector(), cellSize(GRID_CELL_SIZE),
      resizeCooldown(0)
{
}

float Grid::selectQuantizedCellSize(const std::vector<Collider *> &colliders)
{
    constexpr std::array<float, 7> allowedCellSizes{12.5f, 25.0f, 50.0f, 100.0f, 200.0f, 400.0f, 800.0f};
    constexpr size_t maxSamples = 512;

    std::array<float, maxSamples> dynamicExtents;
    std::array<float, maxSamples> allExtents;
    size_t dynamicCount = 0;
    size_t allCount = 0;
    const size_t sampleCount = std::min(colliders.size(), maxSamples);
    if (sampleCount < 16)
        return GRID_CELL_SIZE;
    const size_t intervals = sampleCount - 1;
    const size_t stride = (colliders.size() - 1) / intervals;
    const size_t remainder = (colliders.size() - 1) % intervals;
    PLATFORMATOR_WORK_ADD(gridSizingSampleVisits, sampleCount);

    for (size_t sample = 0; sample < sampleCount; ++sample)
    {
        // Spread the samples across the entire collection, including both ends.
        const size_t i = sample * stride + sample * remainder / intervals;
        const Collider *c = colliders[i];
        if (!c->getIsRegisteredInPhysicsManager() && !c->getIsRegisteredInGrid())
        {
            continue;
        }
        const float extent = c->computeTightExtent();
        if (!std::isfinite(extent) || extent <= 0.0f)
        {
            continue;
        }
        allExtents[allCount++] = extent;
        if (c->hasNonStaticRigidbody())
        {
            dynamicExtents[dynamicCount++] = extent;
        }
    }

    float *sampleData = dynamicCount >= 16 ? dynamicExtents.data() : allExtents.data();
    const size_t count = dynamicCount >= 16 ? dynamicCount : allCount;
    if (count < 16)
    {
        return GRID_CELL_SIZE;
    }

    const size_t mid = count / 2;
    std::nth_element(sampleData, sampleData + mid, sampleData + count);
    const float target = sampleData[mid] * 7.1f;

    constexpr float halfOctave = 1.41421356f;
    for (size_t i = 0; i + 1 < allowedCellSizes.size(); ++i)
    {
        if (target < allowedCellSizes[i] * halfOctave)
        {
            return allowedCellSizes[i];
        }
    }
    return allowedCellSizes.back();
}

void Grid::flushDirtyCells(size_t operationWeight)
{
    if (cellsWithOperations.empty())
    {
        return;
    }
    struct ClearDirtyCells
    {
        std::vector<GridCell *> &cells;
        ~ClearDirtyCells() noexcept { cells.clear(); }
    } clearDirtyCells{cellsWithOperations};

    pairDeltasPending = true;
    const bool runCellsParallel =
        PhysicsManager::hasParallelPhysicsWorkers() &&
        (cellsWithOperations.size() >= GRID_CELL_FLUSH_PARALLEL_THRESHOLD ||
         (cellsWithOperations.size() >= GRID_CELL_FLUSH_DENSE_MIN_CELLS &&
          operationWeight >= GRID_UPDATE_PARALLEL_THRESHOLD));
    if (runCellsParallel)
    {
        tbb::parallel_for(size_t(0), cellsWithOperations.size(), [&](size_t i) {
            cellsWithOperations[i]->flushPendingOperations(scratch.cellPendingOps[i], scratch.batchAddScratch.local());
        });
    }
    else
    {
        auto &batchScratch = scratch.batchAddScratch.local();
        for (size_t i = 0; i < cellsWithOperations.size(); ++i)
            cellsWithOperations[i]->flushPendingOperations(scratch.cellPendingOps[i], batchScratch);
    }
}

void Grid::rebuildGridForCellSize(float newCellSize)
{
    if (owner == nullptr || newCellSize == cellSize)
    {
        return;
    }

    std::vector<Collider *> registered;
    const auto &allColliders = owner->getColliders();
    registered.reserve(allColliders.size());
    for (Collider *collider : allColliders)
    {
        if (collider->getIsRegisteredInGrid())
        {
            registered.push_back(collider);
        }
    }
    if (registered.empty())
    {
        cellSize = newCellSize;
        return;
    }

    // Validate new cell ranges before clearing the grid or queuing negative pair deltas.
    std::vector<GridCellRange> newRanges(registered.size());
    try
    {
        forEachIndexParallelOrSerial(registered.size(), GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD,
                                     [&](size_t i) { newRanges[i] = registered[i]->computeCellRange(newCellSize); });
    }
    catch (const std::out_of_range &)
    {
        return;
    }

    // Cancel old cell witnesses so matching pairs survive intact with zero enter/exit churn.
    candidateCollisions.forEach([this](const ColliderPair &pair) {
        recordPairDelta(pair.getObjectA(), pair.getObjectB(), -pair.getWitnessCount());
    });

    for (Collider *collider : registered)
    {
        collider->cachedCellCount = 0;
    }
    for (size_t i = 0; i < cellsWithOperations.size(); ++i)
    {
        scratch.cellPendingOps[i].clear();
    }
    cells.clear();
    potentiallyEmptyCells.clear();
    cellsWithOperations.clear();
    activeCellBounds = GridCellRange{};
    activeCellBoundsDirty = false;
    cellSize = newCellSize;

    for (size_t i = 0; i < registered.size(); ++i)
    {
        addColliderInternal(registered[i], newRanges[i]);
    }

    flushDirtyCells(registered.size());
    applyCollectedPairDeltas();
}

bool Grid::removeGridCellIfEmpty(GridCell *cell)
{
    if (!cell->getAABB()->getIsEmpty())
    {
        return false;
    }

    return cells.eraseAndMaybeRecycle(cell->getCellKey(), MAX_RECYCLED_GRID_CELLS);
}

GridCell &Grid::getOrCreateCell(const GridCellKey &key)
{
    return cells.getOrCreate(key, this);
}

GridCellPendingOps &Grid::ensureCellPendingOps(GridCell &cell)
{
    if (cell.pendingOpIndex == GridCell::INVALID_OP_INDEX)
    {
        const uint32_t index = static_cast<uint32_t>(cellsWithOperations.size());
        cell.pendingOpIndex = index;
        cellsWithOperations.push_back(&cell);
        if (scratch.cellPendingOps.size() <= index)
        {
            scratch.cellPendingOps.resize(index + 1);
        }
    }
    return scratch.cellPendingOps[cell.pendingOpIndex];
}

void Grid::queueCellAdd(GridCell &cell, Collider *collider)
{
    ensureCellPendingOps(cell).collidersToAdd.push_back(collider);
}

void Grid::queueCellRemove(GridCell &cell, Collider *collider)
{
    queueForEmptyCheck(&cell);
    ensureCellPendingOps(cell).collidersToRemove.push_back(collider);
}

void Grid::queueCellSync(GridCell &cell, Collider *collider)
{
    ensureCellPendingOps(cell).collidersToSync.push_back(collider);
}

void Grid::publishColliderRange(Collider *collider, const GridCellRange &range, GridCell *const *cached,
                                uint8_t cachedCount) noexcept
{
    std::copy_n(cached, cachedCount, collider->cachedCells);
    collider->cachedCellCount = cachedCount;
    collider->gridCellRange = range;
    collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
    collider->dirty &= ~Collider::Filter;
    expandActiveCellBounds(range);
}

void Grid::addColliderInternal(Collider *collider, const GridCellRange &range)
{
    PLATFORMATOR_LOG("Adding collider %s to grid cells in range (%d, %d) to (%d, %d)\n",
                     collider->getGameObject()->getName().c_str(), range.minX, range.minY, range.maxX, range.maxY);

    GridCell *cached[Collider::MAX_CACHED_GRID_CELLS];
    uint8_t cachedCount = 0;
    const bool canCache = rangeFitsCellCache(range);
    range.forEachCell([&](const GridCellKey &key) {
        auto &cell = getOrCreateCell(key);
        queueCellAdd(cell, collider);
        if (canCache)
            cached[cachedCount++] = &cell;
    });

    publishColliderRange(collider, range, cached, cachedCount);
    collider->setIsRegisteredInGrid(true);
}

void Grid::removeColliderInternal(Collider *collider)
{
    const GridCellRange &range = collider->getGridCellRange();

    PLATFORMATOR_LOG("Removing collider %s from grid cells in range (%d, %d) to (%d, %d)\n",
                     collider->getGameObject()->getName().c_str(), range.minX, range.minY, range.maxX, range.maxY);

    forEachCurrentCell(collider, range, [&](GridCell &cell) { queueCellRemove(cell, collider); });
    collider->cachedCellCount = 0;

    collider->invalidateFatBounds();
    collider->setIsRegisteredInGrid(false);
}

void Grid::expandActiveCellBounds(const GridCellRange &range) noexcept
{
    if (activeCellBoundsDirty)
    {
        return;
    }
    activeCellBounds.minX = std::min(activeCellBounds.minX, range.minX);
    activeCellBounds.maxX = std::max(activeCellBounds.maxX, range.maxX);
    activeCellBounds.minY = std::min(activeCellBounds.minY, range.minY);
    activeCellBounds.maxY = std::max(activeCellBounds.maxY, range.maxY);
}

void Grid::recomputeActiveCellBounds() const noexcept
{
    activeCellBounds = GridCellRange{};
    cells.forEach([this](const GridCellKey &key, const GridCell &) {
        activeCellBounds.minX = std::min(activeCellBounds.minX, key.x);
        activeCellBounds.maxX = std::max(activeCellBounds.maxX, key.x);
        activeCellBounds.minY = std::min(activeCellBounds.minY, key.y);
        activeCellBounds.maxY = std::max(activeCellBounds.maxY, key.y);
    });
    activeCellBoundsDirty = false;
}

void Grid::dequeuePairFromNarrowPhase(ColliderPair *pair)
{
    membership(pendingNarrowPhasePairs, pair, &ColliderPair::narrowPhaseQueueIndex, false);
}

namespace
{
inline bool pairNeedsNarrowPhaseCheck(const ColliderPair *pair) noexcept
{
    return pair->getCollision() != nullptr || pair->getObjectA()->overlapsTightBounds(*pair->getObjectB());
}
} // namespace

void Grid::queuePairsForCollider(Collider *collider)
{
    const std::vector<ColliderPair *> *touchingPairs = getTouchingPairs(collider);
    if (touchingPairs == nullptr)
    {
        return;
    }

    for (ColliderPair *pair : *touchingPairs)
    {
        if (!pair->getIsQueuedForNarrowPhase() && pairNeedsNarrowPhaseCheck(pair))
        {
            queuePairForNarrowPhase(pair);
        }
    }
}

void Grid::queuePairForNarrowPhase(ColliderPair *pair)
{
    membership(pendingNarrowPhasePairs, pair, &ColliderPair::narrowPhaseQueueIndex, true);
}

const std::vector<ColliderPair *> *Grid::getTouchingPairs(Collider *collider) const
{
    if (collider == nullptr || collider->adjacentPairs.empty())
    {
        return nullptr;
    }

    return &collider->adjacentPairs;
}

void Grid::clearPendingNarrowPhasePairs()
{
    // Workers consumed their own indices. Their fixed pointer batch lives through the serial reduction.
    pendingNarrowPhasePairs.clear();
}

void Grid::recordPairDelta(Collider *colliderA, Collider *colliderB, int delta)
{
    if (delta == 0)
    {
        return;
    }

    activePairDeltaCollector.record(colliderA, colliderB, delta);
    pairDeltasPending = true;
}

void Grid::applyPairWitnessDelta(Collider *colliderA, Collider *colliderB, int delta)
{
    if (delta == 0)
    {
        return;
    }

    if (delta > 0)
    {
        ColliderPair *pair = candidateCollisions.findOrEmplace(colliderA, colliderB);
        const bool firstWitness = pair->getWitnessCount() == 0;
        pair->addToWitnessCount(delta);
        if (firstWitness)
        {
            registerCandidatePair(pair);
        }
        return;
    }

    if (ColliderPair *pair = candidateCollisions.find(colliderA, colliderB))
    {
        pair->addToWitnessCount(delta);
        if (pair->getWitnessCount() <= 0)
        {
            unregisterCandidatePair(pair);
            candidateCollisions.erase(colliderA, colliderB);
        }
    }
}

void Grid::registerCandidatePair(ColliderPair *pair)
{
    for (Collider *endpoint : {pair->getObjectA(), pair->getObjectB()})
    {
        auto &adjacency = endpoint->adjacentPairs;
        adjacency.push_back(pair);
        pair->setAdjacencyIndex(endpoint, adjacency.size() - 1);
    }

    if (pairNeedsNarrowPhaseCheck(pair))
        queuePairForNarrowPhase(pair);
}

void Grid::unregisterCandidatePair(ColliderPair *pair)
{
    dequeuePairFromNarrowPhase(pair);
    for (Collider *endpoint : {pair->getObjectA(), pair->getObjectB()})
    {
        auto &adjacency = endpoint->adjacentPairs;
        if (pair->getAdjacencyIndex(endpoint) < adjacency.size())
        {
            swapRemoveIndexed(adjacency, pair, [endpoint](const ColliderPair *entry) {
                return entry->getAdjacencyIndex(endpoint);
            }, [endpoint](ColliderPair *entry, size_t index) {
                entry->setAdjacencyIndex(endpoint, index);
            });
        }
    }

    if (owner)
        owner->removePair(pair);
}

void Grid::applyCollectedPairDeltas()
{
    size_t totalNewDeltas = 0;
    size_t nonEmptyBuckets = 0;
    std::vector<PairDelta> *singleBucket = nullptr;
    for (auto &local : activePairDeltaCollector.localPairDeltas)
    {
        if (!local.empty())
        {
            totalNewDeltas += local.size();
            ++nonEmptyBuckets;
            singleBucket = &local;
        }
    }
    if (totalNewDeltas == 0)
    {
        pairDeltasPending = false;
        return;
    }

    std::vector<PairDelta> *deltas = singleBucket;
    if (nonEmptyBuckets > 1)
    {
        scratch.pairDeltas.clear();
        scratch.pairDeltas.reserve(totalNewDeltas);
        for (auto &local : activePairDeltaCollector.localPairDeltas)
        {
            if (!local.empty())
            {
                scratch.pairDeltas.insert(scratch.pairDeltas.end(), local.begin(), local.end());
                local.clear();
            }
        }
        deltas = &scratch.pairDeltas;
    }

    if (deltas->size() > 1)
    {
        const auto deltaLess = [](const PairDelta &a, const PairDelta &b) {
            if (a.sortKey != b.sortKey)
                return a.sortKey < b.sortKey;
            if (a.colliderA != b.colliderA)
                return a.colliderA < b.colliderA;
            return a.colliderB < b.colliderB;
        };
        std::sort(deltas->begin(), deltas->end(), deltaLess);
    }

    for (size_t i = 0; i < deltas->size();)
    {
        const auto first = (*deltas)[i];
        int delta = 0;
        do
        {
            delta += (*deltas)[i++].delta;
        } while (i < deltas->size() && (*deltas)[i].colliderA == first.colliderA &&
                 (*deltas)[i].colliderB == first.colliderB);
        if (delta)
            applyPairWitnessDelta(first.colliderA, first.colliderB, delta);
    }
    deltas->clear();
    pairDeltasPending = false;
}

bool Grid::containsCellPair(Collider *colliderA, Collider *colliderB) const
{
    const platformator_detail::CanonicalColliderPairKey pair(colliderA, colliderB);

    bool found = false;
    cells.forEach([&](const GridCellKey &, const GridCell &cell) {
        found = found || cell.getAABB()->pairsWithBothAxisOverlapping.contains(pair);
    });
    return found;
}

void Grid::flushDeferredPairDeltas()
{
    applyCollectedPairDeltas();
}

void Grid::syncColliderInternal(Collider *collider, const GridCellRange &newRange)
{
    const bool filter = (collider->dirty & Collider::Filter) != 0;
    const auto oldRange = collider->getGridCellRange();
    if (!filter && oldRange == newRange)
    {
        forEachCurrentCell(collider, newRange, [&](GridCell &cell) { queueCellSync(cell, collider); });
        collider->setFlag(ColliderFlags::BROADPHASE_SYNC_NEEDED, false);
        return;
    }

    GridCell *cached[Collider::MAX_CACHED_GRID_CELLS];
    uint8_t cachedCount = 0;
    const bool canCache = rangeFitsCellCache(newRange);

    const auto remove = [&](GridCell &cell) { queueCellRemove(cell, collider); };
    const auto add = [&](const GridCellKey &key) {
        auto &cell = getOrCreateCell(key);
        queueCellAdd(cell, collider);
        if (canCache)
            cached[cachedCount++] = &cell;
    };
    if (filter)
    {
        forEachCurrentCell(collider, oldRange, [&](GridCell &cell) {
            if (!newRange.contains(cell.getCellKey()))
            {
                queueForEmptyCheck(&cell);
            }
            ensureCellPendingOps(cell).collidersToRemove.push_back(collider);
        });
        newRange.forEachCell(add);
    }
    else if (collider->cachedCellCount > 0)
    {
        for (uint8_t i = 0; i < collider->cachedCellCount; ++i)
        {
            GridCell *cell = collider->cachedCells[i];
            if (newRange.contains(cell->getCellKey()))
            {
                queueCellSync(*cell, collider);
                if (canCache)
                    cached[cachedCount++] = cell;
            }
            else
            {
                remove(*cell);
            }
        }
        newRange.forEachDifference(oldRange, add);
    }
    else
    {
        const GridCellRange overlap = oldRange.intersection(newRange);
        oldRange.forEachOutside(overlap, [&](const GridCellKey &key) {
            if (auto *cell = cells.find(key))
                remove(*cell);
        });
        newRange.forEachOutside(overlap, add);
        if (overlap.getIsValid())
        {
            overlap.forEachCell([&](const GridCellKey &key) {
                if (auto *cell = cells.find(key))
                {
                    queueCellSync(*cell, collider);
                    if (canCache)
                        cached[cachedCount++] = cell;
                }
            });
        }
    }
    publishColliderRange(collider, newRange, cached, cachedCount);
}

void Grid::queueForEmptyCheck(GridCell *cell)
{
    if (cell->queuedForEmpty)
    {
        return;
    }

    potentiallyEmptyCells.push_back(cell);
    cell->queuedForEmpty = true;
}

void Grid::flushPendingCellUpdates()
{
    if (!hasPendingOperations())
        return;

    platformator_detail::runPhysicsWork([&] { flushPendingWork(); });
}

void Grid::flushRetiredColliders()
{
    if (pendingRetiredColliders.empty())
    {
        return;
    }

    size_t removedFromGrid = 0;
    for (Collider *collider : pendingRetiredColliders)
    {
        if (!collider->getIsRegisteredInPhysicsManager() && collider->getIsRegisteredInGrid())
        {
            removeColliderInternal(collider);
            ++removedFromGrid;
        }
    }
    pendingRetiredColliders.clear();

    if (removedFromGrid == 0)
    {
        return;
    }

    platformator_detail::runPhysicsWork([&] {
        flushDirtyCells(removedFromGrid);
        if (pairDeltasPending)
        {
            applyCollectedPairDeltas();
        }
        reclaimEmptyCells();
    });
}

// ============================================================================
// Deferred Flush Pipeline
// ============================================================================

size_t Grid::preparePendingColliders(bool hasWorkers)
{
    const size_t opCount = pendingColliderOperations.size();
    const bool runPrepParallel = hasWorkers && opCount >= GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD;
    const size_t prepChunkCount = runPrepParallel ? std::min<size_t>(32, (opCount + 63) / 64) : 1;
    if (scratch.structuralWorkChunks.size() < prepChunkCount)
    {
        scratch.structuralWorkChunks.resize(prepChunkCount);
    }

    float targetCellSize = cellSize;
    if (cells.empty() && opCount >= 32)
    {
        targetCellSize = selectQuantizedCellSize(pendingColliderOperations);
    }

    const auto runPrep = [&](float activeCellSize) {
        const auto prepRange = [&](size_t start, size_t end, std::vector<StructuralWorkItem> &structuralOut) {
            structuralOut.clear();
            for (size_t i = start; i < end; ++i)
            {
                Collider *collider = pendingColliderOperations[i];
                const bool registered = collider->getIsRegisteredInGrid();
                GridCellRange nextRange = collider->getGridCellRange();
                if (collider->getIsRegisteredInPhysicsManager() &&
                    (!registered || (collider->dirty & Collider::Geometry) || collider->isBroadPhaseSyncNeeded()))
                {
                    nextRange = collider->prepareSyncFromCache(activeCellSize);
                }
                if (!collider->getIsRegisteredInPhysicsManager() || !registered || collider->isBroadPhaseSyncNeeded() ||
                    (collider->dirty & Collider::Filter) != 0)
                {
                    structuralOut.push_back(StructuralWorkItem{collider, nextRange});
                }
            }
        };

        if (!runPrepParallel)
        {
            prepRange(0, opCount, scratch.structuralWorkChunks[0]);
        }
        else
        {
            tbb::parallel_for(size_t(0), prepChunkCount, [&](size_t chunkIdx) {
                const auto [start, end] = platformator_detail::balancedChunkRange(chunkIdx, opCount, prepChunkCount);
                prepRange(start, end, scratch.structuralWorkChunks[chunkIdx]);
            });
        }
    };

    if (targetCellSize < cellSize)
    {
        try
        {
            runPrep(targetCellSize);
            cellSize = targetCellSize;
        }
        catch (const std::out_of_range &)
        {
            runPrep(cellSize);
        }
    }
    else
    {
        runPrep(targetCellSize);
        cellSize = targetCellSize;
    }
    return prepChunkCount;
}

void Grid::applyStructuralColliderOps(size_t prepChunkCount)
{
    for (size_t c = 0; c < prepChunkCount; ++c)
    {
        for (const StructuralWorkItem &item : scratch.structuralWorkChunks[c])
        {
            Collider *collider = item.collider;
            if (!collider->getIsRegisteredInPhysicsManager())
            {
                if (collider->getIsRegisteredInGrid())
                    removeColliderInternal(collider);
                continue;
            }
            if (!collider->getIsRegisteredInGrid())
                addColliderInternal(collider, item.nextRange);
            else if (collider->isBroadPhaseSyncNeeded() || (collider->dirty & Collider::Filter))
                syncColliderInternal(collider, item.nextRange);
        }
    }
}

void Grid::reclaimEmptyCells()
{
    for (auto *cell : potentiallyEmptyCells)
    {
        const GridCellKey key = cell->getCellKey();
        cell->queuedForEmpty = false;
        if (removeGridCellIfEmpty(cell) && !activeCellBoundsDirty &&
            (key.x <= activeCellBounds.minX || key.x >= activeCellBounds.maxX ||
             key.y <= activeCellBounds.minY || key.y >= activeCellBounds.maxY))
        {
            activeCellBoundsDirty = true;
        }
    }
    potentiallyEmptyCells.clear();
}

void Grid::maybeResizeGrid()
{
    if (resizeCooldown > 0)
    {
        --resizeCooldown;
    }
    else if (owner != nullptr && !cells.empty())
    {
        const auto &allColliders = owner->getColliders();
        const size_t totalColliders = allColliders.size();
        if (totalColliders >= 128 && totalColliders >= cells.size() * 96)
        {
            const float desiredCellSize = selectQuantizedCellSize(allColliders);
            resizeCooldown = 120;
            if (desiredCellSize <= cellSize * 0.5f)
            {
                rebuildGridForCellSize(desiredCellSize);
            }
        }
    }
}

void Grid::queueNarrowPhasePairsSerial()
{
    const size_t opCount = pendingColliderOperations.size();
    for (size_t i = 0; i < opCount; ++i)
    {
        Collider *collider = pendingColliderOperations[i];
        if (collider->getIsRegisteredInPhysicsManager() && (collider->dirty & Collider::Geometry) != 0)
        {
            queuePairsForCollider(collider);
        }
        collider->gridQueueIndex = Collider::INVALID_INDEX;
        collider->dirty = 0;
    }
}

void Grid::queueNarrowPhasePairsParallel(bool useUniformChunks, size_t totalAdjacentPairs)
{
    buildPairQueueRanges(useUniformChunks, totalAdjacentPairs);

    // Workers claim pairs in serial order without writing pair or collider indices.
    collectNarrowPhasePairs();
    publishNarrowPhasePairs();
}

void Grid::buildPairQueueRanges(bool useUniformChunks, size_t totalAdjacentPairs)
{
    const size_t opCount = pendingColliderOperations.size();
    scratch.pairQueueRanges.clear();
    if (useUniformChunks)
    {
        const size_t chunkCount = std::min<size_t>(32, (opCount + 127) / 128);
        for (size_t c = 0; c < chunkCount; ++c)
        {
            scratch.pairQueueRanges.push_back(platformator_detail::balancedChunkRange(c, opCount, chunkCount));
        }
    }
    else
    {
        const size_t targetPerChunk = std::max<size_t>(2048, (totalAdjacentPairs + 31) / 32);
        size_t chunkStart = 0;
        size_t chunkWeight = 0;
        for (size_t idx = 0; idx < opCount; ++idx)
        {
            Collider *collider = pendingColliderOperations[idx];
            if (collider->getIsRegisteredInPhysicsManager() && (collider->dirty & Collider::Geometry) != 0)
            {
                chunkWeight += collider->adjacentPairs.size();
            }
            if (chunkWeight >= targetPerChunk && scratch.pairQueueRanges.size() < 63)
            {
                scratch.pairQueueRanges.emplace_back(chunkStart, idx + 1);
                chunkStart = idx + 1;
                chunkWeight = 0;
            }
        }
        if (chunkStart < opCount)
        {
            scratch.pairQueueRanges.emplace_back(chunkStart, opCount);
        }
    }
}

void Grid::collectNarrowPhasePairs()
{
    const size_t chunkCount = scratch.pairQueueRanges.size();
    if (scratch.pairQueueChunks.size() < chunkCount)
    {
        scratch.pairQueueChunks.resize(chunkCount);
    }

    // The earliest eligible queued endpoint owns each pair.
    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
        auto &local = scratch.pairQueueChunks[chunkIdx];
        local.clear();
        const auto [start, end] = scratch.pairQueueRanges[chunkIdx];
        for (size_t idx = start; idx < end; ++idx)
        {
            Collider *collider = pendingColliderOperations[idx];
            if (!collider->getIsRegisteredInPhysicsManager() || (collider->dirty & Collider::Geometry) == 0 ||
                collider->adjacentPairs.empty())
            {
                continue;
            }
            const auto &adj = collider->adjacentPairs;
            const size_t adjCount = adj.size();
            const float cMinX = collider->getTightMinX();
            const float cMaxX = collider->getTightMaxX();
            const float cMinY = collider->getTightMinY();
            const float cMaxY = collider->getTightMaxY();
            for (size_t j = 0; j < adjCount; ++j)
            {
                ColliderPair *pair = adj[j];
                if (pair->getIsQueuedForNarrowPhase())
                {
                    continue;
                }
                const Collider *other = pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
                const bool otherQueuedEarlier =
                    (other->dirty & Collider::Geometry) != 0 && static_cast<size_t>(other->gridQueueIndex) < idx;
                if (!otherQueuedEarlier &&
                    (pair->getCollision() != nullptr || other->overlapsTightBounds(cMinX, cMaxX, cMinY, cMaxY)))
                {
                    local.push_back(pair);
                }
            }
        }
    });
}

void Grid::publishNarrowPhasePairs()
{
    const size_t chunkCount = scratch.pairQueueRanges.size();
    // Prefix offsets publish the collected ranges in exact serial order.
    scratch.pairQueueOffsets.resize(chunkCount);
    size_t writeOffset = pendingNarrowPhasePairs.size();
    for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx)
    {
        scratch.pairQueueOffsets[chunkIdx] = writeOffset;
        writeOffset += scratch.pairQueueChunks[chunkIdx].size();
    }
    const bool hasWrites = writeOffset > pendingNarrowPhasePairs.size();
    if (hasWrites)
    {
        pendingNarrowPhasePairs.resize(writeOffset);
    }

    // All workers have finished reading collider indices before this pass clears them.
    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
        if (hasWrites)
        {
            const auto &local = scratch.pairQueueChunks[chunkIdx];
            const size_t localCount = local.size();
            size_t outIdx = scratch.pairQueueOffsets[chunkIdx];
            for (size_t j = 0; j < localCount; ++j)
            {
                ColliderPair *pair = local[j];
                pair->setNarrowPhaseQueueIndex(outIdx);
                pendingNarrowPhasePairs[outIdx] = pair;
                ++outIdx;
            }
        }
        const auto [start, end] = scratch.pairQueueRanges[chunkIdx];
        for (size_t idx = start; idx < end; ++idx)
        {
            Collider *collider = pendingColliderOperations[idx];
            collider->gridQueueIndex = Collider::INVALID_INDEX;
            collider->dirty = 0;
        }
    });
}

void Grid::flushPendingWork()
{
    const size_t opCount = pendingColliderOperations.size();
    const size_t retiredCount = pendingRetiredColliders.size();
    const bool hasWorkers = PhysicsManager::hasParallelPhysicsWorkers();

    size_t prepChunkCount = 0;
    if (opCount > 0)
    {
        prepChunkCount = preparePendingColliders(hasWorkers);
    }
    for (Collider *collider : pendingRetiredColliders)
    {
        if (!collider->getIsRegisteredInPhysicsManager() && collider->getIsRegisteredInGrid())
        {
            removeColliderInternal(collider);
        }
    }
    pendingRetiredColliders.clear();
    if (prepChunkCount > 0)
    {
        applyStructuralColliderOps(prepChunkCount);
    }

    flushDirtyCells(opCount + retiredCount);
    if (pairDeltasPending)
    {
        applyCollectedPairDeltas();
    }
    reclaimEmptyCells();
    maybeResizeGrid();

    if (opCount > 0)
    {
        queuePendingNarrowPhasePairs(opCount, hasWorkers);
        pendingColliderOperations.clear();
    }
}

void Grid::queuePendingNarrowPhasePairs(size_t operationCount, bool hasWorkers)
{
    if (!hasWorkers || candidateCollisions.size() == 0)
    {
        queueNarrowPhasePairsSerial();
        return;
    }
    if (operationCount >= 1024)
    {
        queueNarrowPhasePairsParallel(/*useUniformChunks=*/true, 0);
        return;
    }

    size_t totalAdjacentPairs = 0;
    for (auto *collider : pendingColliderOperations)
    {
        if (collider->getIsRegisteredInPhysicsManager() && (collider->dirty & Collider::Geometry) != 0)
        {
            totalAdjacentPairs += collider->adjacentPairs.size();
        }
    }

    if (totalAdjacentPairs >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD)
        queueNarrowPhasePairsParallel(/*useUniformChunks=*/false, totalAdjacentPairs);
    else
        queueNarrowPhasePairsSerial();
}

void Grid::clearAll()
{
    const auto resetCollider = [](Collider *collider) {
        collider->setIsRegisteredInGrid(false);
        collider->invalidateFatBounds();
        collider->dirty = 0;
        collider->cachedCellCount = 0;
        collider->adjacentPairs.clear();
    };
    for (Collider *collider : pendingColliderOperations)
    {
        resetCollider(collider);
        collider->gridQueueIndex = Collider::INVALID_INDEX;
    }
    for (Collider *collider : pendingRetiredColliders)
    {
        resetCollider(collider);
    }
    if (owner != nullptr)
    {
        for (Collider *collider : owner->getColliders())
        {
            resetCollider(collider);
        }
    }
    else
    {
        cells.forEach([&](const GridCellKey &, GridCell &cell) {
            cell.getAABB()->forEachRegisteredCollider(resetCollider);
        });
        candidateCollisions.forEach([](const ColliderPair &pair) {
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
    pendingRetiredColliders.clear();
    scratch.clear();
    for (auto &local : activePairDeltaCollector.localPairDeltas)
    {
        local.clear();
    }
    activeCellBounds = GridCellRange{};
    activeCellBoundsDirty = false;
    pairDeltasPending = false;
    cellSize = GRID_CELL_SIZE;
    resizeCooldown = 0;
}

void Grid::queueAddCollider(Collider *collider)
{
    queueCollider(collider);
    collider->dirty |= Collider::Geometry;
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedAddCount, 1);
}

void Grid::queueRemoveCollider(Collider *collider)
{
    membership(pendingColliderOperations, collider, &Collider::gridQueueIndex, false);
    collider->dirty = 0;
    if (collider->getIsRegisteredInGrid())
    {
        pendingRetiredColliders.push_back(collider);
    }
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedRemoveCount, 1);
}

void Grid::queueSyncCollider(Collider *collider)
{
    if (queueCollider(collider))
    {
        PLATFORMATOR_BENCH_ADD_COUNTER(QueuedSyncCount, 1);
    }
}
bool Grid::queueCollider(Collider *collider)
{
    return membership(pendingColliderOperations, collider, &Collider::gridQueueIndex, true);
}
