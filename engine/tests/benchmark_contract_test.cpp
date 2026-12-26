#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>
#include <platformator/sprite.h>

#include <iostream>

#include "benchmark/benchmark.h"
#include "benchmark/broadphaseworkload.h"
#include "core/constants.h"
#include "test_support.h"

using namespace test_support;
#if PLATFORMATOR_ENABLE_BENCHMARKS
using namespace platformator_detail;

namespace {
void measureStep(platformator::Runtime& runtime, const std::function<void(double)>& hook = {}) {
    BenchmarkStepTimer timer;
    if (hook) {
        runtime.simulateFrameWithCustomCallback(dt, hook);
    } else {
        runtime.simulateFrame(dt);
    }
}

struct Trace {
    bool callbacks = true, destructors = true;
    int destroyed = 0;
};

struct RetiredWork : test_support::Behavior {
    explicit RetiredWork(Trace& trace, bool destroyOnUpdate = false)
        : trace(trace), destroyOnUpdate(destroyOnUpdate) {}

    void update(double) override {
        if (destroyOnUpdate) {
            getGameObject()->destroy();
        }
    }

    void onDestroy() override {
        auto& recorder = BenchmarkRecorder::getInstance();
        trace.callbacks &= recorder.scopeActive(BenchmarkScopeId::CompleteStep);
    }

    ~RetiredWork() override {
        auto& recorder = BenchmarkRecorder::getInstance();
        trace.destructors &= recorder.scopeActive(BenchmarkScopeId::CompleteStep);
        ++trace.destroyed;
    }

    Trace& trace;
    bool destroyOnUpdate = false;
};

void collisionPassCounters() {
    platformator::Runtime runtime(physicsOnly());
    auto& recorder = BenchmarkRecorder::getInstance();
    recorder.reset();
    auto* mover =
        runtime.createGameObject()->addComponent<BoxCollider>(10, 10)->addComponent<Rigidbody>(
            KINEMATIC, false);
    mover->getComponent<Collider>()->setIsTrigger(true);
    runtime.createGameObject()
        ->setPosition({0, 8})
        ->addComponent<BoxCollider>(10, 10)
        ->addComponent<Rigidbody>(STATIC, false);
    const auto check = [&](int pre, int correction, int post) {
        const int total = pre + correction + post;
        const auto count = [&](BenchmarkCounterId id) {
            return recorder.samples().back().counters[static_cast<size_t>(id)];
        };
        require(count(BenchmarkCounterId::PreSolveGeometryPairs) == pre &&
                    count(BenchmarkCounterId::KinematicCorrectionGeometryPairs) == correction &&
                    count(BenchmarkCounterId::PostSolveGeometryPairs) == post &&
                    count(BenchmarkCounterId::PendingNarrowPhasePairCount) == total &&
                    count(BenchmarkCounterId::BroadPhasePassCount) == total &&
                    count(BenchmarkCounterId::NarrowPhasePassCount) == total,
                "A single moving pair must contribute once per nonempty collision pass");
        require(count(BenchmarkCounterId::CandidatePairCount) == 1 &&
                    count(BenchmarkCounterId::ActiveCollisionCount) == 1,
                "End-of-step snapshots must include persistent contacts even on idle steps");
    };
    measureStep(runtime);
    measureStep(runtime);
    check(0, 0, 0);
    measureStep(runtime, [&](double) {
        mover->setPosition({0.5f, 0});
        mover->getComponent<Rigidbody>()->setVelocity({12, 0});
    });
    check(1, 0, 1);
    measureStep(runtime);
    check(0, 0, 1);
    measureStep(runtime, [&](double) {
        mover->getComponent<Rigidbody>()->setVelocity({0, 0});
        mover->setPosition({1, 0});
    });
    check(1, 0, 0);
    measureStep(runtime, [&](double) {
        mover->getComponent<Collider>()->setIsTrigger(false);
        mover->setPosition({0, 0});
        mover->getComponent<Rigidbody>()->setVelocity({12, 0});
    });
    check(1, 1, 1);
    measureStep(runtime, [&](double) {
        // Exactly touching the wall stops normal motion without correcting position.
        mover->setPosition({0, -2});
        mover->getComponent<Rigidbody>()->setVelocity({0, 120});
    });
    check(1, 0, 0);
}

void generatedEventCounters() {
    for (int recipients = 0; recipients <= 2; ++recipients) {
        platformator::Runtime runtime(physicsOnly());
        auto& recorder = BenchmarkRecorder::getInstance();
        recorder.configure(8, {{"scenario", "event-contract"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 0},
                               {"measured_steps", 8},
                               {"repetitions", 1},
                               {"rendering", false}});
        auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        for (int endpoint = 0; endpoint < recipients; ++endpoint) {
            auto* owner = endpoint == 0 ? a : b;
            owner->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
                new test_support::Behavior);
        }
        const auto count = [&](BenchmarkCounterId id) {
            return recorder.samples().back().counters[static_cast<size_t>(id)];
        };
        measureStep(runtime);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 1,
                "Generated Enter is one pair regardless of recipients");
        measureStep(runtime);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 0 &&
                    count(BenchmarkCounterId::CollisionExitEventCount) == 0,
                "Persistent contact does not increment transition counters");
        measureStep(runtime, [&](double) {
            a->destroy();
            b->destroy();
        });
        require(count(BenchmarkCounterId::CollisionExitEventCount) == 1,
                "Both-retired cleanup Exit belongs to the current complete step");
        a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        measureStep(runtime);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 1,
                "New listener-free lifetime is counted");
        a->destroy();  // No active recording frame.
        measureStep(runtime);
        require(count(BenchmarkCounterId::CollisionExitEventCount) == 0,
                "Out-of-frame Exit cannot leak into next sample");
    }
}

void gridDiagnosticsContract() {
    auto& recorder = BenchmarkRecorder::getInstance();
#if !PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    {
        platformator::Runtime runtime(physicsOnly());
        recorder.configure(2, {{"scenario", "grid-diag-off"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 0},
                               {"measured_steps", 2},
                               {"repetitions", 1},
                               {"rendering", false}});
        runtime.createGameObject()->addComponent<BoxCollider>(10, 10);
        measureStep(runtime);
        measureStep(runtime);
        const auto path = std::filesystem::absolute("benchmark-grid-diag-off.json");
        recorder.writeOutputs(path.string());
        nlohmann::json runJson;
        {
            std::ifstream file(path);
            file >> runJson;
        }
        require(!runJson.contains("grid_diagnostics"),
                "grid_diagnostics must be absent when phase timings are disabled");
        std::filesystem::remove(path);
    }
#else
    const std::array<const char*, 99> expectedKeys = {
        "move_ns",
        "move_parallel_ns",
        "move_publish_ns",
        "move_serial_ns",
        "prepare_ns",
        "publish_ns",
        "structure_ns",
        "cells_ns",
        "reduce_ns",
        "reduce_gather_ns",
        "reduce_sort_ns",
        "reduce_apply_ns",
        "reduce_existing_ns",
        "reduce_lifecycle_ns",
        "reclaim_ns",
        "pair_queue_ns",
        "pair_queue_empty_ns",
        "pair_queue_serial_ns",
        "pair_queue_parallel_collect_ns",
        "pair_queue_parallel_publish_ns",
        "sleep_ns",
        "fat_bound_replacements",
        "additions",
        "dirty_cells",
        "cell_sync_ops",
        "cell_remove_ops",
        "cell_add_ops",
        "touched_cells_occ_0",
        "touched_cells_occ_1_4",
        "touched_cells_occ_5_8",
        "touched_cells_occ_9_plus",
        "touched_cells_small",
        "touched_cells_already_dense",
        "touched_cells_promoted",
        "touched_cells_dense_le_4",
        "touched_cells_occ_9_12",
        "touched_cells_occ_13_16",
        "touched_cells_occ_17_24",
        "touched_cells_occ_25_32",
        "touched_cells_occ_33_plus",
        "touched_ops_occ_0",
        "touched_ops_occ_1_4",
        "touched_ops_occ_5_8",
        "touched_ops_occ_9_12",
        "touched_ops_occ_13_16",
        "touched_ops_occ_17_24",
        "touched_ops_occ_25_32",
        "touched_ops_occ_33_plus",
        "delta_raw_pos",
        "delta_raw_neg",
        "delta_raw_total",
        "delta_raw_abs_sum",
        "delta_unique_pairs",
        "delta_groups_zero",
        "delta_groups_pos",
        "delta_groups_neg",
        "delta_net_abs_sum",
        "candidate_pairs_added",
        "candidate_pairs_removed",
        "candidate_pairs_witness_changed",
        "delta_origin_small",
        "delta_origin_dense",
        "delta_origin_promotion",
        "move_bodies_visited",
        "move_bodies_unchanged",
        "move_isolated_roots",
        "move_fallback_bodies",
        "move_translation_only",
        "move_rotation_only",
        "move_both_trans_rot",
        "move_parallel_batches",
        "move_serial_batches",
        "move_isolated_sync_requests",
        "move_isolated_sync_enqueues",
        "move_vis_already_dirty",
        "move_vis_sprite_lookups",
        "move_vis_invalidations",
        "pair_queue_empty_entries",
        "pair_queue_serial_entries",
        "pair_queue_parallel_entries",
        "pair_queue_parallel_appended_pairs",
        "solver_kinematic_ns",
        "solver_islands_ns",
        "solver_map_ns",
        "solver_prepare_ns",
        "solver_integrate_vel_ns",
        "solver_warm_start_ns",
        "solver_bias_ns",
        "solver_integrate_pos_ns",
        "solver_relax_ns",
        "solver_restitution_ns",
        "solver_writeback_ns",
        "solver_mapped_bodies",
        "solver_active_colors",
        "solver_color_passes",
        "solver_wide_blocks",
        "solver_scalar_constraints",
        "solver_overflow_contacts",
        "solver_restitution_batches"};
    const auto checkJsonShape = [&](const nlohmann::json& runJson, size_t expectedLen) {
        require(runJson.contains("grid_diagnostics"),
                "grid_diagnostics must be present when phase timings are enabled");
        const auto& diag = runJson.at("grid_diagnostics");
        require(diag.is_object() && diag.size() == expectedKeys.size(),
                "Unexpected grid_diagnostics key count");
        for (const char* key : expectedKeys) {
            require(diag.contains(key) && diag.at(key).is_array() &&
                        diag.at(key).size() == expectedLen,
                    std::string("Missing or misaligned grid_diagnostics array: ") + key);
            for (const auto& value : diag.at(key)) {
                require(value.is_number_unsigned(),
                        std::string("Non-unsigned value in grid_diagnostics.") + key);
            }
        }
        for (size_t i = 0; i < expectedLen; ++i) {
            const auto g = [&](const char* k) { return diag.at(k)[i].get<uint64_t>(); };
            const uint64_t dirty = g("dirty_cells");
            const uint64_t occ9Plus = g("touched_cells_occ_9_plus");
            require(g("touched_cells_occ_0") + g("touched_cells_occ_1_4") +
                            g("touched_cells_occ_5_8") + occ9Plus ==
                        dirty,
                    "Touched-cell occupancy buckets must sum to dirty_cells per step");
            require(g("touched_cells_occ_9_12") + g("touched_cells_occ_13_16") +
                            g("touched_cells_occ_17_24") + g("touched_cells_occ_25_32") +
                            g("touched_cells_occ_33_plus") ==
                        occ9Plus,
                    "Fine touched-cell occupancy buckets must sum to occ_9_plus");
            require(g("touched_cells_small") + g("touched_cells_already_dense") +
                            g("touched_cells_promoted") ==
                        dirty,
                    "Touched-cell representation counts must sum to dirty_cells");
            const uint64_t totalOps =
                g("cell_sync_ops") + g("cell_remove_ops") + g("cell_add_ops");
            const uint64_t opsSum = g("touched_ops_occ_0") + g("touched_ops_occ_1_4") +
                                    g("touched_ops_occ_5_8") + g("touched_ops_occ_9_12") +
                                    g("touched_ops_occ_13_16") + g("touched_ops_occ_17_24") +
                                    g("touched_ops_occ_25_32") + g("touched_ops_occ_33_plus");
            require(opsSum == totalOps, "Occupancy-attributed pending ops must equal total ops");
            require(g("delta_raw_pos") + g("delta_raw_neg") == g("delta_raw_total"),
                    "Positive + negative raw deltas must equal total raw deltas");
            require(g("delta_groups_zero") + g("delta_groups_pos") + g("delta_groups_neg") ==
                        g("delta_unique_pairs"),
                    "Zero + positive + negative groups must equal unique pairs");
            require(g("delta_net_abs_sum") <= g("delta_raw_abs_sum"),
                    "Absolute net delta sum must not exceed absolute raw delta sum");
            require(g("delta_origin_small") + g("delta_origin_dense") +
                            g("delta_origin_promotion") ==
                        g("delta_raw_total"),
                    "Delta origin totals must equal total raw deltas");
            require(g("move_parallel_ns") + g("move_publish_ns") + g("move_serial_ns") <=
                        g("move_ns"),
                    "Nested move timings must fit within move_ns");
            require(g("reduce_gather_ns") + g("reduce_sort_ns") + g("reduce_apply_ns") <=
                        g("reduce_ns"),
                    "Nested reduce timings must fit within reduce_ns");
            require(g("reduce_existing_ns") + g("reduce_lifecycle_ns") <= g("reduce_apply_ns"),
                    "Nested reduce apply sub-timings must fit within reduce_apply_ns");
            const uint64_t changed = g("move_isolated_roots") + g("move_fallback_bodies");
            require(g("move_bodies_unchanged") + changed == g("move_bodies_visited"),
                    "Movement path categories must sum to visited bodies");
            require(g("move_translation_only") + g("move_rotation_only") +
                            g("move_both_trans_rot") ==
                        changed,
                    "Movement motion kinds must sum to changed bodies");
            require(g("move_vis_already_dirty") + g("move_vis_sprite_lookups") == changed,
                    "Visibility outcomes must sum to changed bodies");
            require(g("move_vis_invalidations") <= g("move_vis_sprite_lookups"),
                    "Visibility invalidations cannot exceed sprite lookups");
            require(g("move_isolated_sync_enqueues") <= g("move_isolated_sync_requests"),
                    "Isolated sync enqueues cannot exceed isolated sync requests");
            require(g("move_isolated_sync_enqueues") <=
                        runJson.at("counters").at("queued_sync_count")[i].get<uint64_t>(),
                    "Isolated sync enqueues cannot exceed whole-step queued_sync_count");
            if (g("move_parallel_batches") == 0) {
                require(g("move_parallel_ns") == 0 && g("move_publish_ns") == 0,
                        "Serial/empty move path must have zero parallel/publish times");
            }
            if (g("move_serial_batches") == 0) {
                require(g("move_serial_ns") == 0,
                        "Parallel/empty move path must have zero serial time");
            }
            constexpr uint64_t kPairQueueRoundingSlackNs = 16;
            const uint64_t pairQueueChildrenNs = g("pair_queue_empty_ns") +
                                                 g("pair_queue_serial_ns") +
                                                 g("pair_queue_parallel_collect_ns") +
                                                 g("pair_queue_parallel_publish_ns");
            require(pairQueueChildrenNs <= g("pair_queue_ns") + kPairQueueRoundingSlackNs,
                    "Nested pair-queue child timings must fit within pair_queue_ns");
            if (g("pair_queue_empty_entries") == 0) {
                require(g("pair_queue_empty_ns") == 0,
                        "Zero empty-candidate pair-queue entries must have zero empty time");
            }
            if (g("pair_queue_serial_entries") == 0) {
                require(g("pair_queue_serial_ns") == 0,
                        "Zero serial pair-queue entries must have zero serial time");
            }
            if (g("pair_queue_parallel_entries") == 0) {
                require(g("pair_queue_parallel_collect_ns") == 0 &&
                            g("pair_queue_parallel_publish_ns") == 0 &&
                            g("pair_queue_parallel_appended_pairs") == 0,
                        "Zero parallel pair-queue entries must have zero parallel times/appends");
            }
            constexpr uint64_t kSolverRoundingSlackNs = 64;
            const uint64_t solverChildrenNs =
                g("solver_kinematic_ns") + g("solver_islands_ns") + g("solver_map_ns") +
                g("solver_prepare_ns") + g("solver_integrate_vel_ns") + g("solver_warm_start_ns") +
                g("solver_bias_ns") + g("solver_integrate_pos_ns") + g("solver_relax_ns") +
                g("solver_restitution_ns") + g("solver_writeback_ns");
            const uint64_t resolveCollisionsNs =
                runJson.at("scopes_ns").at("resolve_collisions")[i].get<uint64_t>();
            require(solverChildrenNs <= resolveCollisionsNs + kSolverRoundingSlackNs,
                    "Nested solver child timings must fit within resolve_collisions: children=" +
                        std::to_string(solverChildrenNs) +
                        " resolve_collisions=" + std::to_string(resolveCollisionsNs));
            if (g("solver_active_colors") == 0) {
                require(g("solver_mapped_bodies") == 0 && g("solver_color_passes") == 0 &&
                            g("solver_wide_blocks") == 0 && g("solver_scalar_constraints") == 0 &&
                            g("solver_overflow_contacts") == 0 &&
                            g("solver_restitution_batches") == 0 && g("solver_prepare_ns") == 0 &&
                            g("solver_integrate_vel_ns") == 0 && g("solver_warm_start_ns") == 0 &&
                            g("solver_bias_ns") == 0 && g("solver_integrate_pos_ns") == 0 &&
                            g("solver_relax_ns") == 0 && g("solver_restitution_ns") == 0 &&
                            g("solver_writeback_ns") == 0,
                        "Zero active colors must have zero post-map solver times and counts");
            }
            if (g("solver_restitution_batches") == 0) {
                require(g("solver_restitution_ns") == 0,
                        "Zero restitution batches must have zero solver_restitution_ns");
            }
        }
    };

    // Reset after warmup, empty frame, known counts, and two grid calls in one frame.
    {
        platformator::Runtime runtime(physicsOnly());
        recorder.reset();
        // Warmup step before configure must not leak into measured samples.
        auto* warmupBody =
            runtime.createGameObject()->addComponent<BoxCollider>(10, 10)->addComponent<Rigidbody>(
                STATIC, false);
        warmupBody->getComponent<Collider>()->setIsTrigger(true);
        measureStep(runtime);
        recorder.configure(4, {{"scenario", "grid-diag-on"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 4},
                               {"repetitions", 1},
                               {"rendering", false}});

        // Out-of-frame diagnostic writes must be ignored.
        recorder.addGridDiagCount(BenchmarkGridDiagCountId::Additions, 77);
        recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PrepareNs, 999);

        // Step 0: empty frame (no grid work).
        measureStep(runtime);
        {
            const auto& diag = recorder.gridDiagnosticSamples().back();
            for (uint64_t count : diag.counts) {
                require(count == 0, "Empty frame must record zero grid diagnostic counts");
            }
            require(diag.durationsNs[static_cast<size_t>(BenchmarkGridDiagTimeId::PrepareNs)] == 0 &&
                        diag.durationsNs[static_cast<size_t>(BenchmarkGridDiagTimeId::PublishNs)] == 0 &&
                        diag.durationsNs[static_cast<size_t>(BenchmarkGridDiagTimeId::CellsNs)] == 0 &&
                        diag.durationsNs[static_cast<size_t>(BenchmarkGridDiagTimeId::MovePublishNs)] == 0,
                    "Empty frame must ignore out-of-frame writes and warmup");
        }

        // Step 1: add one new collider inside the step -> known additions=1, fat_bound_replacements=0,
        // dirty_cells>=1, cell_add_ops==dirty_cells, touched_cells_occ_1_4==dirty_cells.
        GameObject* mover = nullptr;
        measureStep(runtime, [&](double) {
            mover = runtime.createGameObject()
                        ->setPosition({500, 0})
                        ->addComponent<BoxCollider>(10, 10)
                        ->addComponent<Rigidbody>(KINEMATIC, false);
            mover->getComponent<Collider>()->setIsTrigger(true);
        });
        {
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto get = [&](BenchmarkGridDiagCountId id) {
                return c[static_cast<size_t>(id)];
            };
            require(get(BenchmarkGridDiagCountId::Additions) == 1 &&
                        get(BenchmarkGridDiagCountId::FatBoundReplacements) == 0 &&
                        get(BenchmarkGridDiagCountId::DirtyCells) >= 1 &&
                        get(BenchmarkGridDiagCountId::CellAddOps) ==
                            get(BenchmarkGridDiagCountId::DirtyCells) &&
                        get(BenchmarkGridDiagCountId::CellRemoveOps) == 0 &&
                        get(BenchmarkGridDiagCountId::CellSyncOps) == 0 &&
                        get(BenchmarkGridDiagCountId::TouchedCellsOcc1To4) ==
                            get(BenchmarkGridDiagCountId::DirtyCells),
                    "Single collider addition must record exact diagnostic counts (add=" +
                        std::to_string(get(BenchmarkGridDiagCountId::Additions)) +
                        " repl=" +
                        std::to_string(get(BenchmarkGridDiagCountId::FatBoundReplacements)) +
                        " dirty=" +
                        std::to_string(get(BenchmarkGridDiagCountId::DirtyCells)) +
                        " cellAdd=" +
                        std::to_string(get(BenchmarkGridDiagCountId::CellAddOps)) +
                        " cellRem=" +
                        std::to_string(get(BenchmarkGridDiagCountId::CellRemoveOps)) +
                        " cellSync=" +
                        std::to_string(get(BenchmarkGridDiagCountId::CellSyncOps)) +
                        " occ1_4=" +
                        std::to_string(get(BenchmarkGridDiagCountId::TouchedCellsOcc1To4)) + ")");
        }

        // Step 2: two grid calls in one frame (PreSolve + PostSolve).
        // First jump far enough to replace fat bounds in PreSolve, then move fast enough
        // to replace fat bounds again in PostSolve.
        measureStep(runtime, [&](double) {
            mover->setPosition({1000, 0});
            mover->getComponent<Rigidbody>()->setVelocity({6000, 0});
        });
        {
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto get = [&](BenchmarkGridDiagCountId id) {
                return c[static_cast<size_t>(id)];
            };
            require(get(BenchmarkGridDiagCountId::Additions) == 0 &&
                        get(BenchmarkGridDiagCountId::FatBoundReplacements) == 2 &&
                        get(BenchmarkGridDiagCountId::DirtyCells) >= 2,
                    "Two grid calls in one frame must accumulate fat-bound replacements and dirty cells");
        }

        // Step 3: remove mover -> cell_remove_ops >= 1 and touched_cells_occ_0 >= 1.
        measureStep(runtime, [&](double) { mover->destroy(); });
        {
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto get = [&](BenchmarkGridDiagCountId id) {
                return c[static_cast<size_t>(id)];
            };
            require(get(BenchmarkGridDiagCountId::Additions) == 0 &&
                        get(BenchmarkGridDiagCountId::FatBoundReplacements) == 0 &&
                        get(BenchmarkGridDiagCountId::CellRemoveOps) >= 1 &&
                        get(BenchmarkGridDiagCountId::TouchedCellsOcc0) >= 1,
                    "Removing an isolated collider must record empty touched cell occupancy");
        }

        const auto path = std::filesystem::absolute("benchmark-grid-diag-on.json");
        recorder.writeOutputs(path.string());
        nlohmann::json runJson;
        {
            std::ifstream file(path);
            file >> runJson;
        }
        checkJsonShape(runJson, 4);
        require(runJson.at("grid_diagnostics").at("additions")[1] == 1 &&
                    runJson.at("grid_diagnostics").at("fat_bound_replacements")[2] == 2,
                "Serialized grid_diagnostics must preserve per-step chronological values");
        std::filesystem::remove(path);
    }

    // P4a movement diagnostics: serial mixed categories, rendered sprite invalidation, and
    // parallel vs 1-worker fallback paths.
    {
        platformator::Runtime runtime(physicsOnly());
        recorder.configure(1, {{"scenario", "move-diag-serial-categories"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 0},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        auto makeBody = [&](float x, float y, float vx, float av, bool withCollider) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, y})
                            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            obj->getComponent<Rigidbody>()->setVelocity({vx, 0.f})->setAngularVelocity(av);
            if (withCollider) {
                obj->addComponent<BoxCollider>(10.f, 10.f);
            }
            return obj;
        };
        makeBody(0.f, 0.f, 0.f, 0.f, true);       // unchanged
        makeBody(50.f, 0.f, 120.f, 0.f, true);    // isolated translation-only + collider
        makeBody(100.f, 0.f, 0.f, 1.f, true);     // isolated rotation-only + collider
        makeBody(150.f, 0.f, 120.f, 1.f, true);   // isolated both + collider
        makeBody(200.f, 0.f, 120.f, 0.f, false);  // isolated translation-only, collider-free
        auto* parent = runtime.createGameObject()->setPosition({300.f, 0.f});
        auto* child = makeBody(300.f, 0.f, 120.f, 0.f, true);  // parented fallback
        parent->addChild(child);
        measureStep(runtime);
        const auto& sample = recorder.gridDiagnosticSamples().back();
        const auto g = [&](BenchmarkGridDiagCountId id) {
            return sample.counts[static_cast<size_t>(id)];
        };
        require(g(BenchmarkGridDiagCountId::MoveSerialBatches) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveParallelBatches) == 0 &&
                    sample.durationsNs[static_cast<size_t>(
                        BenchmarkGridDiagTimeId::MoveParallelNs)] == 0 &&
                    sample.durationsNs[static_cast<size_t>(
                        BenchmarkGridDiagTimeId::MovePublishNs)] == 0 &&
                    g(BenchmarkGridDiagCountId::MoveBodiesVisited) == 6 &&
                    g(BenchmarkGridDiagCountId::MoveBodiesUnchanged) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedRoots) == 4 &&
                    g(BenchmarkGridDiagCountId::MoveFallbackBodies) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveTranslationOnly) == 3 &&
                    g(BenchmarkGridDiagCountId::MoveRotationOnly) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveBothTransRot) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests) == 3 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == 3 &&
                    g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == 5 &&
                    g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == 0 &&
                    g(BenchmarkGridDiagCountId::MoveVisInvalidations) == 0,
                "Unexpected P4a serial mixed-category movement counts: visited=" +
                    std::to_string(g(BenchmarkGridDiagCountId::MoveBodiesVisited)) +
                    " unchanged=" +
                    std::to_string(g(BenchmarkGridDiagCountId::MoveBodiesUnchanged)) +
                    " iso=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedRoots)) +
                    " fb=" + std::to_string(g(BenchmarkGridDiagCountId::MoveFallbackBodies)) +
                    " tOnly=" + std::to_string(g(BenchmarkGridDiagCountId::MoveTranslationOnly)) +
                    " rOnly=" + std::to_string(g(BenchmarkGridDiagCountId::MoveRotationOnly)) +
                    " both=" + std::to_string(g(BenchmarkGridDiagCountId::MoveBothTransRot)) +
                    " req=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests)) +
                    " enq=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues)) +
                    " dirty=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty)) +
                    " look=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisSpriteLookups)) +
                    " inv=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisInvalidations)));
    }

    // Parented rotating box: fallback path schedules collider sync via whole-step
    // queued_sync_count without incrementing isolated-root sync counters.
    {
        platformator::Runtime runtime(physicsOnly());
        auto* parent = runtime.createGameObject()->setPosition({100.f, 0.f});
        auto* child = runtime.createGameObject()
                          ->setPosition({100.f, 0.f})
                          ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                          ->addComponent<BoxCollider>(10.f, 10.f);
        parent->addChild(child);
        child->getComponent<Rigidbody>()->setAngularVelocity(1.f);
        // Settle setup transform/collider synchronization before measuring one step.
        measureStep(runtime);
        recorder.configure(1, {{"scenario", "move-diag-parented-rotation"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        measureStep(runtime);
        const auto& c = recorder.gridDiagnosticSamples().back().counts;
        const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
        const int64_t queuedSync =
            recorder.samples().back().counters[static_cast<size_t>(BenchmarkCounterId::QueuedSyncCount)];
        require(g(BenchmarkGridDiagCountId::MoveFallbackBodies) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedRoots) == 0 &&
                    g(BenchmarkGridDiagCountId::MoveRotationOnly) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests) == 0 &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == 0 &&
                    queuedSync == 1,
                "Parented rotation must record fallback sync in queued_sync_count only: fb=" +
                    std::to_string(g(BenchmarkGridDiagCountId::MoveFallbackBodies)) +
                    " rot=" + std::to_string(g(BenchmarkGridDiagCountId::MoveRotationOnly)) +
                    " isoReq=" +
                    std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests)) +
                    " isoEnq=" +
                    std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues)) +
                    " queuedSync=" + std::to_string(queuedSync));
    }

    {
        platformator::Runtime runtime;
        runtime.createMainCameraIfNoMainCameraExists();
        for (int i = 0; i < 2; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({float(i) * 50.f, 0.f})
                            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            obj->getComponent<Rigidbody>()->setVelocity({120.f, 0.f});
            obj->addComponent<Sprite>("assets/textures/black_square.png", 8.f, 8.f);
        }
        // Clear initial spawn visibility dirtiness via one unmeasured render frame.
        require(runtime.simulateAndRenderFrame(dt), "Warmup render frame failed");
        recorder.configure(1, {{"scenario", "move-diag-sprite-vis"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", true}});
        require(runtime.simulateAndRenderFrame(dt), "Measured render frame failed");
        const auto& c = recorder.gridDiagnosticSamples().back().counts;
        const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
        require(g(BenchmarkGridDiagCountId::MoveBodiesVisited) == 2 &&
                    g(BenchmarkGridDiagCountId::MoveVisInvalidations) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == 1 &&
                    g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == 1,
                "First moved sprite must invalidate visibility and second must see already-dirty: "
                "visited=" + std::to_string(g(BenchmarkGridDiagCountId::MoveBodiesVisited)) +
                    " dirty=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty)) +
                    " look=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisSpriteLookups)) +
                    " inv=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisInvalidations)));
    }

    const size_t thresholdBodies = BODY_INTEGRATION_PARALLEL_THRESHOLD + 44;
    for (size_t workers : {size_t(1), size_t(6)}) {
        if (workers == 6 && tbb::this_task_arena::max_concurrency() < 6) {
            continue;
        }
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        recorder.configure(1, {{"scenario", "move-diag-threshold"},
                               {"workers", workers},
                               {"dt", dt},
                               {"warmup_steps", 0},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        for (size_t i = 0; i < thresholdBodies; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({float(i) * 40.f, 0.f})
                            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            obj->getComponent<Rigidbody>()->setVelocity({120.f, 0.f});
            obj->addComponent<BoxCollider>(10.f, 10.f);
        }
        measureStep(runtime);
        const auto& sample = recorder.gridDiagnosticSamples().back();
        const auto g = [&](BenchmarkGridDiagCountId id) {
            return sample.counts[static_cast<size_t>(id)];
        };
        const bool expectParallel = workers > 1;
        require(g(BenchmarkGridDiagCountId::MoveParallelBatches) == uint64_t(expectParallel) &&
                    g(BenchmarkGridDiagCountId::MoveSerialBatches) == uint64_t(!expectParallel) &&
                    g(BenchmarkGridDiagCountId::MoveBodiesVisited) == thresholdBodies &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedRoots) == thresholdBodies &&
                    g(BenchmarkGridDiagCountId::MoveTranslationOnly) == thresholdBodies &&
                    g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == thresholdBodies &&
                    (expectParallel
                         ? sample.durationsNs[static_cast<size_t>(
                               BenchmarkGridDiagTimeId::MoveSerialNs)] == 0
                         : (sample.durationsNs[static_cast<size_t>(
                                BenchmarkGridDiagTimeId::MoveParallelNs)] == 0 &&
                            sample.durationsNs[static_cast<size_t>(
                                BenchmarkGridDiagTimeId::MovePublishNs)] == 0)),
                "Unexpected P4a parallel/serial dispatch counts");
    }

    // P4a-1: Verify already-dirty isolated fast path, clean-cache sprite lookups,
    // zero-sprite clean scans, fallback invalidation refresh, and mixed motion kinds
    // on both serial (1 worker) and parallel (6 workers) batches.
    for (size_t workers : {size_t(1), size_t(6)}) {
        if (workers == 6 && tbb::this_task_arena::max_concurrency() < 6) {
            continue;
        }
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        const bool expectParallel = workers > 1;
        constexpr size_t dynamicCount = 260;
        constexpr size_t kinematicCount = 40;
        constexpr size_t bodyCount = dynamicCount + kinematicCount;
        static_assert(bodyCount > BODY_INTEGRATION_PARALLEL_THRESHOLD,
                      "P4a-1 movement fixture must exceed parallel integration threshold");

        // Case A: Initially clean visibility with non-sprite movers before first
        // registered sprite, followed by many isolated movers, plus fallback & kinematic.
        {
            platformator::Runtime runtime;
            runtime.createMainCameraIfNoMainCameraExists();
            std::vector<Rigidbody*> dynBodies;
            std::vector<Rigidbody*> kinBodies;
            dynBodies.reserve(dynamicCount);
            kinBodies.reserve(kinematicCount);
            std::vector<GameObject*> staticAnchors;

            // Indices 0..15: isolated dynamic movers WITHOUT sprite.
            // 0..7 trans+col, 8..9 trans no-col, 10..11 rot+col, 12..13 both+col, 14..15 unchanged.
            for (size_t i = 0; i < 16; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                if (i != 8 && i != 9) {
                    obj->addComponent<BoxCollider>(10.f, 10.f);
                }
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Index 16: first moving registered Sprite (isolated, trans+col).
            {
                auto* obj = runtime.createGameObject()->setPosition({16.f * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                obj->addComponent<Sprite>("assets/textures/black_square.png", 8.f, 8.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Indices 17..255: isolated dynamic movers (mix of collider-free, rot, both, unchanged).
            for (size_t i = 17; i < 256; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                if (i % 10 != 0) {
                    obj->addComponent<BoxCollider>(10.f, 10.f);
                }
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Index 256: fallback (parented) dynamic body, trans+col.
            {
                auto* anchor = runtime.createGameObject()->setPosition({256.f * 40.f, 100.f});
                staticAnchors.push_back(anchor);
                auto* obj = runtime.createGameObject()->setPosition({256.f * 40.f, 100.f});
                anchor->addChild(obj);
                obj->addComponent<BoxCollider>(10.f, 10.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Index 257: fallback (has child) dynamic body, rot-only+col.
            {
                auto* obj = runtime.createGameObject()->setPosition({257.f * 40.f, 100.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                auto* child = runtime.createGameObject()->setPosition({5.f, 0.f});
                obj->addChild(child);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Indices 258..259: isolated unchanged dynamic bodies.
            for (size_t i = 258; i < 260; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            // Kinematic bodies (40 total): 0..29 trans+col, 30..34 rot-only no-col, 35..39 trans no-col.
            for (size_t i = 0; i < 40; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 200.f});
                if (i < 30) {
                    obj->addComponent<BoxCollider>(10.f, 10.f);
                }
                kinBodies.push_back(obj->addComponent<Rigidbody>(BodyType::KINEMATIC, false)
                                        ->getComponent<Rigidbody>());
            }
            (void)staticAnchors;

            // Two zero-velocity render frames leave visibility clean (nextPass == Reuse).
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case A warmup 1 failed");
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case A warmup 2 failed");

            uint64_t expectedUnchanged = 0;
            uint64_t expectedIsolated = 0;
            uint64_t expectedFallback = 0;
            uint64_t expectedTransOnly = 0;
            uint64_t expectedRotOnly = 0;
            uint64_t expectedBoth = 0;
            uint64_t expectedIsoSync = 0;

            for (size_t i = 0; i < 16; ++i) {
                if (i < 8) {
                    dynBodies[i]->setVelocity({120.f, 0.f});
                    ++expectedIsolated;
                    ++expectedTransOnly;
                    ++expectedIsoSync;
                } else if (i < 10) {
                    dynBodies[i]->setVelocity({120.f, 0.f});
                    ++expectedIsolated;
                    ++expectedTransOnly;
                } else if (i < 12) {
                    dynBodies[i]->setAngularVelocity(2.0f);
                    ++expectedIsolated;
                    ++expectedRotOnly;
                    ++expectedIsoSync;
                } else if (i < 14) {
                    dynBodies[i]->setVelocity({120.f, 0.f});
                    dynBodies[i]->setAngularVelocity(2.0f);
                    ++expectedIsolated;
                    ++expectedBoth;
                    ++expectedIsoSync;
                } else {
                    ++expectedUnchanged;
                }
            }
            // Index 16: registered sprite (isolated, trans+col)
            dynBodies[16]->setVelocity({120.f, 0.f});
            ++expectedIsolated;
            ++expectedTransOnly;
            ++expectedIsoSync;
            // Indices 17..255
            for (size_t i = 17; i < 256; ++i) {
                const bool hasCol = (i % 10 != 0);
                if (i % 17 == 0) {
                    ++expectedUnchanged;
                } else if (i % 7 == 0) {
                    dynBodies[i]->setAngularVelocity(1.5f);
                    ++expectedIsolated;
                    ++expectedRotOnly;
                    if (hasCol) {
                        ++expectedIsoSync;
                    }
                } else if (i % 11 == 0) {
                    dynBodies[i]->setVelocity({90.f, 0.f});
                    dynBodies[i]->setAngularVelocity(-1.5f);
                    ++expectedIsolated;
                    ++expectedBoth;
                    if (hasCol) {
                        ++expectedIsoSync;
                    }
                } else {
                    dynBodies[i]->setVelocity({90.f, 0.f});
                    ++expectedIsolated;
                    ++expectedTransOnly;
                    if (hasCol) {
                        ++expectedIsoSync;
                    }
                }
            }
            // 256: fallback trans+col
            dynBodies[256]->setVelocity({120.f, 0.f});
            ++expectedFallback;
            ++expectedTransOnly;
            // 257: fallback rot-only+col
            dynBodies[257]->setAngularVelocity(2.0f);
            ++expectedFallback;
            ++expectedRotOnly;
            // 258..259: unchanged
            expectedUnchanged += 2;
            // Kinematics (all 40 move, so all 40 enter movingKinematicBodies).
            for (size_t i = 0; i < 40; ++i) {
                if (i < 30) {
                    kinBodies[i]->setVelocity({60.f, 0.f});
                    ++expectedIsolated;
                    ++expectedTransOnly;
                    ++expectedIsoSync;
                } else if (i < 35) {
                    kinBodies[i]->setAngularVelocity(1.5f);
                    ++expectedIsolated;
                    ++expectedRotOnly;
                } else {
                    kinBodies[i]->setVelocity({60.f, 0.f});
                    ++expectedIsolated;
                    ++expectedTransOnly;
                }
            }

            // 14 changed before sprite (indices 0..13) + index 16 itself = 15 lookups.
            const uint64_t expectedLookups = 15;
            const uint64_t expectedInvalidations = 1;
            const uint64_t expectedAlreadyDirty =
                (expectedIsolated + expectedFallback) - expectedLookups;

            recorder.configure(1, {{"scenario", "p4a1-mixed-clean"},
                                   {"workers", workers},
                                   {"dt", dt},
                                   {"warmup_steps", 2},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", true}});
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case A measured frame failed");
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
            require(g(BenchmarkGridDiagCountId::MoveParallelBatches) == uint64_t(expectParallel) &&
                        g(BenchmarkGridDiagCountId::MoveSerialBatches) ==
                            uint64_t(!expectParallel) &&
                        g(BenchmarkGridDiagCountId::MoveBodiesVisited) == bodyCount &&
                        g(BenchmarkGridDiagCountId::MoveBodiesUnchanged) == expectedUnchanged &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedRoots) == expectedIsolated &&
                        g(BenchmarkGridDiagCountId::MoveFallbackBodies) == expectedFallback &&
                        g(BenchmarkGridDiagCountId::MoveTranslationOnly) == expectedTransOnly &&
                        g(BenchmarkGridDiagCountId::MoveRotationOnly) == expectedRotOnly &&
                        g(BenchmarkGridDiagCountId::MoveBothTransRot) == expectedBoth &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests) == expectedIsoSync &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == expectedIsoSync &&
                        g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == expectedLookups &&
                        g(BenchmarkGridDiagCountId::MoveVisInvalidations) ==
                            expectedInvalidations &&
                        g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == expectedAlreadyDirty,
                    "P4a-1 Case A mismatch (workers=" + std::to_string(workers) +
                        "): par=" + std::to_string(g(BenchmarkGridDiagCountId::MoveParallelBatches)) +
                        " ser=" + std::to_string(g(BenchmarkGridDiagCountId::MoveSerialBatches)) +
                        " vis=" + std::to_string(g(BenchmarkGridDiagCountId::MoveBodiesVisited)) +
                        "/" + std::to_string(bodyCount) +
                        " unch=" + std::to_string(g(BenchmarkGridDiagCountId::MoveBodiesUnchanged)) +
                        "/" + std::to_string(expectedUnchanged) +
                        " iso=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedRoots)) +
                        "/" + std::to_string(expectedIsolated) +
                        " fb=" + std::to_string(g(BenchmarkGridDiagCountId::MoveFallbackBodies)) +
                        "/" + std::to_string(expectedFallback) +
                        " tr=" + std::to_string(g(BenchmarkGridDiagCountId::MoveTranslationOnly)) +
                        "/" + std::to_string(expectedTransOnly) +
                        " rot=" + std::to_string(g(BenchmarkGridDiagCountId::MoveRotationOnly)) +
                        "/" + std::to_string(expectedRotOnly) +
                        " both=" + std::to_string(g(BenchmarkGridDiagCountId::MoveBothTransRot)) +
                        "/" + std::to_string(expectedBoth) +
                        " req=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests)) +
                        "/" + std::to_string(expectedIsoSync) +
                        " enq=" + std::to_string(g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues)) +
                        "/" + std::to_string(expectedIsoSync) +
                        " lookups=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisSpriteLookups)) +
                        "/" + std::to_string(expectedLookups) +
                        " inv=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisInvalidations)) +
                        " dirty=" + std::to_string(g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty)) +
                        "/" + std::to_string(expectedAlreadyDirty));
        }

        // Case B: Initially clean visibility with ZERO moving registered sprites.
        {
            platformator::Runtime runtime;
            runtime.createMainCameraIfNoMainCameraExists();
            runtime.createGameObject()
                ->setPosition({10.f, 10.f})
                ->addComponent<Sprite>("assets/textures/black_square.png", 8.f, 8.f);
            std::vector<Rigidbody*> dynBodies;
            dynBodies.reserve(bodyCount);
            for (size_t i = 0; i < bodyCount; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case B warmup 1 failed");
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case B warmup 2 failed");
            for (auto* rb : dynBodies) {
                rb->setVelocity({90.f, 0.f});
            }
            recorder.configure(1, {{"scenario", "p4a1-zero-sprite-clean"},
                                   {"workers", workers},
                                   {"dt", dt},
                                   {"warmup_steps", 2},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", true}});
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case B measured frame failed");
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
            require(g(BenchmarkGridDiagCountId::MoveParallelBatches) == uint64_t(expectParallel) &&
                        g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == bodyCount &&
                        g(BenchmarkGridDiagCountId::MoveVisInvalidations) == 0 &&
                        g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == 0 &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == bodyCount,
                    "P4a-1 Case B zero-sprite clean mismatch");
        }

        // Case C: Fallback (parented) sprite invalidates visibility mid-loop; remaining
        // isolated movers must transition to the already-dirty fast path.
        {
            platformator::Runtime runtime;
            runtime.createMainCameraIfNoMainCameraExists();
            std::vector<Rigidbody*> dynBodies;
            dynBodies.reserve(bodyCount);
            for (size_t i = 0; i < 10; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            {
                auto* anchor = runtime.createGameObject()->setPosition({400.f, 0.f});
                auto* obj = runtime.createGameObject()->setPosition({400.f, 100.f});
                anchor->addChild(obj);
                obj->addComponent<BoxCollider>(10.f, 10.f);
                obj->addComponent<Sprite>("assets/textures/black_square.png", 8.f, 8.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            for (size_t i = 11; i < bodyCount; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>());
            }
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case C warmup 1 failed");
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case C warmup 2 failed");
            for (auto* rb : dynBodies) {
                rb->setVelocity({90.f, 0.f});
            }
            recorder.configure(1, {{"scenario", "p4a1-fallback-invalidation"},
                                   {"workers", workers},
                                   {"dt", dt},
                                   {"warmup_steps", 2},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", true}});
            require(runtime.simulateAndRenderFrame(dt), "P4a-1 Case C measured frame failed");
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
            require(g(BenchmarkGridDiagCountId::MoveParallelBatches) == uint64_t(expectParallel) &&
                        g(BenchmarkGridDiagCountId::MoveFallbackBodies) == 1 &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedRoots) == bodyCount - 1 &&
                        g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == 11 &&
                        g(BenchmarkGridDiagCountId::MoveVisInvalidations) == 1 &&
                        g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == bodyCount - 11 &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == bodyCount - 1,
                    "P4a-1 Case C fallback invalidation mismatch");
        }

        // Case D: Headless already-dirty visibility across dynamic + kinematic parallel batch.
        {
            platformator::Runtime runtime(physicsOnly());
            for (size_t i = 0; i < dynamicCount; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                auto* rb =
                    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>();
                rb->setVelocity({120.f, 0.f});
            }
            for (size_t i = 0; i < kinematicCount; ++i) {
                auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 200.f});
                obj->addComponent<BoxCollider>(10.f, 10.f);
                auto* rb = obj->addComponent<Rigidbody>(BodyType::KINEMATIC, false)
                               ->getComponent<Rigidbody>();
                rb->setVelocity({60.f, 0.f});
            }
            recorder.configure(1, {{"scenario", "p4a1-already-dirty"},
                                   {"workers", workers},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime);
            const auto& c = recorder.gridDiagnosticSamples().back().counts;
            const auto g = [&](BenchmarkGridDiagCountId id) { return c[static_cast<size_t>(id)]; };
            require(g(BenchmarkGridDiagCountId::MoveParallelBatches) == uint64_t(expectParallel) &&
                        g(BenchmarkGridDiagCountId::MoveBodiesVisited) == bodyCount &&
                        g(BenchmarkGridDiagCountId::MoveVisAlreadyDirty) == bodyCount &&
                        g(BenchmarkGridDiagCountId::MoveVisSpriteLookups) == 0 &&
                        g(BenchmarkGridDiagCountId::MoveVisInvalidations) == 0 &&
                        g(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues) == bodyCount,
                    "P4a-1 Case D already-dirty mismatch");
        }
    }

    // Ring wraparound must preserve chronological order for grid_diagnostics.
    {
        recorder.configure(4, {{"scenario", "grid-diag-wrap"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 0},
                               {"measured_steps", 4},
                               {"repetitions", 1},
                               {"rendering", false}});
        for (uint64_t i = 0; i < 6; ++i) {
            recorder.beginFrame();
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::Additions, i + 1);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::DirtyCells, i + 10);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::TouchedCellsOcc1To4, i + 10);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::TouchedCellsSmall, i + 10);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::MoveParallelBatches, 1);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::MoveNs, 1000 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::MoveParallelNs, 500 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::MovePublishNs, 100 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PairQueueNs, 1000 + i * 10);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PairQueueEmptyNs, 10 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PairQueueSerialNs, 20 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PairQueueParallelCollectNs, 30 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::PairQueueParallelPublishNs, 40 + i);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::PairQueueEmptyEntries, 100 + i);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::PairQueueSerialEntries, 200 + i);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::PairQueueParallelEntries, 300 + i);
            recorder.addGridDiagCount(BenchmarkGridDiagCountId::PairQueueParallelAppendedPairs,
                                      400 + i);
            recorder.endFrame();
        }
        const auto path = std::filesystem::absolute("benchmark-grid-diag-wrap.json");
        recorder.writeOutputs(path.string());
        nlohmann::json runJson;
        {
            std::ifstream file(path);
            file >> runJson;
        }
        checkJsonShape(runJson, 4);
        const auto& diag = runJson.at("grid_diagnostics");
        require(diag.at("additions") == nlohmann::json::array({3, 4, 5, 6}) &&
                    diag.at("dirty_cells") == nlohmann::json::array({12, 13, 14, 15}) &&
                    diag.at("move_ns") == nlohmann::json::array({1002, 1003, 1004, 1005}) &&
                    diag.at("move_publish_ns") == nlohmann::json::array({102, 103, 104, 105}) &&
                    diag.at("pair_queue_empty_ns") == nlohmann::json::array({12, 13, 14, 15}) &&
                    diag.at("pair_queue_serial_ns") == nlohmann::json::array({22, 23, 24, 25}) &&
                    diag.at("pair_queue_parallel_collect_ns") ==
                        nlohmann::json::array({32, 33, 34, 35}) &&
                    diag.at("pair_queue_parallel_publish_ns") ==
                        nlohmann::json::array({42, 43, 44, 45}) &&
                    diag.at("pair_queue_empty_entries") ==
                        nlohmann::json::array({102, 103, 104, 105}) &&
                    diag.at("pair_queue_serial_entries") ==
                        nlohmann::json::array({202, 203, 204, 205}) &&
                    diag.at("pair_queue_parallel_entries") ==
                        nlohmann::json::array({302, 303, 304, 305}) &&
                    diag.at("pair_queue_parallel_appended_pairs") ==
                        nlohmann::json::array({402, 403, 404, 405}),
                "Ring wrap must write grid_diagnostics in chronological order");
        std::filesystem::remove(path);
    }

    // P5b-2: Verify pair-queue child timers and counts across zero-op, empty-candidate,
    // serial-candidate, and parallel-candidate paths, including multiple flushes in one step
    // and pre-existing pending pairs created by mergePairWitnessDeltas() before publication.
    {
        constexpr uint64_t kRoundingSlackNs = 16;
        const size_t effectiveWorkers =
            static_cast<size_t>(tbb::this_task_arena::max_concurrency());
        bool ranEmptyPath = false;
        bool ranSerialPath = false;
        bool ranParallelPath = false;
        bool ranMultiFlushPreExisting = false;

        // 1. Zero-op idle step and empty-candidate path with 2 flushes in one step.
        {
            platformator::Runtime runtime(physicsOnly());
            constexpr size_t separatedCount = 8;
            std::vector<GameObject*> bodies;
            bodies.reserve(separatedCount);
            for (size_t i = 0; i < separatedCount; ++i) {
                auto* obj = runtime.createGameObject()
                                ->setPosition({float(i) * 200.f, 0.f})
                                ->addComponent<BoxCollider>(10.f, 10.f)
                                ->addComponent<Rigidbody>(BodyType::KINEMATIC, false);
                obj->getComponent<Collider>()->setIsTrigger(true);
                bodies.push_back(obj);
            }
            // Settle initial registration.
            measureStep(runtime);

            recorder.configure(2, {{"scenario", "p5b2-empty-and-idle"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 1},
                                   {"measured_steps", 2},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            // Step 0: completely idle (opCount == 0).
            measureStep(runtime);
            // Step 1: 2 flushes in one step (PreSolve setPosition + PostSolve velocity),
            // both with candidateCollisions.empty().
            measureStep(runtime, [&](double) {
                for (size_t i = 0; i < separatedCount; ++i) {
                    bodies[i]->setPosition({float(i) * 200.f + 0.5f, 0.f});
                    bodies[i]->getComponent<Rigidbody>()->setVelocity({12.f, 0.f});
                }
            });

            const auto path = std::filesystem::absolute("benchmark-p5b2-empty.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 2);
            const auto& diag = runJson.at("grid_diagnostics");
            const auto& counters = runJson.at("counters");
            // Step 0 (idle): zero-op return stays outside all children.
            require(counters.at("broad_phase_pass_count")[0].get<int64_t>() == 0 &&
                        diag.at("pair_queue_empty_entries")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_serial_entries")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_entries")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_appended_pairs")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_empty_ns")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_serial_ns")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_collect_ns")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_publish_ns")[0].get<uint64_t>() == 0,
                    "P5b-2 idle step must keep zero-op return outside pair-queue children");
            // Step 1 (empty-candidate, 2 flushes): 8 + 8 = 16 empty entries.
            require(counters.at("candidate_pair_count")[1].get<int64_t>() == 0 &&
                        counters.at("broad_phase_pass_count")[1].get<int64_t>() == 2 &&
                        diag.at("pair_queue_empty_entries")[1].get<uint64_t>() ==
                            separatedCount * 2 &&
                        diag.at("pair_queue_serial_entries")[1].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_entries")[1].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_appended_pairs")[1].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_empty_ns")[1].get<uint64_t>() <=
                            diag.at("pair_queue_ns")[1].get<uint64_t>() + kRoundingSlackNs,
                    "P5b-2 empty-candidate multi-flush mismatch");
            std::filesystem::remove(path);
            ranEmptyPath = true;
        }

        // 2. Serial-candidate path (below threshold) with 2 flushes in one step.
        {
            platformator::Runtime runtime(physicsOnly());
            constexpr size_t pairCount = 4;
            std::vector<GameObject*> bodies;
            bodies.reserve(pairCount * 2);
            for (size_t i = 0; i < pairCount; ++i) {
                const float baseX = float(i) * 200.f;
                for (int end = 0; end < 2; ++end) {
                    auto* obj = runtime.createGameObject()
                                    ->setPosition({baseX, end == 0 ? 0.f : 8.f})
                                    ->addComponent<BoxCollider>(20.f, 20.f)
                                    ->addComponent<Rigidbody>(BodyType::KINEMATIC, false);
                    obj->getComponent<Collider>()->setIsTrigger(true);
                    bodies.push_back(obj);
                }
            }
            measureStep(runtime);

            recorder.configure(1, {{"scenario", "p5b2-serial-candidate"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 1},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime, [&](double) {
                for (size_t i = 0; i < bodies.size(); ++i) {
                    const float baseX = float(i / 2) * 200.f;
                    bodies[i]->setPosition({baseX + 0.5f, (i % 2 == 0) ? 0.f : 8.f});
                    bodies[i]->getComponent<Rigidbody>()->setVelocity({12.f, 0.f});
                }
            });

            const auto path = std::filesystem::absolute("benchmark-p5b2-serial.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 1);
            const auto& diag = runJson.at("grid_diagnostics");
            const auto& counters = runJson.at("counters");
            require(counters.at("candidate_pair_count")[0].get<int64_t>() == int64_t(pairCount) &&
                        counters.at("broad_phase_pass_count")[0].get<int64_t>() == 2 &&
                        diag.at("pair_queue_empty_entries")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_serial_entries")[0].get<uint64_t>() ==
                            bodies.size() * 2 &&
                        diag.at("pair_queue_parallel_entries")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_parallel_appended_pairs")[0].get<uint64_t>() == 0 &&
                        diag.at("pair_queue_serial_ns")[0].get<uint64_t>() <=
                            diag.at("pair_queue_ns")[0].get<uint64_t>() + kRoundingSlackNs,
                    "P5b-2 serial-candidate multi-flush mismatch");
            std::filesystem::remove(path);
            ranSerialPath = true;
        }

        // 3. Above-threshold (>= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD) candidate fixture with
        //    2 flushes in one step AND a newly created candidate pair in flush 1 so
        //    pendingNarrowPhasePairs is already non-empty (size 1) when publishNarrowPhasePairs
        //    runs. Tested with 1 worker (serial fallback) and with full workers when > 1.
        constexpr size_t parallelPairs = GRID_PAIR_QUEUE_PARALLEL_THRESHOLD / 2;
        constexpr size_t parallelBodies = parallelPairs * 2;
        static_assert(parallelBodies >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD,
                      "P5b-2 parallel fixture must reach GRID_PAIR_QUEUE_PARALLEL_THRESHOLD");
        std::vector<size_t> workerModes = {size_t(1)};
        if (effectiveWorkers > 1) {
            workerModes.push_back(effectiveWorkers);
        }
        for (size_t workers : workerModes) {
            tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
            const bool expectParallel = workers > 1;
            platformator::Runtime runtime(physicsOnly());
            std::vector<GameObject*> bodies;
            bodies.reserve(parallelBodies);
            for (size_t i = 0; i < parallelPairs; ++i) {
                const float baseX = float(i) * 200.f;
                for (int end = 0; end < 2; ++end) {
                    auto* obj = runtime.createGameObject()
                                    ->setPosition({baseX, end == 0 ? 0.f : 8.f})
                                    ->addComponent<BoxCollider>(20.f, 20.f)
                                    ->addComponent<Rigidbody>(BodyType::KINEMATIC, false);
                    obj->getComponent<Collider>()->setIsTrigger(true);
                    bodies.push_back(obj);
                }
            }
            // Settle initial registration of the 512 overlapping pairs.
            measureStep(runtime);

            recorder.configure(1, {{"scenario", expectParallel ? "p5b2-parallel-candidate"
                                                               : "p5b2-threshold-serial-fallback"},
                                   {"workers", workers},
                                   {"dt", dt},
                                   {"warmup_steps", 1},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime, [&](double) {
                // Add 1 brand-new overlapping pair in flush 1 so mergePairWitnessDeltas()
                // pre-populates pendingNarrowPhasePairs with 1 pair before pair queueing runs.
                const float newX = float(parallelPairs + 10) * 200.f;
                for (int end = 0; end < 2; ++end) {
                    auto* fresh = runtime.createGameObject()
                                      ->setPosition({newX, end == 0 ? 0.f : 8.f})
                                      ->addComponent<BoxCollider>(20.f, 20.f)
                                      ->addComponent<Rigidbody>(BodyType::STATIC, false);
                    fresh->getComponent<Collider>()->setIsTrigger(true);
                }
                // Trigger PreSolve (setPosition) and PostSolve (velocity) for all 1024 movers.
                for (size_t i = 0; i < bodies.size(); ++i) {
                    const float baseX = float(i / 2) * 200.f;
                    bodies[i]->setPosition({baseX + 0.5f, (i % 2 == 0) ? 0.f : 8.f});
                    bodies[i]->getComponent<Rigidbody>()->setVelocity({12.f, 0.f});
                }
            });

            const auto path = std::filesystem::absolute(
                expectParallel ? "benchmark-p5b2-parallel.json"
                               : "benchmark-p5b2-serial-fallback.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 1);
            const auto& diag = runJson.at("grid_diagnostics");
            const auto& counters = runJson.at("counters");
            // Flush 1: 1024 movers + 2 newly added colliders = 1026 entries; 512 existing pairs
            // appended + 1 pre-existing pending pair = 513 pre-solve geometry pairs.
            // Flush 2: 1024 movers = 1024 entries; 512 pairs appended = 512 post-solve pairs.
            const uint64_t expectedEntries = (parallelBodies + 2) + parallelBodies;
            const uint64_t expectedAppended = parallelPairs * 2;
            require(counters.at("candidate_pair_count")[0].get<int64_t>() ==
                            int64_t(parallelPairs + 1) &&
                        counters.at("broad_phase_pass_count")[0].get<int64_t>() == 2 &&
                        counters.at("pre_solve_geometry_pairs")[0].get<int64_t>() ==
                            int64_t(parallelPairs + 1) &&
                        counters.at("post_solve_geometry_pairs")[0].get<int64_t>() ==
                            int64_t(parallelPairs) &&
                        diag.at("pair_queue_empty_entries")[0].get<uint64_t>() == 0,
                    "P5b-2 above-threshold fixture pass/pair breakdown mismatch");
            if (expectParallel) {
                require(diag.at("pair_queue_serial_entries")[0].get<uint64_t>() == 0 &&
                            diag.at("pair_queue_parallel_entries")[0].get<uint64_t>() ==
                                expectedEntries &&
                            diag.at("pair_queue_parallel_appended_pairs")[0].get<uint64_t>() ==
                                expectedAppended &&
                            diag.at("pair_queue_parallel_collect_ns")[0].get<uint64_t>() +
                                    diag.at("pair_queue_parallel_publish_ns")[0].get<uint64_t>() <=
                                diag.at("pair_queue_ns")[0].get<uint64_t>() + kRoundingSlackNs,
                        "P5b-2 parallel-candidate multi-flush + pre-existing pending mismatch");
                ranParallelPath = true;
                ranMultiFlushPreExisting = true;
            } else {
                require(diag.at("pair_queue_serial_entries")[0].get<uint64_t>() ==
                                expectedEntries &&
                            diag.at("pair_queue_parallel_entries")[0].get<uint64_t>() == 0 &&
                            diag.at("pair_queue_parallel_appended_pairs")[0].get<uint64_t>() == 0 &&
                            diag.at("pair_queue_serial_ns")[0].get<uint64_t>() <=
                                diag.at("pair_queue_ns")[0].get<uint64_t>() + kRoundingSlackNs,
                        "P5b-2 1-worker above-threshold serial fallback mismatch");
            }
            std::filesystem::remove(path);
        }

        std::cout << "[INFO] P5b-2 pair-queue diagnostics: effective_workers=" << effectiveWorkers
                  << " empty=" << ranEmptyPath << " serial=" << ranSerialPath
                  << " parallel=" << ranParallelPath
                  << " multi_flush_preexisting=" << ranMultiFlushPreExisting << '\n';
    }

    // P10 Rev2: Solver sub-phase attribution profile contracts.
    {
        // 1. Ring-buffer wrap preserves chronological order for all 18 new solver keys.
        {
            constexpr size_t cap = 3;
            constexpr size_t totalSteps = 5;
            recorder.configure(cap, {{"scenario", "p10-solver-ring-wrap"},
                                     {"workers", 1},
                                     {"dt", dt},
                                     {"warmup_steps", 0},
                                     {"measured_steps", cap},
                                     {"repetitions", 1},
                                     {"rendering", false}});
            constexpr std::array<BenchmarkGridDiagTimeId, 11> solverTimeIds = {
                BenchmarkGridDiagTimeId::SolverKinematicNs,
                BenchmarkGridDiagTimeId::SolverIslandsNs,
                BenchmarkGridDiagTimeId::SolverMapNs,
                BenchmarkGridDiagTimeId::SolverPrepareNs,
                BenchmarkGridDiagTimeId::SolverIntegrateVelNs,
                BenchmarkGridDiagTimeId::SolverWarmStartNs,
                BenchmarkGridDiagTimeId::SolverBiasNs,
                BenchmarkGridDiagTimeId::SolverIntegratePosNs,
                BenchmarkGridDiagTimeId::SolverRelaxNs,
                BenchmarkGridDiagTimeId::SolverRestitutionNs,
                BenchmarkGridDiagTimeId::SolverWritebackNs};
            constexpr std::array<const char*, 11> solverTimeNames = {
                "solver_kinematic_ns",      "solver_islands_ns",    "solver_map_ns",
                "solver_prepare_ns",        "solver_integrate_vel_ns", "solver_warm_start_ns",
                "solver_bias_ns",           "solver_integrate_pos_ns", "solver_relax_ns",
                "solver_restitution_ns",    "solver_writeback_ns"};
            constexpr std::array<BenchmarkGridDiagCountId, 7> solverCountIds = {
                BenchmarkGridDiagCountId::SolverMappedBodies,
                BenchmarkGridDiagCountId::SolverActiveColors,
                BenchmarkGridDiagCountId::SolverColorPasses,
                BenchmarkGridDiagCountId::SolverWideBlocks,
                BenchmarkGridDiagCountId::SolverScalarConstraints,
                BenchmarkGridDiagCountId::SolverOverflowContacts,
                BenchmarkGridDiagCountId::SolverRestitutionBatches};
            constexpr std::array<const char*, 7> solverCountNames = {
                "solver_mapped_bodies",      "solver_active_colors",    "solver_color_passes",
                "solver_wide_blocks",        "solver_scalar_constraints",
                "solver_overflow_contacts",  "solver_restitution_batches"};

            for (size_t step = 0; step < totalSteps; ++step) {
                recorder.beginFrame();
                recorder.enterScope(BenchmarkScopeId::ResolveCollisions);
                uint64_t timeSum = 0;
                for (size_t k = 0; k < solverTimeIds.size(); ++k) {
                    const uint64_t val = static_cast<uint64_t>((step + 1) * 100 + k + 1);
                    recorder.addGridDiagTime(solverTimeIds[k], val);
                    timeSum += val;
                }
                for (size_t k = 0; k < solverCountIds.size(); ++k) {
                    const uint64_t val = static_cast<uint64_t>((step + 1) * 10 + k + 1);
                    recorder.addGridDiagCount(solverCountIds[k], val);
                }
                recorder.leaveScope(BenchmarkScopeId::ResolveCollisions, timeSum);
                recorder.endFrame();
            }

            const auto path = std::filesystem::absolute("benchmark-p10-ring-wrap.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, cap);
            require(runJson.at("complete_capture") == false,
                    "Overwritten solver ring buffer must report complete_capture=false");
            const auto& diag = runJson.at("grid_diagnostics");
            for (size_t i = 0; i < cap; ++i) {
                const size_t step = i + (totalSteps - cap);
                for (size_t k = 0; k < solverTimeNames.size(); ++k) {
                    const uint64_t expected = static_cast<uint64_t>((step + 1) * 100 + k + 1);
                    require(diag.at(solverTimeNames[k])[i].get<uint64_t>() == expected,
                            std::string("Ring-buffer chronological order mismatch for ") +
                                solverTimeNames[k]);
                }
                for (size_t k = 0; k < solverCountNames.size(); ++k) {
                    const uint64_t expected = static_cast<uint64_t>((step + 1) * 10 + k + 1);
                    require(diag.at(solverCountNames[k])[i].get<uint64_t>() == expected,
                            std::string("Ring-buffer chronological order mismatch for ") +
                                solverCountNames[k]);
                }
            }
            std::filesystem::remove(path);
        }

        // 2. Contact-free step: all solver_map_ns..solver_writeback_ns and all 7 counts == 0.
        {
            platformator::Runtime runtime(physicsOnly());
            for (int i = 0; i < 4; ++i) {
                auto* obj = runtime.createGameObject()
                                ->setPosition({float(i) * 100.f, 0.f})
                                ->addComponent<BoxCollider>(10.f, 10.f)
                                ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
                obj->getComponent<Rigidbody>()->setVelocity({60.f, 0.f});
            }
            measureStep(runtime);
            recorder.configure(1, {{"scenario", "p10-contact-free"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 1},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime);
            const auto path = std::filesystem::absolute("benchmark-p10-contact-free.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 1);
            const auto& diag = runJson.at("grid_diagnostics");
            const auto g0 = [&](const char* k) { return diag.at(k)[0].get<uint64_t>(); };
            require(g0("solver_kinematic_ns") == 0 && g0("solver_map_ns") == 0 &&
                        g0("solver_prepare_ns") == 0 && g0("solver_integrate_vel_ns") == 0 &&
                        g0("solver_warm_start_ns") == 0 && g0("solver_bias_ns") == 0 &&
                        g0("solver_integrate_pos_ns") == 0 && g0("solver_relax_ns") == 0 &&
                        g0("solver_restitution_ns") == 0 && g0("solver_writeback_ns") == 0 &&
                        g0("solver_mapped_bodies") == 0 && g0("solver_active_colors") == 0 &&
                        g0("solver_color_passes") == 0 && g0("solver_wide_blocks") == 0 &&
                        g0("solver_scalar_constraints") == 0 &&
                        g0("solver_overflow_contacts") == 0 &&
                        g0("solver_restitution_batches") == 0,
                    "Contact-free step must record zero for solver_map_ns..solver_writeback_ns and "
                    "all 7 solver counts");
            std::filesystem::remove(path);
        }

        // 3. Contact-rich stacked-box step: dynamic contacts with restitution == 0 and > 0.
        //    8 identical 2-box stacks on a static floor yield 16 two-point contacts (8 per color),
        //    so AVX2 wide blocks pack without partial-lane padding and
        //    solver_wide_blocks * 8 + solver_scalar_constraints == mapped constraint count.
        for (bool withRestitution : {false, true}) {
            platformator::Runtime runtime(physicsOnly());
            runtime.createGameObject()
                ->setPosition({0.f, 0.f})
                ->addComponent<BoxCollider>(2000.f, 20.f)
                ->addComponent<Rigidbody>(BodyType::STATIC, false);
            constexpr size_t stackCount = 8;
            constexpr size_t expectedBodies = stackCount * 2;
            constexpr size_t expectedConstraints = stackCount * 2;
            for (size_t i = 0; i < stackCount; ++i) {
                const float x = -280.f + float(i) * 80.f;
                for (size_t level = 0; level < 2; ++level) {
                    const float y = (level == 0) ? -19.5f : -39.0f;
                    auto* box = runtime.createGameObject()
                                    ->setPosition({x, y})
                                    ->addComponent<BoxCollider>(20.f, 20.f)
                                    ->addComponent<Rigidbody>(BodyType::DYNAMIC, true);
                    auto* rb = box->getComponent<Rigidbody>();
                    rb->setRestitution(withRestitution ? 0.8f : 0.0f);
                    rb->setVelocity({0.f, withRestitution ? 240.f : 20.f});
                }
            }
            recorder.configure(1, {{"scenario", withRestitution ? "p10-stacked-restitution"
                                                                : "p10-stacked-no-restitution"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime);
            const auto path = std::filesystem::absolute(
                withRestitution ? "benchmark-p10-stacked-rest.json"
                                : "benchmark-p10-stacked-norest.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 1);
            const auto& diag = runJson.at("grid_diagnostics");
            const auto g0 = [&](const char* k) { return diag.at(k)[0].get<uint64_t>(); };
            const int64_t activeCollisions =
                runJson.at("counters").at("active_collision_count")[0].get<int64_t>();
            require(activeCollisions == int64_t(expectedConstraints),
                    "Stacked-box fixture must produce 16 active contacts, got " +
                        std::to_string(activeCollisions));
            require(g0("solver_mapped_bodies") == expectedBodies,
                    "Expected 16 mapped solver bodies, got " +
                        std::to_string(g0("solver_mapped_bodies")));
            require(g0("solver_active_colors") > 0,
                    "Contact-rich step must have solver_active_colors > 0");
            const uint64_t expectedPasses =
                3 * COLLISION_SOLVER_SUBSTEPS * g0("solver_active_colors") +
                g0("solver_restitution_batches");
            require(g0("solver_color_passes") == expectedPasses && g0("solver_color_passes") > 0,
                    "solver_color_passes mismatch: got=" + std::to_string(g0("solver_color_passes")) +
                        " expected=" + std::to_string(expectedPasses));
            require(g0("solver_wide_blocks") * 8 + g0("solver_scalar_constraints") ==
                        expectedConstraints,
                    "solver_wide_blocks * 8 + solver_scalar_constraints must equal mapped "
                    "constraint count: wide=" +
                        std::to_string(g0("solver_wide_blocks")) +
                        " scalar=" + std::to_string(g0("solver_scalar_constraints")));
            if (withRestitution) {
                require(g0("solver_restitution_batches") > 0,
                        "Restitution-enabled impact must have solver_restitution_batches > 0");
            } else {
                require(g0("solver_restitution_batches") == 0 && g0("solver_restitution_ns") == 0,
                        "Zero-restitution stack must have solver_restitution_batches == 0 and "
                        "solver_restitution_ns == 0");
            }
            std::filesystem::remove(path);
        }

        // 4. Kinematic contact step exercises solver_kinematic_ns inside resolve_collisions.
        {
            platformator::Runtime runtime(physicsOnly());
            for (int i = 0; i < 16; ++i) {
                const float x = float(i) * 80.f;
                runtime.createGameObject()
                    ->setPosition({x, 0.f})
                    ->addComponent<BoxCollider>(20.f, 20.f)
                    ->addComponent<Rigidbody>(BodyType::STATIC, false);
                auto* kin = runtime.createGameObject()
                                ->setPosition({x, -18.f})
                                ->addComponent<BoxCollider>(20.f, 20.f)
                                ->addComponent<Rigidbody>(BodyType::KINEMATIC, false);
                kin->getComponent<Rigidbody>()->setVelocity({0.f, 120.f});
            }
            recorder.configure(1, {{"scenario", "p10-kinematic-contact"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 1},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            measureStep(runtime);
            const auto path = std::filesystem::absolute("benchmark-p10-kinematic.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            checkJsonShape(runJson, 1);
            const auto& diag = runJson.at("grid_diagnostics");
            require(diag.at("solver_kinematic_ns")[0].get<uint64_t>() > 0,
                    "Kinematic contact step must exercise solver_kinematic_ns > 0");
            std::filesystem::remove(path);
        }
    }
#endif
}

// P4a-2a: Verify batched QueuedSyncCount accounting matches exact successful enqueue semantics
// in both diagnostic and timer-off benchmark builds across serial and parallel movement paths.
void queuedSyncAccountingContracts() {
    auto& recorder = BenchmarkRecorder::getInstance();
    const auto queuedSyncOf = [&]() -> int64_t {
        return recorder.samples()
            .back()
            .counters[static_cast<size_t>(BenchmarkCounterId::QueuedSyncCount)];
    };

    // 1. Translating parent + rotation-only child: child rotation enqueues during fallback
    //    publication, then synchronizeTransforms() requests the same child collider again.
    //    Duplicate request must NOT double-count QueuedSyncCount.
    {
        platformator::Runtime runtime(physicsOnly());
        auto* parent = runtime.createGameObject()
                           ->setPosition({0.f, 0.f})
                           ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                           ->addComponent<BoxCollider>(10.f, 10.f);
        auto* child = runtime.createGameObject()
                          ->setPosition({100.f, 0.f})
                          ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                          ->addComponent<BoxCollider>(10.f, 10.f);
        parent->addChild(child);
        parent->getComponent<Rigidbody>()->setVelocity({120.f, 0.f});
        child->getComponent<Rigidbody>()->setAngularVelocity(2.f);
        // Settle initial registration before measuring one step.
        measureStep(runtime);
        recorder.configure(1, {{"scenario", "p4a2a-parent-trans-child-rot"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        measureStep(runtime);
        require(queuedSyncOf() == 2,
                "Translating parent + rotating child must count 2 unique enqueues, got " +
                    std::to_string(queuedSyncOf()));
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        const auto& c = recorder.gridDiagnosticSamples().back().counts;
        require(c[static_cast<size_t>(BenchmarkGridDiagCountId::MoveFallbackBodies)] == 2 &&
                    c[static_cast<size_t>(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues)] == 0,
                "Parent+child fallback must report 0 isolated sync enqueues");
#endif
    }

    // 2. Mixed isolated + fallback + external filter edit + collider-free + unchanged
    //    across serial (1 worker) and parallel (6 workers) movement batches.
    for (size_t workers : {size_t(1), size_t(6)}) {
        if (workers == 6 && tbb::this_task_arena::max_concurrency() < 6) {
            continue;
        }
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        constexpr size_t dynamicCount = 260;
        constexpr size_t kinematicCount = 40;
        constexpr size_t totalBodies = dynamicCount + kinematicCount;
        static_assert(totalBodies > BODY_INTEGRATION_PARALLEL_THRESHOLD,
                      "P4a-2a accounting fixture must exceed parallel threshold");

        uint64_t expectedIsolatedEnqueues = 0;
        uint64_t expectedFallbackEnqueues = 0;

        std::vector<Collider*> extraEditColliders;
        // Isolated dynamic bodies: 0..257 (mix of trans, rot, both, collider-free, unchanged).
        for (size_t i = 0; i < dynamicCount - 2; ++i) {
            auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 0.f});
            const bool hasCol = (i % 5 != 0);
            Collider* col = nullptr;
            if (hasCol) {
                col = obj->addComponent<BoxCollider>(10.f, 10.f)->getComponent<BoxCollider>();
            }
            auto* rb =
                obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false)->getComponent<Rigidbody>();
            if (i % 13 == 0) {
                // Unchanged body.
            } else if (i % 7 == 0) {
                rb->setAngularVelocity(1.5f);
                if (hasCol) {
                    ++expectedIsolatedEnqueues;
                }
            } else if (i % 11 == 0) {
                rb->setVelocity({90.f, 0.f})->setAngularVelocity(-1.5f);
                if (hasCol) {
                    ++expectedIsolatedEnqueues;
                }
            } else {
                rb->setVelocity({90.f, 0.f});
                if (hasCol) {
                    ++expectedIsolatedEnqueues;
                }
            }
            if (i == 1 || i == 2) {
                extraEditColliders.push_back(col);
            }
        }
        // Fallback translating parent + rotation-only child (2 unique enqueues).
        {
            auto* parent = runtime.createGameObject()
                               ->setPosition({260.f * 40.f, 120.f})
                               ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                               ->addComponent<BoxCollider>(10.f, 10.f);
            auto* child = runtime.createGameObject()
                              ->setPosition({260.f * 40.f + 40.f, 120.f})
                              ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                              ->addComponent<BoxCollider>(10.f, 10.f);
            parent->addChild(child);
            parent->getComponent<Rigidbody>()->setVelocity({120.f, 0.f});
            child->getComponent<Rigidbody>()->setAngularVelocity(2.f);
            expectedFallbackEnqueues += 2;
        }
        // Kinematic isolated bodies (40): 30 with collider, 10 without.
        for (size_t i = 0; i < kinematicCount; ++i) {
            auto* obj = runtime.createGameObject()->setPosition({float(i) * 40.f, 240.f});
            const bool hasCol = (i < 30);
            if (hasCol) {
                obj->addComponent<BoxCollider>(10.f, 10.f);
            }
            auto* rb =
                obj->addComponent<Rigidbody>(BodyType::KINEMATIC, false)->getComponent<Rigidbody>();
            rb->setVelocity({60.f, 0.f});
            if (hasCol) {
                ++expectedIsolatedEnqueues;
            }
        }
        // Settle initial setup before applying pre-step filter edits inside the measured step.
        measureStep(runtime);
        require(!extraEditColliders[0]->getIsQueuedForSync() &&
                    !extraEditColliders[1]->getIsQueuedForSync(),
                "External edit targets must start unqueued after settle step");
        constexpr uint64_t expectedExternalEnqueues = 2;

        recorder.configure(1, {{"scenario", "p4a2a-mixed-accounting"},
                               {"workers", workers},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        bool hookRan = false;
        measureStep(runtime, [&](double) {
            hookRan = true;
            extraEditColliders[0]->setCollisionGroup(2);
            extraEditColliders[1]->setCollisionGroup(3);
            require(extraEditColliders[0]->getIsQueuedForSync() &&
                        extraEditColliders[1]->getIsQueuedForSync(),
                    "External filter edits must be queued before physics runs");
        });
        require(hookRan, "Pre-step custom callback hook did not execute");
        require(!extraEditColliders[0]->getIsQueuedForSync() &&
                    !extraEditColliders[1]->getIsQueuedForSync(),
                "External filter edits must be consumed after the successful step");
        const int64_t expectedTotal = static_cast<int64_t>(
            expectedExternalEnqueues + expectedIsolatedEnqueues + expectedFallbackEnqueues);
        require(queuedSyncOf() == expectedTotal,
                "P4a-2a mixed queued_sync_count mismatch (workers=" + std::to_string(workers) +
                    "): got=" + std::to_string(queuedSyncOf()) +
                    " expected=" + std::to_string(expectedTotal));
        require(expectedIsolatedEnqueues == 220 && expectedFallbackEnqueues == 2 &&
                    expectedExternalEnqueues == 2 && expectedTotal == 224,
                "Unexpected P4a-2a fixture breakdown");
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        const auto& c = recorder.gridDiagnosticSamples().back().counts;
        require(c[static_cast<size_t>(BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues)] ==
                    expectedIsolatedEnqueues &&
                c[static_cast<size_t>(BenchmarkGridDiagCountId::MoveIsolatedSyncRequests)] ==
                    expectedIsolatedEnqueues,
                "P4a-2a isolated sync diagnostic mismatch");
#endif
    }

    // 3. All-unchanged step resets queued_sync_count to 0 cleanly.
    {
        platformator::Runtime runtime(physicsOnly());
        runtime.createGameObject()
            ->setPosition({0.f, 0.f})
            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
            ->addComponent<BoxCollider>(10.f, 10.f);
        measureStep(runtime);
        recorder.configure(1, {{"scenario", "p4a2a-empty-step"},
                               {"workers", 1},
                               {"dt", dt},
                               {"warmup_steps", 1},
                               {"measured_steps", 1},
                               {"repetitions", 1},
                               {"rendering", false}});
        measureStep(runtime);
        require(queuedSyncOf() == 0,
                "All-unchanged step must report queued_sync_count == 0, got " +
                    std::to_string(queuedSyncOf()));
    }
}
}  // namespace
#endif
int main() {
#if PLATFORMATOR_ENABLE_BENCHMARKS
    headlessEnvironment();
    try {
        generatedEventCounters();
        collisionPassCounters();
        gridDiagnosticsContract();
        queuedSyncAccountingContracts();
        Trace trace;
        {
            platformator::Runtime runtime(physicsOnly());
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(64, {{"scenario", "contract"},
                                    {"workers", 1},
                                    {"dt", dt},
                                    {"warmup_steps", 0},
                                    {"measured_steps", 64},
                                    {"repetitions", 1},
                                    {"rendering", false}});
            const auto capacity = recorder.sampleCapacity();
            auto* object = runtime.createGameObject()
                               ->addComponent<ScriptComponent>()
                               ->addComponent<BoxCollider>(20, 20);
            object->getComponent<ScriptComponent>()->addBehavior(new RetiredWork(trace, true));
            measureStep(runtime, [&](double) {
                require(recorder.scopeActive(BenchmarkScopeId::CompleteStep),
                        "The complete step includes the custom callback");
            });
            const auto& firstStep = recorder.samples().front().scopeDurationsNanoseconds;
            const auto elapsed = firstStep[static_cast<size_t>(BenchmarkScopeId::CompleteStep)];
            const auto physics = firstStep[static_cast<size_t>(BenchmarkScopeId::Physics)];
            require(elapsed > 0 && physics <= elapsed &&
                        (physics > 0) == bool(PLATFORMATOR_BENCHMARK_PHASE_TIMINGS),
                    "Only diagnostic builds time physics within the complete step");
            object = runtime.createGameObject()->addComponent<ScriptComponent>();
            object->getComponent<ScriptComponent>()->addBehavior(new RetiredWork(trace));
            runtime.requestClearScene();
            measureStep(runtime);
            require(trace.callbacks && trace.destructors && trace.destroyed == 2,
                    "Complete steps include both retirement and scene teardown");
            for (int i = 2; i < 64; ++i) {
                measureStep(runtime);
            }
            require(recorder.samples().size() == 64 && recorder.sampleCapacity() == capacity,
                    "Measured steps must reuse reserved sample storage");
            const auto path = std::filesystem::absolute("benchmark-contract.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            require(runJson.at("schema_version") == 7 && runJson.at("measured_steps") == 64 &&
                        runJson.at("complete_capture") == true &&
                        runJson.contains("boundaries") && runJson.contains("build") &&
                        runJson.contains("machine") && runJson.contains("dependencies") &&
                        runJson.contains("summary") && runJson.contains("samples_ns") &&
                        runJson.contains("scopes_ns") && runJson.contains("counters"),
                    "A run must record unified schema-7 JSON with summary, samples_ns, scopes_ns, "
                    "counters, boundaries, and build/machine/dependency identity");
            const auto& build = runJson.at("build");
            require(build.at("debug_logging") == bool(PLATFORMATOR_ENABLE_DEBUG_LOGGING) &&
                        build.at("debug_draw") == bool(PLATFORMATOR_ENABLE_DEBUG_DRAW) &&
                        build.at("debug_tools") ==
                            (PLATFORMATOR_ENABLE_DEBUG_LOGGING || PLATFORMATOR_ENABLE_DEBUG_DRAW),
                    "The JSON records both debug features and their combined state");
            const auto& boundaries = runJson.at("boundaries");
            require(boundaries.size() == 6 && boundaries.contains("complete_step") &&
                        boundaries.contains("physics") && boundaries.contains("render") &&
                        boundaries.contains("broad_phase") && boundaries.contains("narrow_phase") &&
                        boundaries.contains("resolve_collisions"),
                    "Unexpected timing scopes");
            require(runJson.at("samples_ns").size() == 64 &&
                        runJson.at("samples_ns").front().is_number_unsigned() &&
                        !runJson.at("scopes_ns").contains("complete_step") &&
                        runJson.at("render_samples_ns").empty() &&
                        runJson.contains("grid_diagnostics") ==
                            bool(PLATFORMATOR_BENCHMARK_PHASE_TIMINGS),
                    "Only samples_ns must hold the 64 complete_step durations and "
                    "grid_diagnostics must match phase_timings");
            require(recorder.renderSampleCount() == 0,
                    "Headless complete-step measurements cannot manufacture render samples");
            require(!std::filesystem::exists(path.parent_path() / "benchmark-contract.manifest.json") &&
                        !std::filesystem::exists(path.parent_path() / "benchmark-contract.samples.csv"),
                    "Schema 7 must write a single JSON file without sidecar CSV/manifest files");
            std::filesystem::remove(path);
        }
        {
            platformator::Runtime runtime;
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(2, {{"scenario", "render-contract"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 2},
                                   {"repetitions", 1},
                                   {"rendering", true}});
            require(runtime.simulateAndRenderFrame(dt), "Rendered fixture must execute one step");
            require(recorder.samples().size() == 1 && recorder.renderSampleCount() == 1 &&
                        recorder.samples()[0].scopeDurationsNanoseconds[static_cast<size_t>(
                            BenchmarkScopeId::Render)] == 0,
                    "Render must be an independent sample after complete-step cleanup");
            SDL_Event event{};
            event.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&event);
            require(!runtime.simulateAndRenderFrame(dt) && recorder.samples().size() == 1 &&
                        recorder.renderSampleCount() == 1,
                    "Quit cannot count a skipped step or render sample");
            require(recorder.manifest().at("complete_capture") == false,
                    "An early quit must report an incomplete capture even when all samples were "
                    "retained");
        }
        {
            platformator::Runtime runtime(physicsOnly());
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(4, {{"scenario", "ring-bound"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 4},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            for (int i = 0; i < 6; ++i) {
                measureStep(runtime);
            }
            require(recorder.sampleCapacity() == 4 && recorder.samples().size() == 4,
                    "Ring buffer must wrap at configured expectedSamples rather than "
                    "vector::capacity()");
            require(recorder.manifest().at("complete_capture") == false,
                    "A capture with overwritten samples must report incomplete");
        }
        {
            // Verify nested scope leaves do not double-count and even-N median averages the two
            // middle values.
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(4, {{"scenario", "median-and-nesting"},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 4},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            const std::array<uint64_t, 4> durationsNs = {1'000'000, 2'000'000, 4'000'000,
                                                         10'000'000};
            for (uint64_t ns : durationsNs) {
                recorder.beginFrame();
                recorder.enterScope(BenchmarkScopeId::Physics);
                recorder.enterScope(BenchmarkScopeId::Physics);
                recorder.leaveScope(BenchmarkScopeId::Physics, 9'000'000);
                recorder.leaveScope(BenchmarkScopeId::Physics, ns);
                recorder.endFrame();
            }
            const auto path = std::filesystem::absolute("benchmark-median-nesting.json");
            recorder.writeOutputs(path.string());
            nlohmann::json runJson;
            {
                std::ifstream file(path);
                file >> runJson;
            }
            const auto& physics = runJson.at("summary").at("scopes").at("physics");
            const double avgMs = physics.at("avg_ms").get<double>();
            const double medianMs = physics.at("median_ms").get<double>();
            require(runJson.at("schema_version") == 7, "Expected schema version 7");
            require(std::abs(avgMs - 4.25) < 1e-6,
                    "Nested scope leave must not double-count duration");
            require(std::abs(medianMs - 3.0) < 1e-6,
                    "Even-N median must average the two middle samples");
            std::filesystem::remove(path);
        }
        {
            // broad_phase_dense contract: 2D motion, zero active contacts, positive candidate
            // pairs, and (when phase timings are enabled) active Dense-tier promotion/occupancy.
            const broad_workload::Layout layout(broad_workload::dense, 256);
            platformator::Runtime runtime(physicsOnly());
            auto& recorder = BenchmarkRecorder::getInstance();
            constexpr int denseSteps = 32;
            recorder.configure(denseSteps, {{"scenario", std::string(broad_workload::dense)},
                                            {"workers", 1},
                                            {"dt", dt},
                                            {"warmup_steps", 0},
                                            {"measured_steps", denseSteps},
                                            {"repetitions", 1},
                                            {"rendering", false}});
            std::vector<GameObject*> objects;
            std::vector<Eigen::Vector2f> startPos;
            objects.reserve(layout.count);
            startPos.reserve(layout.count);
            for (size_t i = 0; i < layout.count; ++i) {
                const auto b = layout.body(i, 0);
                auto* obj =
                    runtime.createGameObject()->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
                obj->setPosition({b.x, b.y});
                obj->getComponent<Rigidbody>()->setVelocity({b.dx / float(dt), b.dy / float(dt)});
                obj->addComponent<CircleCollider>(b.width * 0.5f);
                objects.push_back(obj);
                startPos.push_back({b.x, b.y});
            }
            bool sawXMove = false;
            bool sawYMove = false;
            for (int step = 0; step < denseSteps; ++step) {
                measureStep(runtime, [&](double) {
                    if (step > 0 && static_cast<size_t>(step) % layout.halfPeriod == 0) {
                        for (size_t i = 0; i < layout.count; ++i) {
                            const auto b = layout.body(i, static_cast<size_t>(step));
                            objects[i]->getComponent<Rigidbody>()->setVelocity(
                                {b.dx / float(dt), b.dy / float(dt)});
                        }
                    }
                });
                for (size_t i = 0; i < layout.count; ++i) {
                    const auto p = objects[i]->getPosition();
                    sawXMove |= std::abs(p.x() - startPos[i].x()) > 1.0f;
                    sawYMove |= std::abs(p.y() - startPos[i].y()) > 1.0f;
                }
            }
            require(sawXMove && sawYMove,
                    "broad_phase_dense contract requires non-zero movement on both X and Y axes");
            int64_t maxCandidates = 0;
            for (const auto& sample : recorder.samples()) {
                require(sample.counters[static_cast<size_t>(
                            BenchmarkCounterId::ActiveCollisionCount)] == 0,
                        "broad_phase_dense contract must produce zero active contacts");
                require(sample.counters[static_cast<size_t>(
                            BenchmarkCounterId::AwakeDynamicBodyCount)] ==
                            static_cast<int64_t>(layout.count),
                        "broad_phase_dense contract must keep all dynamic bodies awake");
                maxCandidates = std::max(
                    maxCandidates,
                    sample.counters[static_cast<size_t>(BenchmarkCounterId::CandidatePairCount)]);
            }
            require(maxCandidates > 0,
                    "broad_phase_dense contract must produce candidate pairs");
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
            uint64_t totalPromoted = 0;
            uint64_t totalAlreadyDense = 0;
            uint64_t totalOcc33Plus = 0;
            for (const auto& diag : recorder.gridDiagnosticSamples()) {
                totalPromoted +=
                    diag.counts[static_cast<size_t>(BenchmarkGridDiagCountId::TouchedCellsPromoted)];
                totalAlreadyDense += diag.counts[static_cast<size_t>(
                    BenchmarkGridDiagCountId::TouchedCellsAlreadyDense)];
                totalOcc33Plus += diag.counts[static_cast<size_t>(
                    BenchmarkGridDiagCountId::TouchedCellsOcc33Plus)];
            }
            require(totalAlreadyDense > 0 && totalOcc33Plus > 0,
                    "broad_phase_dense contract must actively exercise Dense cells (>32 members): "
                    "promoted=" +
                        std::to_string(totalPromoted) +
                        " alreadyDense=" + std::to_string(totalAlreadyDense) +
                        " occ33Plus=" + std::to_string(totalOcc33Plus));
#endif
        }
        std::cout << "[PASS] complete-step benchmark contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
#else
    std::cout << "[SKIP] benchmark instrumentation is disabled\n";
    return 77;
#endif
}
