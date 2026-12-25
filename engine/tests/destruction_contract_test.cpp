#include <platformator/behaviorquery.h>
#include <platformator/boxcollider.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>
#include <platformator/sprite.h>
#include <platformator/template.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "scopedtempdir.h"
#include "test_support.h"

using namespace test_support;

namespace {
struct Teardown : test_support::Behavior {
    explicit Teardown(std::function<void(GameObject*)> action) : action(std::move(action)) {}

    void onDestroy() override {
        action(getGameObject());
    }

    std::function<void(GameObject*)> action;
};

struct MarkerBehavior : test_support::Behavior {};

struct DestructorObservation {
    int onDestroyCount = 0;
    int dtorCount = 0;
    bool dtorRanAfterOnDestroy = false;
    bool onDestroySawOwner = false;
    bool onDestroyOwnerRetired = false;
    const ScriptComponent* onDestroyScriptSlot = nullptr;
    float onDestroyBoxWidth = 0.0f;
    bool onDestroySawBody = false;
    bool onDestroySawSprite = false;

    bool dtorSawOwner = false;
    bool dtorOwnerHandleInvalid = false;
    uint32_t dtorSlotNonNullMask = 0;
    const ScriptComponent* dtorScriptSlot = nullptr;
    const Sprite* dtorSpriteSlot = nullptr;
    bool dtorBoxNullWhenSlotClear = false;
    bool dtorGetBehaviorNullWhenSlotClear = false;
    bool dtorRawScriptListsEmpty = false;
};

uint32_t nonNullSlotMask(const GameObject& owner) {
    uint32_t mask = 0;
    Component* const* slots = owner.getComponents();
    for (int i = 0; i < COMPONENT_TYPE_COUNT; ++i) {
        const auto type = static_cast<ComponentType>(i);
        // Pointer-nullity check only: never dereference potentially freed siblings.
        if (owner.getComponent(type) != nullptr || slots[i] != nullptr) {
            mask |= (1u << static_cast<unsigned>(i));
        }
    }
    return mask;
}

void recordDestructorObservation(DestructorObservation& obs, GameObject* owner,
                                 const ScriptComponent* rawScript) {
    ++obs.dtorCount;
    obs.dtorRanAfterOnDestroy = (obs.onDestroyCount > 0);
    obs.dtorSawOwner = (owner != nullptr);
    if (owner != nullptr) {
        obs.dtorOwnerHandleInvalid = !owner->getHandle();
        obs.dtorSlotNonNullMask = nonNullSlotMask(*owner);
        obs.dtorScriptSlot = owner->getComponent<ScriptComponent>();
        obs.dtorSpriteSlot = owner->getComponent<Sprite>();
        if (owner->getComponent(COLLIDER) == nullptr) {
            obs.dtorBoxNullWhenSlotClear = (owner->getComponent<BoxCollider>() == nullptr);
        }
        if (obs.dtorScriptSlot == nullptr) {
            obs.dtorGetBehaviorNullWhenSlotClear =
                (platformator::getBehavior<MarkerBehavior>(owner) == nullptr);
        }
    }
    if (rawScript != nullptr) {
        obs.dtorRawScriptListsEmpty = rawScript->getBehaviors().empty() &&
                                      rawScript->getPendingBehaviors().empty() &&
                                      rawScript->getBehavior<MarkerBehavior>() == nullptr;
    }
}

struct DestructorProbe : test_support::Behavior {
    DestructorProbe(DestructorObservation& obs, const ScriptComponent* rawScript = nullptr)
        : obs(obs), rawScript(rawScript) {}

    ~DestructorProbe() override {
        recordDestructorObservation(obs, getGameObject(), rawScript);
    }

    void onDestroy() override {
        ++obs.onDestroyCount;
        GameObject* owner = getGameObject();
        obs.onDestroySawOwner = (owner != nullptr);
        if (owner != nullptr) {
            obs.onDestroyOwnerRetired = owner->isRetired();
            obs.onDestroyScriptSlot = owner->getComponent<ScriptComponent>();
            if (auto* box = owner->getComponent<BoxCollider>()) {
                obs.onDestroyBoxWidth = box->getWidth();
            }
            obs.onDestroySawBody = (owner->getComponent<Rigidbody>() != nullptr);
            obs.onDestroySawSprite = (owner->getComponent<Sprite>() != nullptr);
        }
    }

    DestructorObservation& obs;
    const ScriptComponent* rawScript = nullptr;
};

DestructorObservation* gStagedObservation = nullptr;

class StagedTeardownProbe : public ::Behavior {
    SERIALIZABLE_SCRIPT(StagedTeardownProbe)

   public:
    ~StagedTeardownProbe() override {
        if (gStagedObservation != nullptr) {
            recordDestructorObservation(*gStagedObservation, getGameObject(), nullptr);
        }
    }

    void onDestroy() override {
        if (gStagedObservation != nullptr) {
            ++gStagedObservation->onDestroyCount;
        }
    }
};

struct StagedReplaceObservation {
    int onDestroyCount = 0;
    int dtorCount = 0;
    const ScriptComponent* oldScript = nullptr;
    const ScriptComponent* replacementScript = nullptr;
    const ScriptComponent* dtorObservedScriptSlot = nullptr;
};

StagedReplaceObservation* gStagedReplaceObservation = nullptr;

class StagedReplaceTarget : public test_support::Behavior {
   public:
    static bool registerFactory() {
        ::platformator::registerScriptFactory(
            "StagedReplaceTarget", []() -> ::Behavior* { return new StagedReplaceTarget(); });
        return true;
    }
    inline static const bool registered = registerFactory();

    std::string getTypeName() const override {
        return "StagedReplaceTarget";
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json{{"type", getTypeName()}};
    }

    ::Behavior* clone() const override {
        return new StagedReplaceTarget(*this);
    }

    ~StagedReplaceTarget() override {
        if (gStagedReplaceObservation != nullptr) {
            ++gStagedReplaceObservation->dtorCount;
            if (auto* owner = getGameObject()) {
                gStagedReplaceObservation->dtorObservedScriptSlot =
                    owner->getComponent<ScriptComponent>();
            }
        }
    }

    void onDestroy() override {
        if (gStagedReplaceObservation != nullptr) {
            ++gStagedReplaceObservation->onDestroyCount;
        }
    }
};

class StagedReplaceDriver : public test_support::Behavior {
   public:
    static bool registerFactory() {
        ::platformator::registerScriptFactory(
            "StagedReplaceDriver", []() -> ::Behavior* { return new StagedReplaceDriver(); });
        return true;
    }
    inline static const bool registered = registerFactory();

    std::string getTypeName() const override {
        return "StagedReplaceDriver";
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json{{"type", getTypeName()}};
    }

    ::Behavior* clone() const override {
        return new StagedReplaceDriver(*this);
    }

    void resolveReferences(platformator::ReferenceResolver&) override {
        if (gStagedReplaceObservation == nullptr) {
            return;
        }
        auto* owner = getGameObject();
        auto* parent = owner != nullptr ? owner->getParent() : nullptr;
        if (parent == nullptr || parent->getLifecycle() != ObjectLifecycle::Staged) {
            return;
        }
        gStagedReplaceObservation->oldScript = parent->getComponent<ScriptComponent>();
        auto replacement = std::make_unique<ScriptComponent>();
        gStagedReplaceObservation->replacementScript = replacement.get();
        parent->addComponent(replacement.release());
    }
};

void writeJsonFile(const std::filesystem::path& path, const nlohmann::json& document) {
    std::ofstream file(path);
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file << document.dump(2);
}

void checkRejections(GameObject* owner, GameObject* other, int& rejections) {
    auto& runtime = platformator::Runtime::current();
    const auto size = runtime.getAllGameObjects().size();
    const auto active = other->getActive();
    const auto parent = other->getParent();
    const auto box = other->getComponent<BoxCollider>();
    const std::function<void()> operations[] = {
        [&] { runtime.createGameObject(); },
        [&] { other->destroy(); },
        [&] { other->setActive(false); },
        [&] { other->addComponent<BoxCollider>(10, 10); },
        [&] { other->removeComponent(COLLIDER); },
        [&] { other->addChild(owner); },
        [&] { runtime.clearScene(); },
        [&] { runtime.requestLoadScene("unused.scene"); },
        [&] { runtime.requestClearScene(); },
        [&] { runtime.createMainCameraIfNoMainCameraExists(); }};
    for (const auto& operation : operations) {
        bool rejected = false;
        try {
            operation();
        } catch (const std::logic_error&) {
            rejected = true;
        }
        require(rejected, "Structural work must reject during onDestroy/shutdown");
        ++rejections;
    }
    require(runtime.getAllGameObjects().size() == size && other->getActive() == active &&
                other->getParent() == parent && other->getComponent<BoxCollider>() == box,
            "Rejected teardown operations cannot change state");
}

void hierarchy(bool childFirst, bool shutdown) {
    int calls = 0, rejected = 0;
    {
        platformator::Runtime runtime;
        auto* first = runtime.createGameObject();
        auto* second = runtime.createGameObject();
        auto* parent = childFirst ? second : first;
        auto* child = childFirst ? first : second;
        parent->setPosition({10, 20});
        child->setPosition({30, 40});
        parent->addChild(child);
        require(child->getPosition() == Eigen::Vector2f(30, 40),
                "Reparent must preserve world translation");
        bool rejectedCycle = false;
        try {
            child->addChild(parent);
        } catch (const std::invalid_argument&) {
            rejectedCycle = true;
        }
        require(rejectedCycle && !parent->getParent() && child->getParent() == parent,
                "Cycles reject before editing links");
        for (auto* object : {parent, child}) {
            object->addComponent<BoxCollider>(20, 20)
                ->addComponent<ScriptComponent>()
                ->getComponent<ScriptComponent>()
                ->addBehavior(new Teardown([parent, child, &rejected, &calls](GameObject* owner) {
                    require(owner->getComponent<BoxCollider>()->getWidth() == 20,
                            "Attached components remain readable during teardown");
                    checkRejections(owner, owner == parent ? child : parent, rejected);
                    ++calls;
                }));
        }
        if (!shutdown) {
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                parent->destroy();
                parent->destroy();
            });
            require(calls == 2 && rejected == 20,
                    "Subtree destroy must deliver exactly once before freeing either allocation");
        }
    }
    require(calls == 2 && rejected == 20, "Shutdown must obey the same readable teardown contract");
}

void subtreeOrderAndIsolation() {
    std::vector<int> order;
    platformator::Runtime runtime(physicsOnly());
    auto* survivor = runtime.createGameObject();
    auto* root = runtime.createGameObject();
    auto* left = runtime.createGameObject();
    auto* right = runtime.createGameObject();
    auto* leaf = runtime.createGameObject();
    survivor->addChild(root);
    survivor->addChild(runtime.createGameObject());
    root->addChild(left);
    root->addChild(right);
    right->addChild(leaf);
    int id = 0;
    for (auto* object : {root, left, right, leaf}) {
        object->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
            new Teardown([&, id](GameObject* owner) {
                auto* script = root->getComponent<ScriptComponent>();
                require(!owner->getParent() && owner->getChildren().empty() &&
                            leaf->getLifecycle() == ObjectLifecycle::PendingRetire &&
                            script && script->isRetired() && !script->getIsCallbackEligible(),
                        "The entire subtree remains readable and silent during teardown");
                order.push_back(id);
            }));
        ++id;
    }
    root->destroy();
    require(order == std::vector<int>{3, 2, 1, 0} && survivor->getChildren().size() == 1 &&
                runtime.getAllGameObjects().size() == 2,
            "Subtree destruction preserves reverse pre-order and stops at its root");
}

void slotsAndFailure(bool startFirst) {
    int removed = 0, replaced = 0, cleaned = 0;
    platformator::Runtime runtime;
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    owner->getComponent<ScriptComponent>()->addBehavior(new Teardown([&](GameObject* object) {
        require(!object->getComponent<ScriptComponent>(),
                "Removed script stays absent during onDestroy");
        ++removed;
    }));
    owner->removeComponent(SCRIPT);
    auto* second = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* oldScript = second->getComponent<ScriptComponent>();
    oldScript->addBehavior(new Teardown([&, oldScript](GameObject* object) {
        require(object->getComponent<ScriptComponent>() != oldScript,
                "onDestroy must observe the replacement slot");
        ++replaced;
        throw std::runtime_error("intentional teardown failure");
    }));
    if (startFirst) {
        runtime.simulateFrame(dt);
    }
    oldScript->addBehavior(new Teardown([&](GameObject*) {
        require(replaced == 1, "Pending teardown follows the first behavior even after it throws");
        ++cleaned;
    }));
    ObjectReference<ScriptComponent> expired(oldScript);
    bool failed = false;
    try {
        second->addComponent<ScriptComponent>();
    } catch (const std::runtime_error&) {
        failed = true;
    }
    require(removed == 1 && replaced == 1 && cleaned == 1 && failed && !expired,
            "Callback failure must finish the entire retirement batch");
    runtime.simulateFrame(dt);
    require(second->getComponent<ScriptComponent>() && cleaned == 1,
            "Cleanup restores idle without repeating teardown");
}

void destroysHierarchyAfterCurrentReads() {
    int callbacks = 0;
    platformator::Runtime runtime;
    auto* parent = runtime.createGameObject()->setPosition({10, 20});
    auto* child = runtime.createGameObject()->setPosition({30, 40});
    parent->addChild(child);
    parent->setPosition({40, 50});
    require(child->getPosition() == Eigen::Vector2f(60, 70),
            "A descendant remains immediately readable after its ancestor moves");
    child->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new Teardown([&](GameObject* owner) {
            require(
                owner->getPosition() == Eigen::Vector2f(60, 70),
                "Destroy callbacks can read the current descendant transform before reclamation");
            ++callbacks;
        }));
    ObjectReference<GameObject> parentReference(parent);
    ObjectReference<GameObject> childReference(child);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) { parent->destroy(); });
    require(
        callbacks == 1 && !parentReference && !childReference,
        "Subtree destruction retires the full hierarchy after callbacks without stale references");
}

void rejectMutationDuringRetirement() {
    struct SpawnOnDelete : test_support::Behavior {
        bool& rejected;
        explicit SpawnOnDelete(bool& rejected) : rejected(rejected) {}

        ~SpawnOnDelete() override {
            try {
                platformator::Runtime::current().createGameObject();
            } catch (const std::logic_error&) {
                rejected = true;
            }
        }
    };

    bool rejected = false;
    platformator::Runtime runtime(physicsOnly());
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    owner->getComponent<ScriptComponent>()->addBehavior(new SpawnOnDelete(rejected));
    runtime.simulateFrame(dt);
    owner->destroy();
    require(rejected && runtime.getAllGameObjects().empty(),
            "Behavior destructors cannot create objects during retirement");
    require(runtime.createGameObject() != nullptr, "Retirement must restore normal mutation");
}

void wholeObjectDestructorVisibility(bool deferred) {
    DestructorObservation obs;
    platformator::Runtime runtime(physicsOnly());
    auto* owner = runtime.createGameObject()
                      ->addComponent<BoxCollider>(20.0f, 20.0f)
                      ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                      ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                      ->addComponent<ScriptComponent>();
    auto* script = owner->getComponent<ScriptComponent>();
    script->addBehavior(new MarkerBehavior());
    script->addBehavior(new DestructorProbe(obs, script));
    ObjectReference<GameObject> ownerRef(owner);
    ObjectReference<ScriptComponent> scriptRef(script);

    runtime.simulateFrame(dt);
    if (deferred) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { owner->destroy(); });
    } else {
        owner->destroy();
    }

    require(!ownerRef && !scriptRef, "Whole-object destroy must expire owner and script handles");
    require(obs.onDestroyCount == 1 && obs.dtorCount == 1 && obs.dtorRanAfterOnDestroy,
            "Whole-object destroy must run onDestroy once before the C++ behavior destructor");
    require(obs.onDestroySawOwner && obs.onDestroyOwnerRetired &&
                obs.onDestroyScriptSlot == script && obs.onDestroyBoxWidth == 20.0f &&
                obs.onDestroySawBody && obs.onDestroySawSprite,
            "Whole-object onDestroy must observe attached sibling components before reclamation");
    require(obs.dtorSawOwner && obs.dtorOwnerHandleInvalid,
            "Behavior destructor must observe erased owner handle during reclamation");
    require(obs.dtorSlotNonNullMask == 0 && obs.dtorScriptSlot == nullptr &&
                obs.dtorSpriteSlot == nullptr && obs.dtorBoxNullWhenSlotClear &&
                obs.dtorGetBehaviorNullWhenSlotClear,
            "Whole-object destruction must clear all component slots before destroying components");
    require(obs.dtorRawScriptListsEmpty,
            "ScriptComponent destructor must detach owned behavior lists before deleting behaviors");
}

void sceneRetirementDestructorVisibility(bool shutdown) {
    DestructorObservation obs;
    const ScriptComponent* scriptPtr = nullptr;
    {
        platformator::Runtime runtime(physicsOnly());
        auto* owner = runtime.createGameObject()
                          ->addComponent<BoxCollider>(20.0f, 20.0f)
                          ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                          ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                          ->addComponent<ScriptComponent>();
        auto* script = owner->getComponent<ScriptComponent>();
        scriptPtr = script;
        script->addBehavior(new MarkerBehavior());
        script->addBehavior(new DestructorProbe(obs, script));
        ObjectReference<GameObject> ownerRef(owner);
        ObjectReference<ScriptComponent> scriptRef(script);

        runtime.simulateFrame(dt);
        if (!shutdown) {
            runtime.clearScene();
            require(!ownerRef && !scriptRef,
                    "Scene retirement must expire owner and script handles");
        }
    }

    require(obs.onDestroyCount == 1 && obs.dtorCount == 1 && obs.dtorRanAfterOnDestroy,
            "Scene retirement must run onDestroy once before the C++ behavior destructor");
    require(obs.onDestroySawOwner && obs.onDestroyOwnerRetired &&
                obs.onDestroyScriptSlot == scriptPtr && obs.onDestroyBoxWidth == 20.0f &&
                obs.onDestroySawBody && obs.onDestroySawSprite,
            "Scene retirement onDestroy must observe attached siblings before reclamation");
    require(obs.dtorSawOwner && obs.dtorOwnerHandleInvalid && obs.dtorSlotNonNullMask == 0 &&
                obs.dtorScriptSlot == nullptr && obs.dtorSpriteSlot == nullptr &&
                obs.dtorBoxNullWhenSlotClear && obs.dtorGetBehaviorNullWhenSlotClear &&
                obs.dtorRawScriptListsEmpty,
            "Scene retirement must clear all component slots before destroying components");
}

void standaloneRemovalAndReplacementVisibility(bool deferred) {
    platformator::Runtime runtime(physicsOnly());

    // Standalone component removal: script slot cleared before onDestroy and destructor,
    // while live owner and sibling components remain valid.
    DestructorObservation removedObs;
    auto* removable = runtime.createGameObject()
                          ->addComponent<BoxCollider>(20.0f, 20.0f)
                          ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                          ->addComponent<ScriptComponent>();
    auto* removableScript = removable->getComponent<ScriptComponent>();
    auto* removableSprite = removable->getComponent<Sprite>();
    removableScript->addBehavior(new MarkerBehavior());
    removableScript->addBehavior(new DestructorProbe(removedObs, removableScript));
    ObjectReference<ScriptComponent> removedRef(removableScript);
    runtime.simulateFrame(dt);

    if (deferred) {
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { require(removable->removeComponent(SCRIPT), "Remove must succeed"); });
    } else {
        require(removable->removeComponent(SCRIPT), "Idle remove must succeed");
    }
    require(!removedRef && removable->getComponent<ScriptComponent>() == nullptr,
            "Removed script handle and slot must be cleared");
    require(removedObs.onDestroyCount == 1 && removedObs.dtorCount == 1 &&
                removedObs.dtorRanAfterOnDestroy,
            "Standalone removal must run onDestroy before C++ destructor");
    require(removedObs.onDestroyScriptSlot == nullptr && removedObs.onDestroyBoxWidth == 20.0f &&
                removedObs.onDestroySawSprite,
            "Standalone removal onDestroy must see null script slot and live siblings");
    require(removedObs.dtorScriptSlot == nullptr && removedObs.dtorSpriteSlot == removableSprite &&
                !removedObs.dtorOwnerHandleInvalid &&
                (removedObs.dtorSlotNonNullMask & (1u << SCRIPT)) == 0 &&
                (removedObs.dtorSlotNonNullMask & (1u << COLLIDER)) != 0 &&
                (removedObs.dtorSlotNonNullMask & (1u << SPRITE)) != 0 &&
                removedObs.dtorGetBehaviorNullWhenSlotClear && removedObs.dtorRawScriptListsEmpty,
            "Standalone removal destructor must see null script slot and live siblings");

    // Standalone replacement: replacement slot visible during old script's onDestroy and destructor.
    DestructorObservation replacedObs;
    auto* replaceable = runtime.createGameObject()
                            ->addComponent<BoxCollider>(20.0f, 20.0f)
                            ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                            ->addComponent<ScriptComponent>();
    auto* oldScript = replaceable->getComponent<ScriptComponent>();
    auto* replaceableSprite = replaceable->getComponent<Sprite>();
    oldScript->addBehavior(new MarkerBehavior());
    oldScript->addBehavior(new DestructorProbe(replacedObs, oldScript));
    ObjectReference<ScriptComponent> oldRef(oldScript);
    runtime.simulateFrame(dt);

    const ScriptComponent* replacementScript = nullptr;
    if (deferred) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            replaceable->addComponent<ScriptComponent>();
            replacementScript = replaceable->getComponent<ScriptComponent>();
        });
    } else {
        replaceable->addComponent<ScriptComponent>();
        replacementScript = replaceable->getComponent<ScriptComponent>();
    }
    require(!oldRef && replacementScript != nullptr && replacementScript != oldScript,
            "Replacement must install a distinct live script and expire the old handle");
    require(replacedObs.onDestroyCount == 1 && replacedObs.dtorCount == 1 &&
                replacedObs.dtorRanAfterOnDestroy,
            "Replacement must run onDestroy before C++ destructor");
    require(replacedObs.onDestroyScriptSlot == replacementScript &&
                replacedObs.onDestroyBoxWidth == 20.0f && replacedObs.onDestroySawSprite,
            "Replacement onDestroy must observe replacement script and live siblings");
    require(replacedObs.dtorScriptSlot == replacementScript &&
                replacedObs.dtorSpriteSlot == replaceableSprite &&
                !replacedObs.dtorOwnerHandleInvalid && replacedObs.dtorRawScriptListsEmpty,
            "Replacement destructor must observe replacement script and live siblings");

    // Same-step removal followed by owner destroy: retired component deletes before retired owner.
    if (deferred) {
        DestructorObservation comboObs;
        auto* combo = runtime.createGameObject()
                          ->addComponent<BoxCollider>(20.0f, 20.0f)
                          ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                          ->addComponent<ScriptComponent>();
        auto* comboScript = combo->getComponent<ScriptComponent>();
        auto* comboSprite = combo->getComponent<Sprite>();
        comboScript->addBehavior(new DestructorProbe(comboObs, comboScript));
        ObjectReference<GameObject> comboRef(combo);
        runtime.simulateFrame(dt);
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            require(combo->removeComponent(SCRIPT), "Remove before destroy must succeed");
            combo->destroy();
        });
        require(!comboRef && comboObs.onDestroyCount == 1 && comboObs.dtorCount == 1 &&
                    comboObs.dtorScriptSlot == nullptr && comboObs.dtorSpriteSlot == comboSprite &&
                    !comboObs.dtorOwnerHandleInvalid,
                "Same-step script removal + owner destroy must delete retired script before owner");
    }
}

void stagedAndUnregisteredDestructorVisibility() {
    // Unattached standalone ScriptComponent: no owner, no onDestroy, empty behavior lists in dtor.
    {
        DestructorObservation unattachedObs;
        {
            auto script = std::make_unique<ScriptComponent>();
            script->addBehavior(new MarkerBehavior());
            script->addBehavior(new DestructorProbe(unattachedObs, script.get()));
        }
        require(unattachedObs.onDestroyCount == 0 && unattachedObs.dtorCount == 1 &&
                    !unattachedObs.dtorSawOwner && unattachedObs.dtorRawScriptListsEmpty,
                "Unattached ScriptComponent must run destructor cleanly without onDestroy");
    }

    ScopedTempDir tempDir;
    RuntimeOptions options = physicsOnly();
    options.assetRoot = tempDir.path / "assets";

    auto makeProbedObjectJson = [&](int baseId, const std::string& scriptType) {
        nlohmann::json record;
        {
            platformator::Runtime serializerRuntime(options);
            auto* obj = serializerRuntime.createGameObject()
                            ->setName("staged_obj")
                            ->addComponent<BoxCollider>(20.0f, 20.0f)
                            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                            ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                            ->addComponent<ScriptComponent>();
            obj->getComponent<ScriptComponent>()->addBehavior(
                platformator::createRegisteredBehavior(scriptType));
            record = *obj;
        }
        record["id"] = baseId;
        int nextId = baseId + 1;
        for (auto& comp : record["components"]) {
            comp["id"] = nextId++;
        }
        return record;
    };

    const nlohmann::json validProbe0 = makeProbedObjectJson(0, "StagedTeardownProbe");
    const nlohmann::json validProbe10 = makeProbedObjectJson(10, "StagedTeardownProbe");
    nlohmann::json validReplaceRoot = makeProbedObjectJson(0, "StagedReplaceTarget");
    validReplaceRoot["children"] =
        nlohmann::json::array({makeProbedObjectJson(20, "StagedReplaceDriver")});

    // Failed scene staging: SceneBuildContext::~SceneBuildContext deletes staged objects without
    // onDestroy and must clear all component slots before destroying components.
    {
        platformator::Runtime runtime(options);
        auto* survivor = runtime.createGameObject()->setName("survivor");
        const auto badScenePath = tempDir.path / "failed_staging.scene";
        nlohmann::json badObject = validProbe10;
        for (auto& comp : badObject["components"]) {
            if (comp.at("type").get<int>() == static_cast<int>(COLLIDER)) {
                comp["width"] = -5.0f;  // Single-field corruption triggers mid-load failure.
            }
        }
        writeJsonFile(badScenePath, nlohmann::json::array({validProbe0, badObject}));

        DestructorObservation failedSceneObs;
        gStagedObservation = &failedSceneObs;
        bool threw = false;
        try {
            runtime.loadScene(Scene(badScenePath.string()));
        } catch (const std::runtime_error&) {
            threw = true;
        }
        gStagedObservation = nullptr;

        require(threw && runtime.getGameObject("survivor") == survivor,
                "Failed scene staging must throw and preserve the live scene");
        require(failedSceneObs.onDestroyCount == 0 && failedSceneObs.dtorCount == 1 &&
                    failedSceneObs.dtorSawOwner && failedSceneObs.dtorOwnerHandleInvalid &&
                    failedSceneObs.dtorSlotNonNullMask == 0 &&
                    failedSceneObs.dtorScriptSlot == nullptr &&
                    failedSceneObs.dtorSpriteSlot == nullptr &&
                    failedSceneObs.dtorBoxNullWhenSlotClear &&
                    failedSceneObs.dtorGetBehaviorNullWhenSlotClear,
                "Failed scene staging teardown must clear all slots before component destruction");
    }

    // Staged template teardown: freeing a template destroys staged prototype objects without
    // onDestroy and must clear all component slots before destroying components.
    {
        const auto templatePath = tempDir.path / "assets" / "staged_teardown.template.json";
        writeJsonFile(templatePath,
                      nlohmann::json{{"format", "platformator.object-template"},
                                     {"version", 1},
                                     {"root", validProbe0}});

        DestructorObservation templateObs;
        gStagedObservation = &templateObs;
        {
            platformator::Runtime templateRuntime(options);
            Template loaded = templateRuntime.loadTemplate("assets/staged_teardown.template.json");
            require(static_cast<bool>(loaded), "Template must load cleanly");
        }
        gStagedObservation = nullptr;

        require(templateObs.onDestroyCount == 0 && templateObs.dtorCount == 1 &&
                    templateObs.dtorSawOwner && templateObs.dtorOwnerHandleInvalid &&
                    templateObs.dtorSlotNonNullMask == 0 && templateObs.dtorScriptSlot == nullptr &&
                    templateObs.dtorSpriteSlot == nullptr && templateObs.dtorBoxNullWhenSlotClear &&
                    templateObs.dtorGetBehaviorNullWhenSlotClear,
                "Template prototype teardown must clear all slots before component destruction");
    }

    // Staged component replacement: !isLive() replacement in attachComponent must update the slot
    // before deleting the old component so its destructor never observes itself in the slot.
    {
        const auto replaceTemplatePath = tempDir.path / "assets" / "staged_replace.template.json";
        writeJsonFile(replaceTemplatePath,
                      nlohmann::json{{"format", "platformator.object-template"},
                                     {"version", 1},
                                     {"root", validReplaceRoot}});

        StagedReplaceObservation replaceObs;
        gStagedReplaceObservation = &replaceObs;
        {
            platformator::Runtime templateRuntime(options);
            Template loaded = templateRuntime.loadTemplate("assets/staged_replace.template.json");
            require(static_cast<bool>(loaded), "Replacement probe template must load cleanly");
        }
        gStagedReplaceObservation = nullptr;

        require(replaceObs.onDestroyCount == 0 && replaceObs.dtorCount == 1 &&
                    replaceObs.oldScript != nullptr && replaceObs.replacementScript != nullptr &&
                    replaceObs.replacementScript != replaceObs.oldScript &&
                    replaceObs.dtorObservedScriptSlot == replaceObs.replacementScript,
                "Staged component replacement must publish replacement slot before deleting old");
    }
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        for (bool order : {false, true}) {
            for (bool shutdown : {false, true}) {
                hierarchy(order, shutdown);
            }
        }
        subtreeOrderAndIsolation();
        slotsAndFailure(false);
        slotsAndFailure(true);
        destroysHierarchyAfterCurrentReads();
        rejectMutationDuringRetirement();
        wholeObjectDestructorVisibility(false);
        wholeObjectDestructorVisibility(true);
        sceneRetirementDestructorVisibility(false);
        sceneRetirementDestructorVisibility(true);
        standaloneRemovalAndReplacementVisibility(false);
        standaloneRemovalAndReplacementVisibility(true);
        stagedAndUnregisteredDestructorVisibility();
        std::cout << "[PASS] destruction contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
