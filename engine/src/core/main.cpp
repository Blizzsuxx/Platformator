#include <cstdio>
#include <exception>

#include "platformator/runner.h"
#include "utf8arguments.h"

int main(int argc, char* args[]) {
    try {
        return platformator_detail::withUtf8Arguments(argc, args, [](int count, char* argv[]) {
            return platformator::run(count, argv, "");
        });
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "Platformator: %s\n", exception.what());
        return 1;
    }
}
