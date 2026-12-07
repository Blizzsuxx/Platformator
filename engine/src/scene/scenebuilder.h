#pragma once

#include <cstdint>
#include <json.hpp>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/flatmap.h"
#include "scene/referenceresolver.h"

class GameManager;
class GameObject;

namespace platformator_detail {
void validateObjectSubtreeIds(const nlohmann::json& record, std::unordered_set<int>& ids,
                              int64_t& nextFileId);

class SubtreeBuildSink {
   public:
    virtual ~SubtreeBuildSink() = default;
    virtual GameObject* allocateStagedObject() = 0;
    virtual void addIdentity(BaseObject& object, ObjectKind kind) = 0;
};

GameObject* buildObjectSubtree(const nlohmann::json& record,
                               platformator::ReferenceResolver& resolver, SubtreeBuildSink& sink,
                               GameObject* parent = nullptr);

struct SceneAssetRetentionStorage {
    AssetRetentionLedger ownedRetainedAssets;
};
}  // namespace platformator_detail

class SceneBuildContext : private platformator_detail::SceneAssetRetentionStorage,
                          public platformator_detail::RetainingReferenceResolver,
                          private platformator_detail::SubtreeBuildSink {
    friend class GameManager;

   public:
    explicit SceneBuildContext(GameManager& manager);
    ~SceneBuildContext();
    void prepare(const std::string& sceneFilePath);
    BaseObject* findObject(int id, platformator_detail::ObjectKind kind) override;
    BaseObject* findHandle(platformator::ObjectHandle handle,
                           platformator_detail::ObjectKind kind) override;

   private:
    GameObject* allocateStagedObject() override;
    void addIdentity(BaseObject& object, platformator_detail::ObjectKind kind) override;
    std::string path;
    std::vector<GameObject*> objects;
    platformator_detail::FlatIdMap ids;
    int64_t nextFileId = 0;
    size_t componentCount = 0;
    size_t animatorCount = 0;
};
