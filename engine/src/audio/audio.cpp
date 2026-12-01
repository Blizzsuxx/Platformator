#include "platformator/audio.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include <SDL3/SDL_properties.h>

#include "audio/audiomanager.h"
#include "core/runtimeaccess.h"

Audio::Audio(GameObject *gameObject) : Audio(gameObject, static_cast<AudioWrapper *>(nullptr), 1.0f, false, 0)
{
}

Audio::Audio() : Audio(nullptr)
{
}

Audio::Audio(GameObject *gameObject, const char *filePath, float gain, bool autoPlay, int loopCount)
    : Audio(gameObject, static_cast<AudioWrapper *>(nullptr), gain, autoPlay, loopCount)
{
    if (filePath)
    {
        setAudio(platformator_detail::RuntimeAccess::loadAudio(filePath));
    }
}

Audio::Audio(GameObject *gameObject, AudioWrapper *audioWrapper, float gain, bool autoPlay, int loopCount)
    : Component(gameObject, ComponentType::AUDIO), audioWrapper(),
      gain(std::isfinite(gain) ? std::max(0.0f, gain) : 0.0f), loopCount(loopCount), autoPlay(autoPlay)
{
    if (!std::isfinite(gain))
        throw std::invalid_argument("Audio gain must be finite");
    if (gameObject != nullptr)
        ensureTrack();
    setAudio(audioWrapper);
}

void Audio::ensureTrack() const
{
    if (track)
        return;
    auto *mixer = platformator_detail::RuntimeAccess::audioManager()->getMixer();
    if (!mixer)
        return;
    decltype(track) newTrack(MIX_CreateTrack(mixer), track.get_deleter());
    if (!newTrack)
        throw std::runtime_error(std::string("Failed to create audio track: ") + SDL_GetError());
    if (audioWrapper && !MIX_SetTrackAudio(newTrack.get(), audioWrapper->getAudio()))
        throw std::runtime_error(std::string("Failed to bind audio track: ") + SDL_GetError());
    MIX_SetTrackGain(newTrack.get(), gain);
    track = std::move(newTrack);
}

Audio::~Audio()
{
    cancelPendingReplay();
    track.reset();
    freeAudio();
}

Component *Audio::clone() const
{
    auto cloned = std::make_unique<Audio>();
    cloned->setAudio(audioWrapper.get());
    cloned->setGain(gain);
    cloned->setLoopCount(getLoopCount());
    cloned->setAutoPlay(autoPlay);
    return cloned.release();
}

void Audio::freeAudio()
{
    if (audioWrapper)
    {
        stop();
        if (track)
        {
            MIX_SetTrackAudio(track.get(), nullptr);
        }
        audioWrapper.reset();
    }
}

MIX_Track *Audio::getTrack() const
{
    ensureTrack();
    return track.get();
}

AudioWrapper *Audio::getAudioWrapper() const
{
    return audioWrapper.get();
}

float Audio::getGain() const
{
    return track != nullptr ? MIX_GetTrackGain(track.get()) : gain;
}

bool Audio::isPlaying() const
{
    return track != nullptr && MIX_TrackPlaying(track.get());
}

bool Audio::isPaused() const
{
    return track != nullptr && MIX_TrackPaused(track.get());
}

bool Audio::play()
{
    cancelPendingReplay();
    if (audioWrapper == nullptr)
    {
        return false;
    }
    ensureTrack();
    return AudioManager::playTrackWithLoops(track.get(), loopCount);
}

bool Audio::play(AudioWrapper *audioWrapper)
{
    setAudio(audioWrapper);
    return play();
}

bool Audio::replay(AudioWrapper *audioWrapper, Sint64 fadeOutFrames)
{
    // Retain before cancellation: the argument may be the pending target's only reference.
    auto retained = AudioWrapper::retain(audioWrapper);
    cancelPendingReplay();
    if (track && fadeOutFrames > 0 && MIX_TrackPlaying(track.get()))
    {
        auto *audioManager = platformator_detail::RuntimeAccess::audioManager();
        audioManager->scheduleReplay(this);
        pendingReplay = std::move(retained);
        pendingStopClear = (audioWrapper == nullptr);
        if (!MIX_StopTrack(track.get(), fadeOutFrames))
        {
            cancelPendingReplay();
            return false;
        }
        return true;
    }
    setAudio(audioWrapper);
    if (!stop(fadeOutFrames))
    {
        return false;
    }

    return play();
}

bool Audio::stop(Sint64 fadeOutFrames)
{
    cancelPendingReplay();
    if (track == nullptr)
    {
        return true;
    }

    return MIX_StopTrack(track.get(), fadeOutFrames);
}

bool Audio::pause()
{
    if (track == nullptr)
    {
        return false;
    }

    return MIX_PauseTrack(track.get());
}

bool Audio::resume()
{
    if (track == nullptr)
    {
        return false;
    }

    return MIX_ResumeTrack(track.get());
}

void Audio::setAudio(AudioWrapper *audio)
{
    auto retained = AudioWrapper::retain(audio);
    cancelPendingReplay();
    if (audioWrapper.get() == audio)
        return;
    if (audio && !track && !platformator_detail::RuntimeAccess::audioManager()->getMixer())
        throw std::logic_error("Audio assets require an enabled audio backend");
    if (track && !MIX_SetTrackAudio(track.get(), audio ? audio->getAudio() : nullptr))
    {
        throw std::runtime_error(std::string("Failed to bind audio track: ") + SDL_GetError());
    }
    audioWrapper = std::move(retained);
}

void Audio::cancelPendingReplay()
{
    if (!pendingReplay && !pendingStopClear)
    {
        return;
    }

    platformator_detail::RuntimeAccess::audioManager()->cancelReplay(this);
    pendingReplay.reset();
    pendingStopClear = false;
}

void Audio::finishPendingReplay()
{
    auto pending = std::move(pendingReplay);
    const bool clearAfterStop = pendingStopClear;
    pendingStopClear = false;
    if (pending)
    {
        play(pending.get());
    }
    else if (clearAfterStop)
    {
        setAudio(nullptr);
    }
}

void Audio::setGain(float gain)
{
    if (!std::isfinite(gain))
        throw std::invalid_argument("Audio gain must be finite");
    this->gain = std::max(0.0f, gain);
    if (track != nullptr)
    {
        MIX_SetTrackGain(track.get(), this->gain);
    }
}

void Audio::setLoopCount(int loopCount)
{
    this->loopCount = loopCount;
}

int Audio::getLoopCount() const
{
    return loopCount;
}

const std::string &Audio::getFilePath() const
{
    static const std::string emptyString;
    return audioWrapper != nullptr ? audioWrapper->getFilePath() : emptyString;
}

bool Audio::getAutoPlay() const
{
    return autoPlay;
}

bool Audio::playAndForget(AudioWrapper *audioWrapper)
{
    if (audioWrapper == nullptr)
    {
        return false;
    }

    return platformator_detail::RuntimeAccess::playAndForget(audioWrapper, gain, loopCount);
}

bool Audio::playAndForget()
{
    if (!audioWrapper)
    {
        return false;
    }

    return playAndForget(audioWrapper.get());
}
