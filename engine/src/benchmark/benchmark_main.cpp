#include <exception>

#include "benchmark/benchmark_runner.h"
#include "core/utf8arguments.h"

int main(int argc, char* args[]) {
    try {
        return platformator_detail::withUtf8Arguments(argc, args, [](int count, char* argv[]) {
            platformator_benchmark::runBenchmark(
                platformator_benchmark::parseBenchmarkRunnerOptions(count, argv));
            return 0;
        });
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "%s\n", exception.what());
        platformator_benchmark::printUsage(stderr);
        return 1;
    }
}
