#pragma once

#include <string>
#include <vector>

#include "platformator/baseobject.h"
#include "platformator/referenceresolver.h"
#include "platformator/runtime.h"

class GameManager;

namespace platformator_detail
{
class RuntimeReferenceResolver : public platformator::ReferenceResolver
{
  public:
    explicit RuntimeReferenceResolver(GameManager &manager) noexcept : manager(manager)
    {
    }
    TextureWrapper *loadTexture(const std::string &path) override;
    AudioWrapper *loadAudio(const std::string &path) override;
    AnimationClip *loadAnimationClip(const std::string &path) override;
    Template *loadTemplate(const std::string &path) override;

  protected:
    GameManager &manager;
};

class ActiveReferenceResolver : public RuntimeReferenceResolver
{
  public:
    explicit ActiveReferenceResolver(GameManager &manager) noexcept : RuntimeReferenceResolver(manager)
    {
    }
    explicit ActiveReferenceResolver(platformator::Runtime &runtime);
    BaseObject *findObject(int id, ObjectKind kind) override;
    BaseObject *findHandle(platformator::ObjectHandle handle, ObjectKind kind) override;
};

struct AssetRetentionLedger
{
    std::vector<Asset::Reference<Asset>> retained;

    template <typename T> T *retain(T *asset)
    {
        retained.push_back(Asset::retain<Asset>(asset));
        return asset;
    }
};

class RetainingReferenceResolver : public RuntimeReferenceResolver
{
  public:
    RetainingReferenceResolver(GameManager &manager, AssetRetentionLedger &retainedAssets) noexcept
        : RuntimeReferenceResolver(manager), retainedAssets(retainedAssets)
    {
    }
    TextureWrapper *loadTexture(const std::string &path) override;
    AudioWrapper *loadAudio(const std::string &path) override;
    AnimationClip *loadAnimationClip(const std::string &path) override;
    Template *loadTemplate(const std::string &path) override;

  protected:
    AssetRetentionLedger &retainedAssets;
};
} // namespace platformator_detail
