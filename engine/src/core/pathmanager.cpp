#include "core/pathmanager.h"

#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <stdexcept>

#include "core/runtimeaccess.h"

namespace fs = std::filesystem;

namespace platformator_detail {
fs::path pathFromUtf8(std::string_view path) {
    return fs::path(std::u8string(path.begin(), path.end()));
}

std::string pathToUtf8(const fs::path& path) {
    const auto utf8 = path.u8string();
    return {utf8.begin(), utf8.end()};
}
}  // namespace platformator_detail

using platformator_detail::pathFromUtf8;
using platformator_detail::pathToUtf8;

std::string PathManager::normalizeSeparators(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool PathManager::isLogicalAssetPath(const fs::path& path) {
    return !path.empty() && *path.begin() == "assets";
}

bool PathManager::isPathBeneathRoot(const fs::path& root, const fs::path& path) {
    return std::mismatch(root.begin(), root.end(), path.begin(), path.end()).first == root.end();
}

PathManager::PathManager(const std::string& configuredRoot) : startupBase(fs::current_path()) {
    if (!configuredRoot.empty()) {
        root = fs::absolute(pathFromUtf8(configuredRoot));
    } else {
        const char* base = SDL_GetBasePath();
        if (!base) {
            throw std::runtime_error("Cannot determine the executable directory");
        }
        auto executable = pathFromUtf8(base);
        if (executable.filename().empty()) {
            executable = executable.parent_path();
        }
        root = fs::is_directory(executable / "assets") ? executable / "assets"
                                                       : executable.parent_path() / "assets";
    }
    root = fs::weakly_canonical(root);
    if (root != root.root_path() && root.filename().empty()) {
        root = root.parent_path();
    }
}

PathManager& PathManager::getInstance() {
    return platformator_detail::RuntimeAccess::pathManager();
}

std::string PathManager::canonicalizeAssetPath(const std::string& raw) const {
    if (raw.empty()) {
        return {};
    }
    const auto path = pathFromUtf8(normalizeSeparators(raw));
    if (path.is_absolute() || !isLogicalAssetPath(path) || path == "assets" ||
        path.filename().empty() || path.filename() == ".") {
        throw std::invalid_argument("Asset paths must use assets/...: " + raw);
    }
    for (const auto& component : path) {
        if (component == "..") {
            throw std::invalid_argument("Asset paths cannot contain '..': " + raw);
        }
    }
    fs::path candidate;
    try {
        candidate = fs::weakly_canonical(root / path.lexically_relative("assets"));
    } catch (const fs::filesystem_error& error) {
        throw std::runtime_error("Cannot resolve asset request '" + raw + "': " + error.what());
    }
    if (candidate == root || !isPathBeneathRoot(root, candidate)) {
        throw std::invalid_argument("Asset path escapes configured root: " + raw);
    }
    const auto logical =
        (fs::path("assets") / candidate.lexically_relative(root)).generic_u8string();
    return {logical.begin(), logical.end()};
}

fs::path PathManager::resolveScenePath(const std::string& raw) const {
    if (raw.empty()) {
        throw std::invalid_argument("Scene path is empty");
    }
    const auto path = pathFromUtf8(normalizeSeparators(raw));
    if (path.is_absolute()) {
        return path.lexically_normal();
    }
    if (isLogicalAssetPath(path)) {
        const auto canonical = pathFromUtf8(canonicalizeAssetPath(raw));
        return root / canonical.lexically_relative("assets");
    }
    return (startupBase / path).lexically_normal();
}

ResolvedAssetPath PathManager::resolveAssetPath(const std::string& raw) const {
    const auto canonical = canonicalizeAssetPath(raw);
    if (canonical.empty()) {
        throw std::runtime_error("Required asset not found: '" + raw + "' beneath '" +
                                 pathToUtf8(root) + "'");
    }
    const auto absolute = root / pathFromUtf8(canonical).lexically_relative("assets");
    bool regular = false;
    try {
        regular = fs::is_regular_file(absolute);
    } catch (const fs::filesystem_error& error) {
        throw std::runtime_error("Cannot inspect asset request '" + raw + "': " + error.what());
    }
    if (!regular) {
        throw std::runtime_error("Required asset not found: '" + raw + "' beneath '" +
                                 pathToUtf8(root) + "'");
    }
    return {canonical, pathToUtf8(absolute)};
}
