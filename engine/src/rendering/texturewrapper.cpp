#include "platformator/texturewrapper.h"
#include "core/runtimeaccess.h"

#include <cmath>

TextureWrapper::TextureWrapper(SDL_Texture *texture, const std::string &filePath)
    : Asset(filePath), texture(texture)
{
    if (texture != nullptr)
    {
        float w = 0.0f;
        float h = 0.0f;
        if (SDL_GetTextureSize(texture, &w, &h) && std::isfinite(w) && std::isfinite(h) && w > 0.0f && h > 0.0f)
        {
            width = w;
            height = h;
        }
    }
}

TextureWrapper::~TextureWrapper()
{
    if (texture != nullptr)
    {
        SDL_DestroyTexture(texture);
        texture = nullptr;
    }
    width = 0.0f;
    height = 0.0f;
}

SDL_Texture *TextureWrapper::getTexture() const
{
    return texture;
}

void TextureWrapper::freeFromRuntime()
{
    platformator_detail::RuntimeAccess::freeTexture(this);
}
