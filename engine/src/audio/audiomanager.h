#pragma once

#include <SDL3_mixer/SDL_mixer.h>

#include <cstddef>
#include <memory>
#include <vector>

#include "platformator/audioclip.h"

class Audio;

class AudioManager {
   public:
    explicit AudioManager(bool headless);
    ~AudioManager();
    AudioManager(const AudioManager&) = delete;
    AudioManager& operator=(const AudioManager&) = delete;
    AudioManager(AudioManager&&) = delete;
    AudioManager& operator=(AudioManager&&) = delete;

    MIX_Mixer* getMixer() const noexcept;
    bool setPaused(bool paused) noexcept;

    bool playAndForget(const AudioClip& audio, float gain = 1.0f, int loopCount = 0);
    static bool playTrackWithLoops(MIX_Track* track, int loopCount) noexcept;
    void update(bool simulationPaused);
    void clearTransientAudio();
    void scheduleReplay(Audio* audio);
    void cancelReplay(Audio* audio);

   private:
    struct TransientAudioPlayback {
        AudioClip audio;
        std::unique_ptr<MIX_Track, decltype(&MIX_DestroyTrack)> track;
    };

    void close();
    void releaseFinishedPlaybacks();
    void processPendingReplays(bool simulationPaused);
    void releaseTransientAudioPlayback(size_t index);

    MIX_Mixer* mixer = nullptr;
    bool audioSubsystemInitialized = false;
    bool mixerInitialized = false;
    std::vector<TransientAudioPlayback> transientAudioPlaybacks;
    std::vector<Audio*> pendingAudioReplays;
};
