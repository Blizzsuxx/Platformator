#include "benchmark/benchmark.h"
#if PLATFORMATOR_ENABLE_BENCHMARKS
#include <SDL3/SDL_version.h>
#include <SDL3_image/SDL_image.h>
#include <SDL3_mixer/SDL_mixer.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/version.h>

#include <Eigen/Core>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

#include "benchmarkbuildconfig.h"
#include "core/pathmanager.h"
#if defined(__unix__)
#include <sys/utsname.h>
#endif

namespace {
using namespace platformator_detail;
constexpr int schemaVersion = 5;
constexpr std::array<const char*, BENCHMARK_SCOPE_COUNT> scopeNames = {"complete_step",
                                                                       "physics",
                                                                       "cleanup",
                                                                       "scene_transition",
                                                                       "render",
                                                                       "broad_phase",
                                                                       "narrow_phase",
                                                                       "resolve_collisions",
                                                                       "step_hook",
                                                                       "retirement",
                                                                       "deferred_grid_flush"};
constexpr std::array<const char*, BENCHMARK_COUNTER_COUNT> counterNames = {
    "object_count",
    "occupied_cell_count",
    "candidate_pair_count",
    "pending_narrow_phase_pair_count",
    "active_collision_count",
    "awake_dynamic_body_count",
    "queued_add_count",
    "queued_sync_count",
    "queued_remove_count",
    "collision_enter_event_count",
    "collision_exit_event_count",
    "pre_solve_geometry_pairs",
    "kinematic_correction_geometry_pairs",
    "post_solve_geometry_pairs",
    "broad_phase_pass_count",
    "narrow_phase_pass_count"};

template <typename T>
void appendRingSample(std::vector<T>& ring, size_t& nextIndex, size_t maxSamples, const T& value) {
    if (maxSamples == 0) {
        return;
    }
    if (ring.size() < maxSamples) {
        ring.push_back(value);
    } else {
        ring[nextIndex] = value;
        nextIndex = (nextIndex + 1) % ring.size();
    }
}

std::string dependencyVersion(int version) {
    return std::to_string(SDL_VERSIONNUM_MAJOR(version)) + '.' +
           std::to_string(SDL_VERSIONNUM_MINOR(version)) + '.' +
           std::to_string(SDL_VERSIONNUM_MICRO(version));
}

struct Statistics {
    double average = 0, median = 0, p95 = 0, p99 = 0, minimum = 0, maximum = 0;
};

Statistics statistics(std::vector<double>& values) {
    if (values.empty()) {
        return {};
    }
    long double total = 0;
    for (auto value : values) {
        total += value;
    }
    std::sort(values.begin(), values.end());
    const size_t mid = values.size() / 2;
    const double median =
        (values.size() % 2 == 0) ? 0.5 * (values[mid - 1] + values[mid]) : values[mid];
    const auto percentile = [&](double p) {
        return values[static_cast<size_t>(std::ceil(p * values.size())) - 1];
    };
    return {static_cast<double>(total / values.size()),
            median,
            percentile(.95),
            percentile(.99),
            values.front(),
            values.back()};
}

void write(const std::filesystem::path& path, const std::string& contents) {
    std::ofstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(path, std::ios::binary);
    file << contents;
    file.close();
}

nlohmann::json machine() {
    nlohmann::json result = {{"logical_cpus", std::thread::hardware_concurrency()}};
#if defined(__unix__)
    utsname system{};
    if (uname(&system) == 0) {
        result.update(
            {{"os", system.sysname}, {"kernel", system.release}, {"architecture", system.machine}});
    }
#endif
    std::ifstream cpu("/proc/cpuinfo");
    for (std::string line; std::getline(cpu, line);) {
        if (line.starts_with("model name")) {
            const auto colon = line.find(':');
            if (colon != std::string::npos) {
                const auto first = line.find_first_not_of(" \t", colon + 1);
                if (first != std::string::npos) {
                    result["cpu"] = line.substr(first);
                }
            }
            break;
        }
    }
    return result;
}
}  // namespace

namespace platformator_detail {
BenchmarkRecorder& BenchmarkRecorder::getInstance() {
    static BenchmarkRecorder recorder;
    return recorder;
}

BenchmarkRecorder::BenchmarkRecorder() {
    reset();
}

void BenchmarkRecorder::reset() {
    frameActive = false;
    activeScopes.fill(0);
    currentFrame = {};
    ringCapacity = 4096;
    frames.clear();
    renders.clear();
    frames.reserve(ringCapacity);
    renders.reserve(ringCapacity);
    nextFrame = nextRender = 0;
    totalSteps = 0;
    totalRenders = 0;
    metadata = {{"scenario", "host"},
                {"seed", 0},
                {"workers",
                 tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism)},
                {"dt", nullptr},
                {"warmup_steps", 0},
                {"measured_steps", 0},
                {"repetitions", 1},
                {"rendering", false}};
}

void BenchmarkRecorder::configure(size_t expectedSamples, nlohmann::json run) {
    if (!expectedSamples || !run.contains("scenario") || !run.contains("seed") ||
        !run.contains("workers") || !run.contains("dt") || !run.contains("warmup_steps") ||
        !run.contains("measured_steps") || !run.contains("repetitions") ||
        !run.contains("rendering")) {
        throw std::invalid_argument("Incomplete benchmark run configuration");
    }
    const double dt = run.at("dt").get<double>();
    if (!std::isfinite(dt) || dt <= 0 || run.at("workers").get<int64_t>() <= 0 ||
        run.at("repetitions").get<int64_t>() <= 0) {
        throw std::invalid_argument("Invalid benchmark dt/workers/repetitions");
    }
    reset();
    ringCapacity = expectedSamples;
    frames.reserve(ringCapacity);
    renders.reserve(ringCapacity);
    metadata = std::move(run);
}

void BenchmarkRecorder::beginFrame() {
    assert(!frameActive);
    currentFrame = {};
    frameStartTime = std::chrono::steady_clock::now();
    frameActive = true;
}

void BenchmarkRecorder::endFrame() {
    assert(frameActive);
    currentFrame.scopeDurationsNanoseconds[static_cast<size_t>(BenchmarkScopeId::CompleteStep)] =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                             frameStartTime)
            .count();
    appendRingSample(frames, nextFrame, ringCapacity, currentFrame);
    ++totalSteps;
    frameActive = false;
}

void BenchmarkRecorder::enterScope(BenchmarkScopeId scope) {
    ++activeScopes[static_cast<size_t>(scope)];
}

void BenchmarkRecorder::leaveScope(BenchmarkScopeId scope, uint64_t elapsed) {
    auto& active = activeScopes[static_cast<size_t>(scope)];
    assert(active);
    --active;
    if (active != 0) {
        return;
    }
    if (scope == BenchmarkScopeId::Render) {
        ++totalRenders;
        appendRingSample(renders, nextRender, ringCapacity, elapsed);
    } else if (frameActive) {
        currentFrame.scopeDurationsNanoseconds[static_cast<size_t>(scope)] += elapsed;
    }
}

bool BenchmarkRecorder::scopeActive(BenchmarkScopeId scope) const {
    return scope == BenchmarkScopeId::CompleteStep ? frameActive
                                                   : activeScopes[static_cast<size_t>(scope)] != 0;
}

void BenchmarkRecorder::setCounter(BenchmarkCounterId counter, int64_t value) {
    if (frameActive) {
        currentFrame.counters[static_cast<size_t>(counter)] = value;
    }
}

void BenchmarkRecorder::addCounter(BenchmarkCounterId counter, int64_t delta) {
    if (frameActive) {
        currentFrame.counters[static_cast<size_t>(counter)] += delta;
    }
}

void BenchmarkRecorder::updateMetadata(const nlohmann::json& fields) {
    metadata.update(fields);
}

std::vector<double> BenchmarkRecorder::collectScopeMilliseconds(size_t scope) const {
    std::vector<double> values;
    if (scope == static_cast<size_t>(BenchmarkScopeId::Render)) {
        values.reserve(renders.size());
        for (auto value : renders) {
            values.push_back(value / 1e6);
        }
    } else {
        values.reserve(frames.size());
        for (const auto& frame : frames) {
            values.push_back(frame.scopeDurationsNanoseconds[scope] / 1e6);
        }
    }
    return values;
}

nlohmann::json BenchmarkRecorder::manifest() const {
    auto result = metadata;
    result["schema_version"] = schemaVersion;
    const auto requestedSteps = metadata.at("measured_steps").get<size_t>();
    const auto requestedRenders = metadata.at("rendering").get<bool>() ? requestedSteps : 0;
    result["requested_measured_steps"] = requestedSteps;
    result["measured_steps"] = frames.size();
    result["complete_capture"] =
        totalSteps == frames.size() && totalRenders == renders.size() &&
        (requestedSteps == 0 || (totalSteps == requestedSteps && totalRenders == requestedRenders));
    result["total_steps"] = totalSteps;
    result["render_samples"] = renders.size();
    result["total_render_samples"] = totalRenders;
    result["sample_capacity"] = ringCapacity;
    result["build"] = {
        {"commit", PLATFORMATOR_BENCH_COMMIT},
        {"dirty", bool(PLATFORMATOR_BENCH_DIRTY)},
        {"source_sha256", PLATFORMATOR_BENCH_SOURCE_SHA256},
        {"compiler", PLATFORMATOR_BENCH_COMPILER},
        {"flags", PLATFORMATOR_BENCH_FLAGS},
        {"configuration", PLATFORMATOR_BENCH_CONFIGURATION},
        {"sanitizer", PLATFORMATOR_BENCH_SANITIZER},
        {"work_probes", bool(PLATFORMATOR_ENABLE_WORK_PROBES)},
        {"debug_logging", bool(PLATFORMATOR_ENABLE_DEBUG_LOGGING)},
        {"debug_draw", bool(PLATFORMATOR_ENABLE_DEBUG_DRAW)},
        {"debug_tools", PLATFORMATOR_ENABLE_DEBUG_LOGGING || PLATFORMATOR_ENABLE_DEBUG_DRAW}};
    result["machine"] = machine();
    result["dependencies"] = {
        {"SDL", dependencyVersion(SDL_GetVersion())},
        {"SDL_image", dependencyVersion(IMG_Version())},
        {"SDL_mixer", dependencyVersion(MIX_Version())},
        {"Eigen", std::to_string(EIGEN_MAJOR_VERSION) + '.' + std::to_string(EIGEN_MINOR_VERSION) +
                      '.' + std::to_string(EIGEN_PATCH_VERSION)},
        {"oneTBB", std::to_string(TBB_VERSION_MAJOR) + '.' + std::to_string(TBB_VERSION_MINOR) +
                       '.' + std::to_string(TBB_VERSION_PATCH)},
        {"JSON", std::to_string(NLOHMANN_JSON_VERSION_MAJOR) + '.' +
                     std::to_string(NLOHMANN_JSON_VERSION_MINOR) + '.' +
                     std::to_string(NLOHMANN_JSON_VERSION_PATCH)}};
    result["boundaries"] = {
        {"complete_step",
         "starts/hook/fixed/synchronization/physics/events/update/animation/late/commit/"
         "destructors/"
         "transient cleanup; excludes event pumping, render and recorder storage"},
        {"physics",
         "transform synchronization, broad/narrow phase, support reduction, forces, solve, "
         "movement and "
         "cache publication; nested in complete_step"},
        {"cleanup",
         "transient audio and mutation/scene commit including destruction/free; nested in "
         "complete_step"},
        {"step_hook", "custom step callback, when supplied; nested in complete_step"},
        {"retirement",
         "retirement drain including destroy callbacks, registry removal and frees; nested in "
         "cleanup"},
        {"deferred_grid_flush",
         "grid/cell reconciliation during mutation commit; nested in cleanup"},
        {"scene_transition",
         "selected request preparation through replacement/clear publication; nested in cleanup"},
        {"render", "independent render calls after cleanup; not nested in complete_step"},
        {"broad_phase", "nonempty grid updates for edits, kinematic corrections and movement"},
        {"narrow_phase",
         "queued pairs for edits, kinematic corrections and movement, including transitions"},
        {"resolve_collisions", "kinematic and dynamic solving, excluding the contact refresh between them"}};
    if (!result.contains("physical_invariants")) {
        result["physical_invariants"] = {{"validation", "not_run"}};
    }
    return result;
}

void BenchmarkRecorder::writeOutputs(const std::string& requestedPath) const {
    const auto path = pathFromUtf8(requestedPath);
    if (path.empty()) {
        throw std::invalid_argument("Benchmark CSV output path is empty");
    }
    if (frames.empty()) {
        throw std::runtime_error("Benchmark produced no complete steps");
    }
    try {
        if (!path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path());
        }
        std::ostringstream summary;
        summary << std::setprecision(12)
                << "schema_version,category,name,samples,avg,median,p95,p99,min,max,unit\n";
        for (size_t scope = 0; scope < BENCHMARK_SCOPE_COUNT; ++scope) {
            auto values = collectScopeMilliseconds(scope);
            const auto stats = statistics(values);
            summary << schemaVersion << ",scope," << scopeNames[scope] << ',' << values.size()
                    << ',' << stats.average << ',' << stats.median << ',' << stats.p95 << ','
                    << stats.p99 << ',' << stats.minimum << ',' << stats.maximum << ",ms\n";
        }
        for (size_t counter = 0; counter < BENCHMARK_COUNTER_COUNT; ++counter) {
            long double total = 0;
            int64_t minimum = frames.front().counters[counter];
            int64_t maximum = minimum;
            for (const auto& frame : frames) {
                const int64_t value = frame.counters[counter];
                total += static_cast<long double>(value);
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
            }
            const double average = static_cast<double>(total / frames.size());
            summary << schemaVersion << ",counter," << counterNames[counter] << ',' << frames.size()
                    << ',' << average << ",,,," << minimum << ',' << maximum << ",count\n";
        }
        std::ostringstream raw;
        raw << "schema_version,sample_kind,index";
        for (auto scope : scopeNames) {
            raw << ',' << scope << "_ns";
        }
        for (auto counter : counterNames) {
            raw << ',' << counter;
        }
        raw << '\n';
        for (size_t i = 0; i < frames.size(); ++i) {
            const auto& frame = frames[(nextFrame + i) % frames.size()];
            raw << schemaVersion << ",step," << i;
            for (auto value : frame.scopeDurationsNanoseconds) {
                raw << ',' << value;
            }
            for (auto value : frame.counters) {
                raw << ',' << value;
            }
            raw << '\n';
        }
        for (size_t i = 0; i < renders.size(); ++i) {
            raw << schemaVersion << ",render," << i;
            for (size_t scope = 0; scope < BENCHMARK_SCOPE_COUNT; ++scope) {
                raw << ','
                    << (scope == static_cast<size_t>(BenchmarkScopeId::Render)
                            ? renders[(nextRender + i) % renders.size()]
                            : 0);
            }
            for (size_t counter = 0; counter < BENCHMARK_COUNTER_COUNT; ++counter) {
                raw << ",0";
            }
            raw << '\n';
        }
        auto samplesPath = path;
        samplesPath.replace_extension(".samples.csv");
        auto manifestPath = path;
        manifestPath.replace_extension(".manifest.json");
        write(path, summary.str());
        write(samplesPath, raw.str());
        write(manifestPath, manifest().dump(2) + '\n');
    } catch (const std::exception& error) {
        throw std::runtime_error("Benchmark output '" + pathToUtf8(path) + "': " + error.what());
    }
}

void BenchmarkRecorder::printSummary(FILE* output) const {
    if (frames.empty()) {
        return;
    }
    std::fprintf(output, "[Benchmark] schema_version=%d complete_steps=%zu render_samples=%zu\n",
                 schemaVersion, frames.size(), renders.size());
    for (size_t scope = 0; scope < BENCHMARK_SCOPE_COUNT; ++scope) {
        auto values = collectScopeMilliseconds(scope);
        const auto stats = statistics(values);
        std::fprintf(output,
                     "[Benchmark][Scope] %s avg_ms=%.6f median_ms=%.6f p95_ms=%.6f samples=%zu\n",
                     scopeNames[scope], stats.average, stats.median, stats.p95, values.size());
    }
}

BenchmarkScopeTimer::BenchmarkScopeTimer(BenchmarkScopeId scope)
    : scope(scope), started(std::chrono::steady_clock::now()) {
    BenchmarkRecorder::getInstance().enterScope(scope);
}

BenchmarkScopeTimer::~BenchmarkScopeTimer() {
    BenchmarkRecorder::getInstance().leaveScope(
        scope, std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now() - started)
                   .count());
}
}  // namespace platformator_detail
#endif
