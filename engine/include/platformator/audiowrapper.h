#pragma once

#include <string>

#include <SDL3_mixer/SDL_mixer.h>

#include "platformator/baseobject.h"

class AudioWrapper : public Asset
{
public:
    AudioWrapper(MIX_Audio *audio, const std::string &filePath);
    ~AudioWrapper() override;

    MIX_Audio *getAudio() const;

protected:
    void freeFromRuntime() override;

private:
    MIX_Audio *audio;
};
