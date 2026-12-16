#include "platformator/animationclip.h"

#include <cmath>
#include <utility>

#include "assets/assetstore.h"
#include "core/runtimeaccess.h"

using platformator_detail::AnimationClipResource;

AnimationClipResource::AnimationClipResource() : AssetResource(), frames(), loop(true) {}

AnimationClipResource::AnimationClipResource(std::vector<AnimationFrame> frames, bool loop,
                                             std::string filePath)
    : AssetResource(std::move(filePath)), frames(std::move(frames)), loop(loop) {}

AnimationClipResource::~AnimationClipResource() = default;

bool is_valid_animation_frame_duration(double durationSeconds) noexcept {
    return std::isfinite(durationSeconds) && durationSeconds > 0.0;
}

const std::vector<AnimationFrame>& AnimationClipResource::getFrames() const {
    return frames;
}

bool AnimationClipResource::getLoop() const {
    return loop;
}

void AnimationClipResource::freeFromRuntime() {
    platformator_detail::RuntimeAccess::assetStore().freeAnimationClip(this);
}

AnimationClip AnimationClip::fromDocument(const nlohmann::json& document) {
    AnimationClip clip({}, true);
    document.get_to(*clip.get());
    return clip;
}

nlohmann::json AnimationClip::toDocument() const {
    if (!get()) {
        throw std::logic_error("Cannot save an unbound animation clip");
    }
    return *get();
}
