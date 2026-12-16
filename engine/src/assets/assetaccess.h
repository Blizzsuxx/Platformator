#pragma once

#include "platformator/detail/assethandle.h"

namespace platformator_detail {
// Internal access for cache integration, serialization and diagnostics.
struct AssetAccess {
    template <class T>
    static const T* get(const AssetHandle<T>& asset) noexcept {
        return asset.get();
    }

    template <class T>
    static const std::string& filePath(const AssetHandle<T>& asset) noexcept {
        return asset.filePath();
    }

    template <class T>
    static bool isExpired(const AssetHandle<T>& asset) noexcept {
        return asset.resource.isExpired();
    }

    template <class T>
    static void bind(AssetHandle<T>& asset, T* resource) {
        asset.bind(resource);
    }
};
}  // namespace platformator_detail
