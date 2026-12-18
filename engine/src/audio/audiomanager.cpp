#include "audio/audiomanager.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "buildconfig.h"
#include "core/membership.h"
#include "platformator/audio.h"
#include "platformator/gameobject.h"

AudioManager::AudioManager(bool headless) {
    if (headless) {
        return;
    }

    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        PLATFORMATOR_LOG("SDL audio could not initialize! SDL_Error: %s\n", SDL_GetError());
        throw std::runtime_error(std::string("Failed to initialize SDL audio: ") + SDL_GetError());
    }
    audioSubsystemInitialized = true;

    if (!MIX_Init()) {
        PLATFORMATOR_LOG("SDL_mixer could not initialize! SDL_mixer Error: %s\n", SDL_GetError());
        close();
        throw std::runtime_error(std::string("Failed to initialize SDL_mixer: ") + SDL_GetError());
    }
    mixerInitialized = true;

    // SDL_mixer uses float samples. Request them up front so it doesn't change the
    // stream format while SDL's playback thread is already reading it.
    SDL_AudioSpec spec{};
    if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr)) {
        spec.format = SDL_AUDIO_F32;
        mixer = MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    }
    if (mixer == nullptr) {
        PLATFORMATOR_LOG("SDL_mixer could not create a mixer device! SDL_mixer Error: %s\n",
                         SDL_GetError());
        close();
        throw std::runtime_error(std::string("Failed to create SDL_mixer device: ") +
                                 SDL_GetError());
    }
}

AudioManager::~AudioManager() {
    close();
}

void AudioManager::close() {
    clearTransientAudio();
    while (!pendingAudioReplays.empty()) {
        cancelReplay(pendingAudioReplays.back());
    }

    if (mixer != nullptr) {
        MIX_DestroyMixer(mixer);
        mixer = nullptr;
    }

    if (mixerInitialized) {
        MIX_Quit();
        mixerInitialized = false;
    }

    if (audioSubsystemInitialized) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audioSubsystemInitialized = false;
    }
}

MIX_Mixer* AudioManager::getMixer() const noexcept {
    return mixer;
}

bool AudioManager::setPaused(bool paused) noexcept {
    if (mixer == nullptr) {
        return true;
    }

    const auto device = static_cast<SDL_AudioDeviceID>(
        SDL_GetNumberProperty(MIX_GetMixerProperties(mixer), MIX_PROP_MIXER_DEVICE_NUMBER, 0));
    // Suspend this mixer's logical device, keeping individual track states
    // intact. This also freezes fades and tracks started during game pause.
    if (device == 0) {
        return SDL_SetError("Game mixer has no audio playback device");
    }
    return paused ? SDL_PauseAudioDevice(device) : SDL_ResumeAudioDevice(device);
}

bool AudioManager::playTrackWithLoops(MIX_Track* track, int loopCount) noexcept {
    if (track == nullptr) {
        return false;
    }
    SDL_PropertiesID options = 0;
    if (loopCount != 0) {
        options = SDL_CreateProperties();
        if (options == 0 ||
            !SDL_SetNumberProperty(options, MIX_PROP_PLAY_LOOPS_NUMBER, loopCount)) {
            if (options != 0) {
                SDL_DestroyProperties(options);
            }
            return false;
        }
    }

    const bool played = MIX_PlayTrack(track, options);
    if (options != 0) {
        SDL_DestroyProperties(options);
    }
    return played;
}

bool AudioManager::playAndForget(const AudioClip& audio, float gain, int loopCount) {
    if (!audio || mixer == nullptr) {
        return false;
    }

    std::unique_ptr<MIX_Track, decltype(&MIX_DestroyTrack)> track(MIX_CreateTrack(mixer),
                                                                  MIX_DestroyTrack);
    if (!track || !MIX_SetTrackAudio(track.get(), audio.getAudio())) {
        return false;
    }

    MIX_SetTrackGain(track.get(), std::max(0.0f, gain));

    if (!playTrackWithLoops(track.get(), loopCount)) {
        return false;
    }

    transientAudioPlaybacks.push_back({audio, std::move(track)});
    return true;
}

void AudioManager::update(bool simulationPaused) {
    releaseFinishedPlaybacks();
    processPendingReplays(simulationPaused);
}

void AudioManager::releaseFinishedPlaybacks() {
    size_t index = 0;
    while (index < transientAudioPlaybacks.size()) {
        MIX_Track* track = transientAudioPlaybacks[index].track.get();
        if (!MIX_TrackPlaying(track)) {
            releaseTransientAudioPlayback(index);
            continue;
        }
        ++index;
    }
}

void AudioManager::processPendingReplays(bool simulationPaused) {
    size_t index = 0;
    while (index < pendingAudioReplays.size()) {
        Audio* audio = pendingAudioReplays[index];
        auto* owner = audio->getGameObject();
        if (audio->isRetired() || (owner && (owner->isRetired() || !owner->getActive()))) {
            cancelReplay(audio);
            continue;
        }
        if (simulationPaused || audio->isPlaying() || audio->isPaused()) {
            ++index;
            continue;
        }
        indexedRemove(pendingAudioReplays, audio, &Audio::replayIndex);
        audio->finishPendingReplay();
    }
}

void AudioManager::scheduleReplay(Audio* audio) {
    indexedAdd(pendingAudioReplays, audio, &Audio::replayIndex);
}

void AudioManager::cancelReplay(Audio* audio) {
    indexedRemove(pendingAudioReplays, audio, &Audio::replayIndex);
    audio->pendingReplay.clear();
}

void AudioManager::clearTransientAudio() {
    transientAudioPlaybacks.clear();
}

void AudioManager::releaseTransientAudioPlayback(size_t index) {
    // Take ownership before overwriting the slot so its track is destroyed before its audio
    // reference.
    auto playback = std::move(transientAudioPlaybacks[index]);
    const size_t lastIndex = transientAudioPlaybacks.size() - 1;
    if (index != lastIndex) {
        transientAudioPlaybacks[index] = std::move(transientAudioPlaybacks[lastIndex]);
    }
    transientAudioPlaybacks.pop_back();
}
