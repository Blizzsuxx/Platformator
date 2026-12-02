#include "physics/broadphase/grid.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/membership.h"
#include "core/vectorcapacity.h"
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
    return width > 0 && height > 0 && width * height <= static_cast<int64_t>(Collider::MAX_CACHED_GRID_CELLS);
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
        if (c == nullptr || (!c->desiredInGrid && !c->getIsRegisteredInGrid()))
        {
            continue;
        }
        const float w = c->getTightMaxX() - c->getTightMinX();
        const float h = c->getTightMaxY() - c->getTightMinY();
        const float extent = std::max(w, h);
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
    const bool runCellsParallel =
        PhysicsManager::hasParallelPhysicsWorkers() &&
        (cellsWithOperations.size() >= GRID_CELL_FLUSH_PARALLEL_THRESHOLD ||
         (cellsWithOperations.size() >= GRID_CELL_FLUSH_DENSE_MIN_CELLS &&
          operationWeight >= GRID_UPDATE_PARALLEL_THRESHOLD));
    try
    {
        if (runCellsParallel)
        {
            tbb::parallel_for(size_t(0), cellsWithOperations.size(),
                              [&](size_t i) { cellsWithOperations[i]->flushPendingOperations(); });
        }
        else
        {
            for (auto *cell : cellsWithOperations)
                cell->flushPendingOperations();
        }
    }
    catch (...)
    {
        // Completed cells can be queued again on retry. Keep each pending cell in the list once.
        std::erase_if(cellsWithOperations, [](const GridCell *cell) { return !cell->isQueuedForOperations(); });
        throw;
    }
    cellsWithOperations.clear();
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
        if (collider != nullptr && collider->getIsRegisteredInGrid())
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
    try
    {
        forEachIndexParallelOrSerial(registered.size(), GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD,
                                     [&](size_t i) { registered[i]->calculateGridCellRange(newCellSize); });
    }
    catch (const std::out_of_range &)
    {
        for (Collider *collider : registered)
        {
            collider->gridCellRangeCache = collider->gridCellRange;
        }
        return;
    }

    // Cancel old cell witnesses so matching pairs survive intact with zero enter/exit churn.
    pairDeltasPending = true;
    candidateCollisions.forEach([this](const ColliderPair &pair) {
        recordPairDelta(pair.getObjectA(), pair.getObjectB(), -pair.getWitnessCount());
    });

    for (Collider *collider : registered)
    {
        collider->cachedCellCount = 0;
    }
    cells.clear();
    potentiallyEmptyCells.clear();
    cellsWithOperations.clear();
    activeCellBounds = GridCellRange{};
    activeCellBoundsDirty = false;
    cellSize = newCellSize;

    for (Collider *collider : registered)
    {
        addColliderInternal(collider);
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

GridCell *Grid::findCell(const GridCellKey &key)
{
    return cells.find(key);
}

GridCell &Grid::getOrCreateCell(const GridCellKey &key)
{
    bool created = false;
    auto &cell = cells.getOrCreate(key, this, [&] {
        platformator_detail::reserveForAppend(potentiallyEmptyCells, 1);
        created = true;
    });
    if (created)
        queueForEmptyCheck(&cell);
    return cell;
}

void Grid::queueCellOperation(GridCell &cell, std::vector<Collider *> &queue, Collider *collider)
{
    queueForOperations(&cell);
    if (&queue == &cell.collidersToRemove)
        queueForEmptyCheck(&cell);
    auto &undo = scratch.cellQueuesToRollback;
    platformator_detail::reserveForAppend(undo, 1);
    queue.push_back(collider);
    undo.push_back(&queue);
}

void Grid::publishColliderRange(Collider *collider, GridCell *const *cached, uint8_t cachedCount) noexcept
{
    std::copy_n(cached, cachedCount, collider->cachedCells);
    collider->cachedCellCount = cachedCount;
    collider->updateGridCellRange();
    collider->broadPhaseSyncNeeded = false;
    collider->dirty &= ~Collider::Filter;
    expandActiveCellBounds(collider->getGridCellRange());
}

void Grid::addColliderInternal(Collider *collider)
{
    const auto &range = collider->getGridCellRangeCache();

    PLATFORMATOR_LOG("Adding collider %s to grid cells in range (%d, %d) to (%d, %d)\n",
                     collider->getGameObject()->getName().c_str(), range.minX, range.minY, range.maxX, range.maxY);

    GridCell *cached[Collider::MAX_CACHED_GRID_CELLS];
    uint8_t cachedCount = 0;
    const bool canCache = rangeFitsCellCache(range);
    queueColliderCellOperations([&] {
        range.forEachCell([&](const GridCellKey &key) {
            auto &cell = getOrCreateCell(key);
            queueCellOperation(cell, cell.collidersToAdd, collider);
            if (canCache)
                cached[cachedCount++] = &cell;
        });
    });

    publishColliderRange(collider, cached, cachedCount);
    collider->setIsRegisteredInGrid(true);
}

void Grid::removeColliderInternal(Collider *collider)
{
    const GridCellRange &range = collider->getGridCellRange();

    PLATFORMATOR_LOG("Removing collider %s from grid cells in range (%d, %d) to (%d, %d)\n",
                     collider->getGameObject()->getName().c_str(), range.minX, range.minY, range.maxX, range.maxY);

    queueColliderCellOperations([&] {
        forEachCurrentCell(collider, range, [&](GridCell &cell) {
            queueCellOperation(cell, cell.collidersToRemove, collider);
        });
    });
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
    if (pair == nullptr)
    {
        return;
    }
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
        if (pair != nullptr && !pair->getIsQueuedForNarrowPhase() && pairNeedsNarrowPhaseCheck(pair))
        {
            queuePairForNarrowPhase(pair);
        }
    }
}

void Grid::queuePairForNarrowPhase(ColliderPair *pair)
{
    if (pair == nullptr)
    {
        return;
    }
    membership(pendingNarrowPhasePairs, pair, &ColliderPair::narrowPhaseQueueIndex, true);
}

const std::vector<ColliderPair *> *Grid::getPendingNarrowPhasePairs() const
{
    return &pendingNarrowPhasePairs;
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
        if (firstWitness)
        {
            // Reserve both endpoints' adjacency storage and narrow-phase queue before publishing.
            try
            {
                platformator_detail::reserveForAppend(pair->getObjectA()->adjacentPairs, 1);
                platformator_detail::reserveForAppend(pair->getObjectB()->adjacentPairs, 1);
                if (pairNeedsNarrowPhaseCheck(pair))
                {
                    platformator_detail::reserveForAppend(pendingNarrowPhasePairs, 1);
                }
            }
            catch (...)
            {
                candidateCollisions.erase(colliderA, colliderB);
                throw;
            }
            pair->addToWitnessCount(delta);
            registerCandidatePair(pair);
            return;
        }
        pair->addToWitnessCount(delta);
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

bool Grid::hasPendingPairDeltas() const noexcept
{
    return pairDeltasPending;
}

void Grid::applyCollectedPairDeltas()
{
    if (scratch.pairDeltaCursor >= scratch.pairDeltas.size())
    {
        scratch.pairDeltas.clear();
        scratch.pairDeltaCursor = 0;
    }

    size_t totalNewDeltas = 0;
    for (const auto &local : activePairDeltaCollector.localPairDeltas)
    {
        totalNewDeltas += local.size();
    }
    if (totalNewDeltas > 0)
    {
        if (scratch.pairDeltaCursor > 0)
        {
            scratch.pairDeltas.erase(scratch.pairDeltas.begin(),
                                     scratch.pairDeltas.begin() + static_cast<std::ptrdiff_t>(scratch.pairDeltaCursor));
            scratch.pairDeltaCursor = 0;
        }
        // Reserve before clearing per-thread buffers so allocation failure preserves all deltas for retry.
        platformator_detail::reserveForAppend(scratch.pairDeltas, totalNewDeltas);
        for (auto &local : activePairDeltaCollector.localPairDeltas)
        {
            scratch.pairDeltas.insert(scratch.pairDeltas.end(), local.begin(), local.end());
            local.clear();
        }
        const auto deltaLess = [](const PairDelta &a, const PairDelta &b) {
            if (a.sortKey != b.sortKey)
                return a.sortKey < b.sortKey;
            if (a.colliderA != b.colliderA)
                return a.colliderA < b.colliderA;
            return a.colliderB < b.colliderB;
        };
        if (scratch.pairDeltas.size() >= PAIR_DELTA_PARALLEL_SORT_THRESHOLD &&
            PhysicsManager::hasParallelPhysicsWorkers())
        {
            tbb::parallel_sort(scratch.pairDeltas.begin(), scratch.pairDeltas.end(), deltaLess);
        }
        else
        {
            std::sort(scratch.pairDeltas.begin(), scratch.pairDeltas.end(), deltaLess);
        }
    }

    if (scratch.pairDeltaCursor >= scratch.pairDeltas.size())
    {
        pairDeltasPending = false;
        return;
    }

    while (scratch.pairDeltaCursor < scratch.pairDeltas.size())
    {
        size_t i = scratch.pairDeltaCursor;
        const auto first = scratch.pairDeltas[i];
        int delta = 0;
        do
        {
            delta += scratch.pairDeltas[i++].delta;
        } while (i < scratch.pairDeltas.size() && scratch.pairDeltas[i].colliderA == first.colliderA &&
                 scratch.pairDeltas[i].colliderB == first.colliderB);
        if (delta)
            applyPairWitnessDelta(first.colliderA, first.colliderB, delta);
        scratch.pairDeltaCursor = i;
    }
    scratch.pairDeltas.clear();
    scratch.pairDeltaCursor = 0;
    pairDeltasPending = false;
}

const Grid::CellMap &Grid::getCells() const
{
    return cells;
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

size_t Grid::getCandidatePairCount() const
{
    return candidateCollisions.size();
}

void Grid::flushDeferredPairDeltas()
{
    applyCollectedPairDeltas();
}

void Grid::syncColliderInternal(Collider *collider)
{
    const bool filter = (collider->dirty & Collider::Filter) != 0;
    const auto oldRange = collider->getGridCellRange();
    const auto newRange = collider->getGridCellRangeCache();
    if (!filter && oldRange == newRange)
    {
        queueColliderCellOperations([&] {
            forEachCurrentCell(collider, newRange, [&](GridCell &cell) {
                queueCellOperation(cell, cell.collidersToSync, collider);
            });
        });
        collider->broadPhaseSyncNeeded = false;
        return;
    }

    GridCell *cached[Collider::MAX_CACHED_GRID_CELLS];
    uint8_t cachedCount = 0;
    const bool canCache = rangeFitsCellCache(newRange);

    const auto findOldCell = [&](const GridCellKey &key) -> GridCell * {
        for (uint8_t i = 0; i < collider->cachedCellCount; ++i)
        {
            if (collider->cachedCells[i]->getCellKey() == key)
            {
                return collider->cachedCells[i];
            }
        }
        return findCell(key);
    };

    const auto remove = [&](GridCell &cell) {
        queueCellOperation(cell, cell.collidersToRemove, collider);
    };
    const auto add = [&](const GridCellKey &key) {
        auto &cell = getOrCreateCell(key);
        queueCellOperation(cell, cell.collidersToAdd, collider);
        if (canCache)
            cached[cachedCount++] = &cell;
    };
    queueColliderCellOperations([&] {
        if (filter)
        {
            forEachCurrentCell(collider, oldRange, remove);
            newRange.forEachCell(add);
            return;
        }
        oldRange.forEachDifference(newRange, [&](const GridCellKey &key) {
            if (auto *cell = findOldCell(key))
                remove(*cell);
        });
        newRange.forEachDifference(oldRange, add);
        newRange.forEachSame(oldRange, [&](const GridCellKey &key) {
            if (auto *cell = findOldCell(key))
            {
                queueCellOperation(*cell, cell->collidersToSync, collider);
                if (canCache)
                    cached[cachedCount++] = cell;
            }
        });
    });
    publishColliderRange(collider, cached, cachedCount);
}

void Grid::queueForEmptyCheck(GridCell *cell)
{
    if (cell->isQueuedForEmpty())
    {
        return;
    }

    potentiallyEmptyCells.push_back(cell);
    cell->markQueuedForEmpty();
}

void Grid::flushPendingCellUpdates()
{
    if (pendingColliderOperations.empty() && cellsWithOperations.empty() && potentiallyEmptyCells.empty() &&
        !hasPendingPairDeltas())
        return;

    platformator_detail::runPhysicsWork([&] { flushPendingWork(); });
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

    const auto prepRange = [&](size_t start, size_t end, std::vector<Collider *> &structuralOut) {
        structuralOut.clear();
        for (size_t i = start; i < end; ++i)
        {
            if (i + 4 < end)
            {
                platformator_detail::prefetchRead(pendingColliderOperations[i + 4]);
            }
            Collider *collider = pendingColliderOperations[i];
            const bool registered = collider->getIsRegisteredInGrid();
            if (collider->desiredInGrid && (!registered || (collider->dirty & Collider::Geometry)))
            {
                collider->prepareSyncFromCache(cellSize);
            }
            if (!collider->desiredInGrid || !registered || collider->broadPhaseSyncNeeded ||
                (collider->dirty & (Collider::Filter | Collider::Response)) != 0)
            {
                structuralOut.push_back(collider);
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

    if (cells.empty() && opCount >= 32)
    {
        const float desiredCellSize = selectQuantizedCellSize(pendingColliderOperations);
        if (desiredCellSize != cellSize)
        {
            const float previousCellSize = cellSize;
            try
            {
                forEachIndexParallelOrSerial(opCount, GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD, [&](size_t i) {
                    Collider *collider = pendingColliderOperations[i];
                    if (collider->desiredInGrid)
                    {
                        collider->calculateGridCellRange(desiredCellSize);
                    }
                });
                cellSize = desiredCellSize;
            }
            catch (const std::out_of_range &)
            {
                forEachIndexParallelOrSerial(opCount, GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD, [&](size_t i) {
                    Collider *collider = pendingColliderOperations[i];
                    if (collider->desiredInGrid)
                    {
                        collider->calculateGridCellRange(previousCellSize);
                    }
                });
            }
        }
    }
    return prepChunkCount;
}

void Grid::applyStructuralColliderOps(size_t prepChunkCount)
{
    scratch.responseDirtyColliders.clear();
    for (size_t c = 0; c < prepChunkCount; ++c)
    {
        for (Collider *collider : scratch.structuralWorkChunks[c])
        {
            if (!collider->desiredInGrid)
            {
                if (collider->getIsRegisteredInGrid())
                    removeColliderInternal(collider);
                continue;
            }
            if (!collider->getIsRegisteredInGrid())
                addColliderInternal(collider);
            else if (collider->broadPhaseSyncNeeded || (collider->dirty & Collider::Filter))
                syncColliderInternal(collider);
            if (owner && (collider->dirty & Collider::Response))
                scratch.responseDirtyColliders.push_back(collider);
        }
    }
}

void Grid::reclaimEmptyCellsAndMaybeResize()
{
    for (auto *cell : potentiallyEmptyCells)
    {
        const GridCellKey key = cell->getCellKey();
        const bool wasBoundary =
            !activeCellBoundsDirty &&
            (key.x <= activeCellBounds.minX || key.x >= activeCellBounds.maxX ||
             key.y <= activeCellBounds.minY || key.y >= activeCellBounds.maxY);
        cell->clearQueuedForEmpty();
        if (removeGridCellIfEmpty(cell) && wasBoundary)
        {
            activeCellBoundsDirty = true;
        }
    }
    potentiallyEmptyCells.clear();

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
        if (i + 4 < opCount)
        {
            platformator_detail::prefetchRead(pendingColliderOperations[i + 4]);
        }
        Collider *collider = pendingColliderOperations[i];
        if (collider->desiredInGrid)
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
            if (collider->desiredInGrid)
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
            if (idx + 2 < end)
            {
                platformator_detail::prefetchRead(pendingColliderOperations[idx + 2]);
            }
            Collider *collider = pendingColliderOperations[idx];
            if (!collider->desiredInGrid || collider->adjacentPairs.empty())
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
                if (j + 4 < adjCount)
                {
                    platformator_detail::prefetchRead(adj[j + 4]);
                }
                ColliderPair *pair = adj[j];
                if (pair == nullptr || pair->getIsQueuedForNarrowPhase())
                {
                    continue;
                }
                const Collider *other = pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
                if ((!other->desiredInGrid || static_cast<size_t>(other->gridQueueIndex) > idx) &&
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
                if (j + 4 < localCount)
                {
                    platformator_detail::prefetchWrite(local[j + 4]);
                }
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
    const bool hasWorkers = PhysicsManager::hasParallelPhysicsWorkers();

    const size_t prepChunkCount = preparePendingColliders(hasWorkers);
    applyStructuralColliderOps(prepChunkCount);

    if (!cellsWithOperations.empty())
    {
        pairDeltasPending = true;
        flushDirtyCells(opCount);
    }
    if (hasPendingPairDeltas())
    {
        applyCollectedPairDeltas();
    }
    reclaimEmptyCellsAndMaybeResize();

    if (owner && !scratch.responseDirtyColliders.empty())
    {
        for (auto *collider : scratch.responseDirtyColliders)
        {
            owner->refreshResponse(collider);
        }
        scratch.responseDirtyColliders.clear();
    }

    queuePendingNarrowPhasePairs(opCount, hasWorkers);
    pendingColliderOperations.clear();
}

void Grid::queuePendingNarrowPhasePairs(size_t operationCount, bool hasWorkers)
{
    if (!hasWorkers)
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
        if (collider->desiredInGrid)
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
    for (Collider *collider : pendingColliderOperations)
    {
        collider->setIsRegisteredInGrid(false);
        collider->invalidateFatBounds();
        collider->desiredInGrid = false;
        collider->dirty = 0;
        collider->gridQueueIndex = Collider::INVALID_INDEX;
        collider->cachedCellCount = 0;
    }
    cells.forEach([](const GridCellKey &, GridCell &cell) {
        cell.getAABB()->forEachRegisteredCollider([](Collider *collider) {
            collider->setIsRegisteredInGrid(false);
            collider->invalidateFatBounds();
            collider->desiredInGrid = false;
            collider->dirty = 0;
            collider->cachedCellCount = 0;
        });
    });
    candidateCollisions.forEach([](const ColliderPair &pair) {
        pair.getObjectA()->adjacentPairs.clear();
        pair.getObjectB()->adjacentPairs.clear();
    });
    cells.clear();
    candidateCollisions.clear();
    pendingNarrowPhasePairs.clear();
    potentiallyEmptyCells.clear();
    cellsWithOperations.clear();
    pendingColliderOperations.clear();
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

void Grid::queueForOperations(GridCell *cell)
{
    if (cell->isQueuedForOperations())
    {
        return;
    }

    cellsWithOperations.push_back(cell);
    cell->markQueuedForOperations();
}

void Grid::queueAddCollider(Collider *collider)
{
    queueCollider(collider);
    collider->desiredInGrid = true;
    collider->dirty |= Collider::Geometry;
    PLATFORMATOR_BENCH_ADD_COUNTER(QueuedAddCount, 1);
}

void Grid::queueRemoveCollider(Collider *collider)
{
    queueCollider(collider);
    collider->desiredInGrid = false;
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
    if (collider->gridQueueIndex != Collider::INVALID_INDEX)
        return false;
    const auto index = static_cast<uint32_t>(pendingColliderOperations.size());
    pendingColliderOperations.push_back(collider);
    collider->gridQueueIndex = index;
    return true;
}
