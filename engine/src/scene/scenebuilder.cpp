#include "scene/scenebuilder.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_set>

#include "core/gamemanager.h"
#include "core/jsonvalidation.h"
#include "core/objectregistry.h"
#include "core/pathmanager.h"
#include "physics/broadphase/grid.h"
#include "platformator/behavior.h"
#include "platformator/camera.h"
#include "platformator/collider.h"
#include "platformator/scriptcomponent.h"
#include "platformator/scriptregistration.h"
#include "scene/referenceserialization.h"
#include "scene/scenecomponentio.h"

namespace {
using Json = nlohmann::json;
using Kind = platformator_detail::ObjectKind;

struct ScenePreallocCounts {
    size_t gameObjects = 0;
    size_t rigidbodies = 0;
    size_t boxColliders = 0;
    size_t circleColliders = 0;
};

void validateObjectSubtreeIdsImpl(const Json& record, std::unordered_set<int>& ids, int64_t& next,
                                  size_t depth, ScenePreallocCounts* counts = nullptr) {
    platformator_detail::validateSceneDepth(depth);
    auto add = [&](const Json& value) {
        const int id = platformator_detail::parseCheckedJsonInt<int>(value.at("id"), "object.id",
                                                                     "[0, int_max]");
        if (id < 0 || !ids.insert(id).second) {
            throw std::invalid_argument("Negative or duplicate file ID: " + std::to_string(id));
        }
        next = std::max(next, static_cast<int64_t>(id) + 1);
    };
    add(record);
    unsigned slots = 0;
    if (!record.at("components").is_array() || !record.at("children").is_array()) {
        throw std::invalid_argument("components/children must be arrays");
    }
    if (counts != nullptr) {
        ++counts->gameObjects;
    }
    for (const auto& component : record.at("components")) {
        add(component);
        const int type = platformator_detail::parseCheckedJsonInt<int>(
            component.at("type"), "component.type", "[0, int_max]");
        if (type < 0 || type >= COMPONENT_TYPE_COUNT || (slots & (1u << type))) {
            throw std::invalid_argument("Unknown or duplicate component slot");
        }
        slots |= 1u << type;
        if (counts != nullptr) {
            if (type == RIGID_BODY) {
                ++counts->rigidbodies;
            } else if (type == COLLIDER) {
                const auto colliderIt = component.find("colliderType");
                int colliderType = -1;
                if (colliderIt != component.end() &&
                    platformator_detail::tryParseJsonInt<int>(*colliderIt, colliderType)) {
                    if (colliderType == static_cast<int>(ColliderType::BoxCollider)) {
                        ++counts->boxColliders;
                    } else if (colliderType == static_cast<int>(ColliderType::CircleCollider)) {
                        ++counts->circleColliders;
                    }
                }
            }
        }
    }
    for (const auto& child : record.at("children")) {
        validateObjectSubtreeIdsImpl(child, ids, next, depth + 1, counts);
    }
}

}  // namespace

namespace platformator_detail {
void validateObjectSubtreeIds(const Json& record, std::unordered_set<int>& ids, int64_t& next) {
    validateObjectSubtreeIdsImpl(record, ids, next, 0);
}

// Both loaders validate IDs, depth and component slots before allocating any objects.
template <typename AllocateFn>
void SubtreeBuilder::buildWith(const Json& record, GameObject* parent, AllocateFn& allocateObject,
                               PreallocatedComponents* preallocated) {
    auto* object = allocateObject();
    object->setId(record.at("id").get<int>());
    object->setName(record.at("name").get<std::string>());
    object->setTag(record.at("tag").get<std::string>());
    addIdentity(*object, Kind::GameObject);
    if (parent != nullptr) {
        parent->addChild(object);
    }
    const auto position = record.at("position").get<Eigen::Vector2f>();
    const auto scale = record.at("scale").get<Eigen::Vector2f>();
    const auto rotation = record.at("rotation").get<float>();
    object->setLocalPosition(position);
    object->setRotation(rotation);
    object->setScale(scale);
    object->setActive(record.at("active").get<bool>());
    for (const auto& entry : record.at("components")) {
        auto component = platformator_detail::deserializeComponent(entry, *this, preallocated);
        object->addComponent(component.get());
        auto* raw = component.release();
        addIdentity(*raw, platformator_detail::componentObjectKind(*raw));
    }
    for (const auto& child : record.at("children")) {
        buildWith(child, object, allocateObject, preallocated);
    }
}

void SubtreeBuilder::build(const Json& record, GameObject* parent) {
    auto allocate = [this]() { return allocateStagedObject(); };
    buildWith(record, parent, allocate, nullptr);
}
}  // namespace platformator_detail

SceneBuildContext::SceneBuildContext(GameManager& manager)
    : SubtreeBuilder(manager, retainedAssets) {}

SceneBuildContext::~SceneBuildContext() {
    for (auto* object : objects) {
        for (auto* component : object->components) {
            if (component && component->getHandle()) {
                manager.registry.erase(*component);
            }
        }
        if (object->getHandle()) {
            manager.registry.erase(*object);
        }
        delete object;
    }
}

void SceneBuildContext::addIdentity(BaseObject& object, Kind kind) {
    manager.registry.add(object, kind, false);
    ids.insertOrAssign(object.getId(), &object);
    if (kind != Kind::GameObject) {
        if (GameManager::isPhysicsComponent(static_cast<Component&>(object).getType())) {
            ++physicsComponentCount;
        } else {
            ++otherComponentCount;
        }
        if (kind == Kind::Animator) {
            ++animatorCount;
        }
    }
}

GameObject* SceneBuildContext::allocateStagedObject() {
    GameObject::Owned object(new GameObject());
    objects.push_back(object.get());
    return object.release();
}

void SceneBuildContext::prepare(const std::string& sceneFilePath) {
    const auto resolvedPath = PathManager::getInstance().resolveScenePath(sceneFilePath);
    path = platformator_detail::pathToUtf8(resolvedPath);
    try {
        std::ifstream file(resolvedPath);
        if (!file) {
            throw std::runtime_error("Cannot open scene");
        }
        const auto document = Json::parse(file);
        if (!document.is_array()) {
            throw std::invalid_argument("Scene root must be an array");
        }
        std::unordered_set<int> fileIds;
        ScenePreallocCounts counts;
        for (const auto& record : document) {
            validateObjectSubtreeIdsImpl(record, fileIds, nextFileId, 0, &counts);
        }
        ids.reserve(fileIds.size() + 2);
        objects.reserve(fileIds.size());
        {
            platformator_detail::PreallocatedPool<GameObject::Owned> preallocatedObjects;
            preallocatedObjects.items.reserve(counts.gameObjects);
            for (size_t i = 0; i < counts.gameObjects; ++i) {
                preallocatedObjects.items.emplace_back(new GameObject());
            }
            platformator_detail::PreallocatedComponents preallocatedComponents(
                counts.rigidbodies, counts.boxColliders, counts.circleColliders);
            auto allocate = [&]() {
                auto object = preallocatedObjects.take();
                objects.push_back(object.get());
                return object.release();
            };
            for (const auto& record : document) {
                buildWith(record, nullptr, allocate, &preallocatedComponents);
            }
        }
        for (auto* object : objects) {
            if (auto* script = object->getComponent<ScriptComponent>()) {
                script->resolveBuildReferences(*this);
            }
        }
        bool camera = false;
        std::vector<Collider*> colliders;
        for (auto* object : objects) {
            object->resolveWorldPosition();
            if (object->getActive()) {
                camera |= object->getComponent<Camera>() != nullptr;
                if (auto* collider = object->getComponent<Collider>()) {
                    colliders.push_back(collider);
                }
            }
        }
        gridCellSize = Grid::validateSceneColliders(colliders);
        if (!camera) {
            if (nextFileId > static_cast<int64_t>(std::numeric_limits<int>::max()) - 1) {
                throw std::overflow_error("No IDs available for fallback camera");
            }
            auto* object = allocateStagedObject();
            object->setId(static_cast<int>(nextFileId++));
            object->setName("Main Camera");
            object->addComponent<Camera>();
            auto* fallbackCamera = object->getComponent<Camera>();
            fallbackCamera->setId(static_cast<int>(nextFileId++));
            addIdentity(*object, Kind::GameObject);
            addIdentity(*fallbackCamera, Kind::Camera);
        }
    } catch (const std::exception& error) {
        throw std::runtime_error("Scene '" + path + "': " + error.what());
    }
}

BaseObject* SceneBuildContext::findHandle(platformator::ObjectHandle handle, Kind kind) {
    auto* object = manager.registry.get(handle, kind, true);
    return object && object->getLifecycle() == ObjectLifecycle::Staged ? object : nullptr;
}

BaseObject* SceneBuildContext::findObject(int id, Kind kind) {
    BaseObject* found = ids.find(id);
    return found == nullptr ? nullptr : findHandle(found->getHandle(), kind);
}
