#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/gameobject.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/runtime.h>
#include <platformator/scene.h>
#include <platformator/behavior.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>
#include <platformator/sprite.h>
#include <platformator/template.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "core/gamemanager.h"
#include "core/proceduralstorage.h"
#include "scopedtempdir.h"
#include "test_support.h"

using namespace test_support;

namespace {

struct ExternalBoxCollider : BoxCollider {
    int extraTag = 42;

    ExternalBoxCollider(GameObject* owner, float w, float h, int tag)
        : BoxCollider(owner, w, h), extraTag(tag) {}

    ~ExternalBoxCollider() override {
        if (destroyedFlag) {
            *destroyedFlag += 1;
        }
    }

    int* destroyedFlag = nullptr;
};

struct ExternalRigidbody : Rigidbody {
    int extraTag = 7;

    ExternalRigidbody(GameObject* owner, BodyType type, bool gravity, int tag)
        : Rigidbody(owner, type, gravity), extraTag(tag) {}

    ~ExternalRigidbody() override {
        if (destroyedFlag) {
            *destroyedFlag += 1;
        }
    }

    int* destroyedFlag = nullptr;
};

struct PooledReplacementExitError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace

template <>
struct ComponentTypeFor<ExternalBoxCollider> : ComponentTypeFor<BoxCollider> {};

template <>
struct ComponentTypeFor<ExternalRigidbody> : ComponentTypeFor<Rigidbody> {};

namespace {

template <typename T>
void requireContiguousSpan(const std::vector<T*>& ptrs, size_t beginIdx, size_t count,
                           const char* label) {
    const auto stride = static_cast<std::ptrdiff_t>(sizeof(T));
    for (size_t i = 0; i + 1 < count; ++i) {
        const auto a = reinterpret_cast<uintptr_t>(ptrs[beginIdx + i]);
        const auto b = reinterpret_cast<uintptr_t>(ptrs[beginIdx + i + 1]);
        require(static_cast<std::ptrdiff_t>(b) - static_cast<std::ptrdiff_t>(a) == stride, label);
    }
}

void testMixedMultiBlockAllocationChurnAndHandles() {
    platformator::Runtime runtime(physicsOnly());
    constexpr size_t kTotal = 300;  // Crosses 32, 64, 128 -> into 256 block.
    std::vector<GameObject*> objects;
    std::vector<Rigidbody*> bodies;
    std::vector<BoxCollider*> boxes;
    std::vector<CircleCollider*> circles;
    std::vector<ObjectReference<GameObject>> objRefs;
    std::vector<ObjectReference<Rigidbody>> bodyRefs;

    objects.reserve(kTotal);
    bodies.reserve(kTotal);
    objRefs.reserve(kTotal);
    bodyRefs.reserve(kTotal);

    for (size_t i = 0; i < kTotal; ++i) {
        auto* obj = runtime.createGameObject();
        obj->setPosition({static_cast<float>(i) * 5.0f, 0.0f});
        if (i % 2 == 0) {
            obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            obj->addComponent<BoxCollider>(10.0f, 10.0f);
            boxes.push_back(obj->getComponent<BoxCollider>());
        } else {
            obj->addComponent<Rigidbody>();
            obj->addComponent<CircleCollider>(5.0f);
            circles.push_back(obj->getComponent<CircleCollider>());
        }
        auto* body = obj->getComponent<Rigidbody>();
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*obj),
                "Live procedural GameObject must be pooled");
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*body),
                "Live procedural Rigidbody must be pooled");
        objects.push_back(obj);
        bodies.push_back(body);
        objRefs.emplace_back(obj);
        bodyRefs.emplace_back(body);
    }

    // Verify 32 -> 64 -> 128 block progressions on GameObject & Rigidbody.
    requireContiguousSpan(objects, 0, 32, "GameObject block 0 (32) must be contiguous");
    requireContiguousSpan(objects, 32, 64, "GameObject block 1 (64) must be contiguous");
    requireContiguousSpan(objects, 96, 128, "GameObject block 2 (128) must be contiguous");
    requireContiguousSpan(objects, 224, 76, "GameObject block 3 (256) prefix must be contiguous");
    requireContiguousSpan(bodies, 0, 32, "Rigidbody block 0 (32) must be contiguous");
    requireContiguousSpan(boxes, 0, 32, "BoxCollider block 0 (32) must be contiguous");
    requireContiguousSpan(circles, 0, 32, "CircleCollider block 0 (32) must be contiguous");

    // Retain the first circle to keep its pool live during churn.
    GameObject* lastRetiredObj = objects[kTotal - 1];
    Rigidbody* lastRetiredBody = bodies[kTotal - 1];
    CircleCollider* lastRetiredCircle = circles.back();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 3; i < kTotal; i += 2) {
            objects[i]->destroy();
        }
    });

    // Surviving pointers & handles stay intact; retired handles expired.
    for (size_t i = 0; i < kTotal; ++i) {
        if (i % 2 == 0 || i == 1) {
            require(objRefs[i].get() == objects[i], "Surviving GameObject handle must stay valid");
            require(bodyRefs[i].get() == bodies[i], "Surviving Rigidbody handle must stay valid");
        } else {
            require(!objRefs[i], "Retired GameObject handle must expire");
            require(!bodyRefs[i], "Retired Rigidbody handle must expire");
        }
    }

    // Global LIFO reuse ahead of unused bump slots.
    auto* reusedObj = runtime.createGameObject();
    reusedObj->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
    reusedObj->addComponent<CircleCollider>(7.0f);
    require(reusedObj == lastRetiredObj, "GameObject must reuse LIFO slot");
    require(reusedObj->getComponent<Rigidbody>() == lastRetiredBody,
            "Rigidbody must reuse LIFO slot");
    require(reusedObj->getComponent<CircleCollider>() == lastRetiredCircle,
            "CircleCollider must reuse LIFO slot");
    // Old handle to lastRetiredObj must remain expired even though memory address was reused.
    require(!objRefs[kTotal - 1], "Stale handle must stay expired after address reuse");
}

void testConstructionRollbackAndLiveReplacement() {
    platformator::Runtime runtime(physicsOnly());
    auto* obj = runtime.createGameObject();
    obj->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
    obj->addComponent<BoxCollider>(10.0f, 10.0f);

    // Failed construction rollback: invalid dimensions throw before ownership transfer,
    // and raw slot returns to pool for immediate reuse.
    auto* firstBox = obj->getComponent<BoxCollider>();
    ObjectReference<BoxCollider> firstBoxRef(firstBox);
    bool threwBox = false;
    try {
        obj->addComponent<BoxCollider>(-5.0f, 10.0f);
    } catch (const std::invalid_argument&) {
        threwBox = true;
    }
    require(threwBox, "Invalid BoxCollider dimensions must throw");
    require(firstBoxRef.get() == firstBox && obj->getComponent<BoxCollider>() == firstBox,
            "Failed construction must not replace existing component");

    bool threwCircle = false;
    try {
        obj->addComponent<CircleCollider>(-1.0f);
    } catch (const std::invalid_argument&) {
        threwCircle = true;
    }
    require(threwCircle, "Invalid CircleCollider radius must throw");
    require(obj->getComponent<BoxCollider>() == firstBox,
            "Failed CircleCollider construction must leave BoxCollider intact");

    // Replacement on live object retires old pooled component and attaches new one.
    obj->addComponent<BoxCollider>(20.0f, 30.0f);
    auto* secondBox = obj->getComponent<BoxCollider>();
    require(!firstBoxRef && secondBox && secondBox != firstBox && secondBox->getWidth() == 20.0f,
            "Replacement must retire old pooled BoxCollider and install new one");
}

void testPooledColliderReplacementExitThrow() {
    // Establish one real contact with a scripted survivor, then replace the other collider
    // while idle with a smaller pooled BoxCollider that no longer overlaps. Throwing from
    // onCollisionExit exercises the release point in GameObject::attachPooledComponent.
    struct ExitThrowListener : test_support::Behavior {
        ObjectReference<GameObject> targetRef;
        ObjectReference<BoxCollider> oldBoxRef;
        float expectedNewWidth;
        float expectedNewHeight;
        bool throwOnExit = true;
        int enterCount = 0;
        int exitCount = 0;
        bool sawNewSlot = false;
        bool sawExpiredOldRef = false;
        bool sawDistinctOther = false;

        ExitThrowListener(GameObject* target, BoxCollider* oldBox, float newW, float newH)
            : targetRef(target),
              oldBoxRef(oldBox),
              expectedNewWidth(newW),
              expectedNewHeight(newH) {}

        void onCollisionEnter(const Collision*, Collider*, double) override {
            ++enterCount;
        }

        void onCollisionExit(Collider* other, double) override {
            ++exitCount;
            if (throwOnExit) {
                sawExpiredOldRef = !oldBoxRef;
                auto* currentBox =
                    targetRef ? targetRef->getComponent<BoxCollider>() : nullptr;
                sawNewSlot = currentBox != nullptr &&
                             currentBox->getWidth() == expectedNewWidth &&
                             currentBox->getHeight() == expectedNewHeight;
                sawDistinctOther = (other != currentBox);
                throw PooledReplacementExitError("onCollisionExit failure during pooled replacement");
            }
        }
    };

    platformator::Runtime runtime(physicsOnly());
    constexpr float kSmallSize = 6.0f;
    auto* survivor = runtime.createGameObject()
                         ->setPosition({0.0f, 0.0f})
                         ->addComponent<Rigidbody>(BodyType::STATIC, false)
                         ->addComponent<BoxCollider>(40.0f, 40.0f)
                         ->addComponent<ScriptComponent>();
    auto* target = runtime.createGameObject()
                       ->setPosition({25.0f, 0.0f})
                       ->addComponent<Rigidbody>(BodyType::STATIC, false);
    auto* listener = new ExitThrowListener(target, nullptr, kSmallSize, kSmallSize);
    survivor->getComponent<ScriptComponent>()->addBehavior(listener);

    target->addComponent<BoxCollider>(40.0f, 40.0f);
    auto* oldTargetBox = target->getComponent<BoxCollider>();
    require(!platformator_detail::ProceduralStorage::isHeapOwned(*oldTargetBox),
            "Initial target BoxCollider must be pooled");
    ObjectReference<BoxCollider> oldTargetBoxRef(oldTargetBox);
    listener->oldBoxRef = oldTargetBoxRef;

    runtime.simulateFrame(dt);
    require(listener->enterCount == 1 && listener->exitCount == 0,
            "Expected one active contact before pooled BoxCollider replacement");

    bool reconcileThrew = false;
    try {
        target->addComponent<BoxCollider>(kSmallSize, kSmallSize);
    } catch (const PooledReplacementExitError&) {
        reconcileThrew = true;
    }
    require(reconcileThrew && listener->exitCount == 1,
            "Pooled BoxCollider replacement must run onCollisionExit once and rethrow");
    require(listener->sawExpiredOldRef && listener->sawNewSlot && listener->sawDistinctOther,
            "onCollisionExit must observe expired old reference and new BoxCollider slot");
    require(!oldTargetBoxRef, "Old BoxCollider reference must remain expired after throw");

    auto* newTargetBox = target->getComponent<BoxCollider>();
    require(newTargetBox != nullptr && newTargetBox->getWidth() == kSmallSize &&
                newTargetBox->getHeight() == kSmallSize,
            "New BoxCollider must remain installed after exit callback throw");
    require(!platformator_detail::ProceduralStorage::isHeapOwned(*newTargetBox),
            "Replacement BoxCollider must remain pooled");
    ObjectReference<BoxCollider> newTargetBoxRef(newTargetBox);
    require(newTargetBoxRef.get() == newTargetBox,
            "Replacement BoxCollider handle must remain valid after exit callback throw");

    // Verify no duplicate exit while separated, then confirm the replacement stays registered.
    runtime.simulateFrame(dt);
    require(listener->enterCount == 1 && listener->exitCount == 1,
            "Separated replacement must not emit a duplicate exit or spurious enter");

    listener->throwOnExit = false;
    target->setPosition({22.0f, 0.0f});  // x in [19, 25] overlaps survivor x in [-20, 20].
    runtime.simulateFrame(dt);
    require(listener->enterCount == 2 && listener->exitCount == 1,
            "Replacement pooled BoxCollider must remain registered and generate new contacts");

    // Exercise subsequent removal and shutdown.
    require(target->removeComponent(COLLIDER), "Removing replacement BoxCollider must succeed");
    require(!newTargetBoxRef && target->getComponent<BoxCollider>() == nullptr,
            "Removed replacement BoxCollider must clear slot and expire handle");
    require(listener->exitCount == 2,
            "Removing active replacement BoxCollider must emit exactly one exit");
    runtime.simulateFrame(dt);
    require(listener->exitCount == 2, "Post-removal step must not emit a duplicate exit");
}

void testExternalSubclassesRawAndMixedOwnership() {
    int extBoxDestroys = 0;
    int extBodyDestroys = 0;
    ScopedTempDir temp;
    const auto& tmpRoot = temp.path;
    {
        auto opts = physicsOnly();
        opts.assetRoot = (tmpRoot / "assets").string();
        platformator::Runtime runtime(opts);

        // Pooled GameObject with external subclasses (heap-owned).
        auto* obj1 = runtime.createGameObject();
        obj1->addComponent<ExternalRigidbody>(BodyType::DYNAMIC, false, 99);
        obj1->addComponent<ExternalBoxCollider>(14.0f, 14.0f, 77);
        auto* extBody = static_cast<ExternalRigidbody*>(obj1->getComponent<Rigidbody>());
        auto* extBox = static_cast<ExternalBoxCollider*>(obj1->getComponent<BoxCollider>());
        extBody->destroyedFlag = &extBodyDestroys;
        extBox->destroyedFlag = &extBoxDestroys;
        require(platformator_detail::ProceduralStorage::isHeapOwned(*extBody),
                "External Rigidbody subclass must stay heap-owned");
        require(platformator_detail::ProceduralStorage::isHeapOwned(*extBox),
                "External BoxCollider subclass must stay heap-owned");

        // Pooled GameObject with raw-attached BoxCollider (heap-owned).
        auto* obj2 = runtime.createGameObject();
        auto* rawBox = new BoxCollider(nullptr, 8.0f, 8.0f);
        obj2->addComponent(rawBox);
        require(platformator_detail::ProceduralStorage::isHeapOwned(*rawBox),
                "Raw-attached component must stay heap-owned");

        // Scene-loaded GameObject (heap-owned) + later pooled component (mixed ownership).
        const auto tmpScene = tmpRoot / "test.scene";
        {
            auto* src = runtime.createGameObject();
            src->setName("scene_entity")->addComponent<Rigidbody>(BodyType::STATIC, false);
            Scene outScene(tmpScene.string());
            runtime.saveScene(outScene);
        }
        Scene inScene(tmpScene.string());
        runtime.loadScene(inScene);
        std::filesystem::remove(tmpScene);

        auto* loaded = runtime.getGameObject("scene_entity");
        require(loaded != nullptr, "Loaded scene object must exist");
        require(platformator_detail::ProceduralStorage::isHeapOwned(*loaded),
                "Scene-loaded GameObject must remain heap-owned");
        require(
            platformator_detail::ProceduralStorage::isHeapOwned(*loaded->getComponent<Rigidbody>()),
            "Scene-loaded Rigidbody must remain heap-owned");
        // Add a live procedural pooled BoxCollider onto the heap-owned scene object.
        loaded->addComponent<BoxCollider>(16.0f, 16.0f);
        require(!platformator_detail::ProceduralStorage::isHeapOwned(
                    *loaded->getComponent<BoxCollider>()),
                "Procedural BoxCollider added to scene object must be pooled");

        // Template-instantiated GameObject (pooled) + later pooled component.
        {
            std::ofstream out(tmpRoot / "assets" / "tpl_entity.template");
            out << R"({"format":"platformator.object-template","version":1,"name":"tpl_entity","root":{"id":0,"name":"tpl_entity","tag":"","active":true,"position":{"x":0,"y":0},"scale":{"x":1,"y":1},"rotation":0,"components":[],"children":[]},"reference_bindings":[]})";
        }
        auto tpl = runtime.loadTemplate("assets/tpl_entity.template");
        auto* cloned = tpl.instantiate();
        require(cloned != nullptr && !platformator_detail::ProceduralStorage::isHeapOwned(*cloned),
                "Template-instantiated GameObject must be pooled");
        cloned->addComponent<CircleCollider>(9.0f);
        require(!platformator_detail::ProceduralStorage::isHeapOwned(
                    *cloned->getComponent<CircleCollider>()),
                "Procedural CircleCollider added to template instance must be pooled");
    }
    require(extBoxDestroys == 1 && extBodyDestroys == 1,
            "External subclasses must be destroyed exactly once");
}

void testReleaseAfterLastSurvivor() {
    platformator::Runtime runtime(physicsOnly());
    constexpr size_t kCount = 1024;
    std::vector<GameObject*> objs;
    objs.reserve(kCount);
    for (size_t i = 0; i < kCount; ++i) {
        auto* o = runtime.createGameObject();
        o->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
        o->addComponent<BoxCollider>(10.0f, 10.0f);
        objs.push_back(o);
    }

    // Retire 1,023 leaving 1 survivor: pool must retain blocks and reuse LIFO slot.
    GameObject* lastRetired = objs.back();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 1; i < kCount; ++i) {
            objs[i]->destroy();
        }
    });
    auto* probe = runtime.createGameObject();
    probe->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
    probe->addComponent<BoxCollider>(10.0f, 10.0f);
    require(probe == lastRetired,
            "While a survivor exists, pool must retain blocks and reuse LIFO slot");

    // Retire the last two objects so liveCount reaches 0 -> all blocks must be released.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        objs[0]->destroy();
        probe->destroy();
    });

    // Adjacent allocations can abut. Only assert adjacency inside a block.
    std::vector<GameObject*> fresh;
    fresh.reserve(33);
    for (size_t i = 0; i < 33; ++i) {
        fresh.push_back(runtime.createGameObject());
    }
    requireContiguousSpan(fresh, 0, 32,
                          "Fresh block 0 after release must have 32 contiguous slots");
}


std::filesystem::path findWorkspaceRelativePath(const std::filesystem::path& relativePath) {
    auto search = std::filesystem::current_path();
    while (true) {
        auto candidate = search / relativePath;
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        if (!search.has_parent_path() || search.parent_path() == search) {
            break;
        }
        search = search.parent_path();
    }
    throw std::runtime_error("Could not locate workspace path: " + relativePath.string());
}

void writeJsonFile(const std::filesystem::path& path, const nlohmann::json& j) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << j.dump(2);
}

nlohmann::json makeTemplateObject(int id, const std::string& name, const Eigen::Vector2f& pos,
                                  float rot, const Eigen::Vector2f& scale,
                                  const nlohmann::json& components,
                                  const nlohmann::json& children = nlohmann::json::array()) {
    return {{"id", id},
            {"name", name},
            {"tag", name + "_tag"},
            {"active", true},
            {"position", {{"x", pos.x()}, {"y", pos.y()}}},
            {"scale", {{"x", scale.x()}, {"y", scale.y()}}},
            {"rotation", rot},
            {"components", components},
            {"children", children}};
}

nlohmann::json makeTemplateDoc(const std::string& name, const nlohmann::json& root) {
    return {{"format", "platformator.object-template"},
            {"version", 1},
            {"name", name},
            {"root", root},
            {"reference_bindings", nlohmann::json::array()}};
}

nlohmann::json makeRigidbodyJson(int id, BodyType bodyType, bool gravity, float mass,
                                 const Eigen::Vector2f& velocity = {0.0f, 0.0f},
                                 const Eigen::Vector2f& force = {0.0f, 0.0f},
                                 float angularVelocity = 0.0f, float torque = 0.0f,
                                 float friction = 1.0f, float restitution = 0.0f) {
    return {{"id", id},
            {"type", ComponentType::RIGID_BODY},
            {"bodyType", static_cast<int>(bodyType)},
            {"gravity", gravity},
            {"mass", mass},
            {"velocity", {{"x", velocity.x()}, {"y", velocity.y()}}},
            {"force", {{"x", force.x()}, {"y", force.y()}}},
            {"angularVelocity", angularVelocity},
            {"torque", torque},
            {"friction", friction},
            {"restitution", restitution}};
}

nlohmann::json makeBoxColliderJson(int id, float width, float height,
                                   const Eigen::Vector2f& offset = {0.0f, 0.0f},
                                   bool trigger = false, uint64_t group = 1, uint64_t mask = 1) {
    return {{"id", id},
            {"type", ComponentType::COLLIDER},
            {"colliderType", static_cast<int>(ColliderType::BoxCollider)},
            {"width", width},
            {"height", height},
            {"offset", {{"x", offset.x()}, {"y", offset.y()}}},
            {"trigger", trigger},
            {"collisionGroup", group},
            {"collisionMask", mask}};
}

nlohmann::json makeCircleColliderJson(int id, float radius,
                                      const Eigen::Vector2f& offset = {0.0f, 0.0f},
                                      bool trigger = false, uint64_t group = 1, uint64_t mask = 1) {
    return {{"id", id},
            {"type", ComponentType::COLLIDER},
            {"colliderType", static_cast<int>(ColliderType::CircleCollider)},
            {"radius", radius},
            {"offset", {{"x", offset.x()}, {"y", offset.y()}}},
            {"trigger", trigger},
            {"collisionGroup", group},
            {"collisionMask", mask}};
}

void requireFreshBlock0ForObjectsAndBodies(platformator::Runtime& runtime, const char* context) {
    std::vector<GameObject*> freshObjs;
    std::vector<Rigidbody*> freshBodies;
    freshObjs.reserve(32);
    freshBodies.reserve(32);
    for (size_t i = 0; i < 32; ++i) {
        auto* o = runtime.createGameObject();
        o->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
        freshObjs.push_back(o);
        freshBodies.push_back(o->getComponent<Rigidbody>());
    }
    requireContiguousSpan(freshObjs, 0, 32, context);
    requireContiguousSpan(freshBodies, 0, 32, context);
    runtime.clearScene();
}

class TemplateParityBehavior : public ::Behavior {
   public:
    ObjectReference<GameObject> childRef;
    ObjectReference<Rigidbody> rootBodyRef;
    ObjectReference<BoxCollider> rootBoxRef;
    ObjectReference<CircleCollider> childCircleRef;

    SERIALIZABLE_SCRIPT(TemplateParityBehavior, childRef, rootBodyRef, rootBoxRef, childCircleRef)
};

class ThrowingResolveAssetsBehavior : public ::Behavior {
   public:
    inline static bool shouldThrow = false;

    std::string getTypeName() const override {
        return "ThrowingResolveAssetsBehavior";
    }

    ::Behavior* clone() const override {
        return new ThrowingResolveAssetsBehavior(*this);
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json::object();
    }

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}

    void resolveTemplateAssets(platformator::ReferenceResolver&) override {
        if (shouldThrow) {
            throw std::runtime_error("Injected resolveTemplateAssets failure");
        }
    }
};

class ThrowingCloneBehavior : public ::Behavior {
   public:
    inline static bool shouldThrow = false;

    std::string getTypeName() const override {
        return "ThrowingCloneBehavior";
    }

    ::Behavior* clone() const override {
        if (shouldThrow) {
            throw std::runtime_error("Injected Behavior::clone failure");
        }
        return new ThrowingCloneBehavior(*this);
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json::object();
    }

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}
};

class PostRegThrowBehavior : public ::Behavior {
   public:
    inline static bool shouldThrow = false;
    inline static int destroys = 0;
    inline static platformator::ObjectHandle lastHandle{};

    std::string getTypeName() const override {
        return "PostRegThrowBehavior";
    }

    ::Behavior* clone() const override {
        return new PostRegThrowBehavior(*this);
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json::object();
    }

    void deserialize(const nlohmann::json&) override {}

    void onDestroy() override {
        ++destroys;
    }

    void resolveReferences(platformator::ReferenceResolver&) override {
        if (shouldThrow && getGameObject()->getLifecycle() == ObjectLifecycle::Live) {
            lastHandle = getGameObject()->getHandle();
            throw std::runtime_error("Injected post-registration resolveReferences failure");
        }
    }
};

class StagedMutatePooledBehavior : public ::Behavior {
   public:
    inline static bool throwAfterMutation = false;

    std::string getTypeName() const override {
        return "StagedMutatePooledBehavior";
    }

    ::Behavior* clone() const override {
        return new StagedMutatePooledBehavior(*this);
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json::object();
    }

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}

    void resolveTemplateAssets(platformator::ReferenceResolver&) override {
        auto* owner = getGameObject();
        require(owner->getLifecycle() == ObjectLifecycle::Staged,
                "resolveTemplateAssets must run while clone is Staged");
        if (owner->getName() == "StagedRoot") {
            auto* oldBox = owner->getComponent<BoxCollider>();
            auto* oldBody = owner->getComponent<Rigidbody>();
            require(oldBox && !platformator_detail::ProceduralStorage::isHeapOwned(*oldBox),
                    "StagedRoot initial BoxCollider must be pooled");
            require(oldBody && !platformator_detail::ProceduralStorage::isHeapOwned(*oldBody),
                    "StagedRoot initial Rigidbody must be pooled");
            owner->addComponent<BoxCollider>(30.0f, 40.0f);
            owner->addComponent<Rigidbody>(BodyType::KINEMATIC, false);
        } else if (owner->getName() == "StagedChild") {
            auto* oldCircle = owner->getComponent<CircleCollider>();
            auto* oldBody = owner->getComponent<Rigidbody>();
            require(oldCircle && !platformator_detail::ProceduralStorage::isHeapOwned(*oldCircle),
                    "StagedChild initial CircleCollider must be pooled");
            require(oldBody && !platformator_detail::ProceduralStorage::isHeapOwned(*oldBody),
                    "StagedChild initial Rigidbody must be pooled");
            require(owner->removeComponent(COLLIDER), "StagedChild removeComponent(COLLIDER)");
            require(owner->removeComponent(RIGID_BODY), "StagedChild removeComponent(RIGID_BODY)");
            if (throwAfterMutation) {
                throw std::runtime_error("Injected failure after staged pooled mutation");
            }
        }
    }
};

struct P4b5TestBehaviorRegistrar {
    P4b5TestBehaviorRegistrar() {
        platformator::registerScriptFactory("ThrowingResolveAssetsBehavior",
                                            []() -> ::Behavior* {
                                                return new ThrowingResolveAssetsBehavior();
                                            });
        platformator::registerScriptFactory("ThrowingCloneBehavior", []() -> ::Behavior* {
            return new ThrowingCloneBehavior();
        });
        platformator::registerScriptFactory("PostRegThrowBehavior", []() -> ::Behavior* {
            return new PostRegThrowBehavior();
        });
        platformator::registerScriptFactory("StagedMutatePooledBehavior", []() -> ::Behavior* {
            return new StagedMutatePooledBehavior();
        });
    }
} gP4b5TestBehaviorRegistrar;

void testTemplatePrototypeStaysHeapAndClearSceneReleasesPools() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    const auto child = makeTemplateObject(
        10, "Child", {4.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(11, BodyType::DYNAMIC, false, 1.0f),
                               makeCircleColliderJson(12, 3.0f)}));
    const auto root = makeTemplateObject(
        1, "Root", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                               makeBoxColliderJson(3, 8.0f, 8.0f)}),
        nlohmann::json::array({child}));
    writeJsonFile(temp.path / "assets" / "two_node.pttemplate", makeTemplateDoc("TwoNode", root));

    platformator::Runtime runtime(opts);
    auto tpl = runtime.loadTemplate("assets/two_node.pttemplate");

    // Instantiate 40 clones -> 80 GameObjects, 80 Rigidbodies, 40 BoxColliders, 40 CircleColliders
    // (crosses block 0's 32-slot boundary into block 1 in all four typed pools).
    for (int i = 0; i < 40; ++i) {
        auto* inst = tpl.instantiate({static_cast<float>(i) * 20.0f, 0.0f});
        require(inst != nullptr && !platformator_detail::ProceduralStorage::isHeapOwned(*inst),
                "Template root instance must be pooled");
    }

    // clearScene() while keeping the Template handle loaded in AssetStore.
    runtime.clearScene();

    // If cached prototypes pinned any pooled slot or clearScene() failed to release empty blocks,
    // LIFO free-list reuse from block 1 would break fresh 32-slot block-0 contiguity.
    std::vector<GameObject*> freshObjs;
    std::vector<Rigidbody*> freshBodies;
    std::vector<BoxCollider*> freshBoxes;
    std::vector<CircleCollider*> freshCircles;
    for (size_t i = 0; i < 32; ++i) {
        auto* o = runtime.createGameObject();
        o->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
        o->addComponent<BoxCollider>(5.0f, 5.0f);
        freshObjs.push_back(o);
        freshBodies.push_back(o->getComponent<Rigidbody>());
        freshBoxes.push_back(o->getComponent<BoxCollider>());
    }
    for (size_t i = 0; i < 32; ++i) {
        auto* o = runtime.createGameObject();
        o->addComponent<CircleCollider>(4.0f);
        freshCircles.push_back(o->getComponent<CircleCollider>());
    }
    requireContiguousSpan(freshObjs, 0, 32,
                          "GameObject pool must release all blocks while Template stays cached");
    requireContiguousSpan(freshBodies, 0, 32,
                          "Rigidbody pool must release all blocks while Template stays cached");
    requireContiguousSpan(freshBoxes, 0, 32,
                          "BoxCollider pool must release all blocks while Template stays cached");
    requireContiguousSpan(freshCircles, 0, 32,
                          "CircleCollider pool must release all blocks while Template stays cached");

    // Template handle remains cached and instantiable after clearScene().
    auto* afterClear = tpl.instantiate({5.0f, 6.0f});
    require(afterClear != nullptr && afterClear->getChildren().size() == 1 &&
                !platformator_detail::ProceduralStorage::isHeapOwned(*afterClear),
            "Cached Template handle must remain valid and pooled after clearScene()");
}

void testTemplatePooledOwnershipAndPropertyParity() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    const auto childStatic = makeTemplateObject(
        20, "StaticChild", {3.0f, -4.0f}, 0.75f, {1.5f, 2.5f},
        nlohmann::json::array({makeRigidbodyJson(21, BodyType::STATIC, false, 0.0f, {0.0f, 0.0f},
                                                 {0.0f, 0.0f}, 0.0f, 0.0f, 0.8f, 0.25f),
                               makeCircleColliderJson(22, 7.5f, {-0.75f, 1.25f}, false, 0x20,
                                                      0x15)}));
    const auto childKinematic = makeTemplateObject(
        30, "KinematicChild", {-6.0f, 2.0f}, -0.25f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(31, BodyType::KINEMATIC, false, 2.0f,
                                                 {-4.0f, 5.0f}, {0.0f, 0.0f}, -0.5f, 0.0f, 0.2f,
                                                 0.9f)}));
    const auto root = makeTemplateObject(
        1, "ParityRoot", {1.0f, 2.0f}, 0.5f, {2.0f, 3.0f},
        nlohmann::json::array(
            {makeRigidbodyJson(2, BodyType::DYNAMIC, false, 4.5f, {12.5f, -3.25f}, {10.0f, -20.0f},
                               1.75f, -2.5f, 0.35f, 0.65f),
             makeBoxColliderJson(3, 14.0f, 6.0f, {1.5f, -2.5f}, true, 0x10, 0x35),
             {{"id", 4},
              {"type", ComponentType::CAMERA},
              {"width", 640.0f},
              {"height", 360.0f}},
             {{"id", 5},
              {"type", ComponentType::SCRIPT},
              {"behaviors", nlohmann::json::array({{{"type", "TemplateParityBehavior"},
                                                    {"childRef", 20},
                                                    {"rootBodyRef", 2},
                                                    {"rootBoxRef", 3},
                                                    {"childCircleRef", 22}}})}}}),
        nlohmann::json::array({childStatic, childKinematic}));

    writeJsonFile(temp.path / "assets" / "parity.pttemplate", makeTemplateDoc("Parity", root));

    int extBodyDestroys = 0;
    int extBoxDestroys = 0;
    {
        platformator::Runtime runtime(opts);
        auto tpl = runtime.loadTemplate("assets/parity.pttemplate");
        auto* inst = tpl.instantiate({100.0f, 50.0f}, 0.25f);
        require(inst != nullptr && inst->getChildren().size() == 2,
                "Parity template must instantiate root + 2 children");

        auto* cStatic = inst->getChildren()[0];
        auto* cKin = inst->getChildren()[1];
        auto* rootBody = inst->getComponent<Rigidbody>();
        auto* rootBox = inst->getComponent<BoxCollider>();
        auto* rootCamera = inst->getComponent<Camera>();
        auto* rootScript = inst->getComponent<ScriptComponent>();
        auto* staticBody = cStatic->getComponent<Rigidbody>();
        auto* childCircle = cStatic->getComponent<CircleCollider>();
        auto* kinBody = cKin->getComponent<Rigidbody>();

        // Ownership checks: pooled for exact GameObject/Rigidbody/BoxCollider/CircleCollider,
        // heap for Camera and ScriptComponent.
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*inst) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*cStatic) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*cKin),
                "All template clone GameObjects must be pooled");
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*rootBody) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*staticBody) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*kinBody),
                "All exact template clone Rigidbodies must be pooled");
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*rootBox) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*childCircle),
                "Exact template clone BoxCollider and CircleCollider must be pooled");
        require(rootCamera != nullptr && rootScript != nullptr &&
                    platformator_detail::ProceduralStorage::isHeapOwned(*rootCamera) &&
                    platformator_detail::ProceduralStorage::isHeapOwned(*rootScript),
                "Camera and ScriptComponent clones must stay heap-owned");

        // Exact property parity: root Rigidbody (DYNAMIC).
        require(rootBody->getBodyType() == BodyType::DYNAMIC && !rootBody->getGravity(),
                "Root Rigidbody bodyType/gravity mismatch");
        require(rootBody->getMass() == 4.5f && rootBody->getFriction() == 0.35f &&
                    rootBody->getRestitution() == 0.65f,
                "Root Rigidbody mass/friction/restitution mismatch");
        require(rootBody->getVelocity() == Eigen::Vector2f(12.5f, -3.25f) &&
                    rootBody->getForce() == Eigen::Vector2f(10.0f, -20.0f),
                "Root Rigidbody velocity/force mismatch");
        require(rootBody->getAngularVelocity() == 1.75f && rootBody->getTorque() == -2.5f,
                "Root Rigidbody angularVelocity/torque mismatch");

        // Exact property parity: root BoxCollider (unscaled + scaled).
        require(rootBox->getWidthWithoutScale() == 14.0f &&
                    rootBox->getHeightWithoutScale() == 6.0f && rootBox->getWidth() == 28.0f &&
                    rootBox->getHeight() == 18.0f,
                "Root BoxCollider dimensions/scale mismatch");
        require(rootBox->getOffset() == Eigen::Vector2f(1.5f, -2.5f) && rootBox->getIsTrigger() &&
                    rootBox->getCollisionGroup() == 0x10 && rootBox->getCollisionMask() == 0x35,
                "Root BoxCollider offset/trigger/group/mask mismatch");

        // Exact property parity: child Static Rigidbody + CircleCollider.
        require(staticBody->getBodyType() == BodyType::STATIC && !staticBody->getGravity() &&
                    staticBody->getMass() == 0.0f && staticBody->getFriction() == 0.8f &&
                    staticBody->getRestitution() == 0.25f,
                "Static child Rigidbody parity mismatch");
        require(childCircle->getRadiusWithoutScale() == 7.5f &&
                    childCircle->getRadius() == 7.5f * 2.5f &&
                    childCircle->getOffset() == Eigen::Vector2f(-0.75f, 1.25f) &&
                    !childCircle->getIsTrigger() && childCircle->getCollisionGroup() == 0x20 &&
                    childCircle->getCollisionMask() == 0x15,
                "Child CircleCollider parity mismatch");

        // Exact property parity: child Kinematic Rigidbody.
        require(kinBody->getBodyType() == BodyType::KINEMATIC && !kinBody->getGravity() &&
                    kinBody->getMass() == 2.0f &&
                    kinBody->getVelocity() == Eigen::Vector2f(-4.0f, 5.0f) &&
                    kinBody->getAngularVelocity() == -0.5f && kinBody->getFriction() == 0.2f &&
                    kinBody->getRestitution() == 0.9f,
                "Kinematic child Rigidbody parity mismatch");

        // Hierarchy transforms & internal ObjectReference remapping.
        require(inst->getPosition() == Eigen::Vector2f(100.0f, 50.0f) &&
                    inst->getRotation() == 0.25f &&
                    cStatic->getLocalPosition() == Eigen::Vector2f(3.0f, -4.0f) &&
                    cStatic->getPosition() == Eigen::Vector2f(103.0f, 46.0f),
                "Cloned hierarchy transform mismatch");
        auto* parityBehavior =
            dynamic_cast<TemplateParityBehavior*>(rootScript->getPendingBehaviors().front());
        require(parityBehavior != nullptr && parityBehavior->childRef.get() == cStatic &&
                    parityBehavior->rootBodyRef.get() == rootBody &&
                    parityBehavior->rootBoxRef.get() == rootBox &&
                    parityBehavior->childCircleRef.get() == childCircle,
                "Internal template references must remap to pooled clones");

        // Mixed external subclasses attached onto a pooled template clone stay heap-owned.
        auto* inst2 = tpl.instantiate({200.0f, 50.0f});
        inst2->addComponent<ExternalRigidbody>(BodyType::DYNAMIC, false, 11);
        inst2->addComponent<ExternalBoxCollider>(9.0f, 9.0f, 22);
        auto* extRb = static_cast<ExternalRigidbody*>(inst2->getComponent<Rigidbody>());
        auto* extBox = static_cast<ExternalBoxCollider*>(inst2->getComponent<BoxCollider>());
        extRb->destroyedFlag = &extBodyDestroys;
        extBox->destroyedFlag = &extBoxDestroys;
        require(platformator_detail::ProceduralStorage::isHeapOwned(*extRb) &&
                    platformator_detail::ProceduralStorage::isHeapOwned(*extBox),
                "External subclasses attached to pooled template clone must stay heap-owned");
    }
    require(extBodyDestroys == 1 && extBoxDestroys == 1,
            "External subclasses on pooled template clone must be destroyed once");
}

void testTemplatePreRegistrationRollbackAndPoolRelease() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    // Case A: Throw during resolveTemplateAssets on a 2-node template.
    {
        const auto child = makeTemplateObject(
            10, "Child", {2.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
            nlohmann::json::array({makeRigidbodyJson(11, BodyType::DYNAMIC, false, 1.0f),
                                   makeCircleColliderJson(12, 3.0f),
                                   {{"id", 13},
                                    {"type", ComponentType::SCRIPT},
                                    {"behaviors", nlohmann::json::array(
                                                      {{{"type", "ThrowingResolveAssetsBehavior"}}})}}}));
        const auto root = makeTemplateObject(
            1, "Root", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
            nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                                   makeBoxColliderJson(3, 6.0f, 6.0f)}),
            nlohmann::json::array({child}));
        writeJsonFile(temp.path / "assets" / "throw_assets.pttemplate",
                      makeTemplateDoc("ThrowAssets", root));

        platformator::Runtime runtime(opts);
        ThrowingResolveAssetsBehavior::shouldThrow = false;
        auto tpl = runtime.loadTemplate("assets/throw_assets.pttemplate");
        ThrowingResolveAssetsBehavior::shouldThrow = true;
        bool threw = false;
        try {
            tpl.instantiate();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowingResolveAssetsBehavior::shouldThrow = false;
        require(threw, "resolveTemplateAssets failure must propagate");
        require(runtime.getAllGameObjects().empty(),
                "Failed resolveTemplateAssets must leave zero live objects");
        requireFreshBlock0ForObjectsAndBodies(
            runtime, "Pre-registration resolveTemplateAssets rollback must release empty pools");
    }

    // Case B: Throw during Component::clone() on child of a 2-node template.
    {
        const auto child = makeTemplateObject(
            10, "Child", {2.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
            nlohmann::json::array({makeRigidbodyJson(11, BodyType::DYNAMIC, false, 1.0f),
                                   makeCircleColliderJson(12, 3.0f),
                                   {{"id", 13},
                                    {"type", ComponentType::SCRIPT},
                                    {"behaviors", nlohmann::json::array(
                                                      {{{"type", "ThrowingCloneBehavior"}}})}}}));
        const auto root = makeTemplateObject(
            1, "Root", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
            nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                                   makeBoxColliderJson(3, 6.0f, 6.0f)}),
            nlohmann::json::array({child}));
        writeJsonFile(temp.path / "assets" / "throw_clone.pttemplate",
                      makeTemplateDoc("ThrowClone", root));

        platformator::Runtime runtime(opts);
        ThrowingCloneBehavior::shouldThrow = false;
        auto tpl = runtime.loadTemplate("assets/throw_clone.pttemplate");
        ThrowingCloneBehavior::shouldThrow = true;
        bool threw = false;
        try {
            tpl.instantiate();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowingCloneBehavior::shouldThrow = false;
        require(threw, "Behavior::clone() failure must propagate");
        require(runtime.getAllGameObjects().empty(),
                "Failed clone() must leave zero live objects");
        requireFreshBlock0ForObjectsAndBodies(
            runtime, "Pre-registration clone() rollback must release empty pools");
    }
}

void testTemplatePostRegistrationRollbackAndPoolRelease() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    const auto child = makeTemplateObject(
        10, "Child", {2.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(11, BodyType::DYNAMIC, false, 1.0f),
                               makeCircleColliderJson(12, 3.0f)}));
    const auto root = makeTemplateObject(
        1, "Root", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                               makeBoxColliderJson(3, 6.0f, 6.0f),
                               {{"id", 4},
                                {"type", ComponentType::SCRIPT},
                                {"behaviors", nlohmann::json::array(
                                                  {{{"type", "PostRegThrowBehavior"}}})}}}),
        nlohmann::json::array({child}));
    writeJsonFile(temp.path / "assets" / "post_reg.pttemplate", makeTemplateDoc("PostReg", root));

    platformator::Runtime runtime(opts);
    PostRegThrowBehavior::shouldThrow = false;
    PostRegThrowBehavior::destroys = 0;
    auto tpl = runtime.loadTemplate("assets/post_reg.pttemplate");

    // Case A: Throw during resolveBuildReferences after registration.
    PostRegThrowBehavior::shouldThrow = true;
    bool threwRef = false;
    try {
        tpl.instantiate();
    } catch (const std::runtime_error&) {
        threwRef = true;
    }
    PostRegThrowBehavior::shouldThrow = false;
    require(threwRef, "Post-registration resolveReferences throw must propagate");
    require(PostRegThrowBehavior::destroys == 0,
            "Post-registration rollback must suppress onDestroy()");
    require(runtime.getAllGameObjects().empty(),
            "Post-registration resolveReferences rollback must leave zero live objects");
    requireFreshBlock0ForObjectsAndBodies(
        runtime, "Post-registration resolveReferences rollback must release empty pools");

    // Case B: Out-of-range grid projection throw inside flushIfIdle().
    PostRegThrowBehavior::destroys = 0;
    bool threwRange = false;
    try {
        tpl.instantiate({1e15f, 0.0f});
    } catch (const std::out_of_range&) {
        threwRange = true;
    }
    require(threwRange, "Out-of-range grid projection must throw std::out_of_range");
    require(PostRegThrowBehavior::destroys == 0,
            "Out-of-range flushIfIdle rollback must suppress onDestroy()");
    require(runtime.getAllGameObjects().empty(),
            "Out-of-range flushIfIdle rollback must leave zero live objects");
    requireFreshBlock0ForObjectsAndBodies(
        runtime, "Post-registration flushIfIdle rollback must release empty pools");
}

void testTemplateStagedComponentReplacementAndRemoval() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    const auto child = makeTemplateObject(
        10, "StagedChild", {4.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(11, BodyType::DYNAMIC, false, 1.0f),
                               makeCircleColliderJson(12, 5.0f),
                               {{"id", 13},
                                {"type", ComponentType::SCRIPT},
                                {"behaviors", nlohmann::json::array(
                                                  {{{"type", "StagedMutatePooledBehavior"}}})}}}));
    const auto root = makeTemplateObject(
        1, "StagedRoot", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                               makeBoxColliderJson(3, 8.0f, 8.0f),
                               {{"id", 4},
                                {"type", ComponentType::SCRIPT},
                                {"behaviors", nlohmann::json::array(
                                                  {{{"type", "StagedMutatePooledBehavior"}}})}}}),
        nlohmann::json::array({child}));
    writeJsonFile(temp.path / "assets" / "staged_mutate.pttemplate",
                  makeTemplateDoc("StagedMutate", root));

    platformator::Runtime runtime(opts);
    auto tpl = runtime.loadTemplate("assets/staged_mutate.pttemplate");

    // Success path: root replaces pooled BoxCollider & Rigidbody; child removes pooled
    // CircleCollider & Rigidbody.
    StagedMutatePooledBehavior::throwAfterMutation = false;
    auto* inst = tpl.instantiate();
    require(inst != nullptr && inst->getChildren().size() == 1,
            "Staged mutation template must instantiate");
    auto* rootBox = inst->getComponent<BoxCollider>();
    auto* rootBody = inst->getComponent<Rigidbody>();
    require(rootBox != nullptr && rootBox->getWidthWithoutScale() == 30.0f &&
                rootBox->getHeightWithoutScale() == 40.0f &&
                platformator_detail::ProceduralStorage::isHeapOwned(*rootBox),
            "Replaced staged BoxCollider must be installed and heap-owned");
    require(rootBody != nullptr && rootBody->getBodyType() == BodyType::KINEMATIC &&
                platformator_detail::ProceduralStorage::isHeapOwned(*rootBody),
            "Replaced staged Rigidbody must be installed and heap-owned");
    auto* childInst = inst->getChildren().front();
    require(childInst->getComponent<Collider>() == nullptr &&
                childInst->getComponent<Rigidbody>() == nullptr,
            "Removed staged pooled components must be null on child");
    runtime.clearScene();

    // Rollback path: staged replace/remove followed by throw must cleanly destroy mixed
    // pooled/heap components and release empty pools.
    StagedMutatePooledBehavior::throwAfterMutation = true;
    bool threw = false;
    try {
        tpl.instantiate();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    StagedMutatePooledBehavior::throwAfterMutation = false;
    require(threw, "Throw after staged pooled mutation must propagate");
    require(runtime.getAllGameObjects().empty(),
            "Rollback after staged pooled mutation must leave zero live objects");
    requireFreshBlock0ForObjectsAndBodies(
        runtime, "Rollback after staged pooled mutation must release empty pools");
}

void testTemplateMultiInstanceChurnAndFullRelease() {
    ScopedTempDir temp;
    auto opts = physicsOnly();
    opts.assetRoot = (temp.path / "assets").string();

    const auto root = makeTemplateObject(
        1, "ChurnUnit", {0.0f, 0.0f}, 0.0f, {1.0f, 1.0f},
        nlohmann::json::array({makeRigidbodyJson(2, BodyType::DYNAMIC, false, 1.0f),
                               makeBoxColliderJson(3, 10.0f, 10.0f)}));
    writeJsonFile(temp.path / "assets" / "churn.pttemplate", makeTemplateDoc("Churn", root));

    platformator::Runtime runtime(opts);
    auto tpl = runtime.loadTemplate("assets/churn.pttemplate");

    constexpr size_t kTotal = 300;  // Crosses 32, 64, 128 -> into 256 block.
    std::vector<GameObject*> objects;
    std::vector<Rigidbody*> bodies;
    std::vector<BoxCollider*> boxes;
    std::vector<ObjectReference<GameObject>> objRefs;
    std::vector<ObjectReference<Rigidbody>> bodyRefs;
    std::vector<ObjectReference<BoxCollider>> boxRefs;
    objects.reserve(kTotal);
    bodies.reserve(kTotal);
    boxes.reserve(kTotal);
    objRefs.reserve(kTotal);
    bodyRefs.reserve(kTotal);
    boxRefs.reserve(kTotal);

    for (size_t i = 0; i < kTotal; ++i) {
        auto* o = tpl.instantiate({static_cast<float>(i) * 15.0f, 0.0f});
        auto* rb = o->getComponent<Rigidbody>();
        auto* box = o->getComponent<BoxCollider>();
        require(!platformator_detail::ProceduralStorage::isHeapOwned(*o) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*rb) &&
                    !platformator_detail::ProceduralStorage::isHeapOwned(*box),
                "Churn template instances must be pooled");
        objects.push_back(o);
        bodies.push_back(rb);
        boxes.push_back(box);
        objRefs.emplace_back(o);
        bodyRefs.emplace_back(rb);
        boxRefs.emplace_back(box);
    }

    requireContiguousSpan(objects, 0, 32, "Template GameObject block 0 (32) contiguous");
    requireContiguousSpan(objects, 32, 64, "Template GameObject block 1 (64) contiguous");
    requireContiguousSpan(objects, 96, 128, "Template GameObject block 2 (128) contiguous");
    requireContiguousSpan(objects, 224, 76, "Template GameObject block 3 prefix contiguous");
    requireContiguousSpan(bodies, 0, 32, "Template Rigidbody block 0 (32) contiguous");
    requireContiguousSpan(boxes, 0, 32, "Template BoxCollider block 0 (32) contiguous");

    // Destroy 299 instances, leaving survivor 0.
    GameObject* lastRetiredObj = objects.back();
    Rigidbody* lastRetiredBody = bodies.back();
    BoxCollider* lastRetiredBox = boxes.back();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 1; i < kTotal; ++i) {
            objects[i]->destroy();
        }
    });

    require(objRefs[0].get() == objects[0] && bodyRefs[0].get() == bodies[0] &&
                boxRefs[0].get() == boxes[0],
            "Surviving template instance pointers and handles must stay valid");
    for (size_t i = 1; i < kTotal; ++i) {
        require(!objRefs[i] && !bodyRefs[i] && !boxRefs[i],
                "Retired template instance handles must expire");
    }

    // LIFO slot reuse while survivor pins blocks.
    auto* reused = tpl.instantiate({0.0f, 100.0f});
    require(reused == lastRetiredObj, "Template GameObject must reuse LIFO slot");
    require(reused->getComponent<Rigidbody>() == lastRetiredBody,
            "Template Rigidbody must reuse LIFO slot");
    require(reused->getComponent<BoxCollider>() == lastRetiredBox,
            "Template BoxCollider must reuse LIFO slot");
    require(!objRefs.back() && !bodyRefs.back() && !boxRefs.back(),
            "Stale handles must remain expired after LIFO reuse");

    // Destroy the last 2 survivors -> verify full block release across all 3 pools.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        objects[0]->destroy();
        reused->destroy();
    });

    std::vector<GameObject*> freshObjs;
    std::vector<Rigidbody*> freshBodies;
    std::vector<BoxCollider*> freshBoxes;
    for (size_t i = 0; i < 32; ++i) {
        auto* o = tpl.instantiate({static_cast<float>(i) * 15.0f, 200.0f});
        freshObjs.push_back(o);
        freshBodies.push_back(o->getComponent<Rigidbody>());
        freshBoxes.push_back(o->getComponent<BoxCollider>());
    }
    requireContiguousSpan(freshObjs, 0, 32,
                          "Fresh GameObject block 0 after full release must be contiguous");
    requireContiguousSpan(freshBodies, 0, 32,
                          "Fresh Rigidbody block 0 after full release must be contiguous");
    requireContiguousSpan(freshBoxes, 0, 32,
                          "Fresh BoxCollider block 0 after full release must be contiguous");
}

}  // namespace

int main() {
    headlessEnvironment();
    testMixedMultiBlockAllocationChurnAndHandles();
    testConstructionRollbackAndLiveReplacement();
    testPooledColliderReplacementExitThrow();
    testExternalSubclassesRawAndMixedOwnership();
    testReleaseAfterLastSurvivor();
    testTemplatePrototypeStaysHeapAndClearSceneReleasesPools();
    testTemplatePooledOwnershipAndPropertyParity();
    testTemplatePreRegistrationRollbackAndPoolRelease();
    testTemplatePostRegistrationRollbackAndPoolRelease();
    testTemplateStagedComponentReplacementAndRemoval();
    testTemplateMultiInstanceChurnAndFullRelease();
    std::cout << "ALL PROCEDURAL STORAGE DESIGN CHECKS PASSED.\n";
    return 0;
}
