#pragma once

#include <cassert>
#include <json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "platformator/animationclip.h"
#include "platformator/audiowrapper.h"
#include "platformator/baseobject.h"
#include "platformator/referenceresolver.h"
#include "platformator/runtime.h"
#include "platformator/template.h"
#include "platformator/texturewrapper.h"

template <typename T>
class AssetReference {
    static_assert(std::is_base_of_v<Asset, T>,
                  "AssetReference can only store Asset-derived types.");

   public:
    AssetReference() = default;

    AssetReference(const AssetReference& other)
        : object(Asset::retain(other.get())),
          pendingPath(other.pendingPath),
          runtimeSerial(other.runtimeSerial) {}

    AssetReference(AssetReference&& other) noexcept
        : object(std::move(other.object)),
          pendingPath(std::exchange(other.pendingPath, {})),
          runtimeSerial(std::exchange(other.runtimeSerial, 0)) {}

    explicit AssetReference(T* object) {
        set(object);
    }

    explicit AssetReference(const std::string& filePath) : pendingPath(filePath) {}

    ~AssetReference() {
        assertLifetime();
    }

    AssetReference& operator=(const AssetReference& other) {
        if (this == &other) {
            return *this;
        }

        AssetReference copy(other);
        return *this = std::move(copy);
    }

    AssetReference& operator=(AssetReference&& other) noexcept {
        if (this == &other) {
            return *this;
        }

        assertLifetime();
        object = std::move(other.object);
        pendingPath = std::exchange(other.pendingPath, {});
        runtimeSerial = std::exchange(other.runtimeSerial, 0);
        return *this;
    }

    T* get() const {
        assertLifetime();
        return object.get();
    }

    std::optional<std::string> getFilePath() const {
        const auto path = getFilePathView();
        return path.empty() ? std::nullopt : std::optional<std::string>(path);
    }

    bool hasFilePath() const {
        return !getFilePathView().empty();
    }

    std::string_view getFilePathView() const {
        assertLifetime();
        return object ? object->getFilePath() : pendingPath;
    }

    uint64_t getRuntimeSerial() const {
        assertLifetime();
        return runtimeSerial;
    }

    void set(T* value) {
        assertLifetime();
        if (object.get() != value) {
            object = Asset::retain(value);
            runtimeSerial = value ? value->getRuntimeSerial() : 0;
        }
        pendingPath.clear();
    }

    void setFilePath(const std::string& value) {
        assertLifetime();
        // Copy before releasing the asset, which may own the supplied path.
        pendingPath = value;
        object.reset();
        runtimeSerial = 0;
    }

    void clear() {
        set(nullptr);
    }

    T* resolve() {
        return resolve(platformator::Runtime::current());
    }

    T* resolve(platformator::Runtime& runtime) {
        assertLifetime();
        if (!pendingPath.empty()) {
            set(loadFrom(runtime, pendingPath));
        }
        return object.get();
    }

    T* resolve(platformator::ReferenceResolver& resolver) {
        assertLifetime();
        if (pendingPath.empty()) {
            return object.get();
        }
        T* asset = loadFrom(resolver, pendingPath);
        if constexpr (std::is_same_v<T, Template>) {
            if (!asset && resolver.allowDeferredTemplate(pendingPath)) {
                return nullptr;
            }
        }
        if (!asset) {
            throw std::runtime_error("Required asset failed to load: " + pendingPath);
        }
        set(asset);
        return object.get();
    }

    T& operator*() const {
        return *get();
    }

    T* operator->() const {
        return get();
    }

    explicit operator bool() const {
        return get() != nullptr;
    }

   private:
    template <typename Loader>
    static T* loadFrom(Loader& loader, const std::string& assetPath) {
        if constexpr (std::is_same_v<T, TextureWrapper>) {
            return loader.loadTexture(assetPath);
        } else if constexpr (std::is_same_v<T, AudioWrapper>) {
            return loader.loadAudio(assetPath);
        } else if constexpr (std::is_same_v<T, AnimationClip>) {
            return loader.loadAnimationClip(assetPath);
        } else if constexpr (std::is_same_v<T, Template>) {
            return loader.loadTemplate(assetPath);
        } else {
            static_assert(std::is_same_v<T, void>,
                          "AssetReference does not know how to load this asset type.");
        }
    }

    void assertLifetime() const {
#ifndef NDEBUG
        if (runtimeSerial) {
            const auto* runtime = platformator::Runtime::tryGetCurrent();
            assert(runtime && runtime->getRuntimeSerial() == runtimeSerial &&
                   "Asset references must not outlive their runtime");
        }
#endif
    }

    Asset::Reference<T> object;
    // Only unresolved references own a path. A bound asset supplies its canonical path.
    std::string pendingPath;
    uint64_t runtimeSerial = 0;
};

template <typename T>
void to_json(nlohmann::json& j, const AssetReference<T>& reference) {
    const std::optional<std::string> assetPath = reference.getFilePath();
    if (assetPath.has_value()) {
        j = *assetPath;
        return;
    }

    j = nullptr;
}

template <typename T>
void from_json(const nlohmann::json& j, AssetReference<T>& reference) {
    if (j.is_null()) {
        reference.clear();
        return;
    }

    reference.setFilePath(j.get<std::string>());
}

namespace platformator {
using TextureAssetRef = AssetReference<TextureWrapper>;
using AudioAssetRef = AssetReference<AudioWrapper>;
using AnimationClipRef = AssetReference<AnimationClip>;
using TemplateAssetRef = AssetReference<Template>;

namespace detail {
inline Asset::Reference<Template> requireTemplateAsset(const AssetReference<Template>& tmpl) {
    if (Template* resolved = tmpl.get()) {
        return Asset::retain(resolved);
    }
    const auto path = tmpl.getFilePath();
    if (!path || path->empty()) {
        throw std::invalid_argument("Cannot instantiate an unset template reference");
    }
    return Asset::retain(Runtime::current().loadTemplate(*path));
}
}  // namespace detail

inline GameObject* instantiate(const AssetReference<Template>& tmpl, GameObject* parent = nullptr) {
    return detail::requireTemplateAsset(tmpl)->instantiate(parent);
}

inline GameObject* instantiate(const AssetReference<Template>& tmpl,
                               const Eigen::Vector2f& worldPosition, float worldRotation,
                               GameObject* parent = nullptr) {
    return detail::requireTemplateAsset(tmpl)->instantiate(worldPosition, worldRotation, parent);
}

inline GameObject* instantiate(const AssetReference<Template>& tmpl,
                               const Eigen::Vector2f& worldPosition, GameObject* parent = nullptr) {
    return detail::requireTemplateAsset(tmpl)->instantiate(worldPosition, parent);
}
}  // namespace platformator
