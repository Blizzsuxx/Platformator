#pragma once

#include <filesystem>
#include <string>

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
