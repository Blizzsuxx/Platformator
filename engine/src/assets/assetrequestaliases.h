#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace platformator_detail
{
struct AssetRequestAliases
{
    std::unordered_map<std::string, std::string> paths;
    std::unordered_map<std::string, std::vector<std::string>> reverse;

    const std::string *find(const std::string &request) const
    {
        auto it = paths.find(request);
        return it == paths.end() ? nullptr : &it->second;
    }

    void add(const std::string &request, const std::string &canonical)
    {
        if (paths.find(request) != paths.end()) return;
        paths.emplace(request, canonical);
        reverse[canonical].push_back(request);
    }

    void rebind(const std::string &request, const std::string &canonical)
    {
        auto existing = paths.find(request);
        if (existing == paths.end())
        {
            add(request, canonical);
            return;
        }
        if (existing->second == canonical)
            return;

        const std::string previousCanonical = std::move(existing->second);
        existing->second = canonical;
        reverse[canonical].push_back(request);

        auto previous = reverse.find(previousCanonical);
        if (previous != reverse.end())
        {
            std::erase(previous->second, request);
            if (previous->second.empty())
                reverse.erase(previous);
        }
    }

    void remove(const std::string &canonical)
    {
        auto it = reverse.find(canonical);
        if (it == reverse.end()) return;
        for (const auto &request : it->second) paths.erase(request);
        reverse.erase(it);
        shrinkIfSparse(paths);
        shrinkIfSparse(reverse);
    }

    void clear()
    {
        paths.clear();
        reverse.clear();
        shrinkIfSparse(paths);
        shrinkIfSparse(reverse);
    }

  private:
    template <typename Map> static void shrinkIfSparse(Map &map)
    {
        // Keep small tables for normal churn; shrink geometrically after large peaks.
        if (map.bucket_count() <= 64 || map.size() >= map.bucket_count() / 4) return;
#if defined(_MSVC_STL_VERSION)
        Map compact(map.size() * 2);
        compact.merge(map);
        map.swap(compact);
#else
        if (map.empty())
        {
            Map empty;
            map.swap(empty);
            return;
        }
        map.rehash(map.size() * 2);
#endif
    }
};

enum class AssetAliasUpdate
{
    Add,
    Rebind
};

template <typename Resource>
Resource *publishAsset(std::unordered_map<std::string, std::unique_ptr<Resource>> &cache,
                       AssetRequestAliases &aliases, const std::string &request,
                       const std::string &canonical, std::unique_ptr<Resource> resource,
                       AssetAliasUpdate update = AssetAliasUpdate::Add)
{
    auto [it, inserted] = cache.emplace(canonical, std::move(resource));
    if (update == AssetAliasUpdate::Rebind)
        aliases.rebind(request, canonical);
    else
        aliases.add(request, canonical);
    return it->second.get();
}
} // namespace platformator_detail
