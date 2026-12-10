#pragma once

#include <SDL3/SDL.h>

#include <cmath>
#include <limits>

namespace platformator_detail {
// One frame's camera/output mapping. This type contains values only; it never
// retains references to Camera, GameObject, Sprite, or SDL state.
struct SpriteRenderView {
    float cameraX = 0.0f;
    float cameraY = 0.0f;
    float scaleX = 0.0f;
    float scaleY = 0.0f;
    int outputWidth = 0;
    int outputHeight = 0;
    bool cullingEligible = false;

    bool operator==(const SpriteRenderView&) const = default;
};

inline SDL_FPoint worldToScreenPoint(float worldX, float worldY,
                                     const SpriteRenderView& view) noexcept {
    return {(worldX - view.cameraX) * view.scaleX, (worldY - view.cameraY) * view.scaleY};
}

// Shared view projection for the engine camera and the editor preview. Width
// and height already include the sprite GameObject's local scale, matching
// Sprite::getWidth/getHeight; only parent translation is reflected in worldX/Y.
inline SDL_FRect makeSpriteRenderDestination(float worldX, float worldY, float width, float height,
                                             const SpriteRenderView& view) noexcept {
    const SDL_FPoint origin =
        worldToScreenPoint(worldX - width * 0.5f, worldY - height * 0.5f, view);
    return {origin.x, origin.y, width * view.scaleX, height * view.scaleY};
}

inline bool isColorModulated(SDL_Color color) noexcept {
    return color.r != 255 || color.g != 255 || color.b != 255 || color.a != 255;
}

inline bool shouldPromoteSpriteAlphaBlend(SDL_Color color, SDL_BlendMode blendMode) noexcept {
    return color.a < 255 && blendMode == SDL_BLENDMODE_NONE;
}

inline bool isSafeSpriteRenderDestination(const SDL_FRect& destination) noexcept {
    // The SDL software backend converts coordinates to integers and uses fixed-point
    // vertices. Leave room for rotated corners and differences between vertices.
    constexpr float limit = static_cast<float>(std::numeric_limits<int>::max() / 8);
    return std::abs(destination.x) <= limit && std::abs(destination.y) <= limit &&
           destination.w > 0.0f && destination.w <= limit && destination.h > 0.0f &&
           destination.h <= limit;
}

inline bool submitSpriteRender(SDL_Renderer* renderer, SDL_Texture* texture,
                               const SDL_FRect* source, const SDL_FRect& destination,
                               float angleDegrees, SDL_FlipMode flip,
                               SDL_Color color = SDL_Color{255, 255, 255, 255}) {
    if (!isSafeSpriteRenderDestination(destination) || !std::isfinite(angleDegrees)) {
        return false;
    }

    const bool modulated = texture != nullptr && isColorModulated(color);
    Uint8 previousR = 255;
    Uint8 previousG = 255;
    Uint8 previousB = 255;
    Uint8 previousA = 255;
    SDL_BlendMode previousBlend = SDL_BLENDMODE_BLEND;
    bool restoreBlend = false;
    if (modulated) {
        SDL_GetTextureColorMod(texture, &previousR, &previousG, &previousB);
        SDL_GetTextureAlphaMod(texture, &previousA);
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, color.a);
        if (color.a < 255 && SDL_GetTextureBlendMode(texture, &previousBlend) &&
            shouldPromoteSpriteAlphaBlend(color, previousBlend)) {
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            restoreBlend = true;
        }
    }
    const bool ok = SDL_RenderTextureRotated(renderer, texture, source, &destination, angleDegrees,
                                             nullptr, flip);
    if (modulated) {
        SDL_SetTextureColorMod(texture, previousR, previousG, previousB);
        SDL_SetTextureAlphaMod(texture, previousA);
        if (restoreBlend) {
            SDL_SetTextureBlendMode(texture, previousBlend);
        }
    }
    return ok;
}

inline bool isSpriteVisible(const SDL_FRect& destination, bool rotated, float sine, float cosine,
                            const SpriteRenderView& view, bool safeToSubmit) noexcept {
    if (!view.cullingEligible || !safeToSubmit) {
        return true;
    }

    float left = destination.x;
    float top = destination.y;
    float right = left + destination.w;
    float bottom = top + destination.h;
    if (rotated) {
        const float absSin = std::abs(sine);
        const float absCos = std::abs(cosine);
        const float centerX = destination.x + destination.w * 0.5f;
        const float centerY = destination.y + destination.h * 0.5f;
        const float halfW = (destination.w * absCos + destination.h * absSin) * 0.5f;
        const float halfH = (destination.w * absSin + destination.h * absCos) * 0.5f;
        left = centerX - halfW;
        right = centerX + halfW;
        top = centerY - halfH;
        bottom = centerY + halfH;
    }

    constexpr float margin = 1.0f;
    return right >= -margin && bottom >= -margin && left <= view.outputWidth + margin &&
           top <= view.outputHeight + margin;
}

inline bool isSpriteVisible(const SDL_FRect& destination, bool rotated, float sine, float cosine,
                            const SpriteRenderView& view) noexcept {
    const bool safeToSubmit = isSafeSpriteRenderDestination(destination) &&
                              (!rotated || (std::isfinite(sine) && std::isfinite(cosine)));
    return isSpriteVisible(destination, rotated, sine, cosine, view, safeToSubmit);
}
}  // namespace platformator_detail
