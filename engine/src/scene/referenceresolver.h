#pragma once

#include <string>
#include <vector>

#include "platformator/baseobject.h"
#include "platformator/detail/assetptr.h"
#include "platformator/referenceresolver.h"
#include "platformator/runtime.h"

class GameManager;

namespace platformator_detail {
class RuntimeReferenceResolver : public platformator::ReferenceResolver {
   public:
    using RetainedAssets = std::vector<AssetPtr<AssetResource>>;

    explicit RuntimeReferenceResolver(GameManager& manager,
                                      RetainedAssets* assets = nullptr) noexcept
        : manager(manager), retainedAssets(assets) {}

    TextureResource* loadTexture(const std::string& path) override;
    AudioResource* loadAudio(const std::string& path) override;
    AnimationClipResource* loadAnimationClip(const std::string& path) override;
    TemplateResource* loadTemplate(const std::string& path) override;

   protected:
    template <typename T>
    T* retain(T* asset) {
        if (retainedAssets && asset) {
            retainedAssets->push_back(AssetPtr<AssetResource>(asset));
        }
        return asset;
    }

    GameManager& manager;

   private:
    RetainedAssets* retainedAssets;
};

class ActiveReferenceResolver : public RuntimeReferenceResolver {
   public:
    explicit ActiveReferenceResolver(GameManager& manager) noexcept
        : RuntimeReferenceResolver(manager) {}

    explicit ActiveReferenceResolver(platformator::Runtime& runtime);
    BaseObject* findObject(int id, ObjectKind kind) override;
    BaseObject* findHandle(platformator::ObjectHandle handle, ObjectKind kind) override;
};
}  // namespace platformator_detail
