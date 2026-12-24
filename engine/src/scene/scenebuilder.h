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
struct PreallocatedComponents;

void validateObjectSubtreeIds(const nlohmann::json& record, std::unordered_set<int>& ids,
                              int64_t& nextFileId);

class SubtreeBuilder : public RuntimeReferenceResolver {
   public:
    SubtreeBuilder(GameManager& manager, RetainedAssets& assets)
        : RuntimeReferenceResolver(manager, &assets) {}

    void build(const nlohmann::json& record, GameObject* parent = nullptr);

   protected:
    template <typename AllocateFn>
    void buildWith(const nlohmann::json& record, GameObject* parent, AllocateFn& allocateObject,
                   PreallocatedComponents* preallocated);

   private:
    virtual GameObject* allocateStagedObject() = 0;
    virtual void addIdentity(BaseObject& object, ObjectKind kind) = 0;
};
}  // namespace platformator_detail

class SceneBuildContext final : public platformator_detail::SubtreeBuilder {
    friend class GameManager;

   public:
    explicit SceneBuildContext(GameManager& manager);
    ~SceneBuildContext() override;
    void prepare(const std::string& sceneFilePath);
    BaseObject* findObject(int id, platformator_detail::ObjectKind kind) override;
    BaseObject* findHandle(platformator::ObjectHandle handle,
                           platformator_detail::ObjectKind kind) override;

   private:
    GameObject* allocateStagedObject() override;
    void addIdentity(BaseObject& object, platformator_detail::ObjectKind kind) override;
    RetainedAssets retainedAssets;
    std::string path;
    std::vector<GameObject*> objects;
    platformator_detail::FlatIdMap ids;
    int64_t nextFileId = 0;
    size_t physicsComponentCount = 0;
    size_t otherComponentCount = 0;
    size_t animatorCount = 0;
    float gridCellSize = 0.0f;
};
