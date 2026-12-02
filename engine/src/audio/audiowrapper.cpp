#include "platformator/audiowrapper.h"
#include "core/runtimeaccess.h"

AudioWrapper::AudioWrapper(MIX_Audio *audio, const std::string &filePath)
    : Asset(filePath), audio(audio)
{
}

AudioWrapper::~AudioWrapper()
{
    if (audio != nullptr)
    {
        MIX_DestroyAudio(audio);
        audio = nullptr;
    }
}

MIX_Audio *AudioWrapper::getAudio() const
{
    return audio;
}

void AudioWrapper::freeFromRuntime()
{
    platformator_detail::RuntimeAccess::freeAudio(this);
}
