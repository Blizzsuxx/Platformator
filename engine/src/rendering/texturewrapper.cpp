#include "platformator/texturewrapper.h"
#include "core/runtimeaccess.h"

TextureWrapper::TextureWrapper(SDL_Texture *texture, const std::string &filePath)
    : Asset(filePath), texture(texture)
{
}

TextureWrapper::~TextureWrapper()
{
    if (texture != nullptr)
    {
        SDL_DestroyTexture(texture);
        texture = nullptr;
    }
}

SDL_Texture *TextureWrapper::getTexture() const
{
    return texture;
}

void TextureWrapper::freeFromRuntime()
{
    platformator_detail::RuntimeAccess::freeTexture(this);
}
