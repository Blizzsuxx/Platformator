#include "platformator/texture.h"

#include "assets/assetstore.h"
#include "core/runtimeaccess.h"

using platformator_detail::TextureResource;

TextureResource::TextureResource(SDL_Texture* texture, const std::string& filePath)
    : AssetResource(filePath), texture(texture) {
    if (texture != nullptr) {
        float w = 0.0f;
        float h = 0.0f;
        if (SDL_GetTextureSize(texture, &w, &h) && w > 0.0f && h > 0.0f) {
            width = w;
            height = h;
        }
    }
}

TextureResource::~TextureResource() {
    if (texture != nullptr) {
        SDL_DestroyTexture(texture);
    }
}

SDL_Texture* TextureResource::getTexture() const {
    return texture;
}

void TextureResource::freeFromRuntime() {
    platformator_detail::RuntimeAccess::assetStore().freeTexture(this);
}
