#include "assets/assetstore.h"
#include "audio/audiomanager.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>

#include <SDL3_image/SDL_image.h>
#include <SDL3_mixer/SDL_mixer.h>

#include "buildconfig.h"
#include "core/gamemanager.h"
#include "core/pathmanager.h"
#include "scene/referenceresolver.h"
#include "scene/scenecomponentio.h"
#include "rendering/sdlwindow.h"

namespace platformator_detail
{
template <typename Resource> Resource *AssetStore::Cache<Resource>::lookupAlias(const std::string &request) const
{
    if (const auto *canonical = aliases.find(request))
    {
        const auto found = entries.find(*canonical);
        if (found != entries.end())
        {
            return found->second.get();
        }
        throw std::logic_error("Stale asset request alias");
    }
    return nullptr;
}

template <typename Resource>
Resource *AssetStore::Cache<Resource>::lookupCanonical(const std::string &request, const std::string &canonical)
{
    const auto found = entries.find(canonical);
    if (found == entries.end())
    {
        return nullptr;
    }
    aliases.add(request, canonical);
    return found->second.get();
}

template <typename Resource> Resource *AssetStore::Cache<Resource>::find(const std::string &request) const
{
    if (request.empty())
    {
        return nullptr;
    }
    if (const auto *canonical = aliases.find(request))
    {
        const auto found = entries.find(*canonical);
        return found == entries.end() ? nullptr : found->second.get();
    }
    try
    {
        const auto canonical = PathManager::getInstance().canonicalizeAssetPath(request);
        const auto found = entries.find(canonical);
        return found == entries.end() ? nullptr : found->second.get();
    }
    catch (...)
    {
        return nullptr;
    }
}

template <typename Resource>
Resource *AssetStore::Cache<Resource>::publish(const std::string &request, const std::string &canonical,
                                               std::unique_ptr<Resource> resource)
{
    return publishAsset(entries, aliases, request, canonical, std::move(resource));
}

template <typename Resource>
Resource *AssetStore::Cache<Resource>::replace(const std::string &request, const std::string &canonical,
                                               std::unique_ptr<Resource> replacement)
{
    const auto found = entries.find(canonical);
    if (found == entries.end())
    {
        return publishAsset(entries, aliases, request, canonical, std::move(replacement), AssetAliasUpdate::Rebind);
    }
    if (found->second->getReferenceCount() != 0)
    {
        retired.reserve(retired.size() + 1);
    }
    aliases.rebind(request, canonical);
    std::unique_ptr<Resource> previous = std::move(found->second);
    found->second = std::move(replacement);
    Resource *published = found->second.get();
    if (previous->getReferenceCount() != 0)
    {
        retired.push_back(std::move(previous));
    }
    return published;
}

template <typename Resource> void AssetStore::Cache<Resource>::free(Resource *resource)
{
    if (resource == nullptr)
    {
        return;
    }
    const auto it = entries.find(resource->getFilePath());
    if (it != entries.end() && it->second.get() == resource)
    {
        // Move to a local before erasing so re-entrant free() during nested resource
        // destruction (e.g. Template or AnimationClip) never mutates entries mid-erase.
        auto owned = std::move(it->second);
        aliases.remove(it->first);
        entries.erase(it);
        return;
    }
    for (auto retiredIt = retired.begin(); retiredIt != retired.end(); ++retiredIt)
    {
        if (retiredIt->get() == resource)
        {
            auto owned = std::move(*retiredIt);
            retired.erase(retiredIt);
            return;
        }
    }
}

template <typename Resource> void AssetStore::Cache<Resource>::clear()
{
    aliases.clear();
    // Move to locals before clearing so re-entrant free() calls during nested
    // resource destruction (e.g. Template or AnimationClip) never invalidate iterators.
    auto cached = std::move(entries);
    auto retiredLocal = std::move(retired);
    cached.clear();
    retiredLocal.clear();
}

AssetStore::AssetStore(GameManager &owner) : owner(owner)
{
}

template <typename Resource, typename BuildFn>
Resource *AssetStore::loadCached(Cache<Resource> &cache, const std::string &filePath, const std::string &resolveRequest,
                                 bool required, const char *emptyMessage, BuildFn &&build)
{
    if (filePath.empty())
    {
        if (required)
        {
            throw std::invalid_argument(emptyMessage);
        }
        return nullptr;
    }
    if (auto *cached = cache.lookupAlias(filePath))
    {
        return cached;
    }
    const auto resolved = PathManager::getInstance().resolveAssetPath(resolveRequest);
    if (auto *cached = cache.lookupCanonical(filePath, resolved.canonicalPath))
    {
        return cached;
    }
    std::unique_ptr<Resource> resource = build(resolved);
    if (!resource)
    {
        return nullptr;
    }
    owner.tagAssetRuntime(*resource);
    return cache.publish(filePath, resolved.canonicalPath, std::move(resource));
}

void AssetStore::requireIdleReloadBoundary() const
{
    owner.assertCanMutate();
    if (!owner.isIdle())
    {
        throw std::logic_error("asset reload requires an idle Runtime owner boundary");
    }
}

std::unique_ptr<TextureWrapper> AssetStore::wrapTexture(SDL_Texture *rawTexture, const std::string &filePath,
                                                        const std::string &canonicalPath) const
{
    std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture(rawTexture, SDL_DestroyTexture);
    if (!texture)
    {
        throw std::runtime_error("Texture '" + filePath + "': " + SDL_GetError());
    }
    auto wrapper = std::make_unique<TextureWrapper>(texture.get(), canonicalPath);
    texture.release();
    return wrapper;
}

template <typename Resource, typename BuildFn>
Resource *AssetStore::reloadCached(Cache<Resource> &cache, const std::string &filePath, BuildFn &&build)
{
    requireIdleReloadBoundary();
    const auto resolved = PathManager::getInstance().resolveAssetPath(filePath);
    std::unique_ptr<Resource> replacement = build(resolved);
    owner.tagAssetRuntime(*replacement);
    return cache.replace(filePath, resolved.canonicalPath, std::move(replacement));
}

SDL_Renderer *AssetStore::requireRenderer(const std::string &filePath) const
{
    SDL_Renderer *renderer = owner.getWindow()->getRenderer();
    if (!renderer)
    {
        throw std::runtime_error("Textures require a video renderer: " + filePath);
    }
    return renderer;
}

TextureWrapper *AssetStore::loadTexture(const std::string &filePath, bool required)
{
    return loadCached(textures, filePath, filePath, required, "Required texture path is empty",
                      [&](const auto &resolved) {
                          return wrapTexture(IMG_LoadTexture(requireRenderer(filePath), resolved.absolutePath.c_str()),
                                             filePath, resolved.canonicalPath);
                      });
}

TextureWrapper *AssetStore::findTexture(const std::string &filePath) const
{
    return textures.find(filePath);
}

std::uint64_t AssetStore::textureCacheBytes() const noexcept
{
    std::uint64_t total = 0;
    const auto account = [&](const TextureWrapper *wrapper) noexcept {
        if (wrapper == nullptr || wrapper->getTexture() == nullptr)
        {
            return true;
        }
        float width = 0.0f;
        float height = 0.0f;
        if (!SDL_GetTextureSize(wrapper->getTexture(), &width, &height) || width <= 0.0f || height <= 0.0f)
        {
            return true;
        }
        const auto pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
        if (pixels > (std::numeric_limits<std::uint64_t>::max() - total) / 4ULL)
        {
            return false;
        }
        total += pixels * 4ULL;
        return true;
    };
    for (const auto &entry : textures.entries)
    {
        if (!account(entry.second.get()))
        {
            return std::numeric_limits<std::uint64_t>::max();
        }
    }
    for (const auto &entry : textures.retired)
    {
        if (!account(entry.get()))
        {
            return std::numeric_limits<std::uint64_t>::max();
        }
    }
    return total;
}

TextureWrapper *AssetStore::reloadTexture(const std::string &filePath, SDL_Surface *preparedSurface)
{
    if (filePath.empty() || preparedSurface == nullptr)
    {
        requireIdleReloadBoundary();
        throw std::invalid_argument("Prepared texture reload requires a path and decoded surface");
    }
    return reloadCached(textures, filePath, [&](const auto &resolved) {
        return wrapTexture(SDL_CreateTextureFromSurface(requireRenderer(filePath), preparedSurface), filePath,
                           resolved.canonicalPath);
    });
}

void AssetStore::freeTexture(TextureWrapper *textureWrapper)
{
    if (textureWrapper == nullptr)
    {
        return;
    }
    PLATFORMATOR_LOG("Freeing texture: %s\n", textureWrapper->getFilePath().c_str());
    textures.free(textureWrapper);
}

AudioWrapper *AssetStore::loadAudio(const std::string &filePath, bool required)
{
    return loadCached(audio, filePath, filePath, required, "Required audio path is empty", [&](const auto &resolved) {
        if (!owner.getAudioManager()->getMixer())
        {
            throw std::runtime_error("Audio assets require an audio backend: " + filePath);
        }
        std::unique_ptr<MIX_Audio, decltype(&MIX_DestroyAudio)> loaded(
            MIX_LoadAudio(owner.getAudioManager()->getMixer(), resolved.absolutePath.c_str(), true), MIX_DestroyAudio);
        if (!loaded)
        {
            throw std::runtime_error("Audio '" + filePath + "': " + SDL_GetError());
        }
        auto wrapper = std::make_unique<AudioWrapper>(loaded.get(), resolved.canonicalPath);
        loaded.release();
        return wrapper;
    });
}

void AssetStore::freeAudio(AudioWrapper *audioWrapper)
{
    if (audioWrapper == nullptr)
    {
        return;
    }
    PLATFORMATOR_LOG("Freeing audio: %s\n", audioWrapper->getFilePath().c_str());
    audio.free(audioWrapper);
}

AnimationClip *AssetStore::loadAnimationClip(const std::string &filePath)
{
    ActiveReferenceResolver resolver(owner);
    return loadAnimationClip(filePath, resolver, false);
}

AnimationClip *AssetStore::loadAnimationClip(const std::string &filePath, platformator::ReferenceResolver &resolver,
                                             bool required)
{
    return loadCached(animations, filePath, filePath, required, "Required animation path is empty",
                      [&](const auto &resolved) {
                          std::ifstream file(resolved.absolutePath);
                          if (!file)
                          {
                              throw std::runtime_error("Cannot open animation: " + filePath);
                          }
                          auto clip = std::make_unique<AnimationClip>();
                          try
                          {
                              deserialize(nlohmann::json::parse(file), *clip, resolver);
                          }
                          catch (const std::exception &error)
                          {
                              throw std::runtime_error("Animation '" + filePath + "': " + error.what());
                          }
                          clip->setFilePath(resolved.canonicalPath);
                          return clip;
                      });
}

AnimationClip *AssetStore::findAnimationClip(const std::string &filePath) const
{
    return animations.find(filePath);
}

void AssetStore::rebindReloadedClipFrameTextures(AnimationClip &replacement, const nlohmann::json &preparedDocument)
{
    // Deserialization can resolve a frame through a cached logical request
    // alias that still points at the prior symlink target. The editor has
    // already prepared current frame textures before this owner-thread commit;
    // bind those current wrappers into the replacement clip and rebind each
    // serialized request so future Runtime loads observe the adopted target.
    const auto preparedFrames = preparedDocument.find("frames");
    if (preparedFrames == preparedDocument.end() || !preparedFrames->is_array())
        return;

    struct PendingFrameRebind
    {
        std::size_t index;
        Asset::Reference<TextureWrapper> texture;
        std::string request;
        std::string canonicalPath;
    };
    const auto frameCount = std::min(preparedFrames->size(), replacement.frames.size());
    std::vector<PendingFrameRebind> pending;
    pending.reserve(frameCount);
    for (std::size_t index = 0; index < frameCount; ++index)
    {
        const auto &frame = (*preparedFrames)[index];
        if (!frame.is_object())
        {
            continue;
        }
        const auto texturePath = frame.find("textureWrapperFilePath");
        if (texturePath == frame.end() || !texturePath->is_string())
        {
            continue;
        }
        const auto &request = texturePath->get_ref<const std::string &>();
        if (request.empty())
        {
            continue;
        }
        const auto resolvedTexture = PathManager::getInstance().resolveAssetPath(request);
        const auto cachedTexture = textures.entries.find(resolvedTexture.canonicalPath);
        if (cachedTexture == textures.entries.end())
        {
            continue;
        }
        pending.push_back({index, Asset::retain(cachedTexture->second.get()), request, resolvedTexture.canonicalPath});
    }
    for (const auto &entry : pending)
    {
        replacement.frames[entry.index].setTextureWrapper(entry.texture.get());
        textures.aliases.rebind(entry.request, entry.canonicalPath);
    }
}

AnimationClip *AssetStore::reloadAnimationClip(const std::string &filePath, const nlohmann::json &preparedDocument)
{
    if (filePath.empty())
    {
        requireIdleReloadBoundary();
        throw std::invalid_argument("Animation path is empty");
    }
    return reloadCached(animations, filePath, [&](const auto &resolved) {
        auto replacement = std::make_unique<AnimationClip>();
        ActiveReferenceResolver resolver(owner);
        try
        {
            deserialize(preparedDocument, *replacement, resolver);
        }
        catch (const std::exception &error)
        {
            throw std::runtime_error("Animation '" + filePath + "': " + error.what());
        }

        rebindReloadedClipFrameTextures(*replacement, preparedDocument);
        replacement->setFilePath(resolved.canonicalPath);
        return replacement;
    });
}

void AssetStore::freeAnimationClip(AnimationClip *animationClip)
{
    if (animationClip == nullptr)
    {
        return;
    }
    PLATFORMATOR_LOG("Freeing animation clip: %s\n", animationClip->getFilePath().c_str());
    animations.free(animationClip);
}

Template *AssetStore::loadTemplate(const std::string &filePath, bool required, bool *deferredCyclic)
{
    if (deferredCyclic != nullptr)
    {
        *deferredCyclic = false;
    }
    const std::string normalizedRequest =
        (filePath.starts_with("templates/") || filePath.starts_with("templates\\")) ? "assets/" + filePath : filePath;
    return loadCached(templates, filePath, normalizedRequest, required, "Required template path is empty",
                      [&](const auto &resolved) -> std::unique_ptr<Template> {
                          if (activeTemplateLoads.contains(resolved.canonicalPath))
                          {
                              if (deferredCyclic != nullptr)
                              {
                                  *deferredCyclic = true;
                                  return nullptr;
                              }
                              throw std::runtime_error("Cyclic template dependency: " + filePath);
                          }
                          std::ifstream file(resolved.absolutePath);
                          if (!file)
                          {
                              throw std::runtime_error("Cannot open template: " + filePath);
                          }
                          struct ActiveLoadGuard
                          {
                              std::unordered_set<std::string> &active;
                              const std::string &key;
                              ~ActiveLoadGuard()
                              {
                                  active.erase(key);
                              }
                          };
                          activeTemplateLoads.insert(resolved.canonicalPath);
                          ActiveLoadGuard activeGuard{activeTemplateLoads, resolved.canonicalPath};

                          auto tpl = std::make_unique<Template>();
                          try
                          {
                              owner.loadTemplateDocument(*tpl, nlohmann::json::parse(file));
                          }
                          catch (const std::exception &error)
                          {
                              throw std::runtime_error("Template '" + filePath + "': " + error.what());
                          }
                          tpl->setFilePath(resolved.canonicalPath);
                          return tpl;
                      });
}

void AssetStore::freeTemplate(Template *tpl)
{
    if (tpl == nullptr)
    {
        return;
    }
    PLATFORMATOR_LOG("Freeing template: %s\n", tpl->getFilePath().c_str());
    templates.free(tpl);
}

void AssetStore::freeAll()
{
    templates.clear();
    animations.clear();
    textures.clear();
    audio.clear();
}
} // namespace platformator_detail
