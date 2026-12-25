#pragma once

#include <chrono>
#include <filesystem>
#include <string>

namespace test_support {
struct ScopedTempDir {
    std::filesystem::path path;

    ScopedTempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto root = std::filesystem::temp_directory_path();
        for (size_t index = 0;; ++index) {
            path =
                root / ("platformator-test-" + std::to_string(stamp) + "-" + std::to_string(index));
            if (std::filesystem::create_directory(path)) {
                break;
            }
        }
        std::filesystem::create_directory(path / "assets");
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

}  // namespace test_support
