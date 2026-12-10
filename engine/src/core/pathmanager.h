#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace platformator_detail {
std::filesystem::path pathFromUtf8(std::string_view path);
std::string pathToUtf8(const std::filesystem::path& path);
}  // namespace platformator_detail

struct ResolvedAssetPath {
    std::string canonicalPath;
    std::string absolutePath;
};

class PathManager {
   public:
    explicit PathManager(const std::string& root);
    static PathManager& getInstance();

    const std::filesystem::path& getRoot() const {
        return root;
    }

    std::filesystem::path resolveScenePath(const std::string& path) const;

    std::string canonicalizeAssetPath(const std::string& rawPath) const;
    ResolvedAssetPath resolveAssetPath(const std::string& rawPath) const;

   private:
    static std::string normalizeSeparators(std::string path);
    static bool isLogicalAssetPath(const std::filesystem::path& path);
    static bool isPathBeneathRoot(const std::filesystem::path& root,
                                  const std::filesystem::path& path);

    std::filesystem::path root, startupBase;
};
