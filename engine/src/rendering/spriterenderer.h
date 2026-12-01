#pragma once

#include <SDL3/SDL_render.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "rendering/renderculling.h"

class Camera;
class Sprite;

namespace platformator_detail
{
class SpriteRenderer
{
  public:
    struct RenderFallbackCounts
    {
        std::size_t mappingFallbacks = 0;
        std::size_t numericFallbacks = 0;
    };

    void initialize(bool enableCachedCulling);
    void shutdown() noexcept;
    void add(Sprite *sprite);
    void remove(Sprite *sprite);
    void geometryChanged(Sprite *sprite) noexcept;
    void orderChanged(const Sprite &sprite) noexcept;
    void clear() noexcept;

    void publishCapacityObservation() const noexcept;
    void render(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera, const SpriteRenderView &view);
    RenderFallbackCounts getObservedFallbackCounts() const noexcept;

  private:
    struct SpriteDrawEntry
    {
        size_t rank = 0;
        std::int32_t zOrder = 0;
        uint64_t registrationSequence = 0;
    };

    struct SpriteDrawOrder
    {
        struct Selection
        {
            enum class Kind : std::uint8_t
            {
                Unprepared,
                AllSprites,
                VisibleSprites
            };

            Kind kind = Kind::Unprepared;
            uint64_t revision = 0;

            static Selection forFrame(const RenderCullingState *culling, size_t population) noexcept
            {
                if (!culling || culling->visibleRanks().size() == population)
                    return {Kind::AllSprites, 0};
                return {Kind::VisibleSprites, culling->visibleMembershipRevision()};
            }

            bool operator==(const Selection &) const noexcept = default;

            bool isCurrent(const RenderCullingState *culling) const noexcept
            {
                if (kind == Kind::AllSprites)
                    return true;
                return kind == Kind::VisibleSprites && culling && culling->selectionValid() &&
                       revision == culling->visibleMembershipRevision();
            }

            // Call after isCurrent() has verified the visible selection.
            bool includes(size_t slot, const RenderCullingState *culling) const noexcept
            {
                return kind == Kind::AllSprites || culling->isRankVisible(slot);
            }
        };

        std::vector<uint64_t> sequenceBySlot;
        std::vector<SpriteDrawEntry> entries;
        uint64_t nextSequence = 1;
        Selection preparedSelection;
        bool orderDirty = true;

        void invalidateForPopulationChange() noexcept
        {
            entries.clear();
            orderDirty = true;
            preparedSelection = {};
        }

        void releaseStorage() noexcept
        {
            invalidateForPopulationChange();
            std::vector<uint64_t>().swap(sequenceBySlot);
            std::vector<SpriteDrawEntry>().swap(entries);
            nextSequence = 1;
        }
    };

    RenderFallbackCounts observedFallbackCounts{};
    std::unique_ptr<RenderCullingState> renderCullingState;
    std::optional<SpriteDrawOrder> spriteDrawOrder;

    // Sprite slots also index the culling records and draw-order registration sequences when enabled.
    std::vector<Sprite *> spriteComponents;
    std::vector<SDL_Vertex> spriteBatchVertices;
    std::vector<int> spriteBatchIndices;

    Sprite *resolveCullingRecordSprite(RenderCullingState::RecordIndex index,
                                       const RenderCullingState::Record &record) const;
    Sprite *refreshCullingRecord(Camera &camera, const SpriteRenderView &view, RenderCullingState::RecordIndex index);
    bool isCullingRecordVisible(Camera &camera, const SpriteRenderView &view, const SpriteRenderBounds &query,
                                RenderCullingState::RecordIndex rank, Sprite *resolvedSprite,
                                bool hasResolvedSprite) const;
    void rebuildVisibleSelection(Camera &camera, const SpriteRenderView &view, const SpriteRenderBounds &query,
                                 bool projectionChanged);
    void updateDirtyVisibleRecords(Camera &camera, const SpriteRenderView &view, const SpriteRenderBounds &query);
    bool prepareVisibleSelection(Camera &camera, const SpriteRenderView &view);
    void prepareDrawOrder(bool useCachedSelection);
    void renderSpritesBatched(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera,
                              const SpriteRenderView &view, bool useCachedSelection);
    void publishOrderCapacityObservation() const noexcept;
};
} // namespace platformator_detail
