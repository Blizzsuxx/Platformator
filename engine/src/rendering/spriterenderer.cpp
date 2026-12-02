#include "rendering/spriterenderer.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <vector>

#include "benchmark/workprobe.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "core/vectorcapacity.h"
#include "platformator/camera.h"
#include "platformator/sprite.h"
#include "rendering/spriterendergeometry.h"

namespace platformator_detail
{
namespace
{
template <typename Entry>
bool spriteDrawEntryLess(const Entry &left, const Entry &right) noexcept
{
    PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderComparisons, 1);
    if (left.zOrder != right.zOrder)
    {
        return left.zOrder < right.zOrder;
    }
    return left.registrationSequence < right.registrationSequence;
}

class SpriteBatcher
{
  public:
    SpriteBatcher(SDL_Renderer *renderer, bool isSoftwareRenderer, std::vector<SDL_Vertex> &vertices,
                  std::vector<int> &indices)
        : renderer(renderer), isSoftwareRenderer(isSoftwareRenderer), vertices(vertices), indices(indices)
    {
    }

    void prepareTextureState(SDL_Texture *texture, SDL_Color color)
    {
        if (texture != batchTexture)
        {
            flush();
            batchTexture = texture;
            texBlendMode = SDL_BLENDMODE_BLEND;
            SDL_GetTextureBlendMode(batchTexture, &texBlendMode);
            texR = 1.0f;
            texG = 1.0f;
            texB = 1.0f;
            texA = 1.0f;
            SDL_GetTextureColorModFloat(batchTexture, &texR, &texG, &texB);
            SDL_GetTextureAlphaModFloat(batchTexture, &texA);
            promoteAlphaBlend = platformator_detail::shouldPromoteSpriteAlphaBlend(color, texBlendMode);
            texSizeValid = false;
            return;
        }
        const bool promoteAlpha = platformator_detail::shouldPromoteSpriteAlphaBlend(color, texBlendMode);
        if (promoteAlpha != promoteAlphaBlend)
        {
            flush();
            promoteAlphaBlend = promoteAlpha;
        }
    }

    bool resolveUVs(SDL_Texture *texture, const SDL_FRect *src, SDL_FlipMode flip, float &u0, float &v0, float &u1,
                    float &v1)
    {
        u0 = 0.0f;
        v0 = 0.0f;
        u1 = 1.0f;
        v1 = 1.0f;
        if (src != nullptr)
        {
            if (!std::isfinite(src->x) || !std::isfinite(src->y) || !std::isfinite(src->w) || !std::isfinite(src->h) ||
                src->w <= 0.0f || src->h <= 0.0f)
            {
                return false;
            }
            float w = 0.0f;
            float h = 0.0f;
            float invW = 0.0f;
            float invH = 0.0f;
            if (texture == batchTexture && texSizeValid)
            {
                w = texW;
                h = texH;
                invW = invTexW;
                invH = invTexH;
            }
            else
            {
                if (!SDL_GetTextureSize(texture, &w, &h) || !std::isfinite(w) || !std::isfinite(h) || w <= 0.0f ||
                    h <= 0.0f)
                {
                    return false;
                }
                invW = 1.0f / w;
                invH = 1.0f / h;
                if (texture == batchTexture)
                {
                    texW = w;
                    texH = h;
                    invTexW = invW;
                    invTexH = invH;
                    texSizeValid = true;
                }
            }
            const SDL_FRect bounds{0, 0, w, h};
            SDL_FRect clipped{};
            if (!SDL_GetRectIntersectionFloat(src, &bounds, &clipped))
            {
                return false;
            }
            u0 = clipped.x * invW;
            v0 = clipped.y * invH;
            u1 = (clipped.x + clipped.w) * invW;
            v1 = (clipped.y + clipped.h) * invH;
        }
        if ((flip & SDL_FLIP_HORIZONTAL) != 0)
        {
            std::swap(u0, u1);
        }
        if ((flip & SDL_FLIP_VERTICAL) != 0)
        {
            std::swap(v0, v1);
        }
        return true;
    }

    void appendQuad(const GameObject *object, const SDL_FRect &dst, SDL_Color color, float u0, float v0, float u1,
                    float v1)
    {
        constexpr float inv255 = 1.0f / 255.0f;
        const bool modulated = platformator_detail::isColorModulated(color);
        const SDL_FColor fcolor =
            modulated ? SDL_FColor{static_cast<float>(color.r) * inv255, static_cast<float>(color.g) * inv255,
                                   static_cast<float>(color.b) * inv255, static_cast<float>(color.a) * inv255}
                      : SDL_FColor{texR, texG, texB, texA};

        float x0, y0, x1, y1, x2, y2, x3, y3;
        if (object->getRotation() == 0.0f)
        {
            const float right = dst.x + dst.w;
            const float bottom = dst.y + dst.h;
            x0 = dst.x;
            y0 = dst.y;
            x1 = right;
            y1 = dst.y;
            x2 = right;
            y2 = bottom;
            x3 = dst.x;
            y3 = bottom;
        }
        else
        {
            const float hx = dst.w * 0.5f;
            const float hy = dst.h * 0.5f;
            const float cx = dst.x + hx;
            const float cy = dst.y + hy;
            const float c = object->getCosRotation();
            const float s = object->getSinRotation();
            const float hc = hx * c;
            const float hs = hx * s;
            const float vc = hy * c;
            const float vs = hy * s;
            x0 = cx - hc + vs;
            y0 = cy - hs - vc;
            x1 = cx + hc + vs;
            y1 = cy + hs - vc;
            x2 = cx + hc - vs;
            y2 = cy + hs + vc;
            x3 = cx - hc - vs;
            y3 = cy - hs + vc;
        }

        vertices.push_back(SDL_Vertex{{x0, y0}, fcolor, {u0, v0}});
        vertices.push_back(SDL_Vertex{{x1, y1}, fcolor, {u1, v0}});
        vertices.push_back(SDL_Vertex{{x2, y2}, fcolor, {u1, v1}});
        vertices.push_back(SDL_Vertex{{x3, y3}, fcolor, {u0, v1}});
    }

    void flush()
    {
        if (vertices.empty() || batchTexture == nullptr)
        {
            return;
        }

        const size_t vertexCount = vertices.size();
        const size_t quadCount = vertexCount / 4;
        const size_t requiredIndices = quadCount * 6;
        if (indices.size() < requiredIndices)
        {
            const size_t startQuad = indices.size() / 6;
            indices.resize(requiredIndices);
            for (size_t q = startQuad; q < quadCount; ++q)
            {
                const int base = static_cast<int>(q * 4);
                const size_t dst = q * 6;
                indices[dst + 0] = base + 0;
                indices[dst + 1] = base + 1;
                indices[dst + 2] = base + 2;
                indices[dst + 3] = base + 0;
                indices[dst + 4] = base + 2;
                indices[dst + 5] = base + 3;
            }
        }

        if (promoteAlphaBlend)
        {
            SDL_SetTextureBlendMode(batchTexture, SDL_BLENDMODE_BLEND);
        }

        SDL_RenderGeometryRaw(renderer, batchTexture,
                              &vertices[0].position.x, static_cast<int>(sizeof(SDL_Vertex)),
                              &vertices[0].color, static_cast<int>(sizeof(SDL_Vertex)),
                              &vertices[0].tex_coord.x, static_cast<int>(sizeof(SDL_Vertex)),
                              static_cast<int>(vertexCount),
                              indices.data(), static_cast<int>(requiredIndices),
                              static_cast<int>(sizeof(int)));

        if (isSoftwareRenderer)
        {
            // SDL3's software RenderGeometryRaw fast path mutates texture color/alpha mod internally.
            SDL_SetTextureColorModFloat(batchTexture, texR, texG, texB);
            SDL_SetTextureAlphaModFloat(batchTexture, texA);
        }
        if (promoteAlphaBlend)
        {
            SDL_SetTextureBlendMode(batchTexture, texBlendMode);
        }

        vertices.clear();
    }

  private:
    SDL_Renderer *renderer;
    bool isSoftwareRenderer;
    std::vector<SDL_Vertex> &vertices;
    std::vector<int> &indices;

    SDL_Texture *batchTexture = nullptr;
    SDL_BlendMode texBlendMode = SDL_BLENDMODE_BLEND;
    float texR = 1.0f;
    float texG = 1.0f;
    float texB = 1.0f;
    float texA = 1.0f;
    bool promoteAlphaBlend = false;
    float texW = 0.0f;
    float texH = 0.0f;
    float invTexW = 0.0f;
    float invTexH = 0.0f;
    bool texSizeValid = false;
};
} // namespace

// ============================================================================
// Visible Selection Culling
// ============================================================================

void SpriteRenderer::initialize(bool enableCachedCulling)
{
    spriteDrawOrder.emplace();
    publishOrderCapacityObservation();
    if (enableCachedCulling)
    {
        renderCullingState = std::make_unique<RenderCullingState>();
        renderCullingState->publishCapacityObservation();
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingStateCreations, 1);
    }
}

void SpriteRenderer::shutdown() noexcept
{
    clear();
    renderCullingState.reset();
    spriteDrawOrder.reset();
    publishOrderCapacityObservation();
}

SpriteRenderer::RenderFallbackCounts SpriteRenderer::getObservedFallbackCounts() const noexcept
{
    return observedFallbackCounts;
}

void SpriteRenderer::publishCapacityObservation() const noexcept
{
    if (renderCullingState)
        renderCullingState->publishCapacityObservation();
    publishOrderCapacityObservation();
}

void SpriteRenderer::render(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera,
                            const SpriteRenderView &view)
{
    const bool useCachedSelection = renderCullingState && prepareVisibleSelection(camera, view);
    prepareDrawOrder(useCachedSelection);
    renderSpritesBatched(renderer, isSoftwareRenderer, camera, view, useCachedSelection);
}

Sprite *SpriteRenderer::resolveCullingRecordSprite(RenderCullingState::RecordIndex index,
                                                   const RenderCullingState::Record &record) const
{
    PLATFORMATOR_RENDER_CULLING_ADD(renderCullingHandleResolutions, 1);
    if (index < spriteComponents.size() && spriteComponents[index]->getHandle() == record.spriteHandle)
        return spriteComponents[index];
    return static_cast<Sprite *>(RuntimeAccess::gameManager().resolveHandle(record.spriteHandle, ObjectKind::Sprite));
}

Sprite *SpriteRenderer::refreshCullingRecord(Camera &camera, const SpriteRenderView &view,
                                             RenderCullingState::RecordIndex index)
{
    auto &record = renderCullingState->recordAt(index);
    Sprite *sprite = resolveCullingRecordSprite(index, record);
    if (sprite == nullptr || sprite->getTexture() == nullptr)
    {
        record.boundsValid = false;
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingBoundsRefreshes, 1);
        return sprite;
    }

    const Eigen::Vector2f &position = camera.getPublishedSpritePosition(sprite);
    PLATFORMATOR_RENDER_CULLING_ADD(renderCullingProxyCertifications, 1);
    record.boundsValid = makeCertifiedSpriteRenderProxy(position.x(), position.y(), sprite->getWidth(),
                                                        sprite->getHeight(),
                                                        sprite->getGameObject()->getRotationInDegrees(), view.scaleX,
                                                        view.scaleY, record.bounds);
    PLATFORMATOR_RENDER_CULLING_ADD(renderCullingBoundsRefreshes, 1);
    return sprite;
}

bool SpriteRenderer::isCullingRecordVisible(Camera &camera, const SpriteRenderView &view,
                                            const SpriteRenderBounds &query, RenderCullingState::RecordIndex rank,
                                            Sprite *resolvedSprite, bool hasResolvedSprite) const
{
    const auto &record = renderCullingState->recordAt(rank);
    PLATFORMATOR_RENDER_CULLING_ADD(renderCullingCandidateVisits, 1);
    if (record.boundsValid && !spriteBoundsOverlap(record.bounds, query))
        return false;

    Sprite *sprite = hasResolvedSprite ? resolvedSprite : resolveCullingRecordSprite(rank, record);
    if (sprite == nullptr)
        return true;
    if (!record.boundsValid && sprite->getTexture() == nullptr)
        return true;
    SDL_FRect destination{};
    float angleDegrees = 0.0f;
    camera.prepareSpriteGeometry(sprite, view, destination, angleDegrees);
    PLATFORMATOR_RENDER_VISIBILITY_CHECK();
    return classifySpriteForRender(destination, angleDegrees, view) != SpriteRenderClassification::Reject;
}

void SpriteRenderer::rebuildVisibleSelection(Camera &camera, const SpriteRenderView &view,
                                             const SpriteRenderBounds &query, bool projectionChanged)
{
    auto &state = *renderCullingState;
    if (projectionChanged)
    {
        for (RenderCullingState::RecordIndex rank = 0; rank < state.recordCount(); ++rank)
            refreshCullingRecord(camera, view, rank);
    }
    else
    {
        const auto queuedCount = state.dirtyCount();
        for (RenderCullingState::RecordIndex queued = 0; queued < queuedCount; ++queued)
            refreshCullingRecord(camera, view, state.dirtyAt(queued));
    }

    state.beginVisibleSelectionScratch();
    for (RenderCullingState::RecordIndex rank = 0; rank < state.recordCount(); ++rank)
    {
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingFullPopulationVisits, 1);
        if (isCullingRecordVisible(camera, view, query, rank, nullptr, false))
            state.appendVisibleSelectionScratch(rank);
    }
    state.publishVisibleSelectionScratch();
}

void SpriteRenderer::updateDirtyVisibleRecords(Camera &camera, const SpriteRenderView &view,
                                               const SpriteRenderBounds &query)
{
    auto &state = *renderCullingState;
    const auto queuedCount = state.dirtyCount();
    assert(queuedCount > 0);
    state.beginVisibleDelta();
    for (RenderCullingState::RecordIndex queued = 0; queued < queuedCount; ++queued)
    {
        const auto rank = state.dirtyAt(queued);
        Sprite *sprite = refreshCullingRecord(camera, view, rank);
        state.updateVisibleRank(rank, isCullingRecordVisible(camera, view, query, rank, sprite, true));
    }
    state.finishVisibleDelta();
}

bool SpriteRenderer::prepareVisibleSelection(Camera &camera, const SpriteRenderView &view)
{
    if (!view.cullingEligible)
    {
        ++observedFallbackCounts.mappingFallbacks;
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingMappingFallbacks, 1);
        return false;
    }

    auto &state = *renderCullingState;
    const SpriteRenderViewKey currentView = makeSpriteRenderViewKey(camera.getHandle(), view);
    if (state.selectionValid() && state.dirtyCount() == 0 && sameSpriteRenderView(state.viewKey(), currentView))
    {
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingCacheHits, 1);
        return true;
    }

    PLATFORMATOR_RENDER_CULLING_ADD(renderCullingViewQueryBuilds, 1);
    SpriteRenderBounds query;
    if (!currentView.valid || !makeCertifiedRenderViewQuery(view, query))
    {
        ++observedFallbackCounts.numericFallbacks;
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingNumericFallbacks, 1);
        return false;
    }

    const bool projectionChanged = !sameSpriteRenderProjection(state.projectionKey(), currentView.projection);
    const bool viewChanged = !sameSpriteRenderView(state.viewKey(), currentView);
    if (projectionChanged)
        PLATFORMATOR_RENDER_CULLING_ADD(renderCullingProjectionRebuilds, 1);

    if (projectionChanged || viewChanged || !state.selectionValid())
        rebuildVisibleSelection(camera, view, query, projectionChanged);
    else
        updateDirtyVisibleRecords(camera, view, query);

    state.setPreparedViewKey(currentView);
    state.clearDirtyQueue();
    return true;
}

// ============================================================================
// Draw Ordering
// ============================================================================

void SpriteRenderer::prepareDrawOrder(bool useCachedSelection)
{
    if (!spriteDrawOrder)
        return;

    auto &order = *spriteDrawOrder;
    const size_t population = spriteComponents.size();
    const auto selection = SpriteDrawOrder::Selection::forFrame(useCachedSelection ? renderCullingState.get() : nullptr,
                                                                population);
    const bool membershipChanged = order.preparedSelection != selection;

    if (!order.orderDirty && !membershipChanged)
        return;

    PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderPreparations, 1);
    order.entries.clear();
    const auto appendRank = [&](size_t rank) {
        order.entries.push_back({rank, spriteComponents[rank]->getZOrder(), order.sequenceBySlot[rank]});
    };
    if (useCachedSelection)
    {
        for (const size_t rank : renderCullingState->visibleRanks())
            appendRank(rank);
    }
    else
    {
        for (size_t rank = 0; rank < population; ++rank)
            appendRank(rank);
    }
    PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderEntries, order.entries.size());

    if (order.entries.size() > 1)
    {
        PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderSorts, 1);
        std::sort(order.entries.begin(), order.entries.end(), spriteDrawEntryLess<SpriteDrawEntry>);
    }

    order.preparedSelection = selection;
    order.orderDirty = false;
}

void SpriteRenderer::publishOrderCapacityObservation() const noexcept
{
#if PLATFORMATOR_ENABLE_WORK_PROBES
    if (spriteDrawOrder)
    {
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedRecords, spriteDrawOrder->sequenceBySlot.size());
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedEntryCapacity, spriteDrawOrder->entries.capacity());
        const size_t bytes =
            spriteDrawOrder->sequenceBySlot.capacity() * sizeof(uint64_t) +
            spriteDrawOrder->entries.capacity() * sizeof(SpriteDrawEntry);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedBytes, bytes);
    }
    else
    {
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedRecords, 0);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedEntryCapacity, 0);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedBytes, 0);
    }
#endif
}

// ============================================================================
// Sprite Registration & Change Notifications
// ============================================================================

void SpriteRenderer::add(Sprite *spriteComponent)
{
    if (spriteComponent == nullptr || spriteComponent->getIsRegisteredInWindow() ||
        !spriteComponent->getGameObject()->getActive())
    {
        return;
    }

    const size_t newIndex = spriteComponents.size();
    reserveForAppend(spriteComponents, 1);
    if (spriteDrawOrder)
    {
        const size_t capacity = spriteComponents.capacity();
        if (spriteDrawOrder->sequenceBySlot.capacity() < capacity)
            spriteDrawOrder->sequenceBySlot.reserve(capacity);
        if (spriteDrawOrder->entries.capacity() < capacity)
            spriteDrawOrder->entries.reserve(capacity);
    }

    // The culling state reserves its slot before appending. Everything after it is non-allocating.
    if (renderCullingState)
        renderCullingState->appendRecord(spriteComponent->getHandle());
    if (spriteDrawOrder)
    {
        spriteDrawOrder->sequenceBySlot.push_back(spriteDrawOrder->nextSequence++);
        spriteDrawOrder->invalidateForPopulationChange();
    }
    spriteComponents.push_back(spriteComponent);
    spriteComponent->windowIndex = newIndex;
    publishOrderCapacityObservation();
}

void SpriteRenderer::remove(Sprite *spriteComponent)
{
    if (spriteComponent == nullptr || !spriteComponent->getIsRegisteredInWindow())
    {
        return;
    }

    const size_t removeIndex = spriteComponent->getWindowIndex();
    assert(removeIndex < spriteComponents.size() && spriteComponents[removeIndex] == spriteComponent);
    const size_t lastIndex = spriteComponents.size() - 1;

    if (spriteDrawOrder)
        spriteDrawOrder->invalidateForPopulationChange();
    if (renderCullingState)
        renderCullingState->removeRecord(removeIndex);

    if (removeIndex != lastIndex)
    {
        Sprite *movedSprite = spriteComponents[lastIndex];
        spriteComponents[removeIndex] = movedSprite;
        movedSprite->windowIndex = removeIndex;
        if (spriteDrawOrder)
            spriteDrawOrder->sequenceBySlot[removeIndex] = spriteDrawOrder->sequenceBySlot[lastIndex];
    }

    if (spriteDrawOrder)
        spriteDrawOrder->sequenceBySlot.pop_back();

    spriteComponents.pop_back();
    spriteComponent->windowIndex = SIZE_MAX;
    publishOrderCapacityObservation();
}

void SpriteRenderer::geometryChanged(Sprite *spriteComponent) noexcept
{
    if (!renderCullingState || spriteComponent == nullptr || !spriteComponent->getIsRegisteredInWindow())
        return;

    renderCullingState->markDirty(spriteComponent->getWindowIndex(), spriteComponent->getHandle());
}

void SpriteRenderer::orderChanged(const Sprite &sprite) noexcept
{
    const size_t slot = sprite.windowIndex;
    if (!spriteDrawOrder)
        return;
    auto &order = *spriteDrawOrder;
    if (order.orderDirty)
        return;
    const auto *culling = renderCullingState.get();
    if (slot >= spriteComponents.size() || !order.preparedSelection.isCurrent(culling))
    {
        order.orderDirty = true;
        return;
    }
    if (!order.preparedSelection.includes(slot, culling))
        return;

    order.orderDirty = true;
}

// ============================================================================
// Batched Sprite Submission & Storage Lifecycle
// ============================================================================

void SpriteRenderer::renderSpritesBatched(SDL_Renderer *renderer, bool isSoftwareRenderer, Camera &camera,
                                           const SpriteRenderView &view, bool useCachedSelection)
{
    if (!spriteDrawOrder || spriteDrawOrder->entries.empty())
        return;

    spriteBatchVertices.clear();
    if (const size_t expectedVertices = spriteDrawOrder->entries.size() * 4;
        spriteBatchVertices.capacity() < expectedVertices)
    {
        spriteBatchVertices.reserve(expectedVertices);
    }

    SpriteBatcher batcher(renderer, isSoftwareRenderer, spriteBatchVertices, spriteBatchIndices);

    for (const auto &entry : spriteDrawOrder->entries)
    {
        Sprite *sprite = spriteComponents[entry.rank];
        const GameObject *object = sprite->getGameObject();
        assert(object->getActive());

        SDL_Texture *texture = sprite->getTexture();
        if (texture == nullptr)
        {
            PLATFORMATOR_RENDER_SUBMISSION(sprite);
            continue;
        }

        SDL_FRect dst{};
        float angleDegrees = 0.0f;
        if (useCachedSelection)
        {
            const auto &spritePos = camera.getPublishedSpritePosition(sprite);
            dst = platformator_detail::makeSpriteRenderDestination(spritePos.x(), spritePos.y(), sprite->getWidth(),
                                                                   sprite->getHeight(), view);
        }
        else
        {
            camera.prepareSpriteGeometry(sprite, view, dst, angleDegrees);
            if (view.cullingEligible)
            {
                PLATFORMATOR_RENDER_VISIBILITY_CHECK();
                if (platformator_detail::classifySpriteForRender(dst, angleDegrees, view) ==
                    platformator_detail::SpriteRenderClassification::Reject)
                    continue;
            }
        }

        PLATFORMATOR_RENDER_SUBMISSION(sprite);

        if (!platformator_detail::isSafeSpriteRenderDestination(dst) || !std::isfinite(object->getCosRotation()) ||
            !std::isfinite(object->getSinRotation()))
            continue;

        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
        if (!batcher.resolveUVs(texture, sprite->getSourceRect(), sprite->getFlip(), u0, v0, u1, v1))
            continue;

        const SDL_Color color = sprite->getColor();
        batcher.prepareTextureState(texture, color);
        batcher.appendQuad(object, dst, color, u0, v0, u1, v1);
    }

    batcher.flush();
}

void SpriteRenderer::clear() noexcept
{
    for (Sprite *sprite : spriteComponents)
    {
        sprite->windowIndex = SIZE_MAX;
    }
    spriteComponents.clear();

    std::vector<SDL_Vertex>().swap(spriteBatchVertices);
    std::vector<int>().swap(spriteBatchIndices);
    if (renderCullingState)
        renderCullingState->releaseStorage();
    if (spriteDrawOrder)
        spriteDrawOrder->releaseStorage();
    publishOrderCapacityObservation();
}

} // namespace platformator_detail
