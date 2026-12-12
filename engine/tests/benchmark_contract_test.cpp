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
struct Trace {
    bool callbacks = true, destructors = true, transition = false;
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
        trace.callbacks &= recorder.scopeActive(BenchmarkScopeId::CompleteStep) &&
                           recorder.scopeActive(BenchmarkScopeId::Cleanup) &&
                           recorder.scopeActive(BenchmarkScopeId::Retirement);
        trace.transition |= recorder.scopeActive(BenchmarkScopeId::SceneTransition);
    }

    ~RetiredWork() override {
        auto& recorder = BenchmarkRecorder::getInstance();
        trace.destructors &= recorder.scopeActive(BenchmarkScopeId::CompleteStep) &&
                             recorder.scopeActive(BenchmarkScopeId::Cleanup) &&
                             recorder.scopeActive(BenchmarkScopeId::Retirement);
        ++trace.destroyed;
    }

    Trace& trace;
    bool destroyOnUpdate = false;
};

void collisionPassCounters() {
    platformator::Runtime runtime(physicsOnly());
    auto& recorder = BenchmarkRecorder::getInstance();
    recorder.reset();
    auto* mover = runtime.createGameObject()
                      ->addComponent<BoxCollider>(10, 10)
                      ->addComponent<Rigidbody>(KINEMATIC, false);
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
    runtime.simulateFrame(dt);
    runtime.simulateFrame(dt);
    check(0, 0, 0);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mover->setPosition({0.5f, 0});
        mover->getComponent<Rigidbody>()->setVelocity({12, 0});
    });
    check(1, 0, 1);
    runtime.simulateFrame(dt);
    check(0, 0, 1);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mover->getComponent<Rigidbody>()->setVelocity({0, 0});
        mover->setPosition({1, 0});
    });
    check(1, 0, 0);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mover->getComponent<Collider>()->setIsTrigger(false);
        mover->setPosition({0, 0});
        mover->getComponent<Rigidbody>()->setVelocity({12, 0});
    });
    check(1, 1, 1);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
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
                               {"seed", 0},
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
        runtime.simulateFrame(dt);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 1,
                "Generated Enter is one pair regardless of recipients");
        runtime.simulateFrame(dt);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 0 &&
                    count(BenchmarkCounterId::CollisionExitEventCount) == 0,
                "Persistent contact does not increment transition counters");
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->destroy();
            b->destroy();
        });
        require(count(BenchmarkCounterId::CollisionExitEventCount) == 1,
                "Both-retired cleanup Exit belongs to the current complete step");
        a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
        runtime.simulateFrame(dt);
        require(count(BenchmarkCounterId::CollisionEnterEventCount) == 1,
                "New listener-free lifetime is counted");
        a->destroy();  // No active recording frame.
        runtime.simulateFrame(dt);
        require(count(BenchmarkCounterId::CollisionExitEventCount) == 0,
                "Out-of-frame Exit cannot leak into next sample");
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
        Trace trace;
        {
            platformator::Runtime runtime(physicsOnly());
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(64, {{"scenario", "contract"},
                                    {"seed", 7},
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
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                require(recorder.scopeActive(BenchmarkScopeId::StepHook),
                        "The custom callback is timed as step hook");
            });
            const auto& firstStep = recorder.samples().front().scopeDurationsNanoseconds;
            const auto duration = [&firstStep](BenchmarkScopeId scope) {
                return firstStep[static_cast<size_t>(scope)];
            };
            require(duration(BenchmarkScopeId::StepHook) > 0 &&
                        duration(BenchmarkScopeId::Retirement) > 0 &&
                        duration(BenchmarkScopeId::DeferredGridFlush) > 0 &&
                        duration(BenchmarkScopeId::Retirement) +
                                duration(BenchmarkScopeId::DeferredGridFlush) <=
                            duration(BenchmarkScopeId::Cleanup),
                    "Lifecycle timings include work and fit their cleanup parent scope");
            object = runtime.createGameObject()->addComponent<ScriptComponent>();
            object->getComponent<ScriptComponent>()->addBehavior(new RetiredWork(trace));
            runtime.requestClearScene();
            runtime.simulateFrame(dt);
            require(
                trace.callbacks && trace.destructors && trace.transition && trace.destroyed == 2,
                "Complete-step, cleanup, retirement and selected-transition scopes must include "
                "callbacks and "
                "destructors");
            for (int i = 2; i < 64; ++i) {
                runtime.simulateFrame(dt);
            }
            const auto& idleStep = recorder.samples().back().scopeDurationsNanoseconds;
            require(idleStep[static_cast<size_t>(BenchmarkScopeId::StepHook)] == 0 &&
                        idleStep[static_cast<size_t>(BenchmarkScopeId::Retirement)] == 0 &&
                        idleStep[static_cast<size_t>(BenchmarkScopeId::DeferredGridFlush)] == 0,
                    "An idle step has no custom callback, retirement, or deferred flush time");
            require(recorder.samples().size() == 64 && recorder.sampleCapacity() == capacity,
                    "Measured steps must reuse reserved sample storage");
            const auto path = std::filesystem::absolute("benchmark-contract.csv");
            recorder.writeOutputs(path.string());
            nlohmann::json manifest;
            {
                std::ifstream file(path.parent_path() / "benchmark-contract.manifest.json");
                file >> manifest;
            }
            require(manifest.at("schema_version") == 5 && manifest.at("measured_steps") == 64 &&
                        manifest.at("complete_capture") == true &&
                        manifest.contains("boundaries") && manifest.contains("build") &&
                        manifest.contains("machine") && manifest.contains("dependencies"),
                    "A run must record schema, boundaries, resolved parameters and "
                    "build/machine/dependency identity");
            const auto& build = manifest.at("build");
            require(build.at("debug_logging") == bool(PLATFORMATOR_ENABLE_DEBUG_LOGGING) &&
                        build.at("debug_draw") == bool(PLATFORMATOR_ENABLE_DEBUG_DRAW) &&
                        build.at("debug_tools") ==
                            (PLATFORMATOR_ENABLE_DEBUG_LOGGING || PLATFORMATOR_ENABLE_DEBUG_DRAW),
                    "The manifest records both debug features and their combined state");
            const auto& boundaries = manifest.at("boundaries");
            require(boundaries.contains("step_hook") && boundaries.contains("retirement") &&
                        boundaries.contains("deferred_grid_flush"),
                    "The manifest declares all lifecycle timing scopes");
            require(std::filesystem::is_regular_file(path.parent_path() /
                                                     "benchmark-contract.samples.csv"),
                    "Raw step samples must accompany the summary");
            require(recorder.renderSampleCount() == 0,
                    "Headless complete-step measurements cannot manufacture render samples");
            std::filesystem::remove(path);
            std::filesystem::remove(path.parent_path() / "benchmark-contract.manifest.json");
            std::filesystem::remove(path.parent_path() / "benchmark-contract.samples.csv");
        }
        {
            platformator::Runtime runtime;
            auto& recorder = BenchmarkRecorder::getInstance();
            recorder.configure(2, {{"scenario", "render-contract"},
                                   {"seed", 0},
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
                                   {"seed", 0},
                                   {"workers", 1},
                                   {"dt", dt},
                                   {"warmup_steps", 0},
                                   {"measured_steps", 4},
                                   {"repetitions", 1},
                                   {"rendering", false}});
            for (int i = 0; i < 6; ++i) {
                runtime.simulateFrame(dt);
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
                                   {"seed", 0},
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
            const auto path = std::filesystem::absolute("benchmark-median-nesting.csv");
            recorder.writeOutputs(path.string());
            std::ifstream csv(path);
            std::string line;
            bool checkedPhysicsMedian = false;
            while (std::getline(csv, line)) {
                if (line.rfind("5,scope,physics,", 0) == 0) {
                    // Columns: schema,category,name,samples,avg,median,...
                    std::vector<std::string> cols;
                    size_t start = 0;
                    while (start <= line.size()) {
                        const size_t comma = line.find(',', start);
                        cols.push_back(line.substr(
                            start, comma == std::string::npos ? std::string::npos : comma - start));
                        if (comma == std::string::npos) {
                            break;
                        }
                        start = comma + 1;
                    }
                    require(cols.size() >= 6, "Expected summary columns for physics scope");
                    const double avgMs = std::stod(cols[4]);
                    const double medianMs = std::stod(cols[5]);
                    require(std::abs(avgMs - 4.25) < 1e-6,
                            "Nested scope leave must not double-count duration");
                    require(std::abs(medianMs - 3.0) < 1e-6,
                            "Even-N median must average the two middle samples");
                    checkedPhysicsMedian = true;
                }
            }
            std::filesystem::remove(path);
            std::filesystem::remove(path.parent_path() / "benchmark-median-nesting.manifest.json");
            std::filesystem::remove(path.parent_path() / "benchmark-median-nesting.samples.csv");
            require(checkedPhysicsMedian, "Summary CSV must contain physics scope row");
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
