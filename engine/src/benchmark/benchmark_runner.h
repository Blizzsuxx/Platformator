#pragma once

#include <cstdio>

#include "benchmark/benchmark_scenarios.h"
#include "rendering/sdlwindow.h"

namespace platformator_benchmark
{
BenchmarkRunnerOptions parseBenchmarkRunnerOptions(int argc, char *args[]);
nlohmann::json renderCullingMetadata(const BenchmarkRunnerOptions &options, const SDLWindow *window = nullptr,
                                     const SDLWindow::RenderFallbackCounts &observedFallbacks = {});
void runBenchmark(const BenchmarkRunnerOptions &options);
void printUsage(FILE *output);
} // namespace platformator_benchmark
