#include "core/gamemanager.h"
#include "core/membership.h"
#include "core/runtimeaccess.h"
#include "physics/broadphase/segmentedintervallist.h"
#include "physics/physicsmanager.h"
#include "test_support.h"

#include <platformator/boxcollider.h>
#include <platformator/camera.h>
#include <platformator/rigidbody.h>

#include <array>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace
{
thread_local size_t allocationsUntilFailure = 0;
}

void *operator new(std::size_t size)
{
    if (allocationsUntilFailure && --allocationsUntilFailure == 0)
        throw std::bad_alloc();
    if (void *memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }

namespace
{
struct Body { size_t slot = SIZE_MAX; };
struct Pair { mutable size_t slot = SIZE_MAX; };

template <typename T, typename U>
void checkFailureAndRetry(U *item, size_t T::*index)
{
    std::vector<U *> items;
    allocationsUntilFailure = 1;
    bool failed = false;
    try { membership(items, item, index, true); }
    catch (const std::bad_alloc &) { failed = true; }
    if (!failed || !items.empty() || item->*index != SIZE_MAX)
        throw std::runtime_error("Failed insertion must not publish membership");
    membership(items, item, index, true);
    if (items.size() != 1 || items.front() != item || item->*index != 0)
        throw std::runtime_error("Retry must add membership exactly once");
    membership(items, item, index, false);
    if (!items.empty() || item->*index != SIZE_MAX)
        throw std::runtime_error("Removal after retry must clear membership");
}

bool checkComponentAttachment(bool replace, bool typed, size_t allocation)
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *object = runtime.createGameObject()->addComponent<BoxCollider>(10.f, 20.f);
    if (replace)
        object->addComponent<Rigidbody>(DYNAMIC, false);
    auto *collider = object->getComponent<BoxCollider>();
    auto *old = object->getComponent<Rigidbody>();
    const auto oldHandle = old ? old->getHandle() : platformator::ObjectHandle{};
    auto candidate = std::make_unique<Rigidbody>(nullptr, DYNAMIC, false);
    auto *replacement = candidate.get();
    bool failed = false;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        allocationsUntilFailure = allocation;
        try
        {
            if (typed)
                object->addComponent<Rigidbody>(DYNAMIC, false);
            else
            {
                object->addComponent(replacement);
                candidate.release();
            }
        }
        catch (const std::bad_alloc &)
        {
            failed = true;
        }
        allocationsUntilFailure = 0;
        if (!failed)
        {
            replacement = object->getComponent<Rigidbody>();
            return;
        }
        require(object->getComponent<Rigidbody>() == old && collider->getAttachedRigidbody() == old,
                "Failed attachment must preserve the slot and physics link");
        require(!replacement->getHandle() && replacement->getGameObject() == nullptr,
                "Failed raw attachment must leave ownership with the caller");
        if (old)
            require(runtime.resolveHandle(oldHandle, platformator_detail::ObjectKind::Rigidbody) == old,
                    "A failed replacement must keep the predecessor live");
        object->addComponent(replacement);
        candidate.release();
    });
    require(object->getComponent<Rigidbody>() == replacement && collider->getAttachedRigidbody() == replacement &&
                runtime.getObjectById(replacement->getId()) == replacement,
            "Retry must register the component and link it to the collider");
    if (old)
        require(runtime.resolveHandle(oldHandle, platformator_detail::ObjectKind::Rigidbody) == nullptr,
                "Successful replacement must retire the predecessor");
    replacement->setVelocity({120.f, 0.f});
    runtime.simulateFrame(dt);
    require(std::abs(object->getX() - 1.f) < 0.001f, "Retried rigidbody must integrate once per step");
    object->destroy();
    return failed;
}

void checkPhysicsRegistrationFailure(auto &component, auto add, auto remove, size_t allocation)
{
    using test_support::require;
    PhysicsManager physics;
    bool failed = false;
    allocationsUntilFailure = allocation;
    try
    {
        (physics.*add)(&component);
    }
    catch (const std::bad_alloc &)
    {
        failed = true;
    }
    allocationsUntilFailure = 0;
    require(failed && !component.getIsRegisteredInPhysicsManager() && component.getPhysicsManagerIndex() == SIZE_MAX,
            "Failed physics registration must leave the component unpublished");
    if constexpr (std::is_base_of_v<Collider, std::remove_reference_t<decltype(component)>>)
        require(physics.getColliders().empty() && !component.getIsQueuedForSync() && !component.getIsQueuedForRemove(),
                "Failed collider registration must leave the grid queue unchanged");

    (physics.*add)(&component);
    require(component.getIsRegisteredInPhysicsManager() && component.getPhysicsManagerIndex() == 0,
            "Retry must register the component in the first slot");
    (physics.*remove)(&component);
    require(!component.getIsRegisteredInPhysicsManager() && component.getPhysicsManagerIndex() == SIZE_MAX,
            "Removal after retry must clear membership");
}

void checkPhysicsRegistrationAllocations()
{
    platformator::Runtime runtime(test_support::physicsOnly());
    auto *owner = runtime.createGameObject();
    for (size_t allocation : {1, 2})
    {
        BoxCollider collider(owner, 10.f, 20.f);
        checkPhysicsRegistrationFailure(collider, &PhysicsManager::addColliderComponent,
                                        &PhysicsManager::removeColliderComponent, allocation);
        Rigidbody body(owner, DYNAMIC, false);
        checkPhysicsRegistrationFailure(body, &PhysicsManager::addRigidBodyComponent,
                                        &PhysicsManager::removeRigidBodyComponent, allocation);
    }
}

void checkDeferredReconciliationRetry()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto &manager = platformator_detail::RuntimeAccess::gameManager();
    auto *cameraOwner = runtime.createGameObject();
    auto *firstOwner = runtime.createGameObject();
    auto *secondOwner = runtime.createGameObject();
    auto *thirdOwner = runtime.createGameObject();
    {
        GameManager::PhaseGuard defer(manager, GameManager::Phase::StepHook);
        cameraOwner->addComponent<Camera>();
        firstOwner->addComponent<Rigidbody>(DYNAMIC, false);
        secondOwner->addComponent<Rigidbody>(DYNAMIC, false);
    }
    auto *camera = cameraOwner->getComponent<Camera>();
    auto *first = firstOwner->getComponent<Rigidbody>();
    auto *second = secondOwner->getComponent<Rigidbody>();
    bool failed = false;
    allocationsUntilFailure = 1;
    try
    {
        manager.commitMutations();
    }
    catch (const std::bad_alloc &)
    {
        failed = true;
    }
    allocationsUntilFailure = 0;
    require(failed && camera->getIsCallbackEligible(), "The completed prefix must survive the failed commit");
    for (auto *body : {first, second})
        require(!body->getIsCallbackEligible() && !body->getIsRegisteredInPhysicsManager(),
                "Unfinished components must remain unpublished until retry");

    {
        GameManager::PhaseGuard defer(manager, GameManager::Phase::StepHook);
        thirdOwner->addComponent<Rigidbody>(DYNAMIC, false);
    }
    auto *third = thirdOwner->getComponent<Rigidbody>();
    manager.commitMutations();
    manager.commitMutations();
    size_t index = 0;
    for (auto *body : {first, second, third})
        require(body->getIsCallbackEligible() && body->getIsRegisteredInPhysicsManager() &&
                    body->getPhysicsManagerIndex() == index++,
                "Retry must register unfinished components exactly once, ahead of new work");
}

void checkIntervalSplitRetry()
{
    using platformator_detail::ProjectionAxisBinding;
    using test_support::require;
    BoxCollider collider;
    std::vector<ProjectionAxisBinding> bindings;
    bindings.reserve(MAX_CHUNK_SIZE / 2 + 1);
    SegmentedIntervalList list(nullptr, false);
    for (size_t i = 0; i <= MAX_CHUNK_SIZE / 2; ++i)
    {
        auto &binding = bindings.emplace_back(&collider, false);
        binding.minProxy.setCachedProjectedPosition(static_cast<float>(2 * i));
        binding.maxProxy.setCachedProjectedPosition(static_cast<float>(2 * i + 1));
        if (i < MAX_CHUNK_SIZE / 2)
            list.add(&binding);
    }

    const auto *originalChunk = bindings.front().minProxy.getChunk();
    allocationsUntilFailure = 1;
    bool failed = false;
    try
    {
        list.add(&bindings.back());
    }
    catch (const std::bad_alloc &)
    {
        failed = true;
    }
    allocationsUntilFailure = 0;
    require(failed && list.getChunkCount() == 1 && originalChunk->getSize() == MAX_CHUNK_SIZE &&
                originalChunk->getRightChunk() == nullptr,
            "A failed interval split must leave the original chunk indexed and intact");
    for (size_t i = 0; i < MAX_CHUNK_SIZE / 2; ++i)
    {
        require(bindings[i].minProxy.getChunk() == originalChunk && bindings[i].minProxy.getChunkIndex() == 2 * i &&
                    bindings[i].maxProxy.getChunk() == originalChunk && bindings[i].maxProxy.getChunkIndex() == 2 * i + 1,
                "A failed split must preserve existing endpoint locations");
    }
    auto &addition = bindings.back();
    require(addition.minProxy.getChunk() == nullptr && addition.maxProxy.getChunk() == nullptr,
            "A failed split must leave the new interval unpublished");
    list.add(&addition);
    require(list.getChunkCount() == 2 && addition.minProxy.getChunk() == addition.maxProxy.getChunk(),
            "Retry must publish the split and both new endpoints");
    for (auto &binding : bindings)
        list.remove(&binding);
    require(list.getIsEmpty(), "Removing all intervals after retry must leave one empty chunk");
}

void checkCheckpointAllocationFailureDuringSplit()
{
    using platformator_detail::ProjectionAxisBinding;
    using test_support::require;
    std::array<BoxCollider, MAX_CHUNK_SIZE / 2> colliders;
    std::vector<ProjectionAxisBinding> bindings;
    bindings.reserve(colliders.size());
    SegmentedIntervalList owner(nullptr, true);
    LocalSortArray left(&owner);
    LocalSortArray right(&owner);
    for (size_t i = 0; i < colliders.size(); ++i)
    {
        auto &binding = bindings.emplace_back(&colliders[i], false);
        binding.minProxy.setCachedProjectedPosition(static_cast<float>(i));
        binding.maxProxy.setCachedProjectedPosition(static_cast<float>(i + colliders.size()));
        left.add(&binding.minProxy);
        left.add(&binding.maxProxy);
    }

    allocationsUntilFailure = 1;
    bool failed = false;
    try
    {
        right.initFromSplit(&left);
    }
    catch (const std::bad_alloc &)
    {
        failed = true;
    }
    allocationsUntilFailure = 0;
    require(failed && left.getSize() == MAX_CHUNK_SIZE && right.getSize() == 0 &&
                left.getRightChunk() == nullptr && right.getLeftChunk() == nullptr && left.getCheckpoints()->empty(),
            "Checkpoint allocation must succeed before publishing any part of a split");
    right.initFromSplit(&left);
    require(left.getSize() == colliders.size() && right.getSize() == colliders.size() &&
                left.getRightChunk() == &right && right.getLeftChunk() == &left && right.getCheckpoints()->empty(),
            "Retry must publish the split after checkpoint allocation");
    for (auto &binding : bindings)
        require(left.getCheckpoints()->contains(binding.minProxy.getCollider()) &&
                    binding.minProxy.getChunk() == &left && binding.maxProxy.getChunk() == &right,
                "Retry must publish exact checkpoints at the new chunk boundary");
}

void checkRegistrationCapacity()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *first = runtime.createGameObject();
    const auto handle = first->getHandle();
    size_t increases = 1;
    for (int index = 1; index < 512; ++index)
    {
        const auto capacity = runtime.getAllGameObjects().capacity();
        runtime.createGameObject();
        increases += runtime.getAllGameObjects().capacity() != capacity;
    }
    require(increases <= 8 && runtime.resolveHandle(handle, platformator_detail::ObjectKind::GameObject) == first,
            "512 individual registrations must grow geometrically and retain the original handle");
    std::cout << "512 objects used " << increases << " capacity increases\n";
    const auto &objects = runtime.getAllGameObjects();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (auto *object : objects)
            object->addComponent<Rigidbody>(DYNAMIC, false);
    });
    for (auto *object : objects)
        require(object->getComponent<Rigidbody>()->getIsRegisteredInPhysicsManager(),
                "Components queued together must all reach the physics system");
}
}

int main()
{
    try
    {
        Body body;
        Pair pair;
        checkFailureAndRetry(&body, &Body::slot);
        checkFailureAndRetry(static_cast<const Pair *>(&pair), &Pair::slot);
        test_support::headlessEnvironment();
        for (bool replace : {false, true})
        {
            for (bool typed : {false, true})
            {
                size_t allocation = 1;
                while (allocation <= 16 && checkComponentAttachment(replace, typed, allocation))
                    ++allocation;
                test_support::require(allocation > 1 && allocation <= 16,
                                      "The attachment sweep must exercise failures and the successful boundary");
            }
        }
        checkPhysicsRegistrationAllocations();
        checkDeferredReconciliationRetry();
        checkIntervalSplitRetry();
        checkCheckpointAllocationFailureDuringSplit();
        checkRegistrationCapacity();
        std::cout << "[PASS] membership allocation failure and retry\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
