#include "benchmark/benchmark_runner.h"

#include <oneapi/tbb/global_control.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "benchmark/benchmark.h"
#include "benchmarkbuildconfig.h"
#include "core/constants.h"
#include "core/debugoptions.h"
#include "core/pathmanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "platformator/rigidbody.h"
#include "platformator/runtime.h"
#include "platformator/scriptcomponent.h"

namespace platformator_benchmark {
namespace {
int parseNonNegativeInteger(const std::string& value, const std::string& argumentName) {
    int parsedValue = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), parsedValue);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || parsedValue < 0) {
        throw std::runtime_error(argumentName + " must be greater than or equal to zero.");
    }

    return parsedValue;
}

int parsePositiveInteger(const std::string& value, const std::string& argumentName) {
    const int parsedValue = parseNonNegativeInteger(value, argumentName);
    if (parsedValue <= 0) {
        throw std::runtime_error(argumentName + " must be greater than zero.");
    }

    return parsedValue;
}

double parsePositiveDouble(const std::string& value, const std::string& argumentName) {
    size_t consumed = 0;
    const double parsedValue = std::stod(value, &consumed);
    if (consumed != value.size() || !std::isfinite(parsedValue) || parsedValue <= 0.0) {
        throw std::runtime_error(argumentName + " must be greater than zero.");
    }

    return parsedValue;
}

std::string requireArgumentValue(int argc, char* args[], int& index,
                                 const std::string& argumentName) {
    if (index + 1 >= argc) {
        throw std::runtime_error("Missing value for " + argumentName + ".");
    }

    index++;
    return args[index];
}
}  // namespace

BenchmarkRunnerOptions parseBenchmarkRunnerOptions(int argc, char* args[]) {
    BenchmarkRunnerOptions options;
    bool scenePathSpecified = false;
    bool renderScenarioOptionSpecified = false;
    std::optional<int> workers, warmupFrames, measureFrames;
    std::optional<double> timeDelta;

    struct IntFlag {
        const char* name;
        int BenchmarkRunnerOptions::* field;
        bool positive;
        bool renderOption = false;
    };

    static constexpr IntFlag kIntFlags[] = {
        {"--contact-pair-count", &BenchmarkRunnerOptions::contactPairCount, true},
        {"--sprite-count", &BenchmarkRunnerOptions::spriteCount, true, true},
        {"--repetitions", &BenchmarkRunnerOptions::repetitions, true},
        {"--run-index", &BenchmarkRunnerOptions::runIndex, false},
        {"--box-count", &BenchmarkRunnerOptions::boxCount, false},
        {"--circle-count", &BenchmarkRunnerOptions::circleCount, false},
        {"--broad-count", &BenchmarkRunnerOptions::broadPhaseElementCount, true},
        {"--narrow-count", &BenchmarkRunnerOptions::narrowPhaseElementCount, true},
        {"--ideal-count", &BenchmarkRunnerOptions::idealWorldBodyCount, true},
        {"--steady-count", &BenchmarkRunnerOptions::addRemoveSteadyCount, true},
        {"--add-count", &BenchmarkRunnerOptions::addRemoveAddCount, false},
        {"--remove-count", &BenchmarkRunnerOptions::addRemoveRemoveCount, false},
    };

    for (int index = 1; index < argc; index++) {
        const std::string argument = args[index];
        const auto nextValue = [&]() { return requireArgumentValue(argc, args, index, argument); };

        bool matchedIntFlag = false;
        for (const auto& flag : kIntFlags) {
            if (argument == flag.name) {
                const std::string value = nextValue();
                options.*(flag.field) = flag.positive ? parsePositiveInteger(value, argument)
                                                      : parseNonNegativeInteger(value, argument);
                renderScenarioOptionSpecified |= flag.renderOption;
                matchedIntFlag = true;
                break;
            }
        }
        if (matchedIntFlag) {
            continue;
        }

        if (argument == "--scripted-endpoints") {
            options.scriptedEndpoints = parseNonNegativeInteger(nextValue(), argument);
            if (options.scriptedEndpoints > 2) {
                throw std::runtime_error("--scripted-endpoints must be 0, 1 or 2");
            }
        } else if (argument == "--validate-invariants") {
            options.validateInvariants = true;
        } else if (argument == "--render-profile") {
            options.renderProfile = parseRenderProfile(nextValue());
            renderScenarioOptionSpecified = true;
        } else if (argument == "--workers") {
            workers = parsePositiveInteger(nextValue(), argument);
        } else if (argument == "--seed") {
            const auto value = nextValue();
            const auto parsed =
                std::from_chars(value.data(), value.data() + value.size(), options.seed);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
                throw std::runtime_error("--seed must be a nonnegative integer");
            }
        } else if (argument == "--asset-root") {
            options.runtimeOptions.assetRoot = nextValue();
        } else if (argument == "--scene") {
            if (options.scenario != BenchmarkScenario::None) {
                throw std::runtime_error("--scene cannot be combined with --scenario.");
            }
            options.runtimeOptions.sceneFilePath = nextValue();
            scenePathSpecified = true;
        } else if (argument == "--scenario") {
            if (scenePathSpecified) {
                throw std::runtime_error("--scenario cannot be combined with --scene.");
            }
            options.scenario = parseScenario(nextValue());
            options.runtimeOptions.sceneFilePath.clear();
        } else if (argument == "--warmup-frames") {
            warmupFrames = parseNonNegativeInteger(nextValue(), argument);
        } else if (argument == "--measure-frames") {
            measureFrames = parsePositiveInteger(nextValue(), argument);
        } else if (argument == "--dt") {
            timeDelta = parsePositiveDouble(nextValue(), argument);
        } else if (argument == "--churn-count") {
            const int churnCount = parseNonNegativeInteger(nextValue(), argument);
            options.addRemoveAddCount = churnCount;
            options.addRemoveRemoveCount = churnCount;
        } else if (argument == "--csv-output" || argument == "--csv") {
            options.csvOutputPath = nextValue();
        } else if (argument == "--debug-draw") {
            platformator_detail::addDebugDrawSettings(options.runtimeOptions.debugSettings,
                                                     nextValue());
        } else if (argument == "--render" || argument == "--render-uncapped") {
            options.renderFrames = true;
            options.uncappedRendering = argument == "--render-uncapped";
            options.runtimeOptions.windowSettings.headless = false;
            options.runtimeOptions.windowSettings.width = 1600;
            options.runtimeOptions.windowSettings.height = 900;
            options.runtimeOptions.windowSettings.keepAspectRatio = true;
        } else if (!argument.starts_with("--") && !scenePathSpecified &&
                   options.scenario == BenchmarkScenario::None) {
            options.runtimeOptions.sceneFilePath = argument;
            scenePathSpecified = true;
        } else {
            throw std::runtime_error("Unknown benchmark argument: " + argument);
        }
    }

    if (findBox2DScenario(options.scenario)) {
        options.workers = 1;
        options.warmupFrameCount = options.scenario == BenchmarkScenario::Smash ? 65 : 5;
        options.measureFrameCount = 30;
        options.timeDelta = box2dTimeDelta;
    }
    options.workers = workers ? static_cast<size_t>(*workers) : options.workers;
    options.warmupFrameCount = warmupFrames.value_or(options.warmupFrameCount);
    options.measureFrameCount = measureFrames.value_or(options.measureFrameCount);
    options.timeDelta = timeDelta.value_or(options.timeDelta);
    if (options.runIndex >= options.repetitions) {
        throw std::runtime_error("--run-index must be smaller than --repetitions.");
    }

    if (options.scenario == BenchmarkScenario::RenderCulling) {
        options.renderFrames = true;
        auto& window = options.runtimeOptions.windowSettings;
        window.headless = false;
        window.hidden = true;
        window.width = RENDER_BENCHMARK_WIDTH;
        window.height = RENDER_BENCHMARK_HEIGHT;
        window.keepAspectRatio = false;
    } else if (renderScenarioOptionSpecified) {
        throw std::runtime_error(
            "--render-profile and --sprite-count require --scenario render_culling.");
    }

    if (options.scenario == BenchmarkScenario::RigidBodyContainer &&
        options.boxCount + options.circleCount <= 0) {
        throw std::runtime_error(
            "rigid_body_container scenario requires at least one box or circle.");
    }

    if (isAddRemoveScenario(options.scenario)) {
        if (options.boxCount + options.circleCount <= 0) {
            throw std::runtime_error(
                "add/remove benchmark scenarios require at least one box or circle to define the "
                "steady-state shape mix.");
        }

        if (options.addRemoveAddCount != options.addRemoveRemoveCount) {
            throw std::runtime_error(
                "add/remove benchmark scenarios require matching --add-count and --remove-count "
                "values so the active "
                "population stays stable. Use --churn-count for the common case.");
        }
    }

    return options;
}

nlohmann::json renderCullingMetadata(const BenchmarkRunnerOptions& options,
                                     const SDLWindow* window) {
    const bool headless =
        window != nullptr ? window->isHeadless() : options.runtimeOptions.windowSettings.headless;
    const bool rendering = options.renderFrames && !headless;
    return {{"requested_mode", "linear"},
            {"requested_enabled", true},
            {"headless", !rendering},
            {"disabled", false},
            {"effective_policy", rendering ? "linear" : "headless-no-rendering"},
            {"effective_enabled", rendering}};
}

namespace {
nlohmann::json validatePhysicalState(const platformator::Runtime& runtime,
                                     const BenchmarkRunnerOptions& options,
                                     size_t expectedPopulation, bool snapshot = false,
                                     bool contactsReady = true) {
    const auto& objects = runtime.getAllGameObjects();
    if (options.scenario != BenchmarkScenario::None && objects.size() != expectedPopulation) {
        throw std::runtime_error("Benchmark population does not match the resolved workload");
    }
    if (options.scenario == BenchmarkScenario::PersistentContacts) {
        const size_t pairCount =
            platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount();
        size_t scripts = 0;
        for (const auto* object : objects) {
            scripts += object->getComponent<ScriptComponent>() != nullptr;
        }
        if ((contactsReady && pairCount != size_t(options.contactPairCount)) ||
            scripts != size_t(options.contactPairCount) * options.scriptedEndpoints) {
            throw std::runtime_error(
                "Persistent-contact fixture has incorrect contact/script populations");
        }
    }
    size_t colliders = 0, bodies = 0, dynamicBodies = 0, awakeDynamicBodies = 0, supportTotal = 0,
           maximumSupports = 0;
    std::unordered_map<const Rigidbody*, size_t> expectedSupports;
    nlohmann::json bodySnapshots = nlohmann::json::array(), contacts = nlohmann::json::array();
    for (const auto* object : objects) {
        if (object->getComponent<Collider>()) {
            ++colliders;
        }
        if (options.validateInvariants) {
            if (const auto* body = object->getComponent<Rigidbody>()) {
                expectedSupports.emplace(body, 0);
            }
        }
    }
    if (options.validateInvariants) {
        const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        physics->forEachContactPair([&](const ColliderPair* pair) {
            const auto* collision = pair->getCollision();
            if (collision == nullptr) {
                throw std::runtime_error("Active contact pair missing collision manifold");
            }
            const auto *a = collision->getReferenceObject(), *b = collision->getIncidentObject();
            const auto* bodyA = a->getGameObject()->getComponent<Rigidbody>();
            const auto* bodyB = b->getGameObject()->getComponent<Rigidbody>();
            const auto& normal = collision->getNormal();
            const auto& points = collision->getContactPoints();
            if (!normal.allFinite() || std::abs(normal.squaredNorm() - 1) > 1e-4f ||
                !points.count || points.count > 2) {
                throw std::runtime_error(
                    "Invalid contact manifold: " + a->getGameObject()->getName() + " / " +
                    b->getGameObject()->getName() + " count=" + std::to_string(points.count) +
                    " normal_length_squared=" + std::to_string(normal.squaredNorm()));
            }
            if (!(a->getCollisionGroup() & b->getCollisionMask()) ||
                !(b->getCollisionGroup() & a->getCollisionMask())) {
                throw std::runtime_error("Contact survived a rejecting filter");
            }
            if (bodyA && bodyB && !a->getIsTrigger() && !b->getIsTrigger()) {
                // Independent reduction from normal/configuration, not the pair's cached support
                // flags.
                if (bodyA->qualifiesAsSupportContact(-normal,
                                                     physics->getGravityVectorNormalized())) {
                    ++expectedSupports.at(bodyA);
                }
                if (bodyB->qualifiesAsSupportContact(normal,
                                                     physics->getGravityVectorNormalized())) {
                    ++expectedSupports.at(bodyB);
                }
            }
            nlohmann::json features = nlohmann::json::array();
            for (size_t i = 0; i < points.count; ++i) {
                if (!points.points[i].point.point.allFinite() ||
                    !std::isfinite(points.points[i].separation)) {
                    throw std::runtime_error("Nonfinite contact point in validation mode");
                }
                if (snapshot) {
                    features.push_back(
                        {points.points[i].point.feature.key, points.points[i].separation});
                }
            }
            if (snapshot) {
                contacts.push_back({{"a", std::min(a->getId(), b->getId())},
                                    {"b", std::max(a->getId(), b->getId())},
                                    {"reference", a->getId()},
                                    {"normal", {normal.x(), normal.y()}},
                                    {"features", features}});
            }
        });
    }
    for (const auto* object : objects) {
        if (!object->getPosition().allFinite() || !object->getScale().allFinite() ||
            !std::isfinite(object->getRotation())) {
            throw std::runtime_error("Nonfinite benchmark transform");
        }
        if (const auto* body = object->getComponent<Rigidbody>()) {
            ++bodies;
            if (body->getBodyType() == DYNAMIC) {
                ++dynamicBodies;
                awakeDynamicBodies += !body->getIsSleeping();
            }
            if (!body->getVelocity().allFinite() || !std::isfinite(body->getAngularVelocity())) {
                throw std::runtime_error("Nonfinite benchmark body state");
            }
            const auto supports = body->getSupportContactCount();
            if (supports > (colliders ? colliders - 1 : 0)) {
                throw std::runtime_error("Benchmark support count exceeds possible contacts");
            }
            if (options.validateInvariants && supports != expectedSupports.at(body)) {
                throw std::runtime_error(
                    "Support reduction disagrees with independent contact oracle for " +
                    object->getName());
            }
            supportTotal += supports;
            maximumSupports = std::max(maximumSupports, supports);
            if (snapshot) {
                const auto position = object->getPosition();
                bodySnapshots.push_back(
                    {{"id", object->getId()},
                     {"name", object->getName()},
                     {"position", {position.x(), position.y()}},
                     {"rotation", object->getRotation()},
                     {"velocity", {body->getVelocity().x(), body->getVelocity().y()}},
                     {"angular_velocity", body->getAngularVelocity()},
                     {"supports", supports},
                     {"sleeping", body->getIsSleeping()}});
            }
        }
    }
    nlohmann::json result = {{"finite", true},
                             {"populations_valid", true},
                             {"supports_valid", true},
                             {"objects", objects.size()},
                             {"colliders", colliders},
                             {"bodies", bodies},
                             {"support_total", supportTotal},
                             {"maximum_supports", maximumSupports},
                             {"population_model", options.scenario == BenchmarkScenario::None
                                                      ? "scene controlled"
                                                      : "resolved scenario count"}};
    if (const auto* scene = findBox2DScenario(options.scenario)) {
        if (dynamicBodies != scene->dynamicBodies ||
            bodies != scene->dynamicBodies + scene->staticBodies || colliders != bodies) {
            throw std::runtime_error(
                "Box2D benchmark body or collider count does not match the scenario");
        }
        const bool smash = options.scenario == BenchmarkScenario::Smash;
        if ((!smash && awakeDynamicBodies != dynamicBodies) ||
            (smash && !contactsReady && awakeDynamicBodies != 1)) {
            throw std::runtime_error(
                "Box2D benchmark awake body count does not match the scenario");
        }
        result["dynamic_bodies"] = dynamicBodies;
        result["awake_dynamic_bodies"] = awakeDynamicBodies;
    }
    if (snapshot) {
        std::sort(bodySnapshots.begin(), bodySnapshots.end(),
                  [](const auto& a, const auto& b) { return a.at("id") < b.at("id"); });
        std::sort(contacts.begin(), contacts.end(), [](const auto& a, const auto& b) {
            return std::pair{a.at("a").template get<int>(), a.at("b").template get<int>()} <
                   std::pair{b.at("a").template get<int>(), b.at("b").template get<int>()};
        });
        result["body_snapshots"] = std::move(bodySnapshots);
        result["contact_snapshots"] = std::move(contacts);
    }
    return result;
}
}  // namespace

void runBenchmark(const BenchmarkRunnerOptions& options) {
    tbb::global_control workers(tbb::global_control::max_allowed_parallelism, options.workers);
    platformator::Runtime runtime(options.runtimeOptions);
    const auto* window = platformator_detail::RuntimeAccess::window();
    const bool renderScenario = options.scenario == BenchmarkScenario::RenderCulling;
    const bool paceFrames = options.renderFrames && !options.runtimeOptions.windowSettings.hidden &&
                            !options.uncappedRendering;
    nlohmann::json renderBackend;
    if (renderScenario || options.renderFrames) {
        auto* renderer = runtime.getRenderer();
        if (!renderer || !runtime.getWindowHandle()) {
            throw std::runtime_error("Render benchmark requires an SDL window and renderer");
        }
        SDL_SetRenderVSync(renderer, SDL_RENDERER_VSYNC_DISABLED);
        int vsync = 0;
        if (!SDL_GetRenderVSync(renderer, &vsync) || vsync != SDL_RENDERER_VSYNC_DISABLED) {
            throw std::runtime_error("Render benchmark requires VSync disabled");
        }
        const char* videoDriver = SDL_GetCurrentVideoDriver();
        const char* rendererName = SDL_GetRendererName(renderer);
        if (!videoDriver || !rendererName) {
            throw std::runtime_error("Render benchmark requires an identifiable SDL backend");
        }
        renderBackend = {{"video_driver", videoDriver},
                         {"renderer", rendererName},
                         {"vsync", vsync},
                         {"width", window->getRenderWidth()},
                         {"height", window->getRenderHeight()}};
        if (paceFrames) {
            renderBackend["frame_rate_cap"] = TARGET_FPS;
        }
    }
    auto scenario = resolveScenario(options);
    buildScenario(runtime, options, scenario);
    configureScenarioCamera(runtime, options, scenario);

    std::function<void(double)> callback;
    if (isAddRemoveScenario(options.scenario)) {
        callback = [&](double) {
            applyAddRemoveScenarioChurn(runtime, scenario.addRemove, options.renderFrames);
        };
    } else if (scenario.dynamicBroadPhase.layout.count) {
        callback = [&](double) {
            advanceDynamicBroadPhase(runtime, options, scenario.dynamicBroadPhase);
        };
    } else if (options.scenario == BenchmarkScenario::BroadPhaseStress) {
        callback = [&](double) { applyBroadPhaseStressScenarioMotion(scenario.broadPhaseStress); };
    } else if (options.scenario == BenchmarkScenario::NarrowPhase) {
        callback = [&](double) { applyNarrowPhaseScenarioMotion(scenario.narrowPhase); };
    } else if (scenario.render.movingCamera || !scenario.render.movingSprites.empty()) {
        callback = [&](double) { advanceRenderScenario(scenario.render); };
    }
    const bool box2dScenario = findBox2DScenario(options.scenario) != nullptr;
    const auto sceneStart =
        box2dScenario
            ? validatePhysicalState(runtime, options, scenario.expectedPopulation, false, false)
            : nlohmann::json{};
    using Clock = std::chrono::steady_clock;
    constexpr auto frameInterval =
        std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(FRAME_TIME));
    const auto step = [&]() {
        const auto frameStart = paceFrames ? Clock::now() : Clock::time_point{};
        bool running = true;
        if (options.renderFrames) {
            running = callback ? runtime.simulateAndRenderFrameWithCustomCallback(options.timeDelta,
                                                                                  callback)
                               : runtime.simulateAndRenderFrame(options.timeDelta);
        } else {
            platformator_detail::BenchmarkStepTimer stepTimer;
            if (callback) {
                runtime.simulateFrameWithCustomCallback(options.timeDelta, callback);
            } else {
                runtime.simulateFrame(options.timeDelta);
            }
        }
        if (options.validateInvariants && running) {
            validatePhysicalState(runtime, options, scenario.expectedPopulation);
            const auto& state = scenario.dynamicBroadPhase;
            for (size_t i = 0; i < state.objects.size(); ++i) {
                const auto expected = state.layout.body(i, state.step);
                const auto* object = state.objects[i];
                if (std::abs(object->getX() - expected.x) > 0.01f ||
                    std::abs(object->getY() - expected.y) > 0.01f ||
                    object->getComponent<Rigidbody>()->getIsSleeping()) {
                    throw std::runtime_error("Unexpected broad-phase trajectory at slot " +
                                             std::to_string(i));
                }
            }
        }
        if (paceFrames && running) {
            std::this_thread::sleep_until(frameStart + frameInterval);
        }
        return running;
    };
    int warmup = 0;
    bool running = true;
    for (; warmup < options.warmupFrameCount; ++warmup) {
        if (!step()) {
            running = false;
            break;
        }
    }
    const auto initial = box2dScenario && warmup == 0
                             ? sceneStart
                             : validatePhysicalState(runtime, options, scenario.expectedPopulation,
                                                     false, warmup != 0);
    const std::string_view buildConfig = PLATFORMATOR_BENCH_CONFIGURATION;
    const std::string_view buildSanitizer = PLATFORMATOR_BENCH_SANITIZER;
    const bool cleanBuildForTiming =
        !PLATFORMATOR_ENABLE_WORK_PROBES && !PLATFORMATOR_ENABLE_DEBUG_LOGGING &&
        !PLATFORMATOR_ENABLE_DEBUG_DRAW && (buildSanitizer.empty() || buildSanitizer == "none") &&
        buildConfig == "Release";
    const bool timingEligible = !options.validateInvariants && !paceFrames && cleanBuildForTiming;
    auto& recorder = platformator_detail::BenchmarkRecorder::getInstance();
    recorder.configure(
        options.measureFrameCount,
        {{"scenario", scenarioName(options.scenario)},
         {"seed", options.seed},
         {"workers", options.workers},
         {"effective_workers", PhysicsManager::parallelPhysicsWorkerCount()},
         {"dt", options.timeDelta},
         {"warmup_steps", warmup},
         {"measured_steps", options.measureFrameCount},
         {"repetitions", options.repetitions},
         {"repetition_index", options.runIndex},
         {"rendering", options.renderFrames},
         {"linear_render_culling", renderCullingMetadata(options, window)},
         {"validation_mode", options.validateInvariants ? "per-step" : "boundary-only"},
         {"timing_eligible", timingEligible},
         {"asset_root", platformator_detail::pathToUtf8(runtime.getAssetRoot())},
         {"resolved_parameters", resolvedParameters(options, scenario)},
         {"initial_state", initial}});
    if (box2dScenario) {
        recorder.updateMetadata({{"scene_start_state", sceneStart}});
    }
    if (renderScenario || options.renderFrames) {
        recorder.updateMetadata({{"render_backend", renderBackend}});
    }
    for (int i = 0; running && i < options.measureFrameCount; ++i) {
        running = step();
    }
    if (renderScenario &&
        recorder.renderSampleCount() != static_cast<size_t>(options.measureFrameCount)) {
        throw std::runtime_error(
            "Render benchmark did not complete the requested number of frames");
    }
    const bool finalContactsReady = warmup > 0 || !recorder.samples().empty();
    const auto final = validatePhysicalState(runtime, options, scenario.expectedPopulation,
                                             options.validateInvariants, finalContactsReady);
    for (const auto& sample : recorder.samples()) {
        if (options.scenario != BenchmarkScenario::None &&
            sample.counters[static_cast<size_t>(
                platformator_detail::BenchmarkCounterId::ObjectCount)] !=
                static_cast<int64_t>(scenario.expectedPopulation)) {
            throw std::runtime_error("Measured step population does not match the scenario");
        }
    }
    if (options.scenario == BenchmarkScenario::NarrowPhase && !recorder.samples().empty() &&
        recorder.samples().back().counters[static_cast<size_t>(
            platformator_detail::BenchmarkCounterId::ActiveCollisionCount)] == 0) {
        throw std::runtime_error("Narrow-phase workload produced no accepted contacts");
    }
    recorder.updateMetadata({{"linear_render_culling", renderCullingMetadata(options, window)},
                             {"physical_invariants", final},
                             {"stopped_on_quit", !running}});
    if (!options.csvOutputPath.empty()) {
        recorder.writeOutputs(options.csvOutputPath);
    }
    recorder.printSummary();
}

void printUsage(FILE* output) {
    std::fprintf(
        output,
        "Usage: platformator_benchmark_runner [scene] [--scene path | --scenario "
        "broad_phase|broad_phase_stress|broad_phase_dynamic|broad_phase_clusters|"
        "broad_phase_sizes|broad_phase_churn|narrow_phase|rigid_body_container|add_and_remove|"
        "moving_"
        "add_and_remove|"
        "persistent_contacts|ideal_world|render_culling|large_pyramid|many_pyramids|smash] "
        "[--warmup-frames N] [--measure-frames N] [--dt seconds] [--box-count N] [--circle-count "
        "N] [--broad-count N] "
        "[--contact-pair-count N] [--scripted-endpoints 0|1|2] [--narrow-count N] [--ideal-count "
        "N] [--steady-count N] "
        "[--add-count N] [--remove-count N] [--churn-count N] [--csv-output|--csv path] "
        "[--repetitions N] "
        "[--run-index N] [--workers N] [--seed N] [--validate-invariants] [--asset-root path] "
        "[--render|--render-uncapped] [--debug-draw <categories>]\n"
        "--render caps visible playback at %d FPS. --render-uncapped runs it at full speed.\n"
        "Render scenario: [--sprite-count N] [--render-profile "
        "all_visible|half_visible|ten_percent_visible|none_visible|moving_camera|moving_sprites|"
        "moving_both]\n",
        TARGET_FPS);
}
}  // namespace platformator_benchmark
