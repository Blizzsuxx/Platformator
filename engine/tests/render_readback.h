#pragma once

#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace platformator_test {
inline std::optional<SDL_Point> readRendererRgba(SDL_Renderer* renderer, const SDL_Rect* rect,
                                                 std::span<std::uint8_t> pixels, int width,
                                                 int height, std::string& error) {
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface surface(SDL_RenderReadPixels(renderer, rect), SDL_DestroySurface);
    if (!surface) {
        error = std::string("SDL_RenderReadPixels failed: ") + SDL_GetError();
        return std::nullopt;
    }
    if (surface->format != SDL_PIXELFORMAT_RGBA32) {
        surface.reset(SDL_ConvertSurface(surface.get(), SDL_PIXELFORMAT_RGBA32));
        if (!surface) {
            error = std::string("SDL_ConvertSurface failed: ") + SDL_GetError();
            return std::nullopt;
        }
    }
    if (surface->w > width || surface->h > height ||
        pixels.size() != static_cast<std::size_t>(width) * height * 4) {
        error = "Renderer readback " + std::to_string(surface->w) + "x" +
                std::to_string(surface->h) + " does not fit the reserved " + std::to_string(width) +
                "x" + std::to_string(height) + " storage";
        return std::nullopt;
    }

    const bool mustLock = SDL_MUSTLOCK(surface.get());
    if (mustLock && !SDL_LockSurface(surface.get())) {
        error = std::string("SDL_LockSurface failed: ") + SDL_GetError();
        return std::nullopt;
    }
    const auto* source = static_cast<const std::uint8_t*>(surface->pixels);
    for (int row = 0; row < surface->h; ++row) {
        std::memcpy(pixels.data() + static_cast<std::size_t>(row) * width * 4,
                    source + static_cast<std::size_t>(row) * surface->pitch,
                    static_cast<std::size_t>(surface->w) * 4);
    }
    if (mustLock) {
        SDL_UnlockSurface(surface.get());
    }
    return SDL_Point{surface->w, surface->h};
}
}  // namespace platformator_test
