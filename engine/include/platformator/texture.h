#pragma once

#include <SDL3/SDL_render.h>

#include <string>

#include "platformator/detail/assethandle.h"

namespace platformator_detail {
class TextureResource : public AssetResource {
   public:
    TextureResource(SDL_Texture* texture, const std::string& filePath);
    ~TextureResource() override;

    SDL_Texture* getTexture() const;

    float getWidth() const noexcept {
        return width;
    }

    float getHeight() const noexcept {
        return height;
    }

   protected:
    void freeFromRuntime() override;

   private:
    SDL_Texture* texture;
    float width = 0.0f;
    float height = 0.0f;
};
}  // namespace platformator_detail

class Texture : public platformator_detail::AssetHandle<platformator_detail::TextureResource> {
   public:
    using AssetHandle::AssetHandle;

    float getWidth() const noexcept {
        return get() ? get()->getWidth() : 0;
    }

    float getHeight() const noexcept {
        return get() ? get()->getHeight() : 0;
    }

    SDL_Texture* getTexture() const & noexcept {
        return get() ? get()->getTexture() : nullptr;
    }

    SDL_Texture* getTexture() const && = delete;
};

namespace platformator {
using ::Texture;
}

struct TextureRegion {
    Texture texture;
    SDL_FRect sourceRect{};
    bool hasSourceRect = false;

    TextureRegion() = default;

    explicit TextureRegion(Texture value) : texture(std::move(value)) {}

    TextureRegion(Texture value, const SDL_FRect& rect)
        : texture(std::move(value)), sourceRect(rect), hasSourceRect(true) {}

    void setSourceRect(const SDL_FRect& rect) noexcept {
        sourceRect = rect;
        hasSourceRect = true;
    }

    void clearSourceRect() noexcept {
        sourceRect = {};
        hasSourceRect = false;
    }
};
