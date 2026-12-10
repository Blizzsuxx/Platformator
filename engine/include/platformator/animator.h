#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <json.hpp>

#include "platformator/animationclip.h"
#include "platformator/gameobject.h"

namespace platformator {
class ReferenceResolver;
}

class Animator : public Component {
   public:
    Animator(GameObject* gameObject);
    Animator();
    ~Animator() override;
    Component* clone() const override;

    size_t getCurrentFrameIndex() const;
    float getPlaybackSpeed() const;
    bool getIsPlaying() const;
    bool getIsPaused() const;

    bool play(AnimationClip* animationClip);
    void stop();
    void pause();
    void resume();
    void setPlaybackSpeed(float playbackSpeed);

    const AnimationClip* getCurrentClip() const;
    void setCurrentClip(AnimationClip* clip);
    void setCurrentFrameIndex(size_t frameIndex);
    void addOnClipEndCallback(const std::function<void()>& callback);

   protected:
    void setGameObject(GameObject* gameObject) override;

   private:
    friend class GameObject;
    friend class GameManager;
    friend void to_json(nlohmann::json& j, const Animator& animator);
    friend void deserialize(const nlohmann::json& j, Animator& animator,
                            platformator::ReferenceResolver& resolver);

    Asset::Reference<AnimationClip> currentAnimationClip;
    size_t currentFrameIndex;
    double accumulatedTime;
    float playbackSpeed;
    bool playing;
    bool finished = false;
    size_t gameManagerIndex;
    std::deque<std::function<void()>> onClipEndCallbacks;

    void update(double timeDelta);
    double getCurrentFrameDuration() const;
    void applyCurrentFrame() const;
    void advanceFrame();
};

template <>
struct ComponentTypeFor<Animator> {
    static constexpr ComponentType value = ComponentType::ANIMATOR;
};

void to_json(nlohmann::json& j, const Animator& animator);
