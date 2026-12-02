#include "platformator/animator.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>

#include "platformator/sprite.h"
#include "platformator/texturewrapper.h"

Animator::Animator(GameObject *gameObject)
    : Component(gameObject, ComponentType::ANIMATOR), currentAnimationClip(), currentFrameIndex(0),
      accumulatedTime(0.0), playbackSpeed(1.0f), playing(false), gameManagerIndex(SIZE_MAX), onClipEndCallbacks()
{
}

Animator::Animator() : Animator(nullptr)
{
}

Animator::~Animator() = default;

Component *Animator::clone() const
{
    auto cloned = std::make_unique<Animator>();
    if (currentAnimationClip)
        cloned->setCurrentClip(currentAnimationClip.get());
    cloned->setCurrentFrameIndex(currentFrameIndex);
    cloned->setPlaybackSpeed(playbackSpeed);
    cloned->finished = finished;
    if (playing && currentAnimationClip)
        cloned->resume();
    return cloned.release();
}

size_t Animator::getCurrentFrameIndex() const
{
    return currentFrameIndex;
}

float Animator::getPlaybackSpeed() const
{
    return playbackSpeed;
}

bool Animator::getIsPlaying() const
{
    return playing;
}

bool Animator::getIsPaused() const
{
    return !playing;
}

bool Animator::play(const AnimationClip *animationClip)
{
    if (animationClip == nullptr || animationClip->getFrames().empty())
    {
        return false;
    }

    if (currentAnimationClip.get() == animationClip)
    {
        if (playing)
        {
            return true;
        }

        if (!animationClip->getLoop() && finished)
        {
            currentFrameIndex = 0;
            accumulatedTime = 0.0;
            finished = false;
            applyCurrentFrame();
        }
        playing = true;
        return true;
    }

    setCurrentClip(animationClip);
    playing = true;
    finished = false;
    return true;
}

void Animator::stop()
{
    currentFrameIndex = 0;
    accumulatedTime = 0.0;
    playing = false;
    finished = false;
    applyCurrentFrame();
}

void Animator::pause()
{
    playing = false;
}

void Animator::resume()
{
    const AnimationClip *clip = getCurrentClip();
    if (clip == nullptr || clip->getFrames().empty())
    {
        playing = false;
        return;
    }
    if (!clip->getLoop() && finished)
    {
        currentFrameIndex = 0;
        accumulatedTime = 0.0;
        finished = false;
        applyCurrentFrame();
    }
    playing = true;
}

void Animator::setPlaybackSpeed(float playbackSpeed)
{
    if (!std::isfinite(playbackSpeed))
        throw std::invalid_argument("Animation playback speed must be finite");
    this->playbackSpeed = std::max(0.0f, playbackSpeed);
}

void Animator::update(double timeDelta)
{
    if (!std::isfinite(timeDelta))
        throw std::invalid_argument("Animation timeDelta must be finite");
    if (timeDelta <= 0.0)
        return;

    const AnimationClip *clip = getCurrentClip();
    if (!playing || !getIsCallbackEligible() || clip == nullptr || clip->getFrames().empty() || playbackSpeed <= 0.0f)
    {
        return;
    }

    const double elapsed = accumulatedTime + timeDelta * static_cast<double>(playbackSpeed);
    if (!std::isfinite(elapsed))
        throw std::overflow_error("Animation elapsed time must be finite");
    accumulatedTime = elapsed;

    // Keep representable backlog for the next update while bounding callbacks in a single update.
    constexpr size_t maxFrameTransitions = 1024;
    for (size_t transitions = 0; transitions < maxFrameTransitions && playing && getIsCallbackEligible(); ++transitions)
    {
        assert(!isRetired() && getGameObject()->getActive());
        const double frameDuration = getCurrentFrameDuration();
        if (frameDuration <= 0.0 || accumulatedTime < frameDuration)
        {
            break;
        }

        const double remaining = accumulatedTime - frameDuration;
        if (remaining == accumulatedTime)
        {
            accumulatedTime = 0.0;
            throw std::overflow_error("Animation elapsed time cannot advance by one frame");
        }
        accumulatedTime = remaining;
        advanceFrame();
    }
}

void Animator::applyCurrentFrame() const
{
    const AnimationClip *clip = getCurrentClip();
    if (clip == nullptr || clip->getFrames().empty() || currentFrameIndex >= clip->getFrames().size())
    {
        return;
    }

    GameObject *gameObject = getGameObject();
    if (gameObject == nullptr)
    {
        return;
    }

    Sprite *sprite = gameObject->getComponent<Sprite>();
    if (sprite == nullptr)
    {
        return;
    }

    const AnimationFrame &frame = clip->getFrames()[currentFrameIndex];
    sprite->setTextureRegion(frame.region);
}

const AnimationClip *Animator::getCurrentClip() const
{
    return currentAnimationClip.get();
}

double Animator::getCurrentFrameDuration() const
{
    const AnimationClip *clip = getCurrentClip();
    if (clip == nullptr || clip->getFrames().empty() || currentFrameIndex >= clip->getFrames().size())
    {
        return 0.0;
    }

    const AnimationFrame &frame = clip->getFrames()[currentFrameIndex];
    return is_valid_animation_frame_duration(frame.duration) ? static_cast<double>(frame.duration) : 0.0;
}

void Animator::advanceFrame()
{
    const AnimationClip *clip = getCurrentClip();
    if (clip == nullptr || clip->getFrames().empty())
    {
        return;
    }

    if (currentFrameIndex + 1 < clip->getFrames().size())
    {
        currentFrameIndex++;
        applyCurrentFrame();

        return;
    }
    else if (clip->getLoop())
    {
        currentFrameIndex = 0;
        applyCurrentFrame();
    }
    else
    {
        accumulatedTime = 0.0;
        playing = false;
        finished = true;
    }
    const auto callbackCount = onClipEndCallbacks.size();
    for (size_t i = 0; i < callbackCount && getIsCallbackEligible(); ++i)
    {
        assert(!isRetired() && getGameObject()->getActive());
        onClipEndCallbacks[i]();
    }
}

size_t Animator::getGameManagerIndex() const
{
    return gameManagerIndex;
}

void Animator::setGameManagerIndex(size_t index)
{
    gameManagerIndex = index;
}

void Animator::setCurrentClip(const AnimationClip *clip)
{
    if (currentAnimationClip.get() == clip)
    {
        if (clip == nullptr || clip->getFrames().empty())
        {
            playing = false;
        }
        return;
    }

    currentAnimationClip = Asset::retain(const_cast<AnimationClip *>(clip));
    currentFrameIndex = 0;
    accumulatedTime = 0.0;
    finished = false;
    if (clip != nullptr && !clip->getFrames().empty())
    {
        applyCurrentFrame();
    }
    else
    {
        playing = false;
    }
}

void Animator::setGameObject(GameObject *gameObject)
{
    Component::setGameObject(gameObject);

    if (gameObject != nullptr && currentAnimationClip != nullptr)
    {
        applyCurrentFrame();
    }
}

void Animator::setCurrentFrameIndex(size_t frameIndex)
{
    const AnimationClip *clip = getCurrentClip();
    if (clip == nullptr || clip->getFrames().empty())
    {
        currentFrameIndex = 0;
    }
    else
    {
        currentFrameIndex = std::min(frameIndex, clip->getFrames().size() - 1);
    }
    accumulatedTime = 0.0;
    finished = false;
    applyCurrentFrame();
}

void Animator::addOnClipEndCallback(const std::function<void()> &callback)
{
    if (!callback)
    {
        return;
    }
    onClipEndCallbacks.push_back(callback);
}
