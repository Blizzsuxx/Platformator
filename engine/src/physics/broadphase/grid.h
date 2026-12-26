#pragma once

#include <oneapi/tbb/enumerable_thread_specific.h>

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "buildconfig.h"
#include "core/constants.h"
#include "physics/broadphase/gridcell.h"
#include "physics/broadphase/gridmaps.h"
#include "physics/physicstaskcontext.h"

class PhysicsManager;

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
    friend class GridCell;
    friend class PhysicsManager;

   public:
    using CellMap = ShardedCellMap<32>;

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

    void mergePairWitnessDeltas();
    void applyPendingChanges();

    bool hasPendingChanges() const noexcept {
        return !colliderChanges.empty() || !pendingRetiredColliders.empty() ||
               !cellsWithOperations.empty() || !potentiallyEmptyCells.empty() ||
               pairDeltasPending || hasShardPendingEmpty;
    }

    bool isFailed() const noexcept {
        return failed;
    }

    void clearAll();

    const GridCellRange& getActiveCellBounds() const noexcept {
        return activeCellBounds;
    }

   private:
    struct SpeculativePreparedGeometry {
        std::span<const uint64_t> preparedBits;
        size_t count = 0;

        bool activeFor(size_t opCount) const noexcept {
            return count > 0 && count == opCount && !preparedBits.empty();
        }

        void reset() noexcept {
            preparedBits = {};
            count = 0;
        }
    };

    bool hasCellSize() const noexcept {
        return cellSize.has_value() && *cellSize > 0.0f;
    }

    bool isColliderChangesEmpty() const noexcept {
        return colliderChanges.empty();
    }

    size_t immediateColliderChangeCount() const noexcept {
        return colliderChanges.immediate().size();
    }

    std::span<Collider::PreparedGeometry> prepareSpeculativeGeometryScratch(size_t count) {
        if (scratch.geometry.size() < count) {
            scratch.geometry.resize(count);
        }
        return std::span<Collider::PreparedGeometry>(scratch.geometry).first(count);
    }

    void applyPendingChanges(SpeculativePreparedGeometry* speculative);

    void queueSyncColliderKnownUnique(Collider* collider) {
        colliderChanges.appendKnownUnique(collider);
    }
    size_t reserveSyncCollidersKnownUnique(size_t count) {
        return colliderChanges.reserveKnownUniqueRange(count);
    }
    void writeSyncCollidersKnownUniqueRange(size_t startOffset,
                                            std::span<Collider* const> colliders) noexcept {
        colliderChanges.writeKnownUniqueRange(startOffset, colliders);
    }
    void rollbackSyncCollidersKnownUniqueRange(size_t baseOffset) noexcept {
        colliderChanges.rollbackKnownUniqueRange(baseOffset);
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS
    bool queueSyncColliderUnrecorded(Collider* collider);
#endif
    void queueSyncCollider(Collider* collider);
    void queueRemoveCollider(Collider* collider);
    void queueAddCollider(Collider* collider);

    struct StructuralWorkItem {
        Collider* collider;
        GridCellRange nextRange;
    };

    static constexpr uint8_t INVALID_CACHE_SLOT = 0xFF;

    enum class StagedOpKind : uint8_t {
        Add = 0,
        Remove = 1,
        RemoveAndCheckEmpty = 2,
        Sync = 3,
    };

    struct StagedCellOp {
        GridCellKey key;
        GridCell* cell;
        Collider* collider;
        StagedOpKind kind;
        uint8_t cacheSlot;
    };

    struct alignas(64) ShardWorkState {
        std::vector<GridCell*> dirtyCells;
        std::vector<GridCellPendingOps> pendingOps;
        std::vector<GridCell*> potentiallyEmptyCells;
        std::vector<MediumCell*> mediumCellTransfer;
        std::vector<uint32_t> mediumCheckIndices;
        bool boundsNeedRebuild = false;

        void clear() noexcept {
            dirtyCells.clear();
            pendingOps.clear();
            potentiallyEmptyCells.clear();
            mediumCellTransfer.clear();
            mediumCheckIndices.clear();
            boundsNeedRebuild = false;
        }
    };

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    struct GeometryDiagCounts {
        uint64_t additions = 0;
        uint64_t fatBoundReplacements = 0;
    };

    struct CellDiagSnapshot {
        uint64_t pendingOps = 0;
        uint64_t emittedDeltas = 0;
        bool wasDense = false;
    };
#endif

    struct LifecycleDelta {
        Collider* colliderA;
        Collider* colliderB;
        int delta;
    };

    struct alignas(64) ReduceChunkScratch {
        std::vector<LifecycleDelta> lifecycleDeltas;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        uint64_t rawPos = 0;
        uint64_t rawNeg = 0;
        uint64_t rawAbsSum = 0;
        uint64_t uniquePairs = 0;
        uint64_t groupsZero = 0;
        uint64_t groupsPos = 0;
        uint64_t groupsNeg = 0;
        uint64_t netAbsSum = 0;
        uint64_t witnessChanged = 0;
#endif

        void clear() noexcept {
            lifecycleDeltas.clear();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            rawPos = 0;
            rawNeg = 0;
            rawAbsSum = 0;
            uniquePairs = 0;
            groupsZero = 0;
            groupsPos = 0;
            groupsNeg = 0;
            netAbsSum = 0;
            witnessChanged = 0;
#endif
        }
    };

    struct FlushScratch {
        std::vector<PairDelta> pairDeltas;
        std::array<ReduceChunkScratch, platformator_detail::MAX_BALANCED_CHUNKS> reduceChunks;
        std::vector<GridCellPendingOps> cellPendingOps;
        tbb::enumerable_thread_specific<AABB::BatchScratch> batchAddScratch;
        std::vector<Collider::PreparedGeometry> geometry;
        std::vector<Collider::PreparedStructuralGeometry> structuralGeometry;
        std::vector<std::vector<StructuralWorkItem>> structuralWorkChunks;
        std::vector<uint8_t> prepChunkHasStructural;
        std::vector<std::array<std::vector<StagedCellOp>, CellMap::SHARD_COUNT>>
            shardStagingChunks;
        std::vector<GridCellRange> chunkBounds;
        std::array<ShardWorkState, CellMap::SHARD_COUNT> shardWork;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        std::vector<GeometryDiagCounts> geometryDiagChunks;
        std::vector<CellDiagSnapshot> cellDiagSnapshots;
#endif
        std::vector<std::vector<ColliderPair*>> pairQueueChunks;
        std::vector<size_t> pairQueueOffsets;
        std::vector<MediumCell*> mediumCellTransfer;
        std::vector<uint32_t> mediumCheckIndices;

        void clear() noexcept {
            pairDeltas.clear();
            for (auto& chunk : reduceChunks) {
                chunk.clear();
            }
            cellPendingOps.clear();
            for (auto& local : batchAddScratch) {
                local.clear();
            }
            geometry.clear();
            structuralGeometry.clear();
            structuralWorkChunks.clear();
            prepChunkHasStructural.clear();
            shardStagingChunks.clear();
            chunkBounds.clear();
            for (auto& ws : shardWork) {
                ws.clear();
            }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            geometryDiagChunks.clear();
            cellDiagSnapshots.clear();
#endif
            pairQueueChunks.clear();
            pairQueueOffsets.clear();
            mediumCellTransfer.clear();
            mediumCheckIndices.clear();
        }
    };

    // Late edits stay in the prefix until physics runs. Idle registration may publish
    // the suffix without advancing those edits.
    class ColliderChangeQueue {
       public:
        bool enqueue(Collider* collider);
        void appendKnownUnique(Collider* collider) {
            assert(collider != nullptr);
            assert(collider->gridQueueIndex == Collider::INVALID_INDEX);
            assert(entries.size() < Collider::INVALID_INDEX);

            const auto index = static_cast<uint32_t>(entries.size());
            entries.push_back(collider);
            collider->gridQueueIndex = index;
        }
        size_t reserveKnownUniqueRange(size_t count) {
            const size_t base = entries.size();
            assert(base + count < Collider::INVALID_INDEX);
            entries.resize(base + count);
            return base;
        }
        void writeKnownUniqueRange(size_t startOffset,
                                   std::span<Collider* const> colliders) noexcept {
            for (size_t i = 0; i < colliders.size(); ++i) {
                Collider* collider = colliders[i];
                assert(collider != nullptr);
                assert(collider->gridQueueIndex == Collider::INVALID_INDEX);
                const size_t index = startOffset + i;
                entries[index] = collider;
                collider->gridQueueIndex = static_cast<uint32_t>(index);
            }
        }
        void rollbackKnownUniqueRange(size_t baseOffset) noexcept {
            for (size_t i = baseOffset; i < entries.size(); ++i) {
                if (Collider* collider = entries[i]) {
                    collider->gridQueueIndex = Collider::INVALID_INDEX;
                }
            }
            entries.resize(baseOffset);
        }
        void cancel(Collider* collider);
        void clear();
        void clearPreservingPairs() noexcept;

        bool empty() const noexcept {
            return entries.empty();
        }

        void deferAll() noexcept {
            deferredCount = entries.size();
        }

        void releaseDeferred() noexcept {
            deferredCount = 0;
        }

        std::span<Collider* const> immediate() const noexcept {
            return std::span<Collider* const>(entries).subspan(deferredCount);
        }

        bool isImmediate(const Collider* collider) const noexcept {
            const auto index = collider->gridQueueIndex;
            return index != Collider::INVALID_INDEX && index >= deferredCount;
        }

        static void markConsumed(Collider* collider) noexcept {
            collider->gridQueueIndex = Collider::INVALID_INDEX;
            collider->dirty = 0;
        }

        void finishImmediate() {
            entries.resize(deferredCount);
        }

       private:
        std::vector<Collider*> entries;
        size_t deferredCount = 0;
    };

    void deferChangesUntilNextStep() noexcept {
        colliderChanges.deferAll();
    }

    void applyImmediateChanges(SpeculativePreparedGeometry* speculative = nullptr);

#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    friend struct GridUnwindTestAccess;
#endif
    // Grid update stages
    void abortFlush() noexcept;
    void commitCellChanges();
    void stageColliderRemovals();
    struct PreparedGeometryUpdate {
        size_t opCount = 0;
        size_t chunkCount = 0;
        float activeCellSize = 0.0f;
        bool runParallel = false;
        bool fusedEmptyClear = false;
    };
    PreparedGeometryUpdate prepareColliderGeometry(
        const SpeculativePreparedGeometry* speculative = nullptr);
    void publishColliderGeometry(const PreparedGeometryUpdate& prepared);
    void prepareGeometryRange(size_t start, size_t end, float activeCellSize,
                              uint8_t& hasStructuralOut);
    void prepareGeometryRangeSpeculative(size_t start, size_t end, float activeCellSize,
                                         std::span<const uint64_t> preparedBits,
                                         uint8_t& hasStructuralOut);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    void publishGeometryRange(size_t start, size_t end,
                              std::vector<StructuralWorkItem>& structuralOut,
                              GeometryDiagCounts& diagOut, bool consumeEntries);
#else
    void publishGeometryRange(size_t start, size_t end,
                              std::vector<StructuralWorkItem>& structuralOut,
                              bool consumeEntries);
#endif
    void applyStructuralChanges(size_t prepChunkCount);
    void applyStructuralChangesParallel(size_t prepChunkCount);
    static GridCellPendingOps& ensureShardPendingOps(ShardWorkState& state, GridCell& cell);
    void reclaimEmptyCells();
    void queuePairsForNarrowPhase();
    void queueNarrowPhasePairsSerial();
    void collectNarrowPhasePairs(size_t chunkCount);
    void publishNarrowPhasePairs(size_t chunkCount);
    void updateDirtyCells();

    // Cell sizing & bounds
    static float initialCellSize(std::span<Collider* const> colliders);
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
    static void invalidateSpatialCache(Collider* collider) noexcept;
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

    MediumCell* createMediumCell() {
        MediumCell* cell = mediumCellPool.create();
        ++activeMediumCellCount;
        return cell;
    }

    void destroyMediumCell(MediumCell* cell) noexcept {
        assert(activeMediumCellCount > 0);
        --activeMediumCellCount;
        mediumCellPool.destroy(cell);
    }

    PhysicsManager* owner;
    // Declared before `cells` so every GridCell releases its MediumCell before pool teardown.
    platformator_detail::ChunkedSlotPool<MediumCell, 32, 256> mediumCellPool;
    size_t activeMediumCellCount = 0;
    CellMap cells;
    FlatCandidatePairPool candidateCollisions;
    std::vector<ColliderPair*> pendingNarrowPhasePairs;
    std::vector<GridCell*> potentiallyEmptyCells;
    std::vector<GridCell*> cellsWithOperations;
    ColliderChangeQueue colliderChanges;
    std::vector<Collider*> pendingRetiredColliders;
    FlushScratch scratch;
    PairDeltaCollector activePairDeltaCollector;
    std::optional<float> cellSize;
    GridCellRange activeCellBounds{};
    // Only the serial path sets this flag. Cell workers write to their local sinks.
    bool pairDeltasPending = false;
    bool usedParallelStructure = false;
    bool hasShardPendingEmpty = false;
    bool failed = false;
};
