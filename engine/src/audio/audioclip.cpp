#include "platformator/audioclip.h"

#include "assets/assetstore.h"
#include "core/runtimeaccess.h"

using platformator_detail::AudioResource;

AudioResource::AudioResource(MIX_Audio* audio, const std::string& filePath)
    : AssetResource(filePath), audio(audio) {}

AudioResource::~AudioResource() {
    if (audio != nullptr) {
        MIX_DestroyAudio(audio);
    }
}

MIX_Audio* AudioResource::getAudio() const {
    return audio;
}

void AudioResource::freeFromRuntime() {
    platformator_detail::RuntimeAccess::assetStore().freeAudio(this);
}
