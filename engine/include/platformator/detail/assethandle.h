#pragma once

#include <json.hpp>
#include <optional>
#include <string_view>
#include <type_traits>

#include "platformator/detail/assetptr.h"
#include "platformator/referenceresolver.h"

class Texture;
class AudioClip;
class AnimationClip;
class Template;

namespace platformator {
class Runtime;
}

namespace platformator_detail {
template <class T>
class AssetHandle {
    friend class ::Texture;
    friend class ::AudioClip;
    friend class ::AnimationClip;
    friend class ::Template;
    friend class platformator::Runtime;
    friend struct AssetAccess;

    AssetPtr<T> resource;
    std::string pendingPath;

    explicit AssetHandle(T* value) : resource(value) {}
    explicit AssetHandle(AssetPtr<T> value) : resource(std::move(value)) {}

    T* get() noexcept {
        return resource.get();
    }

    const T* get() const noexcept {
        return resource.get();
    }

    const std::string& filePath() const noexcept {
        return get() ? get()->getFilePath() : pendingPath;
    }

    void bind(T* value) {
        resource = AssetPtr<T>(value);
        pendingPath.clear();
    }

   public:
    using ResourceType = T;
    AssetHandle() = default;

    // Paths are resolved after deserialization, when the scene or template resolver is known.
    explicit AssetHandle(std::string path) : pendingPath(std::move(path)) {}

    explicit operator bool() const noexcept {
        return get() != nullptr;
    }

    bool operator==(const AssetHandle& other) const noexcept {
        return get() == other.get() && pendingPath == other.pendingPath;
    }

    std::string_view getFilePathView() const & noexcept {
        return filePath();
    }

    std::string_view getFilePathView() const && = delete;

    std::optional<std::string> getFilePath() const {
        const auto path = getFilePathView();
        return path.empty() ? std::nullopt : std::optional<std::string>(path);
    }

    bool hasFilePath() const noexcept {
        return !getFilePathView().empty();
    }

    uint64_t getRuntimeSerial() const noexcept {
        return get() ? get()->getRuntimeSerial() : 0;
    }

    void setFilePath(std::string path) {
        pendingPath = std::move(path);
        resource.reset();
    }

    void clear() noexcept {
        pendingPath.clear();
        resource.reset();
    }

    // Returns false for empty, expired or deferred assets. Required load failures throw.
    bool resolve();
    bool resolve(platformator::Runtime& runtime);

    bool resolve(platformator::ReferenceResolver& resolver) {
        if (pendingPath.empty()) {
            return get() != nullptr;
        }
        T* asset;
        if constexpr (std::is_same_v<T, TextureResource>) {
            asset = resolver.loadTexture(pendingPath);
        } else if constexpr (std::is_same_v<T, AudioResource>) {
            asset = resolver.loadAudio(pendingPath);
        } else if constexpr (std::is_same_v<T, AnimationClipResource>) {
            asset = resolver.loadAnimationClip(pendingPath);
        } else if constexpr (std::is_same_v<T, TemplateResource>) {
            asset = resolver.loadTemplate(pendingPath);
            if (!asset && resolver.allowDeferredTemplate(pendingPath)) {
                return false;
            }
        }
        if (!asset) {
            throw std::runtime_error("Required asset failed to load: " + pendingPath);
        }
        bind(asset);
        return true;
    }

    friend void to_json(nlohmann::json& j, const AssetHandle& value) {
        const auto path = value.getFilePathView();
        if (path.empty()) {
            j = nullptr;
        } else {
            j = path;
        }
    }

    friend void from_json(const nlohmann::json& j, AssetHandle& value) {
        if (j.is_null()) {
            value.clear();
        } else {
            value.setFilePath(j.get<std::string>());
        }
    }
};
}  // namespace platformator_detail
