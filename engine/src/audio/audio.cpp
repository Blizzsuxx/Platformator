#include "platformator/audio.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "assets/assetaccess.h"
#include "audio/audiomanager.h"
#include "core/runtimeaccess.h"
#include "platformator/runtime.h"

namespace {
float sanitizeGain(float gain) {
    if (!std::isfinite(gain)) {
        throw std::invalid_argument("Audio gain must be finite");
    }
    return std::max(0.0f, gain);
}
}  // namespace

Audio::Audio(GameObject* gameObject) : Audio(gameObject, AudioClip{}, 1.0f, false, 0) {}

Audio::Audio() : Audio(nullptr) {}

Audio::Audio(GameObject* gameObject, const char* filePath, float gain, bool autoPlay, int loopCount)
    : Audio(gameObject, AudioClip{}, gain, autoPlay, loopCount) {
    if (filePath) {
        setAudio(platformator::Runtime::current().loadAudio(filePath));
    }
}

Audio::Audio(GameObject* gameObject, const AudioClip& audio, float gain, bool autoPlay,
             int loopCount)
    : Component(gameObject, ComponentType::AUDIO),
      clip(),
      gain(sanitizeGain(gain)),
      loopCount(loopCount),
      autoPlay(autoPlay) {
    if (gameObject != nullptr) {
        ensureTrack();
    }
    setAudio(audio);
}

void Audio::ensureTrack() const {
    if (track) {
        return;
    }
    auto* mixer = platformator_detail::RuntimeAccess::audioManager()->getMixer();
    if (!mixer) {
        return;
    }
    decltype(track) newTrack(MIX_CreateTrack(mixer), track.get_deleter());
    if (!newTrack) {
        throw std::runtime_error(std::string("Failed to create audio track: ") + SDL_GetError());
    }
    if (clip && !MIX_SetTrackAudio(newTrack.get(), clip.getAudio())) {
        throw std::runtime_error(std::string("Failed to bind audio track: ") + SDL_GetError());
    }
    MIX_SetTrackGain(newTrack.get(), gain);
    track = std::move(newTrack);
}

Audio::~Audio() {
    cancelPendingReplay();
}

Component* Audio::clone() const {
    auto cloned = std::make_unique<Audio>();
    cloned->setAudio(clip);
    cloned->setGain(gain);
    cloned->setLoopCount(getLoopCount());
    cloned->setAutoPlay(autoPlay);
    return cloned.release();
}

MIX_Track* Audio::getTrack() const {
    ensureTrack();
    return track.get();
}

const AudioClip& Audio::getAudioClip() const {
    return clip;
}

float Audio::getGain() const {
    return track != nullptr ? MIX_GetTrackGain(track.get()) : gain;
}

bool Audio::isPlaying() const {
    return track != nullptr && MIX_TrackPlaying(track.get());
}

bool Audio::isPaused() const {
    return track != nullptr && MIX_TrackPaused(track.get());
}

bool Audio::play() {
    cancelPendingReplay();
    if (!clip) {
        return false;
    }
    ensureTrack();
    if (track == nullptr) {
        return false;
    }
    return AudioManager::playTrackWithLoops(track.get(), loopCount);
}

bool Audio::play(AudioClip audio) {
    setAudio(std::move(audio));
    return play();
}

bool Audio::replay(AudioClip audio, Sint64 fadeOutFrames) {
    cancelPendingReplay();
    if (track && fadeOutFrames > 0 && MIX_TrackPlaying(track.get())) {
        auto* audioManager = platformator_detail::RuntimeAccess::audioManager();
        audioManager->scheduleReplay(this);
        pendingStopClear = !audio;
        pendingReplay = std::move(audio);
        if (!MIX_StopTrack(track.get(), fadeOutFrames)) {
            cancelPendingReplay();
            return false;
        }
        return true;
    }
    if (!stop(0)) {
        return false;
    }
    setAudio(std::move(audio));
    return play();
}

bool Audio::stop(Sint64 fadeOutFrames) {
    cancelPendingReplay();
    if (track == nullptr) {
        return true;
    }

    return MIX_StopTrack(track.get(), fadeOutFrames);
}

bool Audio::pause() {
    if (track == nullptr) {
        return false;
    }

    return MIX_PauseTrack(track.get());
}

bool Audio::resume() {
    if (track == nullptr) {
        return false;
    }

    return MIX_ResumeTrack(track.get());
}

void Audio::setAudio(AudioClip audio) {
    cancelPendingReplay();
    if (clip == audio) {
        return;
    }
    if (audio && !track && !platformator_detail::RuntimeAccess::audioManager()->getMixer()) {
        throw std::logic_error("Audio assets require an enabled audio backend");
    }
    if (track && !MIX_SetTrackAudio(track.get(), audio.getAudio())) {
        throw std::runtime_error(std::string("Failed to bind audio track: ") + SDL_GetError());
    }
    clip = std::move(audio);
}

void Audio::cancelPendingReplay() {
    if (!pendingReplay && !pendingStopClear) {
        return;
    }

    platformator_detail::RuntimeAccess::audioManager()->cancelReplay(this);
    pendingReplay.clear();
    pendingStopClear = false;
}

void Audio::finishPendingReplay() {
    auto pending = std::move(pendingReplay);
    const bool clearAfterStop = pendingStopClear;
    pendingStopClear = false;
    if (pending) {
        play(std::move(pending));
    } else if (clearAfterStop) {
        setAudio(std::move(pending));
    }
}

void Audio::setGain(float gain) {
    this->gain = sanitizeGain(gain);
    if (track != nullptr) {
        MIX_SetTrackGain(track.get(), this->gain);
    }
}

void Audio::setLoopCount(int loopCount) {
    this->loopCount = loopCount;
}

int Audio::getLoopCount() const {
    return loopCount;
}

const std::string& Audio::getFilePath() const {
    return platformator_detail::AssetAccess::filePath(clip);
}

bool Audio::getAutoPlay() const {
    return autoPlay;
}

bool Audio::playAndForget(const AudioClip& audio) {
    if (loopCount < 0) {
        throw std::invalid_argument("Transient audio loop count must be nonnegative");
    }
    if (!audio) {
        return false;
    }

    return platformator_detail::RuntimeAccess::audioManager()->playAndForget(audio, gain,
                                                                             loopCount);
}

bool Audio::playAndForget() {
    return playAndForget(clip);
}
