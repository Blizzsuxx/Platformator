#include <oneapi/tbb/global_control.h>
#include <platformator/boxcollider.h>
#include <platformator/gameobject.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <atomic>
#include <cstdint>
#include <iostream>

#include "benchmark/workprobe.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "test_support.h"

using namespace test_support;

namespace {
class ContactCounterBehavior : public test_support::Behavior {
   public:
    std::atomic<int> enters{0};
    std::atomic<int> exits{0};

    void onCollisionEnter(const Collision* collision, Collider* other, double) override {
        (void)collision;
        (void)other;
        enters.fetch_add(1, std::memory_order_relaxed);
    }

    void onCollisionExit(Collider* other, double) override {
        (void)other;
        exits.fetch_add(1, std::memory_order_relaxed);
    }
};

ContactCounterBehavior* attach_counter(GameObject* obj) {
    if (!obj->getComponent<ScriptComponent>()) {
        obj->addComponent<ScriptComponent>();
    }
    auto* counter = new ContactCounterBehavior();
    obj->getComponent<ScriptComponent>()->addBehavior(counter);
    return counter;
}

void test_collider_filter_defaults() {
    platformator::Runtime runtime(physicsOnly());
    auto* obj = runtime.createGameObject();
    obj->addComponent<BoxCollider>(1.0f, 1.0f);
    auto* collider = obj->getComponent<BoxCollider>();
    require(collider->getCollisionGroup() == 1ULL && collider->getCollisionMask() == 1ULL,
            "Collider group and mask must default to bit 0");
}

void test_collider_mask_solid_filtering(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());

    constexpr uint64_t kLayer1Bit = uint64_t{1} << 1;
    constexpr uint64_t kLayer2Bit = uint64_t{1} << 2;

    auto* a = runtime.createGameObject();
    a->setPosition(Eigen::Vector2f(0.0f, 0.0f));
    a->addComponent<Rigidbody>(DYNAMIC, false);
    a->addComponent<BoxCollider>(1.0f, 1.0f);
    auto* colA = a->getComponent<BoxCollider>();
    colA->setCollisionGroup(kLayer1Bit);
    colA->setCollisionMask(0xFFFFFFFFULL & ~kLayer2Bit);
    auto* aEvents = attach_counter(a);

    auto* b = runtime.createGameObject();
    b->setPosition(Eigen::Vector2f(0.25f, 0.0f));
    b->addComponent<Rigidbody>(STATIC, false);
    b->addComponent<BoxCollider>(1.0f, 1.0f);
    auto* colB = b->getComponent<BoxCollider>();
    colB->setCollisionGroup(kLayer2Bit);
    colB->setCollisionMask(0xFFFFFFFFULL & ~kLayer1Bit);
    auto* bEvents = attach_counter(b);

    for (int step = 0; step < 5; ++step) {
        runtime.simulateFrame(dt);
    }

    require(aEvents->enters.load() == 0 && bEvents->enters.load() == 0,
            "Disabled collider layer mask pair must not produce solid collision enter events");

    // Dynamically move B to layer 1 -> broadphase must allow contact to begin.
    colB->setCollisionGroup(kLayer1Bit);
    colB->setCollisionMask(0xFFFFFFFFULL & ~kLayer2Bit);
    for (int step = 0; step < 3; ++step) {
        runtime.simulateFrame(dt);
    }

    require(aEvents->enters.load() >= 1 && bEvents->enters.load() >= 1,
            "Dynamic setCollisionGroup to matching mask must allow contact to begin");

    // Dynamically move B back to layer 2 -> collision must exit cleanly.
    colB->setCollisionGroup(kLayer2Bit);
    colB->setCollisionMask(0xFFFFFFFFULL & ~kLayer1Bit);
    for (int step = 0; step < 3; ++step) {
        runtime.simulateFrame(dt);
    }

    require(aEvents->exits.load() >= 1 && bEvents->exits.load() >= 1,
            "Dynamic setCollisionGroup to masked-out bit must emit collision exit");
}

void test_trigger_filtering() {
    platformator::Runtime runtime(physicsOnly());

    constexpr uint64_t kLayer3Bit = uint64_t{1} << 3;
    constexpr uint64_t kLayer4Bit = uint64_t{1} << 4;

    auto* sensor = runtime.createGameObject();
    sensor->setPosition(Eigen::Vector2f(0.0f, 0.0f));
    sensor->addComponent<Rigidbody>(DYNAMIC, false);
    sensor->addComponent<BoxCollider>(1.0f, 1.0f);
    auto* sensorCollider = sensor->getComponent<BoxCollider>();
    sensorCollider->setIsTrigger(true);
    sensorCollider->setCollisionGroup(kLayer3Bit);
    sensorCollider->setCollisionMask(0xFFFFFFFFULL & ~kLayer4Bit);
    auto* sensorEvents = attach_counter(sensor);

    auto* target = runtime.createGameObject();
    target->setPosition(Eigen::Vector2f(0.1f, 0.0f));
    target->addComponent<Rigidbody>(STATIC, false);
    target->addComponent<BoxCollider>(1.0f, 1.0f);
    auto* targetCollider = target->getComponent<BoxCollider>();
    targetCollider->setCollisionGroup(kLayer4Bit);
    targetCollider->setCollisionMask(0xFFFFFFFFULL & ~kLayer3Bit);

    for (int step = 0; step < 4; ++step) {
        runtime.simulateFrame(dt);
    }

    require(sensorEvents->enters.load() == 0,
            "Disabled collider mask pair must filter trigger collisions as well");
}

void test_filter_only_change_skips_surviving_narrowphase() {
    platformator::Runtime runtime(physicsOnly());
    constexpr uint64_t kLayer0 = uint64_t{1} << 0;
    constexpr uint64_t kLayer1 = uint64_t{1} << 1;

    auto* a = runtime.createGameObject()
                  ->setPosition({0.0f, 0.0f})
                  ->addComponent<BoxCollider>(2.0f, 2.0f);
    auto* b = runtime.createGameObject()
                  ->setPosition({0.5f, 0.0f})
                  ->addComponent<BoxCollider>(2.0f, 2.0f);
    auto* colA = a->getComponent<BoxCollider>();
    auto* colB = b->getComponent<BoxCollider>();
    colA->setIsTrigger(true);
    colB->setIsTrigger(true);
    colA->setCollisionGroup(kLayer0);
    colA->setCollisionMask(kLayer0);
    colB->setCollisionGroup(kLayer0);
    colB->setCollisionMask(kLayer0);

    runtime.simulateFrame(dt);
    require(platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount() == 1,
            "Initial overlapping trigger pair must be established");

#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.geometryPairs = 0;
#endif
    // Widen A's mask so the existing (A, B) pair survives with unchanged geometry.
    colA->setCollisionMask(kLayer0 | kLayer1);
    runtime.simulateFrame(dt);
    require(platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount() == 1,
            "Surviving trigger pair must remain active after a non-breaking mask update");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.geometryPairs == 0,
            "Filter-only change on a surviving pair must not re-test narrowphase geometry");
#endif
}
}  // namespace

namespace platformator_detail {
struct PhysicsRegistrationTest {
    static void preservesPendingFilter();
    static void defersFilterChangesDuringRetirement();
    static void cancelsDeferredMovementDuringIdleRemoval();
    static void refreshesTriggerResponse();
};

void PhysicsRegistrationTest::preservesPendingFilter() {
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->addComponent<BoxCollider>(2.0f, 2.0f)
                  ->getComponent<BoxCollider>();
    auto* b = runtime.createGameObject()
                  ->setPosition({0.5f, 0.0f})
                  ->addComponent<BoxCollider>(2.0f, 2.0f)
                  ->getComponent<BoxCollider>();
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.synchronizeTransformsAndRefreshCollisions();
    require(physics.getGrid().containsCandidatePair(a, b) && physics.getActiveContactCount() == 1,
            "Fixture must establish an overlapping candidate and contact");

    a->setCollisionMask(0);
    physics.removeColliderComponent(a);
    require(a->getIsRegisteredInGrid() && !a->getIsRegisteredInPhysicsManager(),
            "Collider must still be in the grid while pending removal");
    physics.addColliderComponent(a);
    physics.synchronizeTransformsAndRefreshCollisions();

    require(a->getIsRegisteredInGrid() && !physics.getGrid().containsCandidatePair(a, b) &&
                physics.getActiveContactCount() == 0,
            "The pending filter change must remove stale pairs after re-registration");
}

void PhysicsRegistrationTest::defersFilterChangesDuringRetirement() {
    platformator::Runtime runtime(physicsOnly());
    auto makeBox = [&] {
        return runtime.createGameObject()
            ->addComponent<BoxCollider>(2.0f, 2.0f)
            ->getComponent<BoxCollider>();
    };
    auto* a = makeBox();
    auto* b = makeBox();
    auto* retired = makeBox();
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.synchronizeTransformsAndRefreshCollisions();
    const auto& grid = physics.getGrid();
    require(grid.getCandidatePairCount() == 3, "All three colliders must overlap initially");

    a->setCollisionMask(0);
    physics.removeColliderComponent(retired);
    physics.commitPhysicsChanges(CommitPoint::AfterStep);
    require(!retired->getIsRegisteredInGrid() && grid.getCandidatePairCount() == 1 &&
                grid.containsCandidatePair(a, b),
            "Cleanup must remove the retired collider and preserve the other pair");
    require(grid.hasPendingChanges(),
            "The filter change must remain pending without requiring another cleanup pass");

    physics.commitPhysicsChanges(CommitPoint::Immediate);
    require(grid.hasPendingChanges() && grid.containsCandidatePair(a, b),
            "An idle commit must leave the deferred filter alone");
    physics.synchronizeTransformsAndRefreshCollisions();
    require(!grid.hasPendingChanges() && grid.getCandidatePairCount() == 0,
            "The next physics pass must apply the remaining filter change");
    physics.addColliderComponent(retired);
}

void PhysicsRegistrationTest::cancelsDeferredMovementDuringIdleRemoval() {
    platformator::Runtime runtime(physicsOnly());
    auto makeBox = [&](float x) {
        return runtime.createGameObject()
            ->setPosition({x, 0})
            ->addComponent<BoxCollider>(2, 2)
            ->getComponent<BoxCollider>();
    };
    auto* removed = makeBox(0);
    auto* deferred = makeBox(100);
    auto* immediate = makeBox(200);
    auto& physics = *RuntimeAccess::physicsManager();
    removed->setOffset({10, 0});
    deferred->setOffset({10, 0});
    physics.commitPhysicsChanges(CommitPoint::AfterStep);

    // Remove the first of two deferred entries while an idle update is at the tail.
    immediate->setOffset({10, 0});
    removed->getGameObject()->destroy();
    require(deferred->getCachedWorldPosition().x() == 100 &&
                immediate->getCachedWorldPosition().x() == 210,
            "Swap removal must preserve the publication point of every surviving collider");
    runtime.simulateFrame(dt);
    require(deferred->getCachedWorldPosition().x() == 110 && !physics.getGrid().hasPendingChanges(),
            "The surviving deferred entry must publish exactly once at the next step");
}

void PhysicsRegistrationTest::refreshesTriggerResponse() {
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()
                       ->addComponent<Rigidbody>(DYNAMIC, false)
                       ->addComponent<BoxCollider>(2.0f, 2.0f);
    auto* collider = object->getComponent<BoxCollider>();
    runtime.createGameObject()
        ->setPosition({1.5f, 0.0f})
        ->addComponent<Rigidbody>(STATIC, false)
        ->addComponent<BoxCollider>(2.0f, 2.0f);
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.synchronizeTransformsAndRefreshCollisions();

    const ColliderPair* pair = nullptr;
    physics.forEachContactPair([&](const ColliderPair* contact) { pair = contact; });
    require(physics.getActiveContactCount() == 1 && pair != nullptr && pair->isInSolver() &&
                pair->getCollision()->isHorizontalCollision(),
            "Fixture must establish a non-supporting solid contact in the solver");

    physics.removeColliderComponent(collider);
    require(collider->getIsRegisteredInGrid() && !collider->getIsRegisteredInPhysicsManager(),
            "The trigger change must occur while the collider is only in the grid");
    collider->setIsTrigger(true);
    physics.addColliderComponent(collider);
    // Exercise the narrow-phase fast path before a queued response refresh can fix the pair.
    physics.grid.applyPendingChanges();
    physics.narrowPhase(PhysicsManager::CollisionPhase::PreSolve);
    require(physics.getActiveContactCount() == 1 && !pair->isInSolver() &&
                pair->getCollision()->getResolutionType() == Collision::TRIGGER,
            "A re-registered trigger must keep its contact and leave the solid solver");

    physics.refreshChangedContactResponses();
    physics.removeColliderComponent(collider);
    collider->setIsTrigger(false);
    physics.addColliderComponent(collider);
    physics.synchronizeTransformsAndRefreshCollisions(PhysicsManager::CollisionPhase::PreSolve);
    require(physics.getActiveContactCount() == 1 && pair->isInSolver(),
            "Becoming solid again must restore solver membership before the next solve");
}
}  // namespace platformator_detail

int main() {
    test_collider_filter_defaults();
    test_collider_mask_solid_filtering(1);
    test_collider_mask_solid_filtering(4);
    test_trigger_filtering();
    test_filter_only_change_skips_surviving_narrowphase();
    platformator_detail::PhysicsRegistrationTest::preservesPendingFilter();
    platformator_detail::PhysicsRegistrationTest::defersFilterChangesDuringRetirement();
    platformator_detail::PhysicsRegistrationTest::cancelsDeferredMovementDuringIdleRemoval();
    platformator_detail::PhysicsRegistrationTest::refreshesTriggerResponse();
    std::cout << "physics_layer_test passed\n";
    return 0;
}
