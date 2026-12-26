#pragma once
#include "buildconfig.h"

#if PLATFORMATOR_ENABLE_BENCHMARKS
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <json.hpp>
#include <string>
#include <vector>

namespace platformator_detail {
enum class BenchmarkScopeId : uint8_t {
    CompleteStep,
    Physics,
    Render,
    BroadPhase,
    NarrowPhase,
    ResolveCollisions,
    COUNT
};
enum class BenchmarkCounterId : uint8_t {
    ObjectCount,
    OccupiedCellCount,
    CandidatePairCount,
    PendingNarrowPhasePairCount,
    ActiveCollisionCount,
    AwakeDynamicBodyCount,
    QueuedAddCount,
    QueuedSyncCount,
    QueuedRemoveCount,
    CollisionEnterEventCount,
    CollisionExitEventCount,
    PreSolveGeometryPairs,
    KinematicCorrectionGeometryPairs,
    PostSolveGeometryPairs,
    BroadPhasePassCount,
    NarrowPhasePassCount,
    COUNT
};
constexpr size_t BENCHMARK_SCOPE_COUNT = static_cast<size_t>(BenchmarkScopeId::COUNT);
constexpr size_t BENCHMARK_COUNTER_COUNT = static_cast<size_t>(BenchmarkCounterId::COUNT);

#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
enum class BenchmarkGridDiagTimeId : uint8_t {
    MoveNs,
    MoveParallelNs,
    MovePublishNs,
    MoveSerialNs,
    PrepareNs,
    PublishNs,
    StructureNs,
    CellsNs,
    ReduceNs,
    ReduceGatherNs,
    ReduceSortNs,
    ReduceApplyNs,
    ReduceExistingNs,
    ReduceLifecycleNs,
    ReclaimNs,
    PairQueueNs,
    PairQueueEmptyNs,
    PairQueueSerialNs,
    PairQueueParallelCollectNs,
    PairQueueParallelPublishNs,
    SleepNs,
    SolverKinematicNs,
    SolverIslandsNs,
    SolverMapNs,
    SolverPrepareNs,
    SolverIntegrateVelNs,
    SolverWarmStartNs,
    SolverBiasNs,
    SolverIntegratePosNs,
    SolverRelaxNs,
    SolverRestitutionNs,
    SolverWritebackNs,
    COUNT
};
enum class BenchmarkGridDiagCountId : uint8_t {
    FatBoundReplacements,
    Additions,
    DirtyCells,
    CellSyncOps,
    CellRemoveOps,
    CellAddOps,
    TouchedCellsOcc0,
    TouchedCellsOcc1To4,
    TouchedCellsOcc5To8,
    TouchedCellsOcc9Plus,
    TouchedCellsSmall,
    TouchedCellsAlreadyDense,
    TouchedCellsPromoted,
    TouchedCellsDenseLe4,
    TouchedCellsOcc9To12,
    TouchedCellsOcc13To16,
    TouchedCellsOcc17To24,
    TouchedCellsOcc25To32,
    TouchedCellsOcc33Plus,
    TouchedOpsOcc0,
    TouchedOpsOcc1To4,
    TouchedOpsOcc5To8,
    TouchedOpsOcc9To12,
    TouchedOpsOcc13To16,
    TouchedOpsOcc17To24,
    TouchedOpsOcc25To32,
    TouchedOpsOcc33Plus,
    DeltaRawPos,
    DeltaRawNeg,
    DeltaRawTotal,
    DeltaRawAbsSum,
    DeltaUniquePairs,
    DeltaGroupsZero,
    DeltaGroupsPos,
    DeltaGroupsNeg,
    DeltaNetAbsSum,
    CandidatePairsAdded,
    CandidatePairsRemoved,
    CandidatePairsWitnessChanged,
    DeltaOriginSmall,
    DeltaOriginDense,
    DeltaOriginPromotion,
    MoveBodiesVisited,
    MoveBodiesUnchanged,
    MoveIsolatedRoots,
    MoveFallbackBodies,
    MoveTranslationOnly,
    MoveRotationOnly,
    MoveBothTransRot,
    MoveParallelBatches,
    MoveSerialBatches,
    // Isolated root-leaf movement publication only; whole-step queued_sync_count also includes
    // fallback paths (e.g., parented rotation) and external sync requests.
    MoveIsolatedSyncRequests,
    MoveIsolatedSyncEnqueues,
    MoveVisAlreadyDirty,
    MoveVisSpriteLookups,
    MoveVisInvalidations,
    PairQueueEmptyEntries,
    PairQueueSerialEntries,
    PairQueueParallelEntries,
    PairQueueParallelAppendedPairs,
    SolverMappedBodies,
    SolverActiveColors,
    SolverColorPasses,
    SolverWideBlocks,
    SolverScalarConstraints,
    SolverOverflowContacts,
    SolverRestitutionBatches,
    COUNT
};
constexpr size_t BENCHMARK_GRID_DIAG_TIME_COUNT = static_cast<size_t>(BenchmarkGridDiagTimeId::COUNT);
constexpr size_t BENCHMARK_GRID_DIAG_COUNT_COUNT =
    static_cast<size_t>(BenchmarkGridDiagCountId::COUNT);

struct BenchmarkGridDiagnostics {
    std::array<uint64_t, BENCHMARK_GRID_DIAG_TIME_COUNT> durationsNs{};
    std::array<uint64_t, BENCHMARK_GRID_DIAG_COUNT_COUNT> counts{};
};
#endif

struct BenchmarkFrameStats {
    std::array<uint64_t, BENCHMARK_SCOPE_COUNT> scopeDurationsNanoseconds{};
    std::array<int64_t, BENCHMARK_COUNTER_COUNT> counters{};
};

class BenchmarkRecorder {
   public:
    static BenchmarkRecorder& getInstance();
    void reset();
    void configure(size_t expectedSamples, nlohmann::json metadata);
    void beginFrame();
    void endFrame();
    void enterScope(BenchmarkScopeId scope);
    void leaveScope(BenchmarkScopeId scope, uint64_t nanoseconds);
    bool scopeActive(BenchmarkScopeId scope) const;
    void setCounter(BenchmarkCounterId counter, int64_t value);
    void addCounter(BenchmarkCounterId counter, int64_t delta);
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    void addGridDiagTime(BenchmarkGridDiagTimeId id, uint64_t nanoseconds);
    void addGridDiagCount(BenchmarkGridDiagCountId id, uint64_t delta);

    const std::vector<BenchmarkGridDiagnostics>& gridDiagnosticSamples() const {
        return gridDiagnostics;
    }
#endif
    void updateMetadata(const nlohmann::json& metadata);
    nlohmann::json manifest() const;
    void writeOutputs(const std::string& path) const;
    void printSummary(FILE* output = stdout) const;

    const std::vector<BenchmarkFrameStats>& samples() const {
        return frames;
    }

    size_t sampleCapacity() const {
        return ringCapacity;
    }

    size_t renderSampleCount() const {
        return renders.size();
    }

   private:
    BenchmarkRecorder();
    std::vector<double> collectScopeMilliseconds(size_t scope) const;
    bool frameActive = false;
    size_t ringCapacity = 4096;
    size_t nextFrame = 0, nextRender = 0;
    uint64_t totalSteps = 0;
    uint64_t totalRenders = 0;
    std::chrono::steady_clock::time_point frameStartTime;
    BenchmarkFrameStats currentFrame;
    std::array<unsigned, BENCHMARK_SCOPE_COUNT> activeScopes{};
    std::vector<BenchmarkFrameStats> frames;
    std::vector<uint64_t> renders;
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    size_t nextGridDiag = 0;
    BenchmarkGridDiagnostics currentGridDiag;
    std::vector<BenchmarkGridDiagnostics> gridDiagnostics;
#endif
    nlohmann::json metadata;
};

class BenchmarkStepTimer {
   public:
    BenchmarkStepTimer() {
        BenchmarkRecorder::getInstance().beginFrame();
    }

    ~BenchmarkStepTimer() {
        BenchmarkRecorder::getInstance().endFrame();
    }

    BenchmarkStepTimer(const BenchmarkStepTimer&) = delete;
    BenchmarkStepTimer& operator=(const BenchmarkStepTimer&) = delete;
};

class BenchmarkScopeTimer {
   public:
    explicit BenchmarkScopeTimer(BenchmarkScopeId scope);
    ~BenchmarkScopeTimer();
    BenchmarkScopeTimer(const BenchmarkScopeTimer&) = delete;
    BenchmarkScopeTimer& operator=(const BenchmarkScopeTimer&) = delete;
    BenchmarkScopeTimer(BenchmarkScopeTimer&&) = delete;
    BenchmarkScopeTimer& operator=(BenchmarkScopeTimer&&) = delete;

   private:
    BenchmarkScopeId scope;
    std::chrono::steady_clock::time_point started;
};

#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
class BenchmarkGridDiagTimer {
   public:
    explicit BenchmarkGridDiagTimer(BenchmarkGridDiagTimeId id);
    ~BenchmarkGridDiagTimer();
    BenchmarkGridDiagTimer(const BenchmarkGridDiagTimer&) = delete;
    BenchmarkGridDiagTimer& operator=(const BenchmarkGridDiagTimer&) = delete;
    BenchmarkGridDiagTimer(BenchmarkGridDiagTimer&&) = delete;
    BenchmarkGridDiagTimer& operator=(BenchmarkGridDiagTimer&&) = delete;

   private:
    BenchmarkGridDiagTimeId id;
    std::chrono::steady_clock::time_point started;
};
#endif
}  // namespace platformator_detail

#define PLATFORMATOR_BENCH_CONCAT_INNER(a, b) a##b
#define PLATFORMATOR_BENCH_CONCAT(a, b) PLATFORMATOR_BENCH_CONCAT_INNER(a, b)
#define PLATFORMATOR_BENCH_SCOPE(scope)                                 \
    platformator_detail::BenchmarkScopeTimer PLATFORMATOR_BENCH_CONCAT( \
        benchmarkScope_, __LINE__)(platformator_detail::BenchmarkScopeId::scope)
#define PLATFORMATOR_BENCH_STEP() platformator_detail::BenchmarkStepTimer benchmarkStepTimer
#define PLATFORMATOR_BENCH_SET_COUNTER(counter, value)                \
    platformator_detail::BenchmarkRecorder::getInstance().setCounter( \
        platformator_detail::BenchmarkCounterId::counter, static_cast<int64_t>(value))
#define PLATFORMATOR_BENCH_ADD_COUNTER(counter, delta)                \
    platformator_detail::BenchmarkRecorder::getInstance().addCounter( \
        platformator_detail::BenchmarkCounterId::counter, static_cast<int64_t>(delta))
#else
#define PLATFORMATOR_BENCH_SCOPE(scope) ((void)0)
#define PLATFORMATOR_BENCH_STEP() ((void)0)
#define PLATFORMATOR_BENCH_SET_COUNTER(counter, value) ((void)0)
#define PLATFORMATOR_BENCH_ADD_COUNTER(counter, delta) ((void)0)
#endif

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
#define PLATFORMATOR_BENCH_PHASE(scope) PLATFORMATOR_BENCH_SCOPE(scope)
#define PLATFORMATOR_GRID_DIAG_SCOPE(id)                                   \
    platformator_detail::BenchmarkGridDiagTimer PLATFORMATOR_BENCH_CONCAT( \
        gridDiagScope_, __LINE__)(platformator_detail::BenchmarkGridDiagTimeId::id)
#define PLATFORMATOR_GRID_DIAG_ADD(id, delta)                               \
    platformator_detail::BenchmarkRecorder::getInstance().addGridDiagCount( \
        platformator_detail::BenchmarkGridDiagCountId::id, static_cast<uint64_t>(delta))
#else
#define PLATFORMATOR_BENCH_PHASE(scope) ((void)0)
#define PLATFORMATOR_GRID_DIAG_SCOPE(id) ((void)0)
#define PLATFORMATOR_GRID_DIAG_ADD(id, delta) ((void)0)
#endif
