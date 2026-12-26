#include "physics/physicsmanager.h"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <exception>
#include <tuple>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/callbackerror.h"
#include "core/constants.h"
#include "core/testfailpoints.h"
#include "core/gamemanager.h"
#include "core/membership.h"
#include "core/runtimeaccess.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"
#include "platformator/scriptcomponent.h"

// ============================================================================
// Lifecycle & Worker Detection
// ============================================================================

size_t PhysicsManager::parallelPhysicsWorkerCount() noexcept {
    const size_t allowed =
        tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism);
    if (allowed <= 1) {
        return allowed;
    }
    return std::min(allowed, static_cast<size_t>(tbb::this_task_arena::max_concurrency()));
}

bool PhysicsManager::hasParallelPhysicsWorkers() noexcept {
    return parallelPhysicsWorkerCount() > 1;
}

PhysicsManager::PhysicsManager()
    : colliderComponents(),
      pendingPhysicsEvents(),
      scratch(std::make_unique<platformator_detail::PhysicsScratch>()),
      grid(this),
      gravityVector(GRAVITY_VECTOR_X, GRAVITY_VECTOR_Y),
      gravityVectorNormalized(gravityVector.normalized()) {}

PhysicsManager::~PhysicsManager() = default;

// ============================================================================
// Body Movement Commit & Transform Publication
// ============================================================================

uint8_t PhysicsManager::integrateDynamicBody(Rigidbody* body, double timeDelta) const {
    if (const auto* state = scratch->solverBodies.stateFor(body->activeBodyIndex)) {
        return body->integrateDelta(state->dpX, state->dpY, state->dAngle);
    }
    body->integrateForces(timeDelta, gravityVector);
    return body->integrateLocal(timeDelta);
}

PhysicsManager::MovementResult PhysicsManager::prepareBodyMovement(Rigidbody* body,
                                                                   uint8_t changes) {
    if (changes == 0) {
        return {};
    }

    GameObject* object = body->getGameObject();
    if (object->parent != nullptr || !object->children.empty() ||
        object->transformQueueIndex != SIZE_MAX) {
        return {changes, nullptr};
    }

    // Workers can update an isolated object's world pose without touching shared queues.
    const bool translated = (changes & MOVED_TRANSLATED) != 0;
    const bool rotated = (changes & MOVED_ROTATED) != 0;
    bool worldChanged = false;
    if (translated) {
        worldChanged = object->worldPosition != object->position;
        object->worldPosition = object->position;
        object->worldDirty = false;
    }

    MovementResult result{static_cast<uint8_t>(changes | MOVED_FAST_ROOT_LEAF), nullptr};
    if (!worldChanged && !rotated) {
        return result;
    }

    auto* collider = object->getComponent<Collider>();
    if (collider && (worldChanged || collider->rotationAffectsGeometry())) {
        collider->dirty |= rotated ? static_cast<uint8_t>(Collider::Geometry |
                                                          Collider::ShapeOrRotation)
                                   : static_cast<uint8_t>(Collider::Geometry);
        if (collider->getIsRegisteredInPhysicsManager()) {
            result.colliderToSync = collider;
        }
    }
    return result;
}

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
void PhysicsManager::recordMoveKind(uint8_t flags, MoveDiagCounts& diag) noexcept {
    const bool translated = (flags & MOVED_TRANSLATED) != 0;
    const bool rotated = (flags & MOVED_ROTATED) != 0;
    if (translated && rotated) {
        ++diag.bothTransRot;
    } else if (translated) {
        ++diag.translationOnly;
    } else if (rotated) {
        ++diag.rotationOnly;
    }
}

void PhysicsManager::publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync,
                                                    MoveDiagCounts& diag) {
    ++diag.isolatedRoots;
    if (translated) {
        PLATFORMATOR_WORK_ADD(transformVisits, 1);
    }
    if (colliderToSync != nullptr) {
        PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
        ++diag.isolatedSyncRequests;
        if (grid.queueSyncColliderUnrecorded(colliderToSync)) {
            ++diag.isolatedSyncEnqueues;
        }
    }
}

void PhysicsManager::publishBodyMovement(Rigidbody* body, MovementResult movement,
                                         GameManager& manager, MoveDiagCounts& diag) {
#elif PLATFORMATOR_ENABLE_BENCHMARKS
void PhysicsManager::publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync,
                                                    uint64_t& isolatedSyncEnqueues) {
    if (translated) {
        PLATFORMATOR_WORK_ADD(transformVisits, 1);
    }
    if (colliderToSync != nullptr) {
        PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
        if (grid.queueSyncColliderUnrecorded(colliderToSync)) {
            ++isolatedSyncEnqueues;
        }
    }
}

void PhysicsManager::publishBodyMovement(Rigidbody* body, MovementResult movement,
                                         GameManager& manager, uint64_t& isolatedSyncEnqueues) {
#else
void PhysicsManager::publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync) {
    if (translated) {
        PLATFORMATOR_WORK_ADD(transformVisits, 1);
    }
    if (colliderToSync != nullptr) {
        PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
        grid.queueSyncCollider(colliderToSync);
    }
}

void PhysicsManager::publishBodyMovement(Rigidbody* body, MovementResult movement,
                                         GameManager& manager) {
#endif
    const auto [flags, colliderToSync] = movement;
    if (flags == 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        ++diag.unchanged;
#endif
        return;
    }
    GameObject* object = body->getGameObject();
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    const auto visResult = manager.invalidateSpriteVisibilityTracked(*object);
    if (visResult == GameManager::SpriteVisibilityResult::AlreadyDirty) {
        ++diag.visAlreadyDirty;
    } else {
        ++diag.visSpriteLookups;
        if (visResult == GameManager::SpriteVisibilityResult::Invalidated) {
            ++diag.visInvalidations;
        }
    }
    recordMoveKind(flags, diag);
#else
    manager.invalidateSpriteVisibility(*object);
#endif
    const bool translated = (flags & MOVED_TRANSLATED) != 0;
    const bool rotated = (flags & MOVED_ROTATED) != 0;
    if ((flags & MOVED_FAST_ROOT_LEAF) != 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        publishIsolatedRootSideEffects(translated, colliderToSync, diag);
#elif PLATFORMATOR_ENABLE_BENCHMARKS
        publishIsolatedRootSideEffects(translated, colliderToSync, isolatedSyncEnqueues);
#else
        publishIsolatedRootSideEffects(translated, colliderToSync);
#endif
        return;
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    ++diag.fallbackBodies;
#endif
    if (translated) {
        object->markWorldPositionDirty();
        manager.queueTransform(object);
    }
    if (rotated) {
        object->updateColliderForRotation();
    }
}

Grid::SpeculativePreparedGeometry PhysicsManager::commitMovedBodies(double timeDelta) {
    const size_t totalMoving = awakeDynamicBodies.size() + movingKinematicBodies.size();
    PLATFORMATOR_WORK_ADD(movingBodies, totalMoving);
    if (totalMoving == 0) {
        return {};
    }

    auto& manager = platformator_detail::RuntimeAccess::gameManager();
#if PLATFORMATOR_ENABLE_BENCHMARKS
    struct FlushBenchSyncGuard {
        uint64_t& count;
        ~FlushBenchSyncGuard() {
            if (count > 0) {
                PLATFORMATOR_BENCH_ADD_COUNTER(QueuedSyncCount, static_cast<int64_t>(count));
            }
        }
    };
#endif
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    MoveDiagCounts diag;
    FlushBenchSyncGuard flushBenchSync{diag.isolatedSyncEnqueues};
    const auto flushDiag = [&](bool parallelBatch) {
        PLATFORMATOR_GRID_DIAG_ADD(MoveBodiesVisited, totalMoving);
        PLATFORMATOR_GRID_DIAG_ADD(MoveBodiesUnchanged, diag.unchanged);
        PLATFORMATOR_GRID_DIAG_ADD(MoveIsolatedRoots, diag.isolatedRoots);
        PLATFORMATOR_GRID_DIAG_ADD(MoveFallbackBodies, diag.fallbackBodies);
        PLATFORMATOR_GRID_DIAG_ADD(MoveTranslationOnly, diag.translationOnly);
        PLATFORMATOR_GRID_DIAG_ADD(MoveRotationOnly, diag.rotationOnly);
        PLATFORMATOR_GRID_DIAG_ADD(MoveBothTransRot, diag.bothTransRot);
        if (parallelBatch) {
            PLATFORMATOR_GRID_DIAG_ADD(MoveParallelBatches, 1);
        } else {
            PLATFORMATOR_GRID_DIAG_ADD(MoveSerialBatches, 1);
        }
        PLATFORMATOR_GRID_DIAG_ADD(MoveIsolatedSyncRequests, diag.isolatedSyncRequests);
        PLATFORMATOR_GRID_DIAG_ADD(MoveIsolatedSyncEnqueues, diag.isolatedSyncEnqueues);
        PLATFORMATOR_GRID_DIAG_ADD(MoveVisAlreadyDirty, diag.visAlreadyDirty);
        PLATFORMATOR_GRID_DIAG_ADD(MoveVisSpriteLookups, diag.visSpriteLookups);
        PLATFORMATOR_GRID_DIAG_ADD(MoveVisInvalidations, diag.visInvalidations);
    };
#elif PLATFORMATOR_ENABLE_BENCHMARKS
    uint64_t isolatedSyncEnqueues = 0;
    FlushBenchSyncGuard flushBenchSync{isolatedSyncEnqueues};
#endif

    if (totalMoving < BODY_INTEGRATION_PARALLEL_THRESHOLD || !hasParallelPhysicsWorkers()) {
        try {
            PLATFORMATOR_GRID_DIAG_SCOPE(MoveSerialNs);
            const auto commitMovement = [&](Rigidbody* body, uint8_t changes) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                publishBodyMovement(body, prepareBodyMovement(body, changes), manager, diag);
#elif PLATFORMATOR_ENABLE_BENCHMARKS
                publishBodyMovement(body, prepareBodyMovement(body, changes), manager,
                                    isolatedSyncEnqueues);
#else
                publishBodyMovement(body, prepareBodyMovement(body, changes), manager);
#endif
            };
            for (auto* body : awakeDynamicBodies) {
                commitMovement(body, integrateDynamicBody(body, timeDelta));
            }
            for (auto* body : movingKinematicBodies) {
                commitMovement(body, body->integrateLocal(timeDelta));
            }
        } catch (...) {
            movementCommitFailed = true;
            throw;
        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        flushDiag(false);
#endif
        return {};
    }

    // Keep flags contiguous so publication can skip unchanged bodies without loading pointers.
    auto& moveScratch = scratch->move;
    const size_t awakeCount = awakeDynamicBodies.size();
    const auto runSerialPublish = [&]() {
        PLATFORMATOR_GRID_DIAG_SCOPE(MovePublishNs);
        // SpriteRenderer::nextPass only leaves Scan inside render(), never during publication.
        // Once dirty, visibility stays dirty for the remainder of this loop.
        bool visDirty = manager.isSpriteVisibilityDirty();
        for (size_t i = 0; i < totalMoving; ++i) {
            const uint8_t flags = moveScratch.bodyChanges[i];
            if (flags == 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                ++diag.unchanged;
#endif
                continue;
            }
            if (visDirty && (flags & MOVED_FAST_ROOT_LEAF) != 0) {
                const bool translated = (flags & MOVED_TRANSLATED) != 0;
                Collider* colliderToSync = moveScratch.fastColliders[i];
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                ++diag.visAlreadyDirty;
                recordMoveKind(flags, diag);
                ++diag.isolatedRoots;
#endif
                if (translated) {
                    PLATFORMATOR_WORK_ADD(transformVisits, 1);
                }
                if (colliderToSync != nullptr) {
                    PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
                    grid.queueSyncColliderKnownUnique(colliderToSync);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    ++diag.isolatedSyncRequests;
                    ++diag.isolatedSyncEnqueues;
#elif PLATFORMATOR_ENABLE_BENCHMARKS
                    ++isolatedSyncEnqueues;
#endif
                }
                continue;
            }
            auto* body =
                i < awakeCount ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            publishBodyMovement(body, {flags, moveScratch.fastColliders[i]}, manager, diag);
#elif PLATFORMATOR_ENABLE_BENCHMARKS
            publishBodyMovement(body, {flags, moveScratch.fastColliders[i]}, manager,
                                isolatedSyncEnqueues);
#else
            publishBodyMovement(body, {flags, moveScratch.fastColliders[i]}, manager);
#endif
            if (!visDirty) {
                visDirty = manager.isSpriteVisibilityDirty();
            }
        }
    };

    Grid::SpeculativePreparedGeometry speculativePrepared;
    const bool spriteVisDirty = manager.isSpriteVisibilityDirty();
    const bool canParallelPublish = spriteVisDirty || !manager.hasRegisteredSprites();
    if (canParallelPublish) {
        const size_t wordCount = (totalMoving + 63) / 64;
        const size_t chunkCount = platformator_detail::balancedChunkCount(totalMoving, 64);
        if (moveScratch.publishChunks.size() < chunkCount) {
            moveScratch.publishChunks.resize(chunkCount);
        }
        if (moveScratch.publishOffsets.size() < chunkCount) {
            moveScratch.publishOffsets.resize(chunkCount);
        }
        const bool speculativeEnabled =
            grid.hasCellSize() && grid.isColliderChangesEmpty() && !manager.hasPendingTransforms();
        std::span<Collider::PreparedGeometry> speculativeGeometry;
        uint64_t* speculativeBits = nullptr;
        if (speculativeEnabled) {
            speculativeGeometry = grid.prepareSpeculativeGeometryScratch(totalMoving);
            if (moveScratch.speculativePreparedBits.size() < wordCount) {
                moveScratch.speculativePreparedBits.resize(wordCount);
            }
            speculativeBits = moveScratch.speculativePreparedBits.data();
        }
        try {
            {
                PLATFORMATOR_GRID_DIAG_SCOPE(MoveParallelNs);
                const auto runChunk = [&](size_t chunkIdx, auto doSpeculativeTag) {
                    constexpr bool kSpeculative = decltype(doSpeculativeTag)::value;
                    auto& chunk = moveScratch.publishChunks[chunkIdx];
                    chunk.reset();
                    if constexpr (kSpeculative) {
                        const auto [wordStart, wordEnd] =
                            platformator_detail::balancedChunkRange(chunkIdx, wordCount,
                                                                    chunkCount);
                        for (size_t w = wordStart; w < wordEnd; ++w) {
                            const size_t base = w << 6;
                            const size_t limit = std::min(base + 64, totalMoving);
                            uint64_t preparedMask = 0;
                            for (size_t i = base; i < limit; ++i) {
                                const bool isDynamic = i < awakeCount;
                                auto* body = isDynamic ? awakeDynamicBodies[i]
                                                       : movingKinematicBodies[i - awakeCount];
                                const auto changes = isDynamic
                                                         ? integrateDynamicBody(body, timeDelta)
                                                         : body->integrateLocal(timeDelta);
                                const auto movement = prepareBodyMovement(body, changes);
                                const uint8_t flags = movement.changes;
                                if (flags == 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                    ++chunk.unchanged;
#endif
                                    continue;
                                }
                                if ((flags & MOVED_FAST_ROOT_LEAF) == 0) {
                                    chunk.fallbackBodies.push_back(
                                        {i, static_cast<uint32_t>(chunk.fastColliders.size()),
                                         flags});
                                    continue;
                                }
                                const bool translated = (flags & MOVED_TRANSLATED) != 0;
                                const bool rotated = (flags & MOVED_ROTATED) != 0;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                ++chunk.isolatedRoots;
                                if (translated && rotated) {
                                    ++chunk.bothTransRot;
                                } else if (translated) {
                                    ++chunk.translationOnly;
                                } else if (rotated) {
                                    ++chunk.rotationOnly;
                                }
#endif
                                if (translated) {
                                    ++chunk.transformVisits;
                                }
                                if (movement.colliderToSync != nullptr) {
                                    chunk.fastColliders.push_back(movement.colliderToSync);
                                    if (translated && !rotated &&
                                        movement.colliderToSync->tryPrepareTranslationInsideFat(
                                            speculativeGeometry[i])) {
                                        preparedMask |= (uint64_t{1} << (i - base));
                                    }
                                }
                            }
                            speculativeBits[w] = preparedMask;
                        }
                    } else {
                        const auto [start, end] = platformator_detail::balancedChunkRange(
                            chunkIdx, totalMoving, chunkCount);
                        for (size_t i = start; i < end; ++i) {
                            const bool isDynamic = i < awakeCount;
                            auto* body = isDynamic ? awakeDynamicBodies[i]
                                                   : movingKinematicBodies[i - awakeCount];
                            const auto changes = isDynamic ? integrateDynamicBody(body, timeDelta)
                                                           : body->integrateLocal(timeDelta);
                            const auto movement = prepareBodyMovement(body, changes);
                            const uint8_t flags = movement.changes;
                            if (flags == 0) {
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                                ++chunk.unchanged;
#endif
                                continue;
                            }
                            if ((flags & MOVED_FAST_ROOT_LEAF) == 0) {
                                chunk.fallbackBodies.push_back(
                                    {i, static_cast<uint32_t>(chunk.fastColliders.size()), flags});
                                continue;
                            }
                            const bool translated = (flags & MOVED_TRANSLATED) != 0;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            ++chunk.isolatedRoots;
                            const bool rotated = (flags & MOVED_ROTATED) != 0;
                            if (translated && rotated) {
                                ++chunk.bothTransRot;
                            } else if (translated) {
                                ++chunk.translationOnly;
                            } else if (rotated) {
                                ++chunk.rotationOnly;
                            }
#endif
                            if (translated) {
                                ++chunk.transformVisits;
                            }
                            if (movement.colliderToSync != nullptr) {
                                chunk.fastColliders.push_back(movement.colliderToSync);
                            }
                        }
                    }
                };
                if (speculativeEnabled) {
                    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
                        runChunk(chunkIdx, std::true_type{});
                    });
                } else {
                    tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
                        runChunk(chunkIdx, std::false_type{});
                    });
                }
            }

            {
                PLATFORMATOR_GRID_DIAG_SCOPE(MovePublishNs);
                size_t totalToEnqueue = 0;
                uint64_t totalTransformVisits = 0;
                bool anyFallback = false;
                for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx) {
                    const auto& chunk = moveScratch.publishChunks[chunkIdx];
                    moveScratch.publishOffsets[chunkIdx] = totalToEnqueue;
                    totalToEnqueue += chunk.fastColliders.size();
                    totalTransformVisits += chunk.transformVisits;
                    if (!chunk.fallbackBodies.empty()) {
                        anyFallback = true;
                    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    diag.unchanged += chunk.unchanged;
                    diag.isolatedRoots += chunk.isolatedRoots;
                    if (spriteVisDirty) {
                        diag.visAlreadyDirty += chunk.isolatedRoots;
                    } else {
                        diag.visSpriteLookups += chunk.isolatedRoots;
                    }
                    diag.translationOnly += chunk.translationOnly;
                    diag.rotationOnly += chunk.rotationOnly;
                    diag.bothTransRot += chunk.bothTransRot;
#endif
                }
                if (totalTransformVisits > 0) {
                    PLATFORMATOR_WORK_ADD(transformVisits, totalTransformVisits);
                }
                if (!anyFallback) {
                    if (totalToEnqueue > 0) {
                        PLATFORMATOR_WORK_ADD(colliderSyncRequests, totalToEnqueue);
                        const size_t baseOffset =
                            grid.reserveSyncCollidersKnownUnique(totalToEnqueue);
                        struct KnownUniqueRangeGuard {
                            Grid& grid;
                            size_t baseOffset;
                            bool committed = false;

                            ~KnownUniqueRangeGuard() noexcept {
                                if (!committed) {
                                    grid.rollbackSyncCollidersKnownUniqueRange(baseOffset);
                                }
                            }
                        } rangeGuard{grid, baseOffset};
                        tbb::parallel_for(size_t(0), chunkCount, [&](size_t chunkIdx) {
                            const auto& colliders =
                                moveScratch.publishChunks[chunkIdx].fastColliders;
                            if (!colliders.empty()) {
                                grid.writeSyncCollidersKnownUniqueRange(
                                    baseOffset + moveScratch.publishOffsets[chunkIdx], colliders);
                                PLATFORMATOR_TEST_FAILPOINT(PhysicsMoveAfterReserveKnownUnique);
                            }
                        });
                        rangeGuard.committed = true;
                        if (speculativeEnabled && baseOffset == 0 &&
                            totalToEnqueue == totalMoving &&
                            grid.immediateColliderChangeCount() == totalMoving &&
                            !manager.hasPendingTransforms()) {
                            speculativePrepared = {
                                std::span<const uint64_t>(moveScratch.speculativePreparedBits)
                                    .first(wordCount),
                                totalMoving};
                        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                        diag.isolatedSyncRequests += totalToEnqueue;
                        diag.isolatedSyncEnqueues += totalToEnqueue;
#elif PLATFORMATOR_ENABLE_BENCHMARKS
                        isolatedSyncEnqueues += totalToEnqueue;
#endif
                    }
                } else {
                    if (totalToEnqueue > 0) {
                        PLATFORMATOR_WORK_ADD(colliderSyncRequests, totalToEnqueue);
                    }
                    for (size_t chunkIdx = 0; chunkIdx < chunkCount; ++chunkIdx) {
                        const auto& chunk = moveScratch.publishChunks[chunkIdx];
                        const auto& fastColliders = chunk.fastColliders;
                        size_t fastIdx = 0;
                        for (const auto& entry : chunk.fallbackBodies) {
                            while (fastIdx < entry.fastColliderOffset) {
                                grid.queueSyncColliderKnownUnique(fastColliders[fastIdx++]);
                            }
                            auto* body = entry.bodyIndex < awakeCount
                                             ? awakeDynamicBodies[entry.bodyIndex]
                                             : movingKinematicBodies[entry.bodyIndex - awakeCount];
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                            publishBodyMovement(body, {entry.flags, nullptr}, manager, diag);
#elif PLATFORMATOR_ENABLE_BENCHMARKS
                            publishBodyMovement(body, {entry.flags, nullptr}, manager,
                                                isolatedSyncEnqueues);
#else
                            publishBodyMovement(body, {entry.flags, nullptr}, manager);
#endif
                        }
                        while (fastIdx < fastColliders.size()) {
                            grid.queueSyncColliderKnownUnique(fastColliders[fastIdx++]);
                        }
                    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                    diag.isolatedSyncRequests += totalToEnqueue;
                    diag.isolatedSyncEnqueues += totalToEnqueue;
#elif PLATFORMATOR_ENABLE_BENCHMARKS
                    isolatedSyncEnqueues += totalToEnqueue;
#endif
                }
            }
        } catch (...) {
            movementCommitFailed = true;
            throw;
        }
    } else {
        moveScratch.bodyChanges.resize(totalMoving);
        moveScratch.fastColliders.resize(totalMoving);
        try {
            {
                PLATFORMATOR_GRID_DIAG_SCOPE(MoveParallelNs);
                tbb::parallel_for(
                    tbb::blocked_range<size_t>(0, totalMoving, 64), [&](const auto& range) {
                        for (size_t i = range.begin(); i != range.end(); ++i) {
                            const bool isDynamic = i < awakeCount;
                            auto* body = isDynamic ? awakeDynamicBodies[i]
                                                   : movingKinematicBodies[i - awakeCount];
                            const auto changes = isDynamic ? integrateDynamicBody(body, timeDelta)
                                                           : body->integrateLocal(timeDelta);
                            const auto movement = prepareBodyMovement(body, changes);
                            moveScratch.bodyChanges[i] = movement.changes;
                            moveScratch.fastColliders[i] = movement.colliderToSync;
                        }
                    });
            }
            runSerialPublish();
        } catch (...) {
            movementCommitFailed = true;
            throw;
        }
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    flushDiag(true);
#endif
    return speculativePrepared;
}

// ============================================================================
// Component Registration, Grid Access & World Reset
// ============================================================================

const Grid& PhysicsManager::getGrid() const {
    return grid;
}

const std::vector<Collider*>& PhysicsManager::getColliders() const {
    return colliderComponents;
}

void PhysicsManager::addRigidBodyComponent(Rigidbody* rigidBodyComponent) {
    assert(rigidBodyComponent != nullptr && rigidBodyComponent->getGameObject() != nullptr);
    assert(rigidBodyComponent->activeBodyList == Rigidbody::ActiveList::NONE &&
           rigidBodyComponent->islandId == ColliderPair::INVALID_ISLAND_ID);
    if (rigidBodyComponent->isAwakeDynamic() || rigidBodyComponent->isMovingKinematic()) {
        queueBodyParticipationChange(rigidBodyComponent);
    }
    if (auto* collider = rigidBodyComponent->getGameObject()->getComponent<Collider>();
        collider != nullptr && collider->getIsRegisteredInPhysicsManager()) {
        collider->invalidateResponse();
    }
}

void PhysicsManager::addColliderComponent(Collider* colliderComponent) {
    assert(colliderComponent != nullptr && !colliderComponent->getIsRegisteredInPhysicsManager());
    grid.queueAddCollider(colliderComponent);
    indexedAdd(colliderComponents, colliderComponent, &Collider::physicsManagerIndex);
    if (colliderComponent->getIsRegisteredInGrid()) {
        colliderComponent->invalidateResponse();
    }
}

void PhysicsManager::queueColliderSync(Collider* colliderComponent) {
    grid.queueSyncCollider(colliderComponent);
}

void PhysicsManager::removeRigidBodyComponent(Rigidbody* rigidBodyComponent) {
    assert(rigidBodyComponent != nullptr && rigidBodyComponent->getGameObject() != nullptr);
    indexedRemove(pendingBodyChanges, rigidBodyComponent, &Rigidbody::participationQueueIndex);
    setActiveList(rigidBodyComponent, Rigidbody::ActiveList::NONE);

    if (auto* collider = rigidBodyComponent->getGameObject()->getComponent<Collider>()) {
        if (collider->getAttachedRigidbody() == rigidBodyComponent) {
            collider->invalidateResponse();
        }
        // Release solver reservations while the old body is still alive. The collider
        // may already point to its replacement.
        refreshSolverPairs(collider);
    }
    detachBodyFromIsland(rigidBodyComponent);
}

void PhysicsManager::removeColliderComponent(Collider* colliderComponent) {
    assert(colliderComponent != nullptr && colliderComponent->getIsRegisteredInPhysicsManager());
    grid.queueRemoveCollider(colliderComponent);
    indexedRemove(colliderComponents, colliderComponent, &Collider::physicsManagerIndex);
}

void PhysicsManager::commitPhysicsChanges(CommitPoint point) {
    // Retirement exits follow any step events still queued after a failure.
    advanceEventStage();
    if (point == CommitPoint::AfterStep) {
        grid.deferChangesUntilNextStep();
    }
    grid.applyImmediateChanges();
    reconcileContactResponses();
    reconcileBodyParticipationChanges();
}

void PhysicsManager::broadPhase(Grid::SpeculativePreparedGeometry* speculative) {
    PLATFORMATOR_BENCH_PHASE(BroadPhase);

    grid.applyPendingChanges(speculative);

    PLATFORMATOR_WORK_ADD(broadPhasePasses, 1);
    PLATFORMATOR_BENCH_ADD_COUNTER(BroadPhasePassCount, 1);
}

void PhysicsManager::synchronizeTransformsAndBroadPhase(
    Grid::SpeculativePreparedGeometry* speculative) {
    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    const bool hadPendingTransforms = manager.hasPendingTransforms();
    manager.synchronizeTransforms();
    if (speculative != nullptr && hadPendingTransforms) {
        speculative->reset();
    }
    if (grid.hasPendingChanges()) {
        broadPhase(speculative);
    } else if (speculative != nullptr) {
        speculative->reset();
    }
}

void PhysicsManager::refreshCollisions(CollisionPhase phase,
                                       Grid::SpeculativePreparedGeometry* speculative) {
    synchronizeTransformsAndBroadPhase(speculative);
    narrowPhase(phase);
    reconcileBodyParticipationChanges();
}

void PhysicsManager::preparePhysicsStep() {
    synchronizeTransformsAndBroadPhase();
    reconcileContactResponses();
    narrowPhase(CollisionPhase::PreSolve);
    reconcileBodyParticipationChanges();
}

void PhysicsManager::step(double timeDelta) {
    PLATFORMATOR_BENCH_PHASE(Physics);
    // Pick up changes since the previous step, including response and transform edits.
    preparePhysicsStep();
    advanceEventStage();

    if (resolveKinematicPairs() == KinematicResolution::PositionChanged) {
        // Corrections can create or separate contacts. Refresh after traversal because
        // this may change kinematicSolverPairs itself.
        refreshCollisions(CollisionPhase::KinematicCorrection);
        advanceEventStage();
    }

    solveDynamics(timeDelta);
    Grid::SpeculativePreparedGeometry speculativePrepared;
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(MoveNs);
        speculativePrepared = commitMovedBodies(timeDelta);
    }
    // Events and sleeping decisions need contacts at the committed positions.
    refreshCollisions(CollisionPhase::PostSolve, &speculativePrepared);

    // End-of-physics snapshots must also be recorded on steps with empty queues.
    PLATFORMATOR_BENCH_SET_COUNTER(OccupiedCellCount, grid.getCells().size());
    PLATFORMATOR_BENCH_SET_COUNTER(CandidatePairCount, grid.getCandidatePairCount());
    PLATFORMATOR_BENCH_SET_COUNTER(ActiveCollisionCount, activeContactCount);

    {
        PLATFORMATOR_GRID_DIAG_SCOPE(SleepNs);
        updateSleepingStates(timeDelta);
    }
    emitNarrowPhaseDebugDraw();
    PLATFORMATOR_BENCH_SET_COUNTER(AwakeDynamicBodyCount, awakeDynamicBodies.size());
}

void PhysicsManager::resetBodyState(Rigidbody& body) noexcept {
    body.activeBodyIndex = Rigidbody::INVALID_INDEX;
    body.activeBodyList = Rigidbody::ActiveList::NONE;
    body.participationQueueIndex = Rigidbody::INVALID_INDEX;
    body.islandId = ColliderPair::INVALID_ISLAND_ID;
    body.islandBodyIndex = Rigidbody::INVALID_INDEX;
    body.solverColorMask = 0;
}

void PhysicsManager::clearAll() {
    // The scene retirement pass has reset every body, including detached components.
    for (Collider* collider : colliderComponents) {
        collider->physicsManagerIndex = Collider::INVALID_INDEX;
    }
    for (Collider* collider : pendingColliderResponses) {
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, false);
    }
    grid.clearAll();
    movementCommitFailed = false;
    awakeDynamicBodies.clear();
    movingKinematicBodies.clear();
    pendingBodyChanges.clear();
    colliderComponents.clear();
    pendingColliderResponses.clear();
    activeContactCount = 0;
    pendingPhysicsEvents.clear();
    currentEventStage = 0;

    freeIslandIds.clear();
    activeIslandIds.clear();
    dirtySplitIslandIds.clear();
    kinematicSolverPairs.clear();

    scratch->clear();
}

// ============================================================================
// Physics Events & Gravity
// ============================================================================

namespace {
// Script registration can still be pending when a contact is recorded.
ScriptComponent* collisionListener(const Collider* collider) noexcept {
    if (!collider || !collider->getIsCallbackEligible()) {
        return nullptr;
    }
    const auto* owner = collider->getGameObject();
    return owner ? owner->getComponent<ScriptComponent>() : nullptr;
}

bool hasEligibleListener(const Collider* collider) noexcept {
    const auto* script = collisionListener(collider);
    return script && script->getIsCallbackEligible();
}
}  // namespace

void PhysicsManager::recordContactTransition(PhysicsEvent::EventType type, const ColliderPair* pair,
                                             const Collision* collision) {
    if (type == PhysicsEvent::COLLISION_ENTER) {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionEnterEventCount, 1);
    } else {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionExitEventCount, 1);
    }

    if (!collisionListener(pair->getObjectA()) && !collisionListener(pair->getObjectB())) {
        return;
    }

    pendingPhysicsEvents.push_back(
        PhysicsEvent{type, currentEventStage, pair->getObjectA(), pair->getObjectB(),
                     collision ? std::optional<Collision>(*collision) : std::nullopt});
    PLATFORMATOR_WORK_ADD(contactEventRecords, 1);
}

const std::vector<PhysicsEvent>& PhysicsManager::getPendingPhysicsEvents() const {
    return pendingPhysicsEvents;
}

void PhysicsManager::deliverPhysicsEvent(const PhysicsEvent& event, Collider* receiver,
                                         Collider* other, double timeDelta,
                                         std::exception_ptr& error) {
    // The other endpoint's callback may have removed the collider or replaced its script.
    auto* script = collisionListener(receiver);
    if (!script) {
        return;
    }
    platformator_detail::captureFirstException(error, [&] {
        if (event.type == PhysicsEvent::COLLISION_ENTER) {
            script->dispatchCollisionEnter(event.collision ? &*event.collision : nullptr, other,
                                           timeDelta);
        } else {
            script->dispatchCollisionExit(other, timeDelta);
        }
    });
}

void PhysicsManager::handlePendingPhysicsEvents(double timeDelta) {
    if (pendingPhysicsEvents.empty()) {
        return;
    }

    std::vector<PhysicsEvent> events;
    events.swap(pendingPhysicsEvents);
    currentEventStage = 0;

    auto& sortKeys = scratch->eventSortKeys;
    sortKeys.clear();
    for (size_t i = 0; i < events.size(); ++i) {
        const PhysicsEvent& event = events[i];
        if (!hasEligibleListener(event.colliderA) && !hasEligibleListener(event.colliderB)) {
            continue;
        }
        const uint16_t family = event.type == PhysicsEvent::COLLISION_EXIT ? 0u : 1u;
        sortKeys.push_back(platformator_detail::EventSortKey{
            event.colliderA->getHandle().slot,
            event.colliderB->getHandle().slot,
            static_cast<uint32_t>(i),
            static_cast<uint16_t>((static_cast<uint16_t>(event.stage) << 1u) | family),
        });
    }

    // Slots cannot be reused until dispatch and retirement finish. Equal endpoint
    // slots therefore identify the same pair, with enqueue order breaking ties.
    std::sort(sortKeys.begin(), sortKeys.end(), [](const auto& a, const auto& b) {
        return std::tie(a.stageFamily, a.slotA, a.slotB, a.index) <
               std::tie(b.stageFamily, b.slotA, b.slotB, b.index);
    });

    std::exception_ptr error;
    for (const auto& entry : sortKeys) {
        const PhysicsEvent& event = events[entry.index];
        deliverPhysicsEvent(event, event.colliderA, event.colliderB, timeDelta, error);
        deliverPhysicsEvent(event, event.colliderB, event.colliderA, timeDelta, error);
    }
    sortKeys.clear();
    if (pendingPhysicsEvents.empty()) {
        events.clear();
        pendingPhysicsEvents.swap(events);
    }
    if (error) {
        std::rethrow_exception(error);
    }
}

const Eigen::Vector2f& PhysicsManager::getGravityVector() const {
    return gravityVector;
}

const Eigen::Vector2f& PhysicsManager::getGravityVectorNormalized() const {
    return gravityVectorNormalized;
}
