#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/gameobject.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/runtime.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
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

        // Template-instantiated GameObject (heap-owned) + later pooled component.
        {
            std::ofstream out(tmpRoot / "assets" / "tpl_entity.template");
            out << R"({"format":"platformator.object-template","version":1,"name":"tpl_entity","root":{"id":0,"name":"tpl_entity","tag":"","active":true,"position":{"x":0,"y":0},"scale":{"x":1,"y":1},"rotation":0,"components":[],"children":[]},"reference_bindings":[]})";
        }
        auto tpl = runtime.loadTemplate("assets/tpl_entity.template");
        auto* cloned = tpl.instantiate();
        require(cloned != nullptr && platformator_detail::ProceduralStorage::isHeapOwned(*cloned),
                "Template-instantiated GameObject must remain heap-owned");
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

}  // namespace

int main() {
    headlessEnvironment();
    testMixedMultiBlockAllocationChurnAndHandles();
    testConstructionRollbackAndLiveReplacement();
    testPooledColliderReplacementExitThrow();
    testExternalSubclassesRawAndMixedOwnership();
    testReleaseAfterLastSurvivor();
    std::cout << "ALL PROCEDURAL STORAGE DESIGN CHECKS PASSED.\n";
    return 0;
}
