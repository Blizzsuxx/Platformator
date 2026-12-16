#pragma once

#include <SDL3/SDL.h>

#include <json.hpp>
#include <string>
#include <vector>

#include "platformator/texture.h"

struct AnimationFrame {
    TextureRegion region;
    float duration = 0.1f;

    AnimationFrame() = default;

    AnimationFrame(Texture texture, float duration)
        : region(std::move(texture)), duration(duration) {}

    AnimationFrame(Texture texture, const SDL_FRect& rect, float duration)
        : region(std::move(texture), rect), duration(duration) {}
};

namespace platformator_detail {
struct AnimationClipResource : public AssetResource {
    AnimationClipResource();
    AnimationClipResource(std::vector<AnimationFrame> frames, bool loop, std::string filePath = "");
    ~AnimationClipResource() override;

    const std::vector<AnimationFrame>& getFrames() const;
    bool getLoop() const;

    std::vector<AnimationFrame> frames;
    bool loop = true;

   protected:
    void freeFromRuntime() override;
};

void to_json(nlohmann::json& j, const AnimationClipResource& clip);
void from_json(const nlohmann::json& j, AnimationClipResource& clip);
}  // namespace platformator_detail

class AnimationClip
    : public platformator_detail::AssetHandle<platformator_detail::AnimationClipResource> {
   public:
    using AssetHandle::AssetHandle;

    // A script field stores a path. Animation files store the complete frame document.
    static AnimationClip fromDocument(const nlohmann::json& document);
    nlohmann::json toDocument() const;

    AnimationClip(std::vector<AnimationFrame> frames, bool loop, std::string path = {})
        : AssetHandle(platformator_detail::AssetPtr<ResourceType>::make(std::move(frames), loop,
                                                                        std::move(path))) {}

    const std::vector<AnimationFrame>& getFrames() const & {
        static const std::vector<AnimationFrame> empty;
        return get() ? get()->getFrames() : empty;
    }

    const std::vector<AnimationFrame>& getFrames() const && = delete;

    bool getLoop() const noexcept {
        return get() && get()->getLoop();
    }
};

namespace platformator {
using ::AnimationClip;
}

bool is_valid_animation_frame_duration(double durationSeconds) noexcept;

void to_json(nlohmann::json& j, const AnimationFrame& frame);
void from_json(const nlohmann::json& j, AnimationFrame& frame);
