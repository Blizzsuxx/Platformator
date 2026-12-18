#pragma once

#include <oneapi/tbb/enumerable_thread_specific.h>

#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "core/constants.h"
#include "physics/broadphase/gridcell.h"
#include "physics/broadphase/gridmaps.h"

struct PairDelta {
    uint64_t sortKey;
    Collider* colliderA;
    Collider* colliderB;
    int delta;

    bool operator<(const PairDelta& other) const noexcept {
        if (sortKey != other.sortKey) {
            return sortKey < other.sortKey;
        }
        if (colliderA != other.colliderA) {
            return std::less<const Collider*>{}(colliderA, other.colliderA);
        }
        return std::less<const Collider*>{}(colliderB, other.colliderB);
    }
};

struct PairDeltaCollector {
    tbb::enumerable_thread_specific<std::vector<PairDelta>> localPairDeltas;

    static void recordTo(std::vector<PairDelta>& sink, Collider* colliderA, Collider* colliderB,
                         int delta) {
        uint32_t slotA = colliderA->getHandle().slot;
        uint32_t slotB = colliderB->getHandle().slot;
        if (slotB < slotA ||
            (slotB == slotA && std::less<const Collider*>{}(colliderB, colliderA))) {
            std::swap(colliderA, colliderB);
            std::swap(slotA, slotB);
        }
        const uint64_t sortKey =
            (static_cast<uint64_t>(slotA) << 32) | static_cast<uint64_t>(slotB);
        sink.push_back(PairDelta{sortKey, colliderA, colliderB, delta});
    }

    void record(Collider* colliderA, Collider* colliderB, int delta) {
        recordTo(localPairDeltas.local(), colliderA, colliderB, delta);
    }
};

class Grid {
    friend class AABB;
    friend class PhysicsManager;

   public:
    using CellMap = FlatCellMap;

    explicit Grid(PhysicsManager* owner = nullptr);
    ~Grid() = default;

    [[nodiscard]] static float validateSceneColliders(const std::vector<Collider*>& colliders);
    void initializeCellSize(float size) noexcept;

    const CellMap& getCells() const noexcept {
        return cells;
    }

    float getCellSize() const noexcept {
        return cellSize.value_or(GRID_CELL_SIZE);
    }

    bool containsCellPair(Collider* colliderA, Collider* colliderB) const;

    bool containsCandidatePair(Collider* colliderA, Collider* colliderB) const noexcept {
        return candidateCollisions.find(colliderA, colliderB) != nullptr;
    }

    const FlatCandidatePairPool& getCandidatePairPool() const noexcept {
        return candidateCollisions;
    }

    size_t getCandidatePairCount() const noexcept {
        return candidateCollisions.size();
    }

    void clearPendingNarrowPhasePairs();

    const std::vector<ColliderPair*>& getPendingNarrowPhasePairs() const noexcept {
        return pendingNarrowPhasePairs;
    }

    enum class ChangeScope { All, RetirementsOnly };

    void mergePairWitnessDeltas();
    void applyPendingChanges(ChangeScope scope = ChangeScope::All);

    bool hasPendingChanges(ChangeScope scope = ChangeScope::All) const noexcept {
        if (scope == ChangeScope::RetirementsOnly) {
            return !pendingRetiredColliders.empty();
        }
        return !pendingColliderOperations.empty() || !pendingRetiredColliders.empty() ||
               !cellsWithOperations.empty() || !potentiallyEmptyCells.empty() || pairDeltasPending;
    }

    void clearAll();

    const GridCellRange& getActiveCellBounds() const noexcept {
        return activeCellBounds;
    }

   private:
    void queueSyncCollider(Collider* collider);
    void queueRemoveCollider(Collider* collider);
    void queueAddCollider(Collider* collider);

    struct StructuralWorkItem {
        Collider* collider;
        GridCellRange nextRange;
    };

    struct FlushScratch {
        std::vector<PairDelta> pairDeltas;
        std::vector<GridCellPendingOps> cellPendingOps;
        tbb::enumerable_thread_specific<AABB::BatchScratch> batchAddScratch;
        std::vector<std::vector<StructuralWorkItem>> structuralWorkChunks;
        std::vector<std::vector<ColliderPair*>> pairQueueChunks;
        std::vector<size_t> pairQueueOffsets;

        void clear() noexcept {
            pairDeltas.clear();
            cellPendingOps.clear();
            for (auto& local : batchAddScratch) {
                local.clear();
            }
            structuralWorkChunks.clear();
            pairQueueChunks.clear();
            pairQueueOffsets.clear();
        }
    };

    // Grid update stages
    void commitCellChanges(size_t operationWeight);
    size_t stageColliderRemovals();
    size_t prepareColliderGeometry();
    void preparePendingRange(size_t start, size_t end, float activeCellSize,
                             std::vector<StructuralWorkItem>& structuralOut) const;
    void applyStructuralChanges(size_t prepChunkCount);
    void reclaimEmptyCells();
    void queuePairsForNarrowPhase();
    void queueNarrowPhasePairsSerial();
    void collectNarrowPhasePairs(size_t chunkCount);
    void publishNarrowPhasePairs(size_t chunkCount);
    void updateDirtyCells(size_t operationWeight);

    // Cell sizing & bounds
    static float initialCellSize(const std::vector<Collider*>& colliders);
    static bool rangeFitsCellCache(const GridCellRange& range) noexcept;
    void expandActiveCellBounds(const GridCellRange& range) noexcept;
    void recomputeActiveCellBounds() noexcept;
    bool isBoundaryCell(const GridCellKey& key) const noexcept;

    // Collider cell membership
    template <typename Fn>
    void forEachCurrentCell(const Collider* collider, const GridCellRange& range, Fn&& fn) {
        if (collider->cachedCellCount > 0) {
            for (uint8_t i = 0; i < collider->cachedCellCount; ++i) {
                fn(*collider->cachedCells[i]);
            }
            return;
        }
        range.forEachCell([&](const GridCellKey& key) {
            if (GridCell* cell = cells.find(key)) {
                fn(*cell);
            }
        });
    }

    struct CellCache;
    void queueColliderCellAdd(Collider* collider, const GridCellKey& key, CellCache& cache);
    static void resetColliderState(Collider* collider) noexcept;
    void addColliderToCells(Collider* collider, const GridCellRange& range);
    void syncCollider(Collider* collider, const GridCellRange& newRange);
    void updateColliderInCurrentCells(Collider* collider);
    void rebuildColliderMembership(Collider* collider, const GridCellRange& newRange);
    void migrateColliderBetweenCells(Collider* collider, const GridCellRange& newRange);
    void removeColliderFromCells(Collider* collider);
    GridCellPendingOps& ensureCellPendingOps(GridCell& cell);
    void publishColliderRange(Collider* collider, const GridCellRange& range,
                              const CellCache& cache) noexcept;

    // Pair tracking & narrow-phase queueing
    static void recordGeometryChanges(ColliderPair* pair, uint8_t changedEndpoints) noexcept;
    template <typename Overlaps>
    static bool shouldQueueForNarrowPhase(const ColliderPair* pair, Overlaps&& overlaps) noexcept;
    void queuePairIfNeeded(ColliderPair* pair);
    std::span<ColliderPair* const> adjacentPairs(const Collider* collider) const noexcept;
    void recordPairDelta(Collider* colliderA, Collider* colliderB, int delta);
    void applyPairWitnessDelta(Collider* colliderA, Collider* colliderB, int delta);
    void registerCandidatePair(ColliderPair* pair);
    void unregisterCandidatePair(ColliderPair* pair);

    // Cell lookup & internal queues
    void queueForEmptyCheck(GridCell* cell);

    std::vector<PairDelta>& getLocalPairDeltaSink() {
        return activePairDeltaCollector.localPairDeltas.local();
    }

    PhysicsManager* owner;
    CellMap cells;
    FlatCandidatePairPool candidateCollisions;
    std::vector<ColliderPair*> pendingNarrowPhasePairs;
    std::vector<GridCell*> potentiallyEmptyCells;
    std::vector<GridCell*> cellsWithOperations;
    std::vector<Collider*> pendingColliderOperations;
    std::vector<Collider*> pendingRetiredColliders;
    FlushScratch scratch;
    PairDeltaCollector activePairDeltaCollector;
    std::optional<float> cellSize;
    GridCellRange activeCellBounds{};
    // Only the serial path sets this flag. Cell workers write to their local sinks.
    bool pairDeltasPending = false;
};
