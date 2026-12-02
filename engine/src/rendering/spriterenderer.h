#pragma once

#include <SDL3/SDL_render.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "rendering/spriterendergeometry.h"

class Camera;
class Sprite;

namespace platformator_detail
{
class SpriteRenderer
{
  public:
    void initialize();
    void shutdown() noexcept;
    void add(Sprite *sprite);
    void remove(Sprite *sprite);
    void orderChanged(const Sprite &sprite) noexcept;
    void clear() noexcept;

    void publishCapacityObservation() const noexcept;
    void render(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera, const SpriteRenderView &view);

  private:
    struct SpriteDrawEntry
    {
        size_t rank = 0;
        std::int32_t zOrder = 0;
        uint64_t registrationSequence = 0;
    };

    struct SpriteDrawOrder
    {
        std::vector<uint64_t> sequenceBySlot;
        std::vector<SpriteDrawEntry> entries;
        uint64_t nextSequence = 1;
        bool orderDirty = true;

        void invalidateForPopulationChange() noexcept
        {
            entries.clear();
            orderDirty = true;
        }

        void releaseStorage() noexcept
        {
            invalidateForPopulationChange();
            std::vector<uint64_t>().swap(sequenceBySlot);
            std::vector<SpriteDrawEntry>().swap(entries);
            nextSequence = 1;
        }
    };

    std::optional<SpriteDrawOrder> spriteDrawOrder;
    std::vector<Sprite *> spriteComponents;
    std::vector<SDL_Vertex> spriteBatchVertices;
    std::vector<int> spriteBatchIndices;

    void prepareDrawOrder();
    void renderSpritesBatched(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera,
                              const SpriteRenderView &view);
    void publishOrderCapacityObservation() const noexcept;
};
} // namespace platformator_detail
