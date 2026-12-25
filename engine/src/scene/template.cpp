#include "platformator/template.h"

#include <algorithm>
#include <stdexcept>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>

#include "core/gamemanager.h"
#include "core/inputvalidation.h"
#include "core/jsonvalidation.h"
#include "core/runtimeaccess.h"
#include "platformator/behavior.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"
#include "scene/referenceresolver.h"
#include "scene/scenebuilder.h"

using platformator_detail::TemplateResource;

struct TemplateResource::BuildContext final : platformator_detail::SubtreeBuilder {
    BuildContext(GameManager& manager, TemplateResource& target)
        : SubtreeBuilder(manager, target.retainedAssets), target(target) {}

    GameObject* allocateStagedObject() override {
        target.objects.push_back(GameObject::Owned(new GameObject()));
        return target.objects.back().get();
    }

    void addIdentity(BaseObject& object, platformator_detail::ObjectKind kind) override {
        protoKinds.emplace(object.getId(), kind);
    }

    bool allowDeferredInternalReferenceError() const override {
        return true;
    }

    bool isExternalObjectId(int id) const override {
        return !protoKinds.contains(id);
    }

    BaseObject* findObject(int id, platformator_detail::ObjectKind expected) override {
        const auto it = protoKinds.find(id);
        if (it != protoKinds.end() &&
            !platformator_detail::objectKindMatches(it->second, expected) &&
            !target.invalidInternalReferenceError.has_value()) {
            target.invalidInternalReferenceError =
                "Missing reference target or wrong kind for ID " + std::to_string(id);
        }
        return nullptr;
    }

    BaseObject* findHandle(platformator::ObjectHandle, platformator_detail::ObjectKind) override {
        return nullptr;
    }

    TemplateResource* loadTemplate(const std::string& path) override {
        bool deferred = false;
        TemplateResource* loaded = manager.assetStore().loadTemplate(path, true, &deferred);
        if (deferred) {
            deferredCyclicPaths.insert(path);
            return nullptr;
        }
        return retain(loaded);
    }

    bool allowDeferredTemplate(const std::string& path) override {
        return deferredCyclicPaths.contains(path);
    }

    TemplateResource& target;
    std::unordered_map<int, platformator_detail::ObjectKind> protoKinds;
    std::unordered_set<std::string> deferredCyclicPaths;
};

namespace {
class CloneReferenceResolver final : public platformator_detail::RuntimeReferenceResolver {
   public:
    CloneReferenceResolver(GameManager& manager,
                           const platformator_detail::FlatIdMap& protoIdToClone)
        : RuntimeReferenceResolver(manager), protoIdToClone(protoIdToClone) {}

    bool isExternalObjectId(int id) const override {
        return protoIdToClone.find(id) == nullptr;
    }

    BaseObject* findObject(int id, platformator_detail::ObjectKind kind) override {
        BaseObject* found = protoIdToClone.find(id);
        if (found == nullptr) {
            return nullptr;
        }
        return manager.resolveHandle(found->getHandle(), kind);
    }

    BaseObject* findHandle(platformator::ObjectHandle handle,
                           platformator_detail::ObjectKind kind) override {
        return manager.resolveHandle(handle, kind);
    }

   private:
    const platformator_detail::FlatIdMap& protoIdToClone;
};

platformator_detail::ProceduralStorage::Owned<Component> cloneComponentIntoStorage(
    const Component& comp, platformator_detail::ProceduralStorage& storage) {
    if (typeid(comp) == typeid(Rigidbody)) {
        const auto& src = static_cast<const Rigidbody&>(comp);
        auto cloned = storage.construct<Rigidbody>();
        cloned->setBodyType(src.getBodyType());
        cloned->setGravity(src.getGravity());
        cloned->setVelocity(src.getVelocity());
        cloned->setForce(src.getForce());
        cloned->setMass(src.getMass());
        cloned->setAngularVelocity(src.getAngularVelocity());
        cloned->setTorque(src.getTorque());
        cloned->setFriction(src.getFriction());
        cloned->setRestitution(src.getRestitution());
        return cloned;
    }
    if (typeid(comp) == typeid(BoxCollider)) {
        const auto& src = static_cast<const BoxCollider&>(comp);
        auto cloned = storage.construct<BoxCollider>();
        cloned->setWidth(src.getWidthWithoutScale());
        cloned->setHeight(src.getHeightWithoutScale());
        cloned->setOffset(src.getOffset());
        cloned->setIsTrigger(src.getIsTrigger());
        cloned->setCollisionGroup(src.getCollisionGroup());
        cloned->setCollisionMask(src.getCollisionMask());
        return cloned;
    }
    if (typeid(comp) == typeid(CircleCollider)) {
        const auto& src = static_cast<const CircleCollider&>(comp);
        auto cloned = storage.construct<CircleCollider>();
        cloned->setRadius(src.getRadiusWithoutScale());
        cloned->setOffset(src.getOffset());
        cloned->setIsTrigger(src.getIsTrigger());
        cloned->setCollisionGroup(src.getCollisionGroup());
        cloned->setCollisionMask(src.getCollisionMask());
        return cloned;
    }
    return {comp.clone(), platformator_detail::ProceduralStorage::Deleter{&storage}};
}
}  // namespace

struct TemplateResource::CloneContext {
    explicit CloneContext(platformator_detail::ProceduralStorage& storage) : storage(storage) {}

    ~CloneContext() noexcept {
        const bool needsRelease =
            std::ranges::any_of(clones, [](const auto& clone) { return clone != nullptr; });
        clones.clear();
        if (needsRelease) {
            storage.releaseEmptyPools();
        }
    }

    platformator_detail::ProceduralStorage& storage;
    std::vector<platformator_detail::ProceduralStorage::Owned<GameObject>> clones;
    platformator_detail::FlatIdMap protoIdToClone;
    std::vector<ScriptComponent*> clonedScripts;
    bool trackIds = false;
};

GameObject* TemplateResource::cloneSubtree(const GameObject& proto, GameObject* clonedParent,
                                           const Eigen::Vector2f& localPosition, float rotation,
                                           CloneContext& context) {
    context.clones.push_back(context.storage.construct<GameObject>());
    auto* rawClone = context.clones.back().get();

    rawClone->setName(proto.getName());
    rawClone->setTag(proto.getTag());
    if (context.trackIds) {
        context.protoIdToClone.insertOrAssign(proto.getId(), rawClone);
    }

    if (clonedParent != nullptr) {
        clonedParent->addChild(rawClone);
    }

    // Apply transform and component-affecting scale before attaching components and recursing into
    // children.
    rawClone->setLocalPosition(localPosition);
    rawClone->setRotation(rotation);
    rawClone->setScale(proto.getScale());
    rawClone->setActive(proto.getActive());

    for (size_t i = 0; i < COMPONENT_TYPE_COUNT; ++i) {
        if (const Component* comp = proto.getComponents()[i]) {
            auto compClone = cloneComponentIntoStorage(*comp, context.storage);
            rawClone->addComponent(compClone.get());
            Component* rawComp = compClone.release();
            if (context.trackIds) {
                context.protoIdToClone.insertOrAssign(comp->getId(), rawComp);
            }
        }
    }

    if (auto* script = rawClone->getComponent<ScriptComponent>()) {
        context.clonedScripts.push_back(script);
    }

    for (const GameObject* child : proto.getChildren()) {
        cloneSubtree(*child, rawClone, child->getLocalPosition(), child->getRotation(), context);
    }

    return rawClone;
}

TemplateResource::TemplateResource() = default;
TemplateResource::~TemplateResource() = default;

void TemplateResource::freeFromRuntime() {
    platformator_detail::RuntimeAccess::assetStore().freeTemplate(this);
}

void TemplateResource::loadFromJsonDocument(const nlohmann::json& document, GameManager& manager) {
    if (!document.is_object()) {
        throw std::invalid_argument("Template document must be a JSON object");
    }
    if (!document.contains("format") || !document["format"].is_string() ||
        document["format"].get<std::string>() != "platformator.object-template") {
        throw std::invalid_argument("Invalid template format");
    }
    int version = 0;
    if (!document.contains("version") ||
        !platformator_detail::tryParseJsonInt<int>(document["version"], version) || version != 1) {
        throw std::invalid_argument("Unsupported template version");
    }
    if (!document.contains("root") || !document["root"].is_object()) {
        throw std::invalid_argument("Template document must contain a root object");
    }

    const auto& rootRecord = document["root"];

    std::unordered_set<int> fileIds;
    int64_t nextFileId = 0;
    platformator_detail::validateObjectSubtreeIds(rootRecord, fileIds, nextFileId);
    objects.reserve(fileIds.size());

    BuildContext builder(manager, *this);
    builder.protoKinds.reserve(fileIds.size());
    builder.build(rootRecord);

    hasScripts = false;
    for (const auto& object : objects) {
        if (auto* script = object->getComponent<ScriptComponent>()) {
            hasScripts = true;
            script->resolveBuildReferences(builder);
        }
    }
}

GameObject* TemplateResource::instantiate(GameObject* parent) const {
    return instantiateImpl(std::nullopt, std::nullopt, parent);
}

GameObject* TemplateResource::instantiate(const Eigen::Vector2f& worldPosition, float worldRotation,
                                          GameObject* parent) const {
    return instantiateImpl(worldPosition, worldRotation, parent);
}

GameObject* TemplateResource::instantiate(const Eigen::Vector2f& worldPosition,
                                          GameObject* parent) const {
    return instantiateImpl(worldPosition, std::nullopt, parent);
}

GameObject* TemplateResource::instantiateImpl(std::optional<Eigen::Vector2f> worldPosition,
                                              std::optional<float> worldRotation,
                                              GameObject* parent) const {
    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    manager.assertCanMutate();

    if (objects.empty()) {
        throw std::logic_error("Cannot instantiate an empty template");
    }

    if (parent != nullptr) {
        if (parent->getHandle().runtimeSerial != manager.registry.serial() ||
            parent->getLifecycle() != ObjectLifecycle::Live) {
            throw std::invalid_argument("Parent GameObject must be live in the active runtime");
        }
    }

    if (worldPosition.has_value()) {
        platformator_detail::finite(*worldPosition, "worldPosition");
    }
    if (worldRotation.has_value()) {
        platformator_detail::finite(*worldRotation, "worldRotation");
    }

    if (invalidInternalReferenceError.has_value()) {
        throw std::runtime_error(*invalidInternalReferenceError);
    }

    const GameObject& protoRoot = *objects.front();
    const Eigen::Vector2f initialRootPos =
        worldPosition.has_value()
            ? *worldPosition
            : (parent != nullptr ? (parent->getPosition() + protoRoot.getLocalPosition()).eval()
                                 : protoRoot.getLocalPosition());
    const float initialRootRot = worldRotation.value_or(protoRoot.getRotation());

    CloneContext context(manager.proceduralStorage);
    context.clones.reserve(objects.size());
    context.trackIds = hasScripts;
    if (hasScripts) {
        context.protoIdToClone.reserve(objects.size() * 2);
    }

    GameObject* clonedRoot =
        cloneSubtree(protoRoot, nullptr, initialRootPos, initialRootRot, context);

    CloneReferenceResolver cloneResolver(manager, context.protoIdToClone);
    // Resolve deferred cyclic template paths while clones remain Staged so failures roll
    // back via RAII.
    for (ScriptComponent* script : context.clonedScripts) {
        for (Behavior* behavior : script->getPendingBehaviors()) {
            behavior->resolveTemplateAssets(cloneResolver);
        }
    }

    std::vector<platformator::ObjectHandle> scriptHandles;
    scriptHandles.reserve(context.clonedScripts.size());
    manager.registerGameObjectSubtree(context.clones);
    for (const auto* script : context.clonedScripts) {
        scriptHandles.push_back(script->getHandle());
    }

    // Removes the partially instantiated clone tree unless the transaction below commits.
    struct RollbackGuard {
        GameManager& manager;
        platformator::ObjectHandle root;
        const std::vector<platformator::ObjectHandle>& scripts;
        bool committed = false;

        ~RollbackGuard() noexcept {
            if (committed) {
                return;
            }
            auto* object = static_cast<GameObject*>(
                manager.resolveHandle(root, platformator_detail::ObjectKind::GameObject));
            if (!object) {
                return;
            }
            for (const auto handle : scripts) {
                auto* script = static_cast<ScriptComponent*>(manager.resolveHandle(
                    handle, platformator_detail::ObjectKind::ScriptComponent));
                if (script) {
                    script->destructionDelivered = true;
                }
            }
            try {
                manager.removeGameObject(object);
                manager.flushIfIdle();
            } catch (...) {
            }
        }
    } rollbackGuard{manager, clonedRoot->getHandle(), scriptHandles};

    if (parent != nullptr) {
        parent->addChild(clonedRoot);
        if (!worldPosition.has_value()) {
            clonedRoot->setLocalPosition(protoRoot.getLocalPosition());
        }
    }

    for (ScriptComponent* script : context.clonedScripts) {
        script->resolveBuildReferences(cloneResolver);
    }

    manager.flushIfIdle();
    rollbackGuard.committed = true;
    return clonedRoot;
}

Template Template::requireBound() const {
    if (*this) {
        return *this;
    }
    if (!hasFilePath()) {
        throw std::invalid_argument("Cannot instantiate an unset template");
    }
    return platformator::Runtime::current().loadTemplate(*getFilePath());
}

GameObject* Template::instantiate(GameObject* parent) const {
    return requireBound().get()->instantiate(parent);
}

GameObject* Template::instantiate(const Eigen::Vector2f& position, float rotation,
                                  GameObject* parent) const {
    return requireBound().get()->instantiate(position, rotation, parent);
}

GameObject* Template::instantiate(const Eigen::Vector2f& position, GameObject* parent) const {
    return requireBound().get()->instantiate(position, parent);
}
