#include <exception>

#include "benchmark/benchmark_runner.h"

int main(int argc, char* args[]) {
    try {
        platformator_benchmark::runBenchmark(
            platformator_benchmark::parseBenchmarkRunnerOptions(argc, args));
        return 0;
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "%s\n", exception.what());
        platformator_benchmark::printUsage(stderr);
        return 1;
    }
}
