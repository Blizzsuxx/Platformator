#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"

namespace {
constexpr uint8_t JOB_KIND_SCALAR = 0;
constexpr uint8_t JOB_KIND_WIDE_1PT = 1;
constexpr uint8_t JOB_KIND_WIDE_2PT = 2;

struct SplitColorMeta {
    size_t color;
    size_t firstChunkIdx;
    size_t chunkCount;
    size_t tailWideOffset;
    size_t tailScalarOffset;
    size_t finalWide;
    size_t finalScalar;
};
}  // namespace

void PhysicsManager::prepareSolverBatch(SolverBatch& batch, const SoftStepParams& params,
                                        BatchMode mode) {
    const auto& buf = scratch->solverBodies;
    const auto scalar = [&](const SolverPreStepJob& job) {
        batch.restitution |= prepareSolverConstraint(job, buf.states.data(), buf.forces.data(),
                                                     params, batch.scalar.emplace_back());
    };
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    if (mode == BatchMode::AllowWide && batch.jobs.size() >= 4) {
        using namespace platformator_solver_simd;
        // Keep one- and two-point contacts together to avoid extra work on the second point.
        std::array<SolverPreStepJob, 8> lanes[2];
        size_t counts[2]{};
        const auto emit = [&](size_t group) {
            const size_t count = counts[group];
            counts[group] = 0;
            if (count < 4) {
                for (size_t i = 0; i < count; ++i) {
                    scalar(lanes[group][i]);
                }
                return;
            }
            auto& wide = batch.wide.emplace_back();
            auto& cold = batch.cold.emplace_back();
            if (count == 8) {
                wide.resetMasks();
            } else {
                wide = WideConstraint8{};
                cold = WideConstraint8Cold{};
            }
            for (size_t i = 0; i < count; ++i) {
                batch.restitution |=
                    packWideContactLane(wide, cold, i, lanes[group][i], buf, params);
            }
            finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
        };
        assert(batch.jobKinds.size() == batch.jobs.size());
        for (size_t i = 0; i < batch.jobs.size(); ++i) {
            const auto& job = batch.jobs[i];
            const uint8_t kind = batch.jobKinds[i];
            if (kind == JOB_KIND_SCALAR) {
                scalar(job);
                continue;
            }
            const size_t group = kind == JOB_KIND_WIDE_2PT ? 1 : 0;
            lanes[group][counts[group]++] = job;
            if (counts[group] == 8) {
                emit(group);
            }
        }
        emit(1);
        emit(0);
        return;
    }
#else
    (void)mode;
#endif
    batch.scalar.reserve(batch.jobs.size());
    for (const auto& job : batch.jobs) {
        scalar(job);
    }
}

void PhysicsManager::solveConstraintIterations(const SoftStepParams& params) {
    using namespace platformator_solver_simd;
    using platformator_detail::balancedChunkCount;
    using platformator_detail::balancedChunkRange;
    using platformator_detail::MAX_BALANCED_CHUNKS;
    using platformator_detail::makeBodyPrepCache;
    using platformator_detail::makeDynamicBodyState;
    using platformator_detail::makeKinematicBodyState;
    using platformator_detail::makeSolverBodyForce;
    using platformator_detail::parallelOrSerialRange;
    using platformator_detail::SolverPreparation;

    using platformator_detail::SolverEndpointSnapshot;

    auto& graph = scratch->graph;
    auto& batches = scratch->batches;
    auto& buf = scratch->solverBodies;
    const bool allowParallel = graph.contactCount >= 256 && hasParallelPhysicsWorkers();
    const auto preparation = graph.contactCount >= 4 && cpuSupportsAVX2()
                                 ? SolverPreparation::WithCache
                                 : SolverPreparation::WithoutCache;
    const size_t awakeDynamicCount = awakeDynamicBodies.size();
    const size_t totalActiveBodies = awakeDynamicCount + movingKinematicBodies.size();

    // Ensure abnormal exit after prepareDirect()/reset() never leaves uninitialized or stale
    // localIndices visible to subsequent calls.
    struct LocalIndicesGuard {
        platformator_detail::SolverBodyBuffers& buffers;
        bool active = true;
        ~LocalIndicesGuard() {
            if (active) {
                buffers.localIndices.clear();
            }
        }
    } localIndicesGuard{buf};

    // Map only endpoints with a usable contact. Other awake bodies keep the free integration path.
    std::array<size_t, ConstraintGraph::TOTAL_BUCKETS> colors;
    size_t count = 0;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t mappedBodyCount = 0;
#endif
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(SolverMapNs);

        // Stage 1: Validate and resolve each unique participating Rigidbody once per step.
        const size_t denseEndpointCount = graph.denseEndpoints.size();
        graph.endpointSnapshots.clear();
        graph.endpointSnapshots.resize(graph.endpoints.size());
        const auto* endpointsData = graph.endpoints.data();
        auto* snapshotsData = graph.endpointSnapshots.data();
        if (denseEndpointCount > 0) {
            const uint32_t* denseIds = graph.denseEndpoints.data();
            const auto resolveEndpoint = [awakeDynamicCount](const Rigidbody* rb) noexcept
                -> SolverEndpointSnapshot {
                if (!isActiveSolverBody(rb)) {
                    return {UINT32_MAX, 0u};
                }
                if (rb->isAwakeDynamic()) {
                    return {static_cast<uint32_t>(1 + rb->activeBodyIndex),
                            SolverEndpointSnapshot::FLAG_VALID};
                }
                if (rb->isMovingKinematic()) {
                    return {static_cast<uint32_t>(1 + awakeDynamicCount + rb->activeBodyIndex),
                            SolverEndpointSnapshot::FLAG_VALID |
                                SolverEndpointSnapshot::FLAG_MOVING_KINEMATIC};
                }
                return {STATIC_SOLVER_BODY_SLOT, SolverEndpointSnapshot::FLAG_VALID};
            };
            parallelOrSerialRange(0, denseEndpointCount, 256, 128, allowParallel,
                                  [&](size_t first, size_t last) {
                                      for (size_t i = first; i < last; ++i) {
                                          const uint32_t id = denseIds[i];
                                          snapshotsData[id] =
                                              resolveEndpoint(endpointsData[id].body);
                                      }
                                  });
        }

        const bool useParallelMap =
            allowParallel && totalActiveBodies <= 4 * graph.contactCount;
        if (!useParallelMap) {
            buf.reset(totalActiveBodies, preparation);
            PLATFORMATOR_WORK_ADD(solverBodySlotsInitialized, buf.localIndices.size());

            for (size_t c = 0; c < graph.buckets.size(); ++c) {
                const auto& descriptors = graph.buckets[c];
                if (descriptors.empty()) {
                    continue;
                }
                auto& batch = batches[c];
                batch.clear();
                batch.jobs.reserve(descriptors.size());
                batch.jobKinds.reserve(descriptors.size());
                for (const auto& desc : descriptors) {
                    const auto& snapA = snapshotsData[desc.endpointA];
                    const auto& snapB = snapshotsData[desc.endpointB];
                    if (((snapA.flags & snapB.flags) & SolverEndpointSnapshot::FLAG_VALID) == 0u) {
                        continue;
                    }
                    Collision* collision = desc.pair->getCollision();
                    if (collision == nullptr) {
                        continue;
                    }
                    const size_t ptCount = collision->getContactPoints().count;
                    if (ptCount == 0) {
                        continue;
                    }
                    const bool refIsA = collision->getReferenceObject() == desc.pair->getObjectA();
                    Rigidbody* rbA = endpointsData[desc.endpointA].body;
                    Rigidbody* rbB = endpointsData[desc.endpointB].body;
                    Rigidbody* refBody = refIsA ? rbA : rbB;
                    Rigidbody* incBody = refIsA ? rbB : rbA;
                    const uint32_t slotA = mapSolverBody(refBody);
                    const uint32_t slotB = mapSolverBody(incBody);
                    batch.jobs.push_back({collision, refBody, incBody, slotA, slotB});
                    const uint8_t kind =
                        (((snapA.flags | snapB.flags) &
                          SolverEndpointSnapshot::FLAG_MOVING_KINEMATIC) != 0u)
                            ? JOB_KIND_SCALAR
                            : (ptCount == 2 ? JOB_KIND_WIDE_2PT : JOB_KIND_WIDE_1PT);
                    batch.jobKinds.push_back(kind);
                }
                if (!batch.jobs.empty()) {
                    colors[count++] = c;
                }
            }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            mappedBodyCount = buf.states.size() - 1;
#endif
        } else {
            // Compact non-empty bucket prefix offsets for flat parallel extraction.
            std::array<size_t, ConstraintGraph::TOTAL_BUCKETS> activeBuckets;
            std::array<size_t, ConstraintGraph::TOTAL_BUCKETS + 1> bucketOffsets;
            size_t activeBucketCount = 0;
            size_t totalPairs = 0;
            bucketOffsets[0] = 0;
            for (size_t c = 0; c < graph.buckets.size(); ++c) {
                const auto& descriptors = graph.buckets[c];
                if (descriptors.empty()) {
                    continue;
                }
                auto& batch = batches[c];
                batch.clear();
                batch.jobs.resize(descriptors.size());
                batch.jobKinds.resize(descriptors.size());
                activeBuckets[activeBucketCount] = c;
                totalPairs += descriptors.size();
                ++activeBucketCount;
                bucketOffsets[activeBucketCount] = totalPairs;
            }

            auto& participating = scratch->solverParticipating;
            participating.resize(totalActiveBodies);
            if (totalActiveBodies > 0) {
                std::memset(participating.data(), 0, totalActiveBodies);
            }
            buf.prepareDirect(totalActiveBodies, preparation);
            PLATFORMATOR_WORK_ADD(solverBodySlotsInitialized, buf.localIndices.size());

            std::array<uint8_t, ConstraintGraph::TOTAL_BUCKETS> bucketAnyInvalid{};
            uint8_t* participatingData = participating.data();

            const auto markParticipating = [participatingData](uint32_t slot) noexcept {
                if (slot != STATIC_SOLVER_BODY_SLOT) {
                    std::atomic_ref<uint8_t> flag(participatingData[slot - 1]);
                    if (flag.load(std::memory_order_relaxed) == 0u) {
                        flag.store(1u, std::memory_order_relaxed);
                    }
                }
            };

            // Stage 2 (Step 1a): Flat parallel descriptor extraction using pre-resolved snapshots.
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, totalPairs, 256),
                [&](const tbb::blocked_range<size_t>& range) {
                    const size_t begin = range.begin();
                    const size_t end = range.end();
                    size_t bIdx = static_cast<size_t>(
                                      std::upper_bound(bucketOffsets.begin(),
                                                       bucketOffsets.begin() + activeBucketCount + 1,
                                                       begin) -
                                      bucketOffsets.begin()) -
                                  1;
                    size_t bucketEnd = bucketOffsets[bIdx + 1];
                    size_t localIdx = begin - bucketOffsets[bIdx];
                    size_t color = activeBuckets[bIdx];
                    const auto* descriptorsData = graph.buckets[color].data();
                    auto* jobsData = batches[color].jobs.data();
                    auto* kindsData = batches[color].jobKinds.data();

                    for (size_t gIdx = begin; gIdx < end; ++gIdx) {
                        if (gIdx == bucketEnd) {
                            ++bIdx;
                            bucketEnd = bucketOffsets[bIdx + 1];
                            localIdx = 0;
                            color = activeBuckets[bIdx];
                            descriptorsData = graph.buckets[color].data();
                            jobsData = batches[color].jobs.data();
                            kindsData = batches[color].jobKinds.data();
                        }
                        const auto& desc = descriptorsData[localIdx];
                        const auto& snapA = snapshotsData[desc.endpointA];
                        const auto& snapB = snapshotsData[desc.endpointB];
                        Collision* collision = nullptr;
                        size_t ptCount = 0;
                        if (((snapA.flags & snapB.flags) & SolverEndpointSnapshot::FLAG_VALID) !=
                                0u &&
                            (collision = desc.pair->getCollision()) != nullptr &&
                            (ptCount = collision->getContactPoints().count) != 0) {
                            const bool refIsA =
                                collision->getReferenceObject() == desc.pair->getObjectA();
                            Rigidbody* rbA = endpointsData[desc.endpointA].body;
                            Rigidbody* rbB = endpointsData[desc.endpointB].body;
                            Rigidbody* refBody = refIsA ? rbA : rbB;
                            Rigidbody* incBody = refIsA ? rbB : rbA;
                            const uint32_t slotRef = refIsA ? snapA.solverSlot : snapB.solverSlot;
                            const uint32_t slotInc = refIsA ? snapB.solverSlot : snapA.solverSlot;
                            assert(slotRef <= totalActiveBodies && slotInc <= totalActiveBodies);
                            jobsData[localIdx] =
                                SolverPreStepJob{collision, refBody, incBody, slotRef, slotInc};
                            const uint8_t kind =
                                (((snapA.flags | snapB.flags) &
                                  SolverEndpointSnapshot::FLAG_MOVING_KINEMATIC) != 0u)
                                    ? JOB_KIND_SCALAR
                                    : (ptCount == 2 ? JOB_KIND_WIDE_2PT : JOB_KIND_WIDE_1PT);
                            kindsData[localIdx] = kind;
                            markParticipating(slotRef);
                            markParticipating(slotInc);
                        } else {
                            jobsData[localIdx].collision = nullptr;
                            std::atomic_ref<uint8_t> invalidFlag(bucketAnyInvalid[bIdx]);
                            if (invalidFlag.load(std::memory_order_relaxed) == 0u) {
                                invalidFlag.store(1u, std::memory_order_relaxed);
                            }
                        }
                        ++localIdx;
                    }
                },
                tbb::static_partitioner());

            for (size_t bIdx = 0; bIdx < activeBucketCount; ++bIdx) {
                const size_t color = activeBuckets[bIdx];
                auto& batch = batches[color];
                if (bucketAnyInvalid[bIdx] != 0u) {
                    size_t writeIdx = 0;
                    const size_t n = batch.jobs.size();
                    for (size_t i = 0; i < n; ++i) {
                        if (batch.jobs[i].collision != nullptr) {
                            if (writeIdx != i) {
                                batch.jobs[writeIdx] = batch.jobs[i];
                                batch.jobKinds[writeIdx] = batch.jobKinds[i];
                            }
                            ++writeIdx;
                        }
                    }
                    batch.jobs.resize(writeIdx);
                    batch.jobKinds.resize(writeIdx);
                }
                if (!batch.jobs.empty()) {
                    colors[count++] = color;
                }
            }

            if (count == 0) {
                buf.localIndices.clear();
                return;
            }

            // Step 1b: Flat parallel body-buffer population over active bodies.
            const bool withCache = buf.hasPrepCache();
            const auto populateBodyRange = [&](size_t first, size_t last) -> uint64_t {
                uint64_t localMapped = 0;
                for (size_t i = first; i < last; ++i) {
                    const size_t slot = i + 1;
                    if (participatingData[i] != 0u) {
                        buf.localIndices[i] = static_cast<uint32_t>(slot);
                        if (i < awakeDynamicCount) {
                            Rigidbody* rb = awakeDynamicBodies[i];
                            assert(rb->isInAwakeDynamicList() && rb->activeBodyIndex == i);
                            buf.states[slot] = makeDynamicBodyState(rb);
                            buf.forces[slot] = makeSolverBodyForce(rb, gravityVector);
                            if (withCache) {
                                buf.prep[slot] = makeBodyPrepCache(rb);
                            }
                        } else {
                            Rigidbody* rb = movingKinematicBodies[i - awakeDynamicCount];
                            assert(rb->isMovingKinematic() &&
                                   rb->activeBodyIndex == i - awakeDynamicCount);
                            buf.states[slot] = makeKinematicBodyState(rb);
                            buf.forces[slot] = SolverBodyForce{};
                            if (withCache) {
                                buf.prep[slot] = makeBodyPrepCache(rb);
                            }
                        }
                        ++localMapped;
                    } else {
                        buf.localIndices[i] = UNMAPPED_SOLVER_BODY;
                        buf.states[slot] = SolverBodyState{};
                        buf.forces[slot] = SolverBodyForce{};
                    }
                }
                return localMapped;
            };

            if (totalActiveBodies > 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                if (totalActiveBodies >= 512) {
                    const size_t chunkCount = balancedChunkCount(totalActiveBodies, 256);
                    std::array<uint64_t, MAX_BALANCED_CHUNKS> chunkMappedCounts{};
                    tbb::parallel_for(
                        tbb::blocked_range<size_t>(0, chunkCount, 1),
                        [&](const tbb::blocked_range<size_t>& range) {
                            for (size_t ci = range.begin(); ci < range.end(); ++ci) {
                                const auto [first, last] =
                                    balancedChunkRange(ci, totalActiveBodies, chunkCount);
                                chunkMappedCounts[ci] = populateBodyRange(first, last);
                            }
                        },
                        tbb::static_partitioner());
                    for (size_t ci = 0; ci < chunkCount; ++ci) {
                        mappedBodyCount += chunkMappedCounts[ci];
                    }
                } else {
                    mappedBodyCount = populateBodyRange(0, totalActiveBodies);
                }
#else
                parallelOrSerialRange(0, totalActiveBodies, 512, 256, true,
                                      [&](size_t first, size_t last) {
                                          (void)populateBodyRange(first, last);
                                      });
#endif
            }
        }
    }
    if (count == 0) {
        buf.localIndices.clear();
        return;
    }

    // Preparation and writeback only modify individual constraints, so colors and chunks overlap.
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(SolverPrepareNs);
        auto& tasks = scratch->solverPrepareTasks;
        tasks.clear();
        tasks.reserve(count * 4);
        std::array<SplitColorMeta, ConstraintGraph::TOTAL_BUCKETS> splitColors;
        size_t splitColorCount = 0;
        size_t nextChunkScratchIdx = 0;

        for (size_t i = 0; i < count; ++i) {
            const size_t color = colors[i];
            auto& batch = batches[color];
            const bool allowWide =
                buf.hasPrepCache() && color != ConstraintGraph::OVERFLOW_COLOR;
#if PLATFORMATOR_HAS_RUNTIME_AVX2
            if (allowParallel && allowWide && batch.jobs.size() >= 256) {
                const size_t jobCount = batch.jobs.size();
                const size_t chunkCount =
                    std::max<size_t>(2, balancedChunkCount(jobCount, 256));
                const size_t firstChunkIdx = nextChunkScratchIdx;
                const uint8_t* kinds = batch.jobKinds.data();
                assert(batch.jobKinds.size() == jobCount);

                struct ChunkPlan {
                    size_t begin;
                    size_t end;
                    size_t c0;
                    size_t c1;
                    size_t c2;
                    size_t startRank[2];
                };
                assert(chunkCount <= MAX_BALANCED_CHUNKS);
                std::array<ChunkPlan, MAX_BALANCED_CHUNKS> chunkPlans;
                size_t totalC1 = 0;
                size_t totalC2 = 0;

                size_t prevEnd = 0;
                for (size_t ci = 0; ci < chunkCount; ++ci) {
                    const size_t begin = prevEnd;
                    size_t end = jobCount;
                    if (ci + 1 < chunkCount) {
                        const auto [rawBegin, rawEnd] =
                            balancedChunkRange(ci, jobCount, chunkCount);
                        (void)rawBegin;
                        end = std::clamp((rawEnd + 4) & ~size_t(7), begin, jobCount);
                    }
                    prevEnd = end;
                    size_t c0 = 0;
                    size_t c1 = 0;
                    size_t c2 = 0;
                    for (size_t j = begin; j < end; ++j) {
                        const uint8_t k = kinds[j];
                        c0 += (k == JOB_KIND_SCALAR);
                        c1 += (k == JOB_KIND_WIDE_1PT);
                        c2 += (k == JOB_KIND_WIDE_2PT);
                    }
                    chunkPlans[ci] = ChunkPlan{begin, end, c0, c1, c2, {totalC1, totalC2}};
                    totalC1 += c1;
                    totalC2 += c2;
                }

                // Match serial prepareSolverBatch() wide-vs-scalar cutoff globally per group.
                const size_t wideLimit[2] = {
                    (totalC1 & 7u) >= 4 ? totalC1 : (totalC1 & ~size_t(7)),
                    (totalC2 & 7u) >= 4 ? totalC2 : (totalC2 & ~size_t(7)),
                };

                size_t runningWide = 0;
                size_t runningScalar = 0;
                size_t totalTailWide1 = 0;
                size_t totalTailWide2 = 0;
                for (size_t ci = 0; ci < chunkCount; ++ci) {
                    const auto& p = chunkPlans[ci];
                    const size_t endRank[2] = {p.startRank[0] + p.c1, p.startRank[1] + p.c2};
                    size_t wideCount[2]{};
                    size_t tailScalar[2]{};
                    for (size_t g = 0; g < 2; ++g) {
                        if (p.startRank[g] < wideLimit[g]) {
                            wideCount[g] = std::min(endRank[g], wideLimit[g]) - p.startRank[g];
                        }
                        if (endRank[g] > wideLimit[g]) {
                            tailScalar[g] = endRank[g] - std::max(p.startRank[g], wideLimit[g]);
                        }
                    }
                    const size_t chunkFullWide = (wideCount[0] / 8) + (wideCount[1] / 8);
                    const size_t chunkScalar = p.c0 + tailScalar[0] + tailScalar[1];
                    totalTailWide1 += (wideCount[0] & 7u);
                    totalTailWide2 += (wideCount[1] & 7u);

                    tasks.push_back(platformator_detail::SolverPrepareTask{
                        color, p.begin, p.end, runningWide, runningScalar, nextChunkScratchIdx++,
                        chunkFullWide, chunkScalar, {p.startRank[0], p.startRank[1]},
                        {wideLimit[0], wideLimit[1]}, true, true});
                    runningWide += chunkFullWide;
                    runningScalar += chunkScalar;
                }

                // Every remaining tail lane belongs to a wide block (totalTailWide_g % 8 is 0 or
                // 4..7).
                assert((totalTailWide1 & 7u) == 0 || (totalTailWide1 & 7u) >= 4);
                assert((totalTailWide2 & 7u) == 0 || (totalTailWide2 & 7u) >= 4);
                const size_t tailWide1 = (totalTailWide1 + 7) / 8;
                const size_t tailWide2 = (totalTailWide2 + 7) / 8;
                const size_t finalWide = runningWide + tailWide1 + tailWide2;
                const size_t finalScalar = runningScalar;

                batch.wide.resize(finalWide);
                batch.cold.resize(finalWide);
                batch.scalar.resize(finalScalar);

                splitColors[splitColorCount++] =
                    SplitColorMeta{color,       firstChunkIdx, chunkCount, runningWide,
                                   runningScalar, finalWide,   finalScalar};
                continue;
            }
#endif
            tasks.push_back(platformator_detail::SolverPrepareTask{
                color, 0, batch.jobs.size(), 0, 0, SIZE_MAX, 0, 0, {0, 0}, {0, 0}, allowWide,
                false});
        }

        if (nextChunkScratchIdx > 0) {
            scratch->solverPrepareChunks.resize(nextChunkScratchIdx);
        }

        const auto runPrepareTask = [&](const platformator_detail::SolverPrepareTask& task) {
            auto& batch = batches[task.color];
            if (!task.isSplit) {
                prepareSolverBatch(batch, params,
                                   task.allowWide ? BatchMode::AllowWide : BatchMode::Scalar);
                return;
            }
#if PLATFORMATOR_HAS_RUNTIME_AVX2
            auto& chunk = scratch->solverPrepareChunks[task.chunkScratchIdx];
            chunk.tailCounts = {0, 0};
            bool chunkRestitution = false;
            size_t wideWriteIdx = task.wideOffset;
            size_t scalarWriteIdx = task.scalarOffset;
            size_t rank[2] = {task.startRank[0], task.startRank[1]};
            const auto* jobsData = batch.jobs.data();
            const auto* kindsData = batch.jobKinds.data();

            for (size_t j = task.jobBegin; j < task.jobEnd; ++j) {
                const auto& job = jobsData[j];
                const uint8_t kind = kindsData[j];
                if (kind == JOB_KIND_SCALAR) {
                    chunkRestitution |= prepareSolverConstraint(
                        job, buf.states.data(), buf.forces.data(), params,
                        batch.scalar[scalarWriteIdx++]);
                    continue;
                }
                const size_t group = kind == JOB_KIND_WIDE_2PT ? 1 : 0;
                const size_t r = rank[group]++;
                if (r >= task.wideLimit[group]) {
                    chunkRestitution |= prepareSolverConstraint(
                        job, buf.states.data(), buf.forces.data(), params,
                        batch.scalar[scalarWriteIdx++]);
                    continue;
                }
                uint8_t& laneCount = chunk.tailCounts[group];
                chunk.tailLanes[group][laneCount++] = job;
                if (laneCount == 8) {
                    auto& wide = batch.wide[wideWriteIdx];
                    auto& cold = batch.cold[wideWriteIdx];
                    ++wideWriteIdx;
                    wide.resetMasks();
                    for (size_t lane = 0; lane < 8; ++lane) {
                        chunkRestitution |= packWideContactLane(
                            wide, cold, lane, chunk.tailLanes[group][lane], buf, params);
                    }
                    finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
                    laneCount = 0;
                }
            }
            chunk.restitution = chunkRestitution;
            assert(wideWriteIdx == task.wideOffset + task.expectedWide);
            assert(scalarWriteIdx == task.scalarOffset + task.expectedScalar);
#endif
        };

        if (allowParallel && tasks.size() > 1) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, tasks.size(), 1),
                              [&](const tbb::blocked_range<size_t>& range) {
                                  for (size_t t = range.begin(); t < range.end(); ++t) {
                                      runPrepareTask(tasks[t]);
                                  }
                              });
        } else {
            for (const auto& task : tasks) {
                runPrepareTask(task);
            }
        }

#if PLATFORMATOR_HAS_RUNTIME_AVX2
        for (size_t s = 0; s < splitColorCount; ++s) {
            const auto& meta = splitColors[s];
            auto& batch = batches[meta.color];
            size_t tailWideIdx = meta.tailWideOffset;
            size_t tailScalarIdx = meta.tailScalarOffset;
            std::array<SolverPreStepJob, 8> lanes[2];
            size_t counts[2]{};

            const auto emitTail = [&](size_t group) {
                const size_t laneCount = counts[group];
                counts[group] = 0;
                if (laneCount == 0) {
                    return;
                }
                assert(laneCount >= 4);
                auto& wide = batch.wide[tailWideIdx];
                auto& cold = batch.cold[tailWideIdx];
                ++tailWideIdx;
                if (laneCount == 8) {
                    wide.resetMasks();
                } else {
                    wide = WideConstraint8{};
                    cold = WideConstraint8Cold{};
                }
                for (size_t lane = 0; lane < laneCount; ++lane) {
                    batch.restitution |=
                        packWideContactLane(wide, cold, lane, lanes[group][lane], buf, params);
                }
                finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
            };

            for (size_t ci = 0; ci < meta.chunkCount; ++ci) {
                const auto& chunk = scratch->solverPrepareChunks[meta.firstChunkIdx + ci];
                batch.restitution |= chunk.restitution;
                for (size_t group = 0; group < 2; ++group) {
                    const size_t tc = chunk.tailCounts[group];
                    for (size_t k = 0; k < tc; ++k) {
                        lanes[group][counts[group]++] = chunk.tailLanes[group][k];
                        if (counts[group] == 8) {
                            emitTail(group);
                        }
                    }
                }
            }
            emitTail(1);
            emitTail(0);
            assert(tailWideIdx == meta.finalWide);
            assert(tailScalarIdx == meta.finalScalar);
        }
#endif
    }

    bool restitution = false;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t solverWideBlocks = 0;
    uint64_t solverScalarConstraints = 0;
    uint64_t solverOverflowContacts = 0;
    uint64_t solverRestitutionBatches = 0;
#endif
    for (size_t i = 0; i < count; ++i) {
        const auto& batch = batches[colors[i]];
        restitution |= batch.restitution;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        solverWideBlocks += batch.wide.size();
        solverScalarConstraints += batch.scalar.size();
        if (colors[i] == ConstraintGraph::OVERFLOW_COLOR) {
            solverOverflowContacts = batch.jobs.size();
        }
        if (batch.restitution) {
            ++solverRestitutionBatches;
        }
#endif
        PLATFORMATOR_WORK_ADD(solverConstraints, batch.jobs.size());
        PLATFORMATOR_WORK_ADD(solverWideBlocks, batch.wide.size());
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    PLATFORMATOR_GRID_DIAG_ADD(SolverMappedBodies, mappedBodyCount);
    PLATFORMATOR_GRID_DIAG_ADD(SolverActiveColors, count);
    PLATFORMATOR_GRID_DIAG_ADD(SolverWideBlocks, solverWideBlocks);
    PLATFORMATOR_GRID_DIAG_ADD(SolverScalarConstraints, solverScalarConstraints);
    PLATFORMATOR_GRID_DIAG_ADD(SolverOverflowContacts, solverOverflowContacts);
    PLATFORMATOR_GRID_DIAG_ADD(SolverRestitutionBatches, solverRestitutionBatches);
#endif
    PLATFORMATOR_WORK_ADD(solverGraphDispatches, 1);
    PLATFORMATOR_WORK_ADD(solverOverflowContacts,
                          graph.buckets[ConstraintGraph::OVERFLOW_COLOR].size());

    auto* states = buf.states.data();
    // Each color must finish before the next reads the updated velocities. Overflow is serial.
    enum class PassScope { All, RestitutionOnly };
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t solverColorPasses = 0;
#endif
    const auto pass = [&](auto&& scalar, auto&& wide, PassScope scope = PassScope::All) {
        for (size_t i = 0; i < count; ++i) {
            const size_t color = colors[i];
            auto& batch = batches[color];
            if (scope == PassScope::RestitutionOnly && !batch.restitution) {
                continue;
            }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            ++solverColorPasses;
#endif
            if (!batch.wide.empty()) {
                const size_t n = batch.wide.size();
                parallelOrSerialRange(0, n, 32, std::max<size_t>(8, n / 16), allowParallel,
                                      [&](size_t first, size_t last) { wide(batch, first, last); });
            }
            if (!batch.scalar.empty()) {
                parallelOrSerialRange(0, batch.scalar.size(), 128, 32,
                                      allowParallel && color != ConstraintGraph::OVERFLOW_COLOR,
                                      [&](size_t first, size_t last) {
                                          for (size_t j = first; j < last; ++j) {
                                              auto& sc = batch.scalar[j];
                                              scalar(sc, states[sc.bodyIndexA],
                                                     states[sc.bodyIndexB]);
                                          }
                                      });
            }
        }
    };
    const auto solve = [&](auto useBias) {
        constexpr bool bias = decltype(useBias)::value;
        pass([&](SolverConstraint& sc, SolverBodyState& a,
                 SolverBodyState& b) { solveConstraintSoft<bias>(sc, a, b, params); },
             [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                 solveWide8SoftRangeAVX2<bias>(batch.wide.data(), first, last, states, params);
#endif
             });
    };

    const bool advance = params.h > 0.0f;
    constexpr std::true_type withBias{};
    constexpr std::false_type withoutBias{};
    for (size_t substep = 0; substep < params.subSteps; ++substep) {
        if (advance) {
            PLATFORMATOR_GRID_DIAG_SCOPE(SolverIntegrateVelNs);
            parallelOrSerialRange(
                1, buf.states.size(), 512, 256, allowParallel, [&](size_t first, size_t last) {
                    integrateSolverVelocities(states, buf.forces.data(), first, last, params.h);
                });
        }
        if (advance || substep == 0) {
            PLATFORMATOR_GRID_DIAG_SCOPE(SolverWarmStartNs);
            pass(applyWarmStart, [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                applyWarmStartWide8RangeAVX2(batch.wide.data(), first, last, states);
#endif
            });
        }
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(SolverBiasNs);
            solve(withBias);
        }
        if (advance) {
            PLATFORMATOR_GRID_DIAG_SCOPE(SolverIntegratePosNs);
            parallelOrSerialRange(1, buf.states.size(), 512, 256, allowParallel,
                                  [&](size_t first, size_t last) {
                                      integrateSolverPositions(states, first, last, params.h);
                                  });
        }
        // Relax velocities after the position correction.
        {
            PLATFORMATOR_GRID_DIAG_SCOPE(SolverRelaxNs);
            solve(withoutBias);
        }
    }

    if (restitution) {
        PLATFORMATOR_GRID_DIAG_SCOPE(SolverRestitutionNs);
        pass([&](SolverConstraint& sc, SolverBodyState& a,
                 SolverBodyState& b) { applyRestitutionSoft(sc, a, b, params); },
             [&](SolverBatch& batch, size_t first, size_t last) {
#if PLATFORMATOR_HAS_RUNTIME_AVX2
                 applyRestitutionWide8RangeAVX2(batch.wide.data(), batch.cold.data(), first, last,
                                                states, params);
#endif
             },
             PassScope::RestitutionOnly);
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    PLATFORMATOR_GRID_DIAG_ADD(SolverColorPasses, solverColorPasses);
#endif
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(SolverWritebackNs);
        std::array<size_t, ConstraintGraph::TOTAL_BUCKETS + 1> wideOffsets;
        std::array<size_t, ConstraintGraph::TOTAL_BUCKETS + 1> scalarOffsets;
        wideOffsets[0] = 0;
        scalarOffsets[0] = 0;
        for (size_t i = 0; i < count; ++i) {
            const auto& batch = batches[colors[i]];
            wideOffsets[i + 1] = wideOffsets[i] + batch.wide.size();
            scalarOffsets[i + 1] = scalarOffsets[i] + batch.scalar.size();
        }
        const size_t totalWide = wideOffsets[count];
        const size_t totalScalar = scalarOffsets[count];

        if (totalWide > 0) {
            parallelOrSerialRange(
                0, totalWide, 64, 32, allowParallel, [&](size_t first, size_t last) {
                    size_t cIdx = static_cast<size_t>(
                                      std::upper_bound(wideOffsets.begin(),
                                                       wideOffsets.begin() + count + 1, first) -
                                      wideOffsets.begin()) -
                                  1;
                    size_t cEnd = wideOffsets[cIdx + 1];
                    size_t localIdx = first - wideOffsets[cIdx];
                    const auto* wideData = batches[colors[cIdx]].wide.data();
                    const auto* coldData = batches[colors[cIdx]].cold.data();
                    for (size_t gIdx = first; gIdx < last; ++gIdx) {
                        while (gIdx == cEnd) {
                            ++cIdx;
                            cEnd = wideOffsets[cIdx + 1];
                            localIdx = 0;
                            wideData = batches[colors[cIdx]].wide.data();
                            coldData = batches[colors[cIdx]].cold.data();
                        }
                        storeWideImpulses(wideData[localIdx], coldData[localIdx]);
                        ++localIdx;
                    }
                });
        }
        if (totalScalar > 0) {
            parallelOrSerialRange(
                0, totalScalar, 128, 64, allowParallel, [&](size_t first, size_t last) {
                    size_t cIdx = static_cast<size_t>(
                                      std::upper_bound(scalarOffsets.begin(),
                                                       scalarOffsets.begin() + count + 1, first) -
                                      scalarOffsets.begin()) -
                                  1;
                    size_t cEnd = scalarOffsets[cIdx + 1];
                    size_t localIdx = first - scalarOffsets[cIdx];
                    const auto* scalarData = batches[colors[cIdx]].scalar.data();
                    for (size_t gIdx = first; gIdx < last; ++gIdx) {
                        while (gIdx == cEnd) {
                            ++cIdx;
                            cEnd = scalarOffsets[cIdx + 1];
                            localIdx = 0;
                            scalarData = batches[colors[cIdx]].scalar.data();
                        }
                        storeConstraintImpulses(scalarData[localIdx]);
                        ++localIdx;
                    }
                });
        }
        // Publish velocities even for a standalone solve. Movement reads the same states
        // before active body membership can change.
        parallelOrSerialRange(
            0, awakeDynamicCount, 512, 256, allowParallel, [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    if (const auto* state = buf.stateFor(i)) {
                        auto* body = awakeDynamicBodies[i];
                        assert(body->isInAwakeDynamicList() && body->activeBodyIndex == i);
                        body->velocity = Eigen::Vector2f(state->vx, state->vy);
                        body->angularVelocity = state->w;
                    }
                }
            });
    }
    localIndicesGuard.active = false;
}
