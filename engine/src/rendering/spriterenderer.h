#pragma once

#include <SDL3/SDL_render.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "rendering/renderculling.h"

#ifndef PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
#define PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES 0
#endif

class Camera;
class Sprite;

namespace platformator_detail
{
class SpriteRenderer
{
  public:
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    enum class BenchmarkSpriteOrderMode
    {
        DefaultRebuild,
        ForcedFullSort,
        SingleEntryRepair
    };

    struct BenchmarkOrderTiming
    {
        std::uint64_t calls = 0;
        std::uint64_t totalNs = 0;
    };
#endif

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

#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    void setBenchmarkSpriteOrderMode(BenchmarkSpriteOrderMode mode) noexcept;
    BenchmarkOrderTiming consumeBenchmarkOrderTiming() noexcept;
    BenchmarkOrderTiming consumeBenchmarkSelectionTiming() noexcept;
#endif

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
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
        BenchmarkSpriteOrderMode orderMode = BenchmarkSpriteOrderMode::DefaultRebuild;
        size_t singleEditSlot = 0;
        BenchmarkOrderTiming benchmarkTiming{};
        bool singleEditCandidateValid = false;
#endif
        bool orderDirty = true;

        void invalidateForPopulationChange() noexcept
        {
            entries.clear();
            orderDirty = true;
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
            singleEditCandidateValid = false;
#endif
            preparedSelection = {};
        }

        void releaseStorage() noexcept
        {
            invalidateForPopulationChange();
            std::vector<uint64_t>().swap(sequenceBySlot);
            std::vector<SpriteDrawEntry>().swap(entries);
            nextSequence = 1;
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
            singleEditSlot = 0;
            benchmarkTiming = {};
#endif
        }
    };

    RenderFallbackCounts observedFallbackCounts{};
    std::unique_ptr<RenderCullingState> renderCullingState;
    std::optional<SpriteDrawOrder> spriteDrawOrder;
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    BenchmarkOrderTiming benchmarkSelectionTiming{};
#endif

    // Sprite slots also index the culling records and draw-order registration sequences when enabled.
    std::vector<Sprite *> spriteComponents;
    std::vector<SDL_Vertex> spriteBatchVertices;
    std::vector<int> spriteBatchIndices;

#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    bool trySingleEntryRepair(SpriteDrawOrder &order, size_t population);
#endif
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
