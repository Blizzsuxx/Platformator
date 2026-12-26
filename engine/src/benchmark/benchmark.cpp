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
#include <thread>

#include "benchmarkbuildconfig.h"
#include "core/pathmanager.h"
#if defined(__unix__)
#include <sys/utsname.h>
#endif

namespace {
using namespace platformator_detail;
constexpr int schemaVersion = 7;
constexpr std::array<const char*, BENCHMARK_SCOPE_COUNT> scopeNames = {
    "complete_step", "physics", "render", "broad_phase", "narrow_phase", "resolve_collisions"};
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
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
constexpr std::array<const char*, BENCHMARK_GRID_DIAG_TIME_COUNT> gridDiagTimeNames = {
    "move_ns",          "move_parallel_ns", "move_publish_ns", "move_serial_ns",
    "prepare_ns",       "publish_ns",       "structure_ns",    "cells_ns",
    "reduce_ns",        "reduce_gather_ns", "reduce_sort_ns",  "reduce_apply_ns",
    "reduce_existing_ns", "reduce_lifecycle_ns",
    "reclaim_ns",       "pair_queue_ns",    "pair_queue_empty_ns", "pair_queue_serial_ns",
    "pair_queue_parallel_collect_ns",
    "pair_queue_parallel_publish_ns",
    "sleep_ns",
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
    "solver_writeback_ns"};
constexpr std::array<const char*, BENCHMARK_GRID_DIAG_COUNT_COUNT> gridDiagCountNames = {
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
    "solver_mapped_bodies",
    "solver_active_colors",
    "solver_color_passes",
    "solver_wide_blocks",
    "solver_scalar_constraints",
    "solver_overflow_contacts",
    "solver_restitution_batches"};
#endif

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
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    currentGridDiag = {};
    gridDiagnostics.clear();
    gridDiagnostics.reserve(ringCapacity);
    nextGridDiag = 0;
#endif
    totalSteps = 0;
    totalRenders = 0;
    metadata = {{"scenario", "host"},
                {"workers",
                 tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism)},
                {"dt", nullptr},
                {"warmup_steps", 0},
                {"measured_steps", 0},
                {"repetitions", 1},
                {"rendering", false}};
}

void BenchmarkRecorder::configure(size_t expectedSamples, nlohmann::json run) {
    if (!expectedSamples || !run.contains("scenario") || !run.contains("workers") ||
        !run.contains("dt") || !run.contains("warmup_steps") || !run.contains("measured_steps") ||
        !run.contains("repetitions") || !run.contains("rendering")) {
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
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    gridDiagnostics.reserve(ringCapacity);
#endif
    metadata = std::move(run);
}

void BenchmarkRecorder::beginFrame() {
    assert(!frameActive);
    currentFrame = {};
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    currentGridDiag = {};
#endif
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
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    appendRingSample(gridDiagnostics, nextGridDiag, ringCapacity, currentGridDiag);
#endif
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

#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
void BenchmarkRecorder::addGridDiagTime(BenchmarkGridDiagTimeId id, uint64_t nanoseconds) {
    if (frameActive) {
        currentGridDiag.durationsNs[static_cast<size_t>(id)] += nanoseconds;
    }
}

void BenchmarkRecorder::addGridDiagCount(BenchmarkGridDiagCountId id, uint64_t delta) {
    if (frameActive) {
        currentGridDiag.counts[static_cast<size_t>(id)] += delta;
    }
}
#endif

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
        {"phase_timings", bool(PLATFORMATOR_BENCHMARK_PHASE_TIMINGS)},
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
         "transform synchronization, broad/narrow phase, forces, solve, "
         "movement and "
         "cache publication; nested in complete_step"},
        {"render", "independent render calls after cleanup; not nested in complete_step"},
        {"broad_phase", "nonempty grid updates for edits, kinematic corrections and movement"},
        {"narrow_phase",
         "queued pairs for edits, kinematic corrections and movement, including transitions"},
        {"resolve_collisions",
         "kinematic and dynamic solving, excluding the contact refresh between them"}};
    if (!result.contains("physical_invariants")) {
        result["physical_invariants"] = {{"validation", "not_run"}};
    }
    return result;
}

void BenchmarkRecorder::writeOutputs(const std::string& requestedPath) const {
    const auto path = pathFromUtf8(requestedPath);
    if (path.empty()) {
        throw std::invalid_argument("Benchmark output path is empty");
    }
    if (frames.empty()) {
        throw std::runtime_error("Benchmark produced no complete steps");
    }
    try {
        if (!path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path());
        }
        auto output = manifest();
        nlohmann::json scopeSummary = nlohmann::json::object();
        for (size_t scope = 0; scope < BENCHMARK_SCOPE_COUNT; ++scope) {
            auto values = collectScopeMilliseconds(scope);
            const auto stats = statistics(values);
            scopeSummary[scopeNames[scope]] = {{"samples", values.size()},
                                               {"avg_ms", stats.average},
                                               {"median_ms", stats.median},
                                               {"p95_ms", stats.p95},
                                               {"p99_ms", stats.p99},
                                               {"min_ms", stats.minimum},
                                               {"max_ms", stats.maximum}};
        }
        nlohmann::json counterSummary = nlohmann::json::object();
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
            counterSummary[counterNames[counter]] = {
                {"samples", frames.size()}, {"avg", average}, {"min", minimum}, {"max", maximum}};
        }
        output["summary"] = {{"scopes", std::move(scopeSummary)},
                             {"counters", std::move(counterSummary)}};

        nlohmann::json scopesNs = nlohmann::json::object();
        for (size_t scope = 0; scope < BENCHMARK_SCOPE_COUNT; ++scope) {
            if (scope == static_cast<size_t>(BenchmarkScopeId::Render)) {
                continue;
            }
            std::vector<uint64_t> values;
            values.reserve(frames.size());
            for (size_t i = 0; i < frames.size(); ++i) {
                const auto& frame = frames[(nextFrame + i) % frames.size()];
                values.push_back(frame.scopeDurationsNanoseconds[scope]);
            }
            if (scope == static_cast<size_t>(BenchmarkScopeId::CompleteStep)) {
                output["samples_ns"] = std::move(values);
            } else {
                scopesNs[scopeNames[scope]] = std::move(values);
            }
        }
        std::vector<uint64_t> renderSamplesNs;
        renderSamplesNs.reserve(renders.size());
        for (size_t i = 0; i < renders.size(); ++i) {
            renderSamplesNs.push_back(renders[(nextRender + i) % renders.size()]);
        }
        nlohmann::json counters = nlohmann::json::object();
        for (size_t counter = 0; counter < BENCHMARK_COUNTER_COUNT; ++counter) {
            std::vector<int64_t> values;
            values.reserve(frames.size());
            for (size_t i = 0; i < frames.size(); ++i) {
                const auto& frame = frames[(nextFrame + i) % frames.size()];
                values.push_back(frame.counters[counter]);
            }
            counters[counterNames[counter]] = std::move(values);
        }
        output["render_samples_ns"] = std::move(renderSamplesNs);
        output["scopes_ns"] = std::move(scopesNs);
        output["counters"] = std::move(counters);
#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        assert(gridDiagnostics.size() == frames.size());
        nlohmann::json gridDiag = nlohmann::json::object();
        for (size_t id = 0; id < BENCHMARK_GRID_DIAG_TIME_COUNT; ++id) {
            std::vector<uint64_t> values;
            values.reserve(gridDiagnostics.size());
            for (size_t i = 0; i < gridDiagnostics.size(); ++i) {
                const auto& entry = gridDiagnostics[(nextGridDiag + i) % gridDiagnostics.size()];
                values.push_back(entry.durationsNs[id]);
            }
            gridDiag[gridDiagTimeNames[id]] = std::move(values);
        }
        for (size_t id = 0; id < BENCHMARK_GRID_DIAG_COUNT_COUNT; ++id) {
            std::vector<uint64_t> values;
            values.reserve(gridDiagnostics.size());
            for (size_t i = 0; i < gridDiagnostics.size(); ++i) {
                const auto& entry = gridDiagnostics[(nextGridDiag + i) % gridDiagnostics.size()];
                values.push_back(entry.counts[id]);
            }
            gridDiag[gridDiagCountNames[id]] = std::move(values);
        }
        output["grid_diagnostics"] = std::move(gridDiag);
#endif
        write(path, output.dump() + '\n');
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
        if (!PLATFORMATOR_BENCHMARK_PHASE_TIMINGS &&
            scope != static_cast<size_t>(BenchmarkScopeId::CompleteStep) &&
            scope != static_cast<size_t>(BenchmarkScopeId::Render)) {
            continue;
        }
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

#if PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
BenchmarkGridDiagTimer::BenchmarkGridDiagTimer(BenchmarkGridDiagTimeId id)
    : id(id), started(std::chrono::steady_clock::now()) {}

BenchmarkGridDiagTimer::~BenchmarkGridDiagTimer() {
    BenchmarkRecorder::getInstance().addGridDiagTime(
        id, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                 started)
                .count());
}
#endif
}  // namespace platformator_detail
#endif
