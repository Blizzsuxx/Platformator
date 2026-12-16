#pragma once

#include <SDL3_mixer/SDL_mixer.h>

#include <string>

#include "platformator/detail/assethandle.h"

namespace platformator_detail {
class AudioResource : public AssetResource {
   public:
    AudioResource(MIX_Audio* audio, const std::string& filePath);
    ~AudioResource() override;

    MIX_Audio* getAudio() const;

   protected:
    void freeFromRuntime() override;

   private:
    MIX_Audio* audio;
};
}  // namespace platformator_detail

class AudioClip : public platformator_detail::AssetHandle<platformator_detail::AudioResource> {
   public:
    using AssetHandle::AssetHandle;

    MIX_Audio* getAudio() const & noexcept {
        return get() ? get()->getAudio() : nullptr;
    }

    MIX_Audio* getAudio() const && = delete;
};

namespace platformator {
using ::AudioClip;
}
