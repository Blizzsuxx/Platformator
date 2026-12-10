#include "rendering/spriterenderer.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <vector>

#include "benchmark/workprobe.h"
#include "platformator/camera.h"
#include "platformator/sprite.h"
#include "rendering/spriterendergeometry.h"

namespace platformator_detail {
namespace {
class SpriteBatcher {
   public:
    SpriteBatcher(SDL_Renderer* renderer, bool isSoftwareRenderer,
                  std::vector<SDL_Vertex>& vertices, std::vector<int>& indices)
        : renderer(renderer),
          isSoftwareRenderer(isSoftwareRenderer),
          vertices(vertices),
          indices(indices) {}

    void prepareTextureState(SDL_Texture* texture, SDL_Color color) {
        if (texture != batchTexture) {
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
            promoteAlphaBlend =
                platformator_detail::shouldPromoteSpriteAlphaBlend(color, texBlendMode);
            return;
        }
        const bool promoteAlpha =
            platformator_detail::shouldPromoteSpriteAlphaBlend(color, texBlendMode);
        if (promoteAlpha != promoteAlphaBlend) {
            flush();
            promoteAlphaBlend = promoteAlpha;
        }
    }

    bool resolveUVs(const TextureWrapper* textureWrapper, const SDL_FRect* src, SDL_FlipMode flip,
                    float& u0, float& v0, float& u1, float& v1) {
        u0 = 0.0f;
        v0 = 0.0f;
        u1 = 1.0f;
        v1 = 1.0f;
        if (src != nullptr) {
            if (!std::isfinite(src->x) || !std::isfinite(src->y) || !std::isfinite(src->w) ||
                !std::isfinite(src->h) || src->w <= 0.0f || src->h <= 0.0f) {
                return false;
            }
            if (textureWrapper != sizedWrapper) {
                const float width = textureWrapper->getWidth();
                const float height = textureWrapper->getHeight();
                if (width <= 0.0f || height <= 0.0f) {
                    return false;
                }
                sizedWrapper = textureWrapper;
                texW = width;
                texH = height;
                invTexW = 1.0f / width;
                invTexH = 1.0f / height;
            }
            const SDL_FRect bounds{0, 0, texW, texH};
            SDL_FRect clipped{};
            if (!SDL_GetRectIntersectionFloat(src, &bounds, &clipped)) {
                return false;
            }
            u0 = clipped.x * invTexW;
            v0 = clipped.y * invTexH;
            u1 = (clipped.x + clipped.w) * invTexW;
            v1 = (clipped.y + clipped.h) * invTexH;
        }
        if ((flip & SDL_FLIP_HORIZONTAL) != 0) {
            std::swap(u0, u1);
        }
        if ((flip & SDL_FLIP_VERTICAL) != 0) {
            std::swap(v0, v1);
        }
        return true;
    }

    void appendQuad(const GameObject* object, const SDL_FRect& dst, SDL_Color color, float u0,
                    float v0, float u1, float v1) {
        constexpr float inv255 = 1.0f / 255.0f;
        const bool modulated = platformator_detail::isColorModulated(color);
        const SDL_FColor fcolor = modulated ? SDL_FColor{static_cast<float>(color.r) * inv255,
                                                         static_cast<float>(color.g) * inv255,
                                                         static_cast<float>(color.b) * inv255,
                                                         static_cast<float>(color.a) * inv255}
                                            : SDL_FColor{texR, texG, texB, texA};

        float x0, y0, x1, y1, x2, y2, x3, y3;
        if (object->getRotation() == 0.0f) {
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
        } else {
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

    void flush() {
        if (vertices.empty() || batchTexture == nullptr) {
            return;
        }

        const size_t vertexCount = vertices.size();
        const size_t quadCount = vertexCount / 4;
        const size_t requiredIndices = quadCount * 6;
        if (indices.size() < requiredIndices) {
            const size_t startQuad = indices.size() / 6;
            indices.resize(requiredIndices);
            for (size_t q = startQuad; q < quadCount; ++q) {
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

        if (promoteAlphaBlend) {
            SDL_SetTextureBlendMode(batchTexture, SDL_BLENDMODE_BLEND);
        }

        SDL_RenderGeometryRaw(
            renderer, batchTexture, &vertices[0].position.x, static_cast<int>(sizeof(SDL_Vertex)),
            &vertices[0].color, static_cast<int>(sizeof(SDL_Vertex)), &vertices[0].tex_coord.x,
            static_cast<int>(sizeof(SDL_Vertex)), static_cast<int>(vertexCount), indices.data(),
            static_cast<int>(requiredIndices), static_cast<int>(sizeof(int)));

        if (isSoftwareRenderer) {
            // SDL3's software RenderGeometryRaw fast path mutates texture color/alpha mod
            // internally.
            SDL_SetTextureColorModFloat(batchTexture, texR, texG, texB);
            SDL_SetTextureAlphaModFloat(batchTexture, texA);
        }
        if (promoteAlphaBlend) {
            SDL_SetTextureBlendMode(batchTexture, texBlendMode);
        }

        vertices.clear();
    }

   private:
    SDL_Renderer* renderer;
    bool isSoftwareRenderer;
    std::vector<SDL_Vertex>& vertices;
    std::vector<int>& indices;

    SDL_Texture* batchTexture = nullptr;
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
    const TextureWrapper* sizedWrapper = nullptr;
};
}  // namespace

// ============================================================================
// Lifecycle & Rendering
// ============================================================================

void SpriteRenderer::initialize() {
    assert(spriteComponents.empty());
    spriteDrawOrder.emplace(SpriteDrawOrder{});
    publishCapacityObservation();
}

void SpriteRenderer::shutdown() noexcept {
    clear();
    spriteDrawOrder.reset();
    publishCapacityObservation();
}

void SpriteRenderer::render(SDL_Renderer* renderer, bool isSoftwareRenderer, Camera& camera,
                            const SpriteRenderView& view) {
    prepareDrawOrder();
    // Build a selection only after an unchanged frame, so moving views keep a single render pass.
    const bool stableView = view.cullingEligible && !visibilityDirty && view == previousView;
    const bool reuseVisibility = stableView && visibleSelectionValid;
    if (!reuseVisibility) {
        visibleSprites.clear();
    }
    visibleSelectionValid = false;
    visibilityDirty = false;
    renderSpritesBatched(renderer, isSoftwareRenderer, camera, view, reuseVisibility,
                         stableView && !reuseVisibility);
    previousView = view;
    visibleSelectionValid = stableView && !visibilityDirty;
}

// ============================================================================
// Draw Ordering
// ============================================================================

void SpriteRenderer::prepareDrawOrder() {
    if (!spriteDrawOrder) {
        return;
    }

    auto& order = *spriteDrawOrder;
    if (!order.orderDirty) {
        return;
    }

    PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderPreparations, 1);
    order.entries.clear();
    const size_t population = spriteComponents.size();
    bool sorted = true;
    for (size_t rank = 0; rank < population; ++rank) {
        Sprite* sprite = spriteComponents[rank];
        const SpriteDrawEntry entry{sprite, sprite->getZOrder(), order.sequenceBySlot[rank]};
        if (sorted && !order.entries.empty() && entry < order.entries.back()) {
            sorted = false;
        }
        order.entries.push_back(entry);
    }
    PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderEntries, order.entries.size());

    if (!sorted && order.entries.size() > 1) {
        PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderSorts, 1);
        std::sort(order.entries.begin(), order.entries.end(),
                  [](const SpriteDrawEntry& left, const SpriteDrawEntry& right) noexcept {
                      PLATFORMATOR_RENDER_CULLING_ADD(spriteOrderComparisons, 1);
                      return left < right;
                  });
    }

    order.orderDirty = false;
}

void SpriteRenderer::publishCapacityObservation() const noexcept {
#if PLATFORMATOR_ENABLE_WORK_PROBES
    if (spriteDrawOrder) {
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedRecords,
                                        spriteDrawOrder->sequenceBySlot.size());
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedEntryCapacity,
                                        spriteDrawOrder->entries.capacity());
        const size_t bytes = spriteDrawOrder->sequenceBySlot.capacity() * sizeof(uint64_t) +
                             spriteDrawOrder->entries.capacity() * sizeof(SpriteDrawEntry);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedBytes, bytes);
    } else {
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedRecords, 0);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedEntryCapacity, 0);
        PLATFORMATOR_RENDER_CULLING_SET(spriteOrderOwnedBytes, 0);
    }
#endif
}

// ============================================================================
// Sprite Registration & Change Notifications
// ============================================================================

void SpriteRenderer::add(Sprite* spriteComponent) {
    if (spriteComponent == nullptr || spriteComponent->getIsRegisteredInWindow() ||
        spriteComponent->getGameObject() == nullptr ||
        !spriteComponent->getGameObject()->getActive()) {
        return;
    }

    const size_t newIndex = spriteComponents.size();
    spriteComponents.push_back(spriteComponent);
    if (spriteDrawOrder) {
        auto& order = *spriteDrawOrder;
        const size_t capacity = spriteComponents.capacity();
        if (order.sequenceBySlot.capacity() < capacity) {
            order.sequenceBySlot.reserve(capacity);
        }
        if (order.entries.capacity() < capacity) {
            order.entries.reserve(capacity);
        }
        if (visibleSprites.capacity() < capacity) {
            visibleSprites.reserve(capacity);
        }

        const uint64_t seq = order.nextSequence++;
        order.sequenceBySlot.push_back(seq);
        const std::int32_t zOrder = spriteComponent->getZOrder();
        if (!order.orderDirty && (order.entries.empty() || zOrder >= order.entries.back().zOrder)) {
            order.entries.push_back({spriteComponent, zOrder, seq});
        } else {
            order.invalidateForPopulationChange();
        }
    }
    invalidateVisibility();
    spriteComponent->windowIndex = static_cast<uint32_t>(newIndex);
    publishCapacityObservation();
}

void SpriteRenderer::remove(Sprite* spriteComponent) {
    if (spriteComponent == nullptr || !spriteComponent->getIsRegisteredInWindow()) {
        return;
    }

    const size_t removeIndex = spriteComponent->windowIndex;
    assert(removeIndex < spriteComponents.size() &&
           spriteComponents[removeIndex] == spriteComponent);
    const size_t lastIndex = spriteComponents.size() - 1;

    if (spriteDrawOrder) {
        auto& order = *spriteDrawOrder;
        if (!order.orderDirty) {
            const SpriteDrawEntry removed{spriteComponent, spriteComponent->getZOrder(),
                                          order.sequenceBySlot[removeIndex]};
            const auto entry = std::lower_bound(order.entries.begin(), order.entries.end(), removed);
            if (entry != order.entries.end() && entry->sprite == spriteComponent) {
                order.entries.erase(entry);
            } else {
                order.invalidateForPopulationChange();
            }
        } else {
            order.invalidateForPopulationChange();
        }
    }

    if (removeIndex != lastIndex) {
        Sprite* movedSprite = spriteComponents[lastIndex];
        spriteComponents[removeIndex] = movedSprite;
        movedSprite->windowIndex = static_cast<uint32_t>(removeIndex);
        if (spriteDrawOrder) {
            spriteDrawOrder->sequenceBySlot[removeIndex] =
                spriteDrawOrder->sequenceBySlot[lastIndex];
        }
    }

    if (spriteDrawOrder) {
        spriteDrawOrder->sequenceBySlot.pop_back();
    }

    spriteComponents.pop_back();
    spriteComponent->windowIndex = Sprite::INVALID_WINDOW_INDEX;
    invalidateVisibility();
    publishCapacityObservation();
}

void SpriteRenderer::orderChanged() noexcept {
    if (spriteDrawOrder) {
        spriteDrawOrder->orderDirty = true;
    }
    invalidateVisibility();
}

// ============================================================================
// Batched Sprite Submission & Storage Lifecycle
// ============================================================================

void SpriteRenderer::renderSpritesBatched(SDL_Renderer* renderer, bool isSoftwareRenderer,
                                          Camera& camera, const SpriteRenderView& view,
                                          bool reuseVisibility, bool recordVisibility) {
    if (!spriteDrawOrder || spriteDrawOrder->entries.empty()) {
        return;
    }

    const size_t population =
        reuseVisibility ? visibleSprites.size() : spriteDrawOrder->entries.size();
    if (population == 0) {
        return;
    }

    spriteBatchVertices.clear();
    if (const size_t expectedVertices = population * 4;
        spriteBatchVertices.capacity() < expectedVertices) {
        spriteBatchVertices.reserve(expectedVertices);
    }

    SpriteBatcher batcher(renderer, isSoftwareRenderer, spriteBatchVertices, spriteBatchIndices);

    const auto submit = [&](Sprite* sprite, bool checkVisibility) {
        const GameObject* object = sprite->getGameObject();
        assert(object->getActive());

        const TextureWrapper* textureWrapper = sprite->getTextureWrapper();
        SDL_Texture* texture = textureWrapper ? textureWrapper->getTexture() : nullptr;
        if (texture == nullptr) {
            PLATFORMATOR_RENDER_SUBMISSION(sprite);
            return true;
        }

        const SDL_FRect dst =
            camera.prepareSpriteDestination(sprite, view, Camera::PositionSource::Synchronized);
        const float rotation = object->getRotation();
        const float sinRot = object->getSinRotation();
        const float cosRot = object->getCosRotation();
        const bool safeToSubmit = platformator_detail::isSafeSpriteRenderDestination(dst) &&
                                  std::isfinite(rotation);
        if (checkVisibility) {
            PLATFORMATOR_RENDER_VISIBILITY_CHECK();
            if (!platformator_detail::isSpriteVisible(dst, rotation != 0.0f, sinRot, cosRot, view,
                                                       safeToSubmit)) {
                return false;
            }
        }

        PLATFORMATOR_RENDER_SUBMISSION(sprite);

        if (!safeToSubmit) {
            return true;
        }

        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
        if (!batcher.resolveUVs(textureWrapper, sprite->getSourceRect(), sprite->getFlip(), u0, v0,
                                u1, v1)) {
            return true;
        }

        const SDL_Color color = sprite->getColor();
        batcher.prepareTextureState(texture, color);
        batcher.appendQuad(object, dst, color, u0, v0, u1, v1);
        return true;
    };

    if (reuseVisibility) {
        for (Sprite* sprite : visibleSprites) {
            submit(sprite, false);
        }
    } else {
        for (const auto& entry : spriteDrawOrder->entries) {
            if (submit(entry.sprite, view.cullingEligible) && recordVisibility) {
                visibleSprites.push_back(entry.sprite);
            }
        }
    }

    batcher.flush();
}

void SpriteRenderer::clear() noexcept {
    for (Sprite* sprite : spriteComponents) {
        sprite->windowIndex = Sprite::INVALID_WINDOW_INDEX;
    }
    spriteComponents.clear();
    invalidateVisibility();
    visibleSelectionValid = false;

    std::vector<Sprite*>().swap(visibleSprites);
    std::vector<SDL_Vertex>().swap(spriteBatchVertices);
    std::vector<int>().swap(spriteBatchIndices);
    if (spriteDrawOrder) {
        spriteDrawOrder->releaseStorage();
    }
    publishCapacityObservation();
}

}  // namespace platformator_detail
