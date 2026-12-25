#pragma once

#include <SDL3/SDL_render.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "rendering/spriterendergeometry.h"

class Camera;
class Sprite;

namespace platformator_detail {
class SpriteRenderer {
   public:
    void initialize();
    void shutdown() noexcept;
    void add(Sprite* sprite);
    void remove(Sprite* sprite);
    void orderChanged() noexcept;

    void invalidateVisibility() noexcept {
        nextPass = VisibilityPass::Scan;
    }

    bool isVisibilityDirty() const noexcept {
        return nextPass == VisibilityPass::Scan;
    }

    bool hasRegisteredSprites() const noexcept {
        return !spriteComponents.empty();
    }

    void clear() noexcept;

    void publishCapacityObservation() const noexcept;
    void render(SDL_Renderer* renderer, bool isSoftwareRenderer, Camera& camera,
                const SpriteRenderView& view);

   private:
    struct SpriteDrawEntry {
        Sprite* sprite = nullptr;
        std::int32_t zOrder = 0;
        uint64_t registrationSequence = 0;

        bool operator<(const SpriteDrawEntry& other) const noexcept {
            return zOrder < other.zOrder ||
                   (zOrder == other.zOrder && registrationSequence < other.registrationSequence);
        }
    };

    struct SpriteDrawOrder {
        std::vector<uint64_t> sequenceBySlot;
        std::vector<SpriteDrawEntry> entries;
        uint64_t nextSequence = 1;
        bool orderDirty = false;

        void invalidate() noexcept {
            entries.clear();
            orderDirty = true;
        }
    };

    SpriteDrawOrder spriteDrawOrder;
    std::vector<Sprite*> spriteComponents;
    std::vector<Sprite*> visibleSprites;
    SpriteRenderView previousView;
    bool renderingEnabled = false;
    enum class VisibilityPass { Scan, Record, Reuse };
    VisibilityPass nextPass = VisibilityPass::Scan;
    std::vector<SDL_Vertex> spriteBatchVertices;
    std::vector<int> spriteBatchIndices;

    void prepareDrawOrder();
    void renderSpritesBatched(SDL_Renderer* renderer, bool isSoftwareRenderer, Camera& camera,
                              const SpriteRenderView& view, VisibilityPass pass);
};
}  // namespace platformator_detail
