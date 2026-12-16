#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <json.hpp>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "assets/assetrequestaliases.h"
#include "platformator/animationclip.h"
#include "platformator/audioclip.h"
#include "platformator/template.h"
#include "platformator/texture.h"

class GameManager;

namespace platformator {
class ReferenceResolver;
}

namespace platformator_detail {
class AssetStore {
   public:
    explicit AssetStore(GameManager& owner);

    TextureResource* loadTexture(const std::string& filePath, bool required = false);
    TextureResource* findTexture(const std::string& filePath) const;
    std::uint64_t textureCacheBytes() const noexcept;
    TextureResource* reloadTexture(const std::string& filePath, SDL_Surface* preparedSurface);
    void freeTexture(TextureResource* textureWrapper);

    AudioResource* loadAudio(const std::string& filePath, bool required = false);
    void freeAudio(AudioResource* audioWrapper);

    AnimationClipResource* loadAnimationClip(const std::string& filePath);
    AnimationClipResource* loadAnimationClip(const std::string& filePath,
                                             platformator::ReferenceResolver& resolver,
                                             bool required);
    AnimationClipResource* findAnimationClip(const std::string& filePath) const;
    AnimationClipResource* reloadAnimationClip(const std::string& filePath,
                                               const nlohmann::json& preparedDocument);
    void freeAnimationClip(AnimationClipResource* animationClip);

    TemplateResource* loadTemplate(const std::string& filePath, bool required = false,
                                   bool* deferredCyclic = nullptr);
    void freeTemplate(TemplateResource* tpl);

    void freeAll();

   private:
    template <typename Resource>
    struct Cache {
        std::unordered_map<std::string, std::unique_ptr<Resource>> entries;
        AssetRequestAliases aliases;
        std::vector<std::unique_ptr<Resource>> retired;

        Resource* lookupAlias(const std::string& request) const;
        Resource* lookupCanonical(const std::string& request, const std::string& canonical);
        Resource* find(const std::string& request) const;
        Resource* publish(const std::string& request, const std::string& canonical,
                          std::unique_ptr<Resource> resource);
        Resource* replace(const std::string& request, const std::string& canonical,
                          std::unique_ptr<Resource> replacement);
        void free(Resource* resource);
        void clear();
    };

    void requireIdleReloadBoundary() const;
    SDL_Renderer* requireRenderer(const std::string& filePath) const;
    void rebindReloadedClipFrameTextures(AnimationClipResource& replacement,
                                         const nlohmann::json& preparedDocument);
    std::unique_ptr<TextureResource> wrapTexture(SDL_Texture* rawTexture,
                                                 const std::string& filePath,
                                                 const std::string& canonicalPath) const;
    template <typename Resource, typename BuildFn>
    Resource* loadCached(Cache<Resource>& cache, const std::string& filePath,
                         const std::string& resolveRequest, bool required, const char* emptyMessage,
                         BuildFn&& build);
    template <typename Resource, typename BuildFn>
    Resource* reloadCached(Cache<Resource>& cache, const std::string& filePath,
                           const char* emptyMessage, BuildFn&& build, bool inputValid = true);
    template <typename Resource>
    void freeCached(Cache<Resource>& cache, Resource* resource, const char* label);

    GameManager& owner;
    Cache<TextureResource> textures;
    Cache<AudioResource> audio;
    Cache<AnimationClipResource> animations;
    Cache<TemplateResource> templates;
    std::unordered_set<std::string> activeTemplateLoads;
};
}  // namespace platformator_detail
