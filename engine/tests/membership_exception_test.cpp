#include "core/gamemanager.h"
#include "core/membership.h"
#include "core/runtimeaccess.h"
#include "physics/broadphase/aabb.h"
#include "physics/broadphase/grid.h"
#include "physics/broadphase/segmentedintervallist.h"
#include "physics/physicsmanager.h"
#include "test_support.h"

#include <platformator/animator.h>
#include <platformator/boxcollider.h>
#include <platformator/camera.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <array>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string_view>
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

class StartAllocationProbe final : public test_support::Behavior
{
  public:
    void start() override
    {
        if (++starts == 1)
            allocationsUntilFailure = 1;
    }
    int starts = 0;
};

void checkStartupDoesNotRepeatAfterAllocationFailure()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *script = runtime.createGameObject()->addComponent<ScriptComponent>()->getComponent<ScriptComponent>();
    auto *behavior = script->addBehavior(new StartAllocationProbe());
    try
    {
        runtime.simulateFrame(dt);
    }
    catch (const std::bad_alloc &)
    {
    }
    allocationsUntilFailure = 0;
    runtime.simulateFrame(dt);
    require(behavior->starts == 1 && script->getBehaviors().size() == 1 && script->getPendingBehaviors().empty(),
            "An attempted behavior must be promoted exactly once after an allocation failure");
}

void checkActivationAllocationFailure()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *object = runtime.createGameObject()->addComponent<Animator>();
    auto *animator = object->getComponent<Animator>();
    allocationsUntilFailure = 1;
    bool failed = false;
    try { object->setActive(false); }
    catch (const std::bad_alloc &) { failed = true; }
    allocationsUntilFailure = 0;
    require(failed && object->getActive() && animator->getIsCallbackEligible(),
            "Failed activation preflight must preserve the published active state");
    object->setActive(false);
    runtime.simulateFrame(dt);
    require(!object->getActive() && animator->getGameManagerIndex() == SIZE_MAX,
            "Retry must unregister the inactive animator");
}

void checkReparentAllocationFailure()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *oldParent = runtime.createGameObject()->setPosition({8.0f, 3.0f});
    auto *newParent = runtime.createGameObject();
    auto *child = runtime.createGameObject()->setPosition({12.0f, 7.0f});
    oldParent->addChild(child);
    runtime.simulateFrame(dt);

    allocationsUntilFailure = 1;
    bool failed = false;
    try { newParent->addChild(child); }
    catch (const std::bad_alloc &) { failed = true; }
    allocationsUntilFailure = 0;
    require(failed && child->getParent() == oldParent && oldParent->getChildren().size() == 1 &&
                newParent->getChildren().empty() && child->getLocalPosition() == Eigen::Vector2f(4.0f, 4.0f),
            "Failed reparenting must preserve the original parent and local position");
    newParent->addChild(child);
    runtime.simulateFrame(dt);
    require(child->getParent() == newParent && oldParent->getChildren().empty() &&
                newParent->getChildren().size() == 1 && child->getPosition() == Eigen::Vector2f(12.0f, 7.0f),
            "Retry must publish one parent link while preserving world position");
}

void checkCellAddAllocationFailure()
{
    using test_support::require;
    std::array<BoxCollider, MAX_CHUNK_SIZE / 2 + 1> colliders;
    AABB cell(nullptr);
    for (size_t i = 0; i + 1 < colliders.size(); ++i)
        cell.add(&colliders[i]);
    auto *addition = &colliders.back();
    allocationsUntilFailure = 1;
    bool failed = false;
    try { cell.add(addition); }
    catch (const std::bad_alloc &) { failed = true; }
    allocationsUntilFailure = 0;
    require(failed && cell.getBinding(addition) == nullptr,
            "A failed cell insertion must not leave a binding for a collider with no endpoints");
    cell.add(addition);
    auto *binding = cell.getBinding(addition);
    require(binding && binding->xBinding.minProxy.getChunk() && binding->xBinding.maxProxy.getChunk() &&
                binding->yBinding.minProxy.getChunk() && binding->yBinding.maxProxy.getChunk(),
            "Retry must install all four cell endpoints");
    for (auto &collider : colliders)
        cell.remove(&collider);
    require(cell.getIsEmpty(), "Removing the colliders after retry must leave an empty cell");
}

void checkCellAddPreservesPairsOnRetry()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    std::vector<std::unique_ptr<BoxCollider>> colliders;
    for (size_t i = 0; i < 35; ++i)
    {
        auto &collider = colliders.emplace_back(std::make_unique<BoxCollider>(runtime.createGameObject(), 1.f, 1.f));
        collider->prepareSync();
    }

    const auto pairCount = [](size_t count) { return count ? count * (count - 1) / 2 : 0; };
    for (const auto [existingCount, addedCount] : {std::pair{16u, 1u}, {0u, 32u}, {3u, 32u}})
    {
        bool reachedSuccess = false;
        for (size_t fault = 1; fault <= 128; ++fault)
        {
            Grid grid;
            AABB cell(&grid);
            cell.beginDeltaBatch();
            for (size_t i = 0; i < existingCount; ++i)
                cell.add(colliders[i].get());
            grid.flushDeferredPairDeltas();

            std::vector<Collider *> additions;
            for (size_t i = existingCount; i < existingCount + addedCount; ++i)
                additions.push_back(colliders[i].get());

            bool failed = false;
            allocationsUntilFailure = fault;
            try
            {
                cell.addBatch(additions);
            }
            catch (const std::bad_alloc &)
            {
                failed = true;
            }
            allocationsUntilFailure = 0;
            if (failed)
            {
                for (auto *collider : additions)
                    require(cell.getBinding(collider) == nullptr, "Failed cell batch must roll back new bindings");
                grid.flushDeferredPairDeltas();
                require(grid.getCandidatePairCount() == pairCount(existingCount),
                        "Failed cell add must preserve the existing overlap witnesses");
                cell.addBatch(additions);
            }
            grid.flushDeferredPairDeltas();
            require(grid.getCandidatePairCount() == pairCount(existingCount + addedCount),
                    "Cell add must publish all and only the expected overlaps");
            cell.removeBatch(additions);
            grid.flushDeferredPairDeltas();
            require(grid.getCandidatePairCount() == pairCount(existingCount),
                    "Removing the added colliders must retract their witnesses exactly once");
            for (size_t i = 0; i < existingCount; ++i)
                cell.remove(colliders[i].get());
            grid.flushDeferredPairDeltas();
            require(grid.getCandidatePairCount() == 0 && cell.getIsEmpty(), "Removing every collider must clear the cell");
            if (!failed)
            {
                reachedSuccess = fault > 1;
                break;
            }
        }
        require(reachedSuccess, "Cell allocation sweep must exercise failures and a successful boundary");
    }
}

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

void checkExitErrorSurvivesReconciliationFailure()
{
    using namespace test_support;
    struct ExitError {};
    struct ExitProbe : test_support::Behavior
    {
        explicit ExitProbe(GameObject *owner) : owner(owner) {}
        void onCollisionExit(Collider *, double) override
        {
            ++calls;
            owner->addComponent<Rigidbody>(DYNAMIC, false);
            allocationsUntilFailure = 1;
            throw ExitError{};
        }
        GameObject *owner;
        int calls = 0;
    };

    platformator::Runtime runtime(physicsOnly());
    auto *owner = runtime.createGameObject();
    auto *observer = runtime.createGameObject()->addComponent<BoxCollider>(10.f, 10.f)->addComponent<ScriptComponent>();
    auto *probe = observer->getComponent<ScriptComponent>()->addBehavior(new ExitProbe(owner));
    auto *victim = runtime.createGameObject()->addComponent<BoxCollider>(10.f, 10.f);
    runtime.simulateFrame(dt);
    bool sawExitError = false;
    try
    {
        victim->setActive(false);
    }
    catch (const ExitError &)
    {
        sawExitError = true;
    }
    catch (const std::bad_alloc &)
    {
    }
    allocationsUntilFailure = 0;
    auto *body = owner->getComponent<Rigidbody>();
    require(sawExitError && body && !body->getIsRegisteredInPhysicsManager(),
            "The original exit error must survive a failed follow-up registration");
    platformator_detail::RuntimeAccess::gameManager().commitMutations();
    require(body->getIsRegisteredInPhysicsManager() && probe->calls == 1,
            "Retry must publish the pending body without repeating the callback");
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

void checkGridQueueAndPairDrainRetry()
{
    using namespace test_support;
    // 1. Grid cell work-queue OOM retry must never leave a collider registered with an empty cell.
    for (size_t failAt = 1; failAt <= 16; ++failAt)
    {
        platformator::Runtime runtime(physicsOnly());
        auto &manager = platformator_detail::RuntimeAccess::gameManager();
        auto &grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        GameObject *box = nullptr;
        {
            GameManager::PhaseGuard defer(manager, GameManager::Phase::StepHook);
            box = runtime.createGameObject()->setPosition({25.f, 25.f})->addComponent<BoxCollider>(10.f, 10.f);
        }
        bool failed = false;
        allocationsUntilFailure = failAt;
        try
        {
            manager.commitMutations();
        }
        catch (const std::bad_alloc &)
        {
            failed = true;
        }
        allocationsUntilFailure = 0;
        manager.commitMutations();
        auto *collider = box->getComponent<BoxCollider>();
        require(collider->getIsRegisteredInGrid(), "Collider must register in the grid after retry");
        size_t populatedCells = 0;
        grid.getCells().forEach([&](const GridCellKey &, const GridCell &cell) {
            if (!cell.getAABB()->getIsEmpty())
                ++populatedCells;
        });
        require(populatedCells == 1, "Retried grid queue flush must populate the collider's cell");
        if (!failed)
            break;
    }

    // 2. Pair-delta drain OOM retry must preserve unfinished deltas and publish candidate pairs.
    for (size_t failAt = 1; failAt <= 16; ++failAt)
    {
        platformator::Runtime runtime(physicsOnly());
        auto &manager = platformator_detail::RuntimeAccess::gameManager();
        auto &grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        {
            GameManager::PhaseGuard defer(manager, GameManager::Phase::StepHook);
            runtime.createGameObject()->setPosition({10.f, 10.f})->addComponent<BoxCollider>(10.f, 10.f);
            runtime.createGameObject()->setPosition({12.f, 10.f})->addComponent<BoxCollider>(10.f, 10.f);
        }
        bool failed = false;
        allocationsUntilFailure = failAt;
        try
        {
            manager.commitMutations();
        }
        catch (const std::bad_alloc &)
        {
            failed = true;
        }
        allocationsUntilFailure = 0;
        manager.commitMutations();
        require(grid.getCandidatePairCount() == 1,
                "Retried pair-delta drain must publish the overlapping candidate pair");
        if (!failed)
            break;
    }
}

void checkGridMoveRetry(bool changeTarget)
{
    using namespace test_support;
    size_t failures = 0;
    for (size_t failAt = 1; failAt <= 64; ++failAt)
    {
        platformator::Runtime runtime(physicsOnly());
        auto &manager = platformator_detail::RuntimeAccess::gameManager();
        auto &grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        auto *object = runtime.createGameObject()->setPosition({5.f, 5.f})->addComponent<BoxCollider>(20.f, 20.f);
        auto *collider = object->getComponent<BoxCollider>();
        const auto oldRange = collider->getGridCellRange();
        object->setPosition({405.f, 405.f});
        bool failed = false;
        allocationsUntilFailure = failAt;
        try
        {
            manager.commitMutations();
        }
        catch (const std::bad_alloc &)
        {
            failed = true;
        }
        allocationsUntilFailure = 0;
        if (!failed)
            break;
        ++failures;

        const float target = changeTarget ? 6.f : 405.f;
        if (changeTarget)
            object->setPosition({target, target});
        manager.commitMutations();
        const auto expectedRange = changeTarget ? oldRange : GridCellRange(1, 2, 1, 2);
        require(collider->getGridCellRange() == expectedRange, "Retry must publish the latest cell range");
        size_t populatedCells = 0;
        grid.getCells().forEach([&](const GridCellKey &key, const GridCell &cell) {
            require(key.x >= expectedRange.minX && key.x <= expectedRange.maxX && key.y >= expectedRange.minY &&
                        key.y <= expectedRange.maxY,
                    "Retry must reclaim cells outside the final range");
            populatedCells += !cell.getAABB()->getIsEmpty();
        });
        require(populatedCells == 4, "Retry must publish the complete cell membership");
        const auto hit = runtime.raycast({target - 20.f, target}, {1.f, 0.f}, 40.f);
        require(hit && hit->collider == collider, "Raycast must find the collider at its retried position");
    }
    require(failures > 4 && failures < 64, "Allocation sweep must exercise failures and reach success");
}

void checkPositionRetryMovesCollider()
{
    using namespace test_support;
    platformator::Runtime runtime(physicsOnly());
    auto *obj = runtime.createGameObject()->setPosition({0.0f, 0.0f})->addComponent<BoxCollider>(10.0f, 10.0f);
    runtime.simulateFrame(dt);

    bool sawFailure = false;
    for (size_t failAt = 1; failAt <= 16; ++failAt)
    {
        bool failed = false;
        allocationsUntilFailure = failAt;
        try
        {
            obj->setPosition({100.0f, 0.0f});
        }
        catch (const std::bad_alloc &)
        {
            failed = true;
            sawFailure = true;
        }
        allocationsUntilFailure = 0;

        if (failed)
        {
            require((obj->getPosition() - Eigen::Vector2f(0.0f, 0.0f)).norm() < 1e-4f,
                    "Failed setPosition must not publish the new position without queueing transform sync");
            obj->setPosition({100.0f, 0.0f});
            runtime.simulateFrame(dt);
            const auto oldHit = runtime.raycast({-20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f);
            const auto newHit = runtime.raycast({80.0f, 0.0f}, {1.0f, 0.0f}, 40.0f);
            require(!oldHit.has_value() && newHit.has_value() && newHit->collider == obj->getComponent<BoxCollider>(),
                    "Retried setPosition must move the collider to its new world location");
            obj->setPosition({0.0f, 0.0f});
            runtime.simulateFrame(dt);
        }
        else
        {
            obj->setPosition({0.0f, 0.0f});
            runtime.simulateFrame(dt);
            break;
        }
    }
    require(sawFailure, "Position retry test must exercise transform queue allocation failure");
}
}

int main(int argc, char **argv)
{
    test_support::headlessEnvironment();
    try
    {
        if (argc == 2)
        {
            const std::string_view test = argv[1];
            if (test == "startup") checkStartupDoesNotRepeatAfterAllocationFailure();
            else if (test == "activation") checkActivationAllocationFailure();
            else if (test == "reparent") checkReparentAllocationFailure();
            else if (test == "cell-add") checkCellAddAllocationFailure();
            else throw std::invalid_argument("Unknown allocation test");
            return 0;
        }
        Body body;
        Pair pair;
        checkFailureAndRetry(&body, &Body::slot);
        checkFailureAndRetry(static_cast<const Pair *>(&pair), &Pair::slot);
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
        checkExitErrorSurvivesReconciliationFailure();
        checkIntervalSplitRetry();
        checkCheckpointAllocationFailureDuringSplit();
        checkRegistrationCapacity();
        checkStartupDoesNotRepeatAfterAllocationFailure();
        checkActivationAllocationFailure();
        checkReparentAllocationFailure();
        checkCellAddAllocationFailure();
        checkCellAddPreservesPairsOnRetry();
        checkGridQueueAndPairDrainRetry();
        checkGridMoveRetry(false);
        checkGridMoveRetry(true);
        checkPositionRetryMovesCollider();
        std::cout << "[PASS] membership allocation failure and retry\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
