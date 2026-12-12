#pragma once

#include <Eigen/Dense>
#include <json.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platformator/baseobject.h"
#include "platformator/gameobject.h"

class GameManager;

namespace platformator_detail {
class AssetStore;
}

class Template : public Asset {
    friend class GameManager;
    friend class platformator_detail::AssetStore;

   public:
    Template();
    ~Template() override;

    GameObject* instantiate(GameObject* parent = nullptr) const;
    GameObject* instantiate(const Eigen::Vector2f& worldPosition, float worldRotation,
                            GameObject* parent = nullptr) const;
    GameObject* instantiate(const Eigen::Vector2f& worldPosition,
                            GameObject* parent = nullptr) const;

   protected:
    void freeFromRuntime() override;

   private:
    struct BuildContext;
    struct CloneContext;

    static GameObject* cloneSubtree(const GameObject& proto, GameObject* clonedParent,
                                    const Eigen::Vector2f& localPosition, float rotation,
                                    CloneContext& context);
    void loadFromJsonDocument(const nlohmann::json& document, GameManager& manager);
    GameObject* instantiateImpl(std::optional<Eigen::Vector2f> worldPosition,
                                std::optional<float> worldRotation, GameObject* parent) const;

    std::optional<std::string> invalidInternalReferenceError;
    std::vector<Asset::Reference<Asset>> retainedAssets;
    // Destroy prototype GameObjects before the retained dependencies.
    std::vector<GameObject::Owned> objects;
    bool hasScripts = false;
};
