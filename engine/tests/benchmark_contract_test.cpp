#include <platformator/boxcollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <iostream>

#include "benchmark/benchmark.h"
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
    const std::array<const char*, 55> expectedKeys = {
        "move_ns",
        "move_publish_ns",
        "prepare_ns",
        "publish_ns",
        "structure_ns",
        "cells_ns",
        "reduce_ns",
        "reduce_gather_ns",
        "reduce_sort_ns",
        "reduce_apply_ns",
        "reclaim_ns",
        "pair_queue_ns",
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
        "delta_origin_promotion"};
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
            require(g("move_publish_ns") <= g("move_ns"),
                    "move_publish_ns must be a subset of move_ns");
            require(g("reduce_gather_ns") + g("reduce_sort_ns") + g("reduce_apply_ns") <=
                        g("reduce_ns"),
                    "Nested reduce timings must fit within reduce_ns");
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
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::MoveNs, 1000 + i);
            recorder.addGridDiagTime(BenchmarkGridDiagTimeId::MovePublishNs, 100 + i);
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
                    diag.at("move_publish_ns") == nlohmann::json::array({102, 103, 104, 105}),
                "Ring wrap must write grid_diagnostics in chronological order");
        std::filesystem::remove(path);
    }
#endif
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
