#pragma once

#include <SDL3_mixer/SDL_mixer.h>

#include <json.hpp>
#include <memory>
#include <string>

#include "platformator/audioclip.h"
#include "platformator/gameobject.h"

class Audio : public Component {
   public:
    Audio(GameObject* gameObject);
    Audio(GameObject* gameObject, const char* filePath, float gain = 1.0f, bool autoPlay = false,
          int loopCount = 0);
    Audio(GameObject* gameObject, const AudioClip& audio, float gain = 1.0f, bool autoPlay = false,
          int loopCount = 0);
    Audio();
    ~Audio() override;
    Component* clone() const override;

    MIX_Track* getTrack() const;
    const AudioClip& getAudioClip() const;
    const std::string& getFilePath() const;
    bool getAutoPlay() const;

    void setAutoPlay(bool value) {
        autoPlay = value;
    }

    float getGain() const;
    bool isPlaying() const;
    bool isPaused() const;
    int getLoopCount() const;

    bool play();
    bool play(AudioClip audio);
    // A positive fade on a playing track queues the new sound until the fade ends.
    // Returns whether playback started or the replay was scheduled.
    bool replay(AudioClip audio, Sint64 fadeOutFrames = 0);
    bool playAndForget(const AudioClip& audio);
    bool playAndForget();
    bool stop(Sint64 fadeOutFrames = 0);
    bool pause();
    bool resume();

    void setAudio(AudioClip audio);
    void setGain(float gain);
    void setLoopCount(int loopCount);

   private:
    friend class GameManager;
    friend class AudioManager;
    AudioClip clip;
    AudioClip pendingReplay;
    mutable std::unique_ptr<MIX_Track, decltype(&MIX_DestroyTrack)> track{nullptr,
                                                                          MIX_DestroyTrack};
    float gain;
    int loopCount;
    bool autoPlay;
    size_t replayIndex = SIZE_MAX;

    void ensureTrack() const;
    void cancelPendingReplay();
    void finishPendingReplay();
};

template <>
struct ComponentTypeFor<Audio> {
    static constexpr ComponentType value = ComponentType::AUDIO;
};

void to_json(nlohmann::json& j, const Audio& audio);
