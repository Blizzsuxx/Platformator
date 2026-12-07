#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace platformator_detail {
struct AssetRequestAliases {
    std::unordered_map<std::string, std::string> paths;
    std::unordered_map<std::string, std::vector<std::string>> reverse;

    const std::string* find(const std::string& request) const {
        auto it = paths.find(request);
        return it == paths.end() ? nullptr : &it->second;
    }

    void add(const std::string& request, const std::string& canonical) {
        if (paths.find(request) != paths.end()) {
            return;
        }
        paths.emplace(request, canonical);
        reverse[canonical].push_back(request);
    }

    void rebind(const std::string& request, const std::string& canonical) {
        auto existing = paths.find(request);
        if (existing == paths.end()) {
            add(request, canonical);
            return;
        }
        if (existing->second == canonical) {
            return;
        }

        const std::string previousCanonical = std::move(existing->second);
        existing->second = canonical;
        reverse[canonical].push_back(request);

        auto previous = reverse.find(previousCanonical);
        if (previous != reverse.end()) {
            std::erase(previous->second, request);
            if (previous->second.empty()) {
                reverse.erase(previous);
            }
        }
    }

    void remove(const std::string& canonical) {
        auto it = reverse.find(canonical);
        if (it == reverse.end()) {
            return;
        }
        for (const auto& request : it->second) {
            paths.erase(request);
        }
        reverse.erase(it);
    }

    void clear() {
        paths.clear();
        reverse.clear();
    }
};
}  // namespace platformator_detail
