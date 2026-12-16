#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

class GameManager;

namespace platformator_detail {
template <class T>
class AssetPtr;

class AssetResource {
    friend class ::GameManager;
    template <class T>
    friend class AssetPtr;

    // The store owns native resources and must destroy them before the backends.
    // Handles share this binding, which can safely outlive the resource.
    struct Binding {
        explicit Binding(AssetResource* asset) : asset(asset) {}

        ~Binding() {
            if (asset && asset->runtimeSerial != 0) {
                asset->freeFromRuntime();
            }
        }

        AssetResource* asset;
        std::unique_ptr<AssetResource> owned;  // Only for value-created, in-memory assets.
    };

    std::weak_ptr<Binding> binding;
    uint64_t runtimeSerial = 0;
    std::string filePath;

    std::shared_ptr<Binding> retain() {
        auto result = binding.lock();
        if (!result) {
            result = std::make_shared<Binding>(this);
            binding = result;
        }
        return result;
    }

    virtual void freeFromRuntime() = 0;

   protected:
    explicit AssetResource(std::string path = {}) : filePath(std::move(path)) {}

   public:
    AssetResource(const AssetResource&) = delete;
    AssetResource& operator=(const AssetResource&) = delete;

    virtual ~AssetResource() {
        if (auto live = binding.lock()) {
            live->asset = nullptr;
        }
    }

    uint64_t getRuntimeSerial() const noexcept {
        return runtimeSerial;
    }

    const std::string& getFilePath() const noexcept {
        return filePath;
    }

    size_t getReferenceCount() const noexcept {
        return binding.use_count();
    }

    void setFilePath(std::string path) {
        if (runtimeSerial != 0) {
            throw std::logic_error("Registered asset file paths cannot be changed");
        }
        filePath = std::move(path);
    }
};

template <class T>
class AssetPtr {
    std::shared_ptr<AssetResource::Binding> binding;

   public:
    AssetPtr() = default;

    explicit AssetPtr(T* asset) : binding(asset ? asset->retain() : nullptr) {}

    template <class... Args>
    static AssetPtr make(Args&&... args) {
        auto owned = std::make_unique<T>(std::forward<Args>(args)...);
        AssetPtr result(owned.get());
        result.binding->owned = std::move(owned);
        return result;
    }

    void reset() noexcept {
        binding.reset();
    }

    T* get() const noexcept {
        return binding ? static_cast<T*>(binding->asset) : nullptr;
    }

    bool isExpired() const noexcept {
        return binding && !binding->asset;
    }

    explicit operator bool() const noexcept {
        return get() != nullptr;
    }

    bool operator==(std::nullptr_t) const noexcept {
        return !get();
    }

    T* operator->() const noexcept {
        return get();
    }

    T& operator*() const noexcept {
        return *get();
    }
};
}  // namespace platformator_detail
