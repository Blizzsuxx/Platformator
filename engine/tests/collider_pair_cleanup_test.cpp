#include "core/gamemanager.h"
#include <SDL3/SDL.h>
#include <oneapi/tbb/global_control.h>

#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <array>

#include "core/constants.h"
#include "core/flatmap.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"
#include "platformator/rigidbody.h"
#include "platformator/runtime.h"
#include "platformator/scriptcomponent.h"
#include "test_support.h"

namespace {
using platformator::Runtime;

constexpr double kTimeStep = FRAME_TIME;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

bool containsObjectId(Runtime& runtime, int objectId) {
    return runtime.getObjectById(objectId) != nullptr;
}

class TestBehavior : public Behavior {
   public:
    std::string getTypeName() const override {
        return "ColliderPairCleanupTestBehavior";
    }

    void serialize(nlohmann::json&) const override {}

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}
};

class DestroyOnUpdateBehavior : public TestBehavior {
   public:
    DestroyOnUpdateBehavior() : ran(false) {}

    void update(double) override {
        if (ran) {
            return;
        }

        ran = true;
        getRuntime().destroyGameObject(getGameObject());
    }

   private:
    bool ran;
};

class DriftBehavior : public TestBehavior {
   public:
    explicit DriftBehavior(const Eigen::Vector2f& delta) : delta(delta) {}

    void update(double) override {
        GameObject* gameObject = getGameObject();
        gameObject->setPosition(gameObject->getPosition() + delta);
    }

   private:
    Eigen::Vector2f delta;
};

class CollisionCounterBehavior : public TestBehavior {
   public:
    CollisionCounterBehavior() : enterCount(0), exitCount(0) {}

    void onCollisionEnter(const Collision*, Collider*, double) override {
        enterCount++;
    }

    void onCollisionExit(Collider*, double) override {
        exitCount++;
    }

    size_t enterCount;
    size_t exitCount;
};

class UpdateActionBehavior : public TestBehavior {
   public:
    std::function<void()> action;

    void update(double) override {
        if (action) {
            action();
        }
    }
};

GameObject* createStaticBox(Runtime& runtime, const std::string& name, float x, float y,
                            float width, float height) {
    return runtime.createGameObject()
        ->setName(name)
        ->addComponent<Rigidbody>(STATIC, false)
        ->addComponent<BoxCollider>(width, height)
        ->setPosition(Eigen::Vector2f(x, y));
}

GameObject* createDynamicCircle(Runtime& runtime, const std::string& name, float x, float y,
                                float radius) {
    return runtime.createGameObject()
        ->setName(name)
        ->addComponent<Rigidbody>(DYNAMIC, false)
        ->addComponent<CircleCollider>(radius)
        ->setPosition(Eigen::Vector2f(x, y));
}

void runEqualEndpointsAndMigration() {
    RuntimeOptions options;
    options.windowSettings.headless = true;
    Runtime runtime(options);
    auto* a = createStaticBox(runtime, "equal endpoints a", 0, 0, 4, 4);
    a->getComponent<BoxCollider>()->setIsTrigger(true);
    auto* b = createStaticBox(runtime, "equal endpoints b", 0, 0, 4, 4);
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    runtime.simulateFrame(kTimeStep);
    require(physics->getActiveContactCount() == 1,
            "Identical endpoint coordinates retain one confirmed overlap");
    b->setPosition({1000, 0});
    runtime.simulateFrame(kTimeStep);
    require(physics->getActiveContactCount() == 0,
            "Migration removes the old equal-endpoint overlap");
    b->setPosition({0, 0});
    runtime.simulateFrame(kTimeStep);
    require(physics->getActiveContactCount() == 1,
            "Migration back restores the equal-endpoint overlap");
}

void runDestroyedVictimCleanupScenario() {
    Runtime runtime;

    GameObject* survivor = createDynamicCircle(runtime, "Deletion Sync Survivor", 0.0f, 0.0f, 20.0f)
                               ->addComponent<ScriptComponent>();
    GameObject* victim = createStaticBox(runtime, "Deletion Sync Victim", 0.0f, 0.0f, 40.0f, 40.0f)
                             ->addComponent<ScriptComponent>();
    const int victimId = victim->getId();

    ScriptComponent* survivorScriptComponent = survivor->getComponent<ScriptComponent>();
    ScriptComponent* victimScriptComponent = victim->getComponent<ScriptComponent>();
    require(survivorScriptComponent != nullptr && victimScriptComponent != nullptr,
            "Collider pair cleanup regression failed to create the script components.");

    auto* survivorCounter = new CollisionCounterBehavior();
    survivorScriptComponent->addBehavior(survivorCounter);
    survivorScriptComponent->addBehavior(new DriftBehavior(Eigen::Vector2f(1.0f, 0.0f)));
    victimScriptComponent->addBehavior(new DestroyOnUpdateBehavior());

    runtime.simulateFrame(kTimeStep);
    require(survivorCounter->enterCount == 1,
            "Collider pair cleanup regression expected an initial collision enter before the "
            "victim was destroyed.");
    require(!containsObjectId(runtime, victimId),
            "Collider pair cleanup regression expected the victim to be removed from the "
            "GameManager immediately.");

    for (int frameIndex = 0; frameIndex < 8; ++frameIndex) {
        runtime.simulateFrame(kTimeStep);
    }

    require(survivorCounter->exitCount == 1,
            "Collider pair cleanup regression observed duplicate collision exits after the victim "
            "was destroyed.");
}

void runNonPrimaryRemovalCoverageScenario() {
    Runtime runtime;

    GameObject* covering = createStaticBox(runtime, "Coverage Long", 20.0f, 100.0f, 8.0f, 180.0f);
    GameObject* victim = createStaticBox(runtime, "Coverage Victim", 20.0f, 100.0f, 8.0f, 8.0f)
                             ->addComponent<ScriptComponent>();
    const int coveringId = covering->getId();
    const int victimId = victim->getId();
    BoxCollider* coveringCollider = covering->getComponent<BoxCollider>();
    BoxCollider* victimCollider = victim->getComponent<BoxCollider>();
    ScriptComponent* victimScriptComponent = victim->getComponent<ScriptComponent>();
    require(coveringCollider != nullptr && victimCollider != nullptr &&
                victimScriptComponent != nullptr,
            "Coverage removal scenario failed to create the required collider state.");

    for (int index = 0; index < 31; ++index) {
        const float x = 110.0f + static_cast<float>(index % 3) * 8.0f;
        const float y = 8.0f + static_cast<float>(index) * 5.5f;
        createStaticBox(runtime, "Coverage Filler " + std::to_string(index), x, y, 4.0f, 4.0f);
    }

    runtime.simulateFrame(kTimeStep);
    require(platformator_detail::RuntimeAccess::physicsManager()->getGrid().containsCellPair(
                coveringCollider, victimCollider),
            "Coverage removal scenario expected an initial same-cell full-overlap pair before "
            "deletion.");

    victimScriptComponent->addBehavior(new DestroyOnUpdateBehavior());
    runtime.simulateFrame(kTimeStep);

    require(!containsObjectId(runtime, victimId),
            "Coverage removal scenario expected the victim to be removed from the GameManager "
            "immediately.");
    require(containsObjectId(runtime, coveringId),
            "Coverage removal scenario unexpectedly removed the covering collider.");
    require(
        !platformator_detail::RuntimeAccess::physicsManager()->getGrid().containsCellPair(
            coveringCollider, victimCollider),
        "Coverage removal scenario left a stale same-cell pair witness for the removed victim.");
}

void runDirectAabbDeltaFlush() {
    Runtime runtime(test_support::physicsOnly());
    Grid grid;
    AABB aabb(&grid);
    constexpr size_t colliderCount = 16;
    constexpr size_t pairCount = colliderCount * (colliderCount - 1) / 2;
    std::vector<Collider*> colliders;
    for (size_t i = 0; i < colliderCount; ++i) {
        auto* collider = createStaticBox(runtime, "Batch collider", 100, 100, 20, 20)
                             ->getComponent<BoxCollider>();
        platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
        colliders.push_back(collider);
    }

    std::vector<Collider*> repeated = colliders;
    repeated.insert(repeated.end(), colliders.begin(), colliders.end());
    aabb.add(colliders.front());
    aabb.addBatch(repeated);
    require(grid.hasPendingChanges(), "Direct AABB additions must schedule a Grid flush.");
    grid.applyPendingChanges();
    require(grid.getCandidatePairCount() == pairCount,
            "Duplicate additions must create each pair once.");

    for (Collider* collider : colliders) {
        aabb.remove(collider);
    }
    require(grid.hasPendingChanges(), "Direct AABB removals must schedule a Grid flush.");
    grid.applyPendingChanges();
    require(!grid.hasPendingChanges() && aabb.getIsEmpty() && grid.getCandidatePairCount() == 0,
            "Direct removals must clear all pairs on the next Grid flush.");
}

void runGridBatchRemoval() {
    Runtime runtime(test_support::physicsOnly());
    constexpr size_t colliderCount = 16;
    constexpr size_t pairCount = colliderCount * (colliderCount - 1) / 2;
    std::vector<GameObject*> objects;
    for (size_t i = 0; i < colliderCount; ++i) {
        objects.push_back(createStaticBox(runtime, "Batch collider", 100, 100, 20, 20));
    }
    runtime.simulateFrame(kTimeStep);

    const Grid& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    require(grid.getCells().size() == 1 && grid.getCandidatePairCount() == pairCount,
            "All batch colliders must start in one cell.");

    const auto setActive = [&](size_t count, bool active) {
        runtime.simulateFrameWithCustomCallback(kTimeStep, [&](double) {
            for (size_t i = 0; i < count; ++i) {
                objects[i]->setActive(active);
            }
        });
    };
    setActive(colliderCount - 1, false);
    require(grid.getCells().size() == 1 && grid.getCandidatePairCount() == 0 &&
                objects.back()->getComponent<BoxCollider>()->getIsRegisteredInGrid(),
            "A partial removal must preserve the remaining collider and its cell.");

    setActive(colliderCount - 1, true);
    require(grid.getCandidatePairCount() == pairCount, "Reinsertion must restore all pairs.");
    setActive(colliderCount, false);
    require(grid.getCells().empty() && grid.getCandidatePairCount() == 0,
            "A full batch must clear the cell and all its pairs.");

    setActive(colliderCount, true);
    require(grid.getCells().size() == 1 && grid.getCandidatePairCount() == pairCount,
            "The cell must accept insertions after the full removal.");
}

void runColliderParticipationBoundary() {
    Runtime runtime(test_support::physicsOnly());
    auto* target =
        createStaticBox(runtime, "Target", 100, 100, 20, 20)->addComponent<ScriptComponent>();
    auto* mover = createStaticBox(runtime, "Mover", 500, 100, 20, 20);
    auto* leaving = createStaticBox(runtime, "Leaving", 900, 100, 20, 20);
    auto* targetCollider = target->getComponent<BoxCollider>();
    auto* moverCollider = mover->getComponent<BoxCollider>();
    auto* leavingCollider = leaving->getComponent<BoxCollider>();
    targetCollider->setIsTrigger(true);
    auto* observer = new UpdateActionBehavior;
    target->getComponent<ScriptComponent>()->addBehavior(observer);
    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics.getGrid();
    runtime.simulateFrame(kTimeStep);

    bool observed = false;
    observer->action = [&] {
        if (observed) {
            return;
        }
        observed = true;
        for (auto* collider : {moverCollider, leavingCollider}) {
            require(
                !collider->getIsRegisteredInPhysicsManager() && !collider->getIsRegisteredInGrid(),
                "Pre-physics deactivation must remove both registrations before Update.");
        }
        require(grid.getCells().size() == 1 && grid.getCandidatePairCount() == 0 &&
                    physics.getActiveContactCount() == 0,
                "Deactivated movers must leave no bindings or contact candidates.");
        mover->setActive(true);
    };
    runtime.simulateFrameWithCustomCallback(kTimeStep, [&](double) {
        mover->setPosition({100, 100});
        leavingCollider->setOffset({1e14f, 0});
        mover->setActive(false);
        leaving->removeComponent(COLLIDER);
    });

    require(observed && moverCollider->getIsRegisteredInPhysicsManager() &&
                !moverCollider->getIsRegisteredInGrid() &&
                leaving->getComponent<Collider>() == nullptr && grid.getCells().size() == 1,
            "Reactivation during Update reconciles registration at cleanup without flushing adds "
            "to Grid.");
    runtime.simulateFrame(kTimeStep);
    require(moverCollider->getIsRegisteredInGrid() && physics.getActiveContactCount() == 1 &&
                grid.containsCellPair(targetCollider, moverCollider),
            "Reactivation in the same frame must flush to Grid and pick up the overlap on the next "
            "physics step.");
}

void runMultiWitnessTransitions() {
    Runtime runtime;
    auto* a = createStaticBox(runtime, "wide a", 0, 0, 600, 600)->addComponent<ScriptComponent>();
    auto* b = createStaticBox(runtime, "wide b", 50, 0, 600, 600);
    a->getComponent<BoxCollider>()->setIsTrigger(true);
    auto* counter = new CollisionCounterBehavior;
    a->getComponent<ScriptComponent>()->addBehavior(counter);
    // Populate the initial narrow-phase batch beyond its parallel threshold.
    for (int i = 0; i < 70; ++i) {
        const float x = 10000.0f + i * 400.0f;
        createStaticBox(runtime, "parallel witness a", x, 0, 10, 10)
            ->getComponent<BoxCollider>()
            ->setIsTrigger(true);
        createStaticBox(runtime, "parallel witness b", x, 0, 10, 10);
    }
    runtime.simulateFrame(kTimeStep);
    require(counter->enterCount == 1, "Multiple cell witnesses produce one Enter");
    b->setPosition({210, 0});
    runtime.simulateFrame(kTimeStep);
    runtime.simulateFrame(kTimeStep);
    require(counter->enterCount == 1 && counter->exitCount == 0,
            "Losing only some witnesses preserves contact");
    b->setPosition({2000, 0});
    runtime.simulateFrame(kTimeStep);
    require(counter->exitCount == 1, "Losing the final witness ends contact once");
    b->setPosition({50, 0});
    runtime.simulateFrame(kTimeStep);
    require(counter->enterCount == 2, "Returning after final witness loss creates a new contact");
    b->getComponent<BoxCollider>()->setCollisionMask(0);
    runtime.simulateFrame(kTimeStep);
    require(counter->exitCount == 2, "Filter exclusion ends contact once");
    b->getComponent<BoxCollider>()->setCollisionMask(1);
    runtime.simulateFrame(kTimeStep);
    require(counter->enterCount == 3, "Re-enabled overlap begins a new lifetime");
    b->setActive(false);
    require(counter->exitCount == 3, "Idle deactivation exits before reclamation");
    b->setActive(true);
    runtime.simulateFrame(kTimeStep);
    require(counter->enterCount == 4, "Reactivation confirms a fresh contact");
    b->removeComponent(COLLIDER);
    for (int i = 0; i < 3; ++i) {
        runtime.simulateFrame(kTimeStep);
    }
    require(counter->exitCount == 4, "Collider removal closes only its own contact lifetime");
}

void runFlatHashMapSingleProbeEraseAndPrefetch() {
    struct ConstantWrapHash {
        size_t operator()(int) const noexcept {
            return 7u;
        }
    };
    struct CollidingBucketHash {
        size_t operator()(int key) const noexcept {
            return static_cast<size_t>(key & 3);
        }
    };

    // 1. Empty-map prefetch safety (capacity == 0) and after clearAndRelease().
    {
        FlatHashMap<int, int*, ConstantWrapHash, std::equal_to<int>, 8> emptyMap;
        emptyMap.prefetch(0);
        emptyMap.prefetch(42);
        const auto missing = emptyMap.findSlot(42);
        require(!missing && missing.slot == decltype(emptyMap)::INVALID_SLOT &&
                    missing.value == nullptr && emptyMap.empty(),
                "Empty FlatHashMap prefetch and findSlot must be safe and return empty.");

        int v = 99;
        emptyMap.insertOrAssign(42, &v);
        emptyMap.prefetch(42);
        emptyMap.clearAndRelease();
        emptyMap.prefetch(42);
        require(emptyMap.empty() && !emptyMap.findSlot(42),
                "FlatHashMap prefetch after clearAndRelease must be safe.");
    }

    // 2. Wrap-around collision chain: erase middle, head, and tail via findSlot + eraseSlot /
    // extractSlot and verify backward-shift preserves every remaining key.
    {
        FlatHashMap<int, int*, ConstantWrapHash, std::equal_to<int>, 8> map;
        std::array<int, 5> values = {10, 20, 30, 40, 50};
        for (int i = 0; i < 5; ++i) {
            map.insertOrAssign(values[static_cast<size_t>(i)], &values[static_cast<size_t>(i)]);
        }

        const auto verifyState = [&](const std::vector<int>& present,
                                     const std::vector<int>& absent, const std::string& label) {
            require(map.size() == present.size(), label + " size mismatch");
            for (int key : present) {
                const int* found = map.find(key);
                const auto slot = map.findSlot(key);
                require(found != nullptr && *found == key && slot && slot.value == found,
                        label + " missing or corrupted live key " + std::to_string(key));
            }
            for (int key : absent) {
                require(map.find(key) == nullptr && !map.findSlot(key),
                        label + " erased key still present " + std::to_string(key));
            }
        };

        // Erase middle (30), then head (10), then tail (50), then reinsert and drain.
        auto slot30 = map.findSlot(30);
        require(slot30 && *slot30.value == 30, "Expected key 30 before middle erase");
        int* extracted30 = map.extractSlot(slot30.slot);
        require(extracted30 == &values[2], "extractSlot returned wrong pointer for middle key");
        verifyState({10, 20, 40, 50}, {30}, "After middle erase:");

        auto slot10 = map.findSlot(10);
        require(slot10 && *slot10.value == 10, "Expected key 10 before head erase");
        map.eraseSlot(slot10.slot);
        verifyState({20, 40, 50}, {10, 30}, "After head erase:");

        auto slot50 = map.findSlot(50);
        require(slot50 && *slot50.value == 50, "Expected key 50 before tail erase");
        map.eraseSlot(slot50.slot);
        verifyState({20, 40}, {10, 30, 50}, "After tail erase:");

        // Reinsert erased keys and drain all via findSlot + eraseSlot.
        map.insertOrAssign(30, &values[2]);
        map.insertOrAssign(10, &values[0]);
        verifyState({10, 20, 30, 40}, {50}, "After reinsertion:");
        for (int key : {20, 10, 40, 30}) {
            auto s = map.findSlot(key);
            require(s && *s.value == key, "Expected key during drain");
            map.eraseSlot(s.slot);
        }
        require(map.empty() && map.size() == 0, "Drained map must be empty");
    }

    // 3. Heavy multi-bucket collision stress with 64 keys sharing 4 buckets.
    {
        FlatHashMap<int, int*, CollidingBucketHash, std::equal_to<int>, 8> map;
        constexpr int kCount = 64;
        std::array<int, kCount> values{};
        std::vector<bool> alive(kCount, true);
        for (int i = 0; i < kCount; ++i) {
            values[static_cast<size_t>(i)] = i;
            map.insertOrAssign(i, &values[static_cast<size_t>(i)]);
        }

        // Erase in interleaved order (evens from middle outward, then odds) to stress backward
        // shifts across overlapping probe chains.
        std::vector<int> eraseOrder;
        for (int i = 0; i < kCount; i += 2) {
            eraseOrder.push_back((i + 16) % kCount);
        }
        for (int i = 1; i < kCount; i += 2) {
            eraseOrder.push_back((kCount - i) % kCount);
        }

        size_t expectedSize = kCount;
        for (int key : eraseOrder) {
            map.prefetch(key);
            const auto slot = map.findSlot(key);
            require(slot && slot.value == &values[static_cast<size_t>(key)],
                    "Heavy collision lookup failed before erase for key " + std::to_string(key));
            map.eraseSlot(slot.slot);
            alive[static_cast<size_t>(key)] = false;
            --expectedSize;
            require(map.size() == expectedSize, "Heavy collision size mismatch after erase");
            require(map.find(key) == nullptr && !map.findSlot(key),
                    "Heavy collision erased key still findable: " + std::to_string(key));
            for (int check = 0; check < kCount; ++check) {
                int* found = map.find(check);
                if (alive[static_cast<size_t>(check)]) {
                    require(found == &values[static_cast<size_t>(check)],
                            "Heavy collision backward-shift broke live key " +
                                std::to_string(check));
                } else {
                    require(found == nullptr,
                            "Heavy collision dead key resurrected " + std::to_string(check));
                }
            }
        }
        require(map.empty(), "Heavy collision map must be empty after full drain");
    }
}

void runCandidatePairRemovedFastAndSlowPaths() {
    // 1. !hasCollision fast path: overlapping fat AABBs in the same cell, zero tight contact.
    {
        Runtime runtime(test_support::physicsOnly());
        auto* a = createDynamicCircle(runtime, "FastPath A", 0.0f, 0.0f, 10.0f)
                      ->addComponent<ScriptComponent>();
        auto* b = createDynamicCircle(runtime, "FastPath B", 20.5f, 0.0f, 10.0f);
        auto* counter = new CollisionCounterBehavior();
        a->getComponent<ScriptComponent>()->addBehavior(counter);
        auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        const auto& grid = physics->getGrid();
        auto* colA = a->getComponent<CircleCollider>();
        auto* colB = b->getComponent<CircleCollider>();

        runtime.simulateFrame(kTimeStep);
        const ColliderPair* pair = grid.getCandidatePairPool().find(colA, colB);
        require(pair != nullptr && pair->getCollision() == nullptr && !pair->isInSolver() &&
                    grid.getCandidatePairCount() == 1 && physics->getActiveContactCount() == 0,
                "Fast-path setup expected one non-colliding candidate pair.");

        b->setPosition({5000.0f, 0.0f});
        runtime.simulateFrame(kTimeStep);
        require(grid.getCandidatePairCount() == 0 && physics->getActiveContactCount() == 0 &&
                    counter->enterCount == 0 && counter->exitCount == 0,
                "Non-colliding candidate pair removal must stay clean with zero events.");
    }

    // 2. hasCollision == true (dynamic-dynamic): exit event, island/solver removal, and partner
    // wake-up when final cell witness disappears directly.
    {
        Runtime runtime(test_support::physicsOnly());
        auto* sleeperObj = runtime.createGameObject()
                               ->setName("DynSleeper")
                               ->addComponent<Rigidbody>(DYNAMIC, false)
                               ->addComponent<BoxCollider>(20.0f, 20.0f)
                               ->addComponent<ScriptComponent>()
                               ->setPosition({0.0f, 0.0f});
        auto* moverObj = runtime.createGameObject()
                             ->setName("DynMover")
                             ->addComponent<Rigidbody>(DYNAMIC, false)
                             ->addComponent<BoxCollider>(20.0f, 20.0f)
                             ->setPosition({5.0f, 0.0f});
        auto* counter = new CollisionCounterBehavior();
        sleeperObj->getComponent<ScriptComponent>()->addBehavior(counter);
        auto* sleeperRb = sleeperObj->getComponent<Rigidbody>();
        auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        const auto& grid = physics->getGrid();

        runtime.simulateFrame(kTimeStep);
        const ColliderPair* pair = grid.getCandidatePairPool().find(
            sleeperObj->getComponent<BoxCollider>(), moverObj->getComponent<BoxCollider>());
        require(pair != nullptr && pair->getCollision() != nullptr && pair->isInSolver() &&
                    physics->getActiveContactCount() == 1 && counter->enterCount == 1 &&
                    counter->exitCount == 0,
                "Dynamic-dynamic setup expected an active solver contact.");

        sleeperRb->setIsSleeping(true);
        require(sleeperRb->getIsSleeping(), "Expected dynamic partner to be sleeping before exit.");

        // Move mover far away in one step so pair removal runs onCandidatePairRemoved directly
        // while hasCollision is still true.
        moverObj->setPosition({5000.0f, 0.0f});
        runtime.simulateFrame(kTimeStep);
        require(counter->exitCount == 1 && physics->getActiveContactCount() == 0 &&
                    grid.getCandidatePairCount() == 0 && !sleeperRb->getIsSleeping(),
                "Dynamic-dynamic pair removal must emit exit, clear solver contact, and wake "
                "sleeping partner.");

        // Step once more to confirm no stale island/graph entries remain.
        runtime.simulateFrame(kTimeStep);
        require(physics->getActiveContactCount() == 0,
                "Post-removal step must keep zero active contacts for dynamic-dynamic pair.");
    }

    // 3. hasCollision == true (kinematic-dynamic): exit event, solver removal, and dynamic partner
    // wake-up.
    {
        Runtime runtime(test_support::physicsOnly());
        auto* dynObj = runtime.createGameObject()
                           ->setName("KinDynPartner")
                           ->addComponent<Rigidbody>(DYNAMIC, false)
                           ->addComponent<BoxCollider>(20.0f, 20.0f)
                           ->addComponent<ScriptComponent>()
                           ->setPosition({0.0f, 0.0f});
        auto* kinObj = runtime.createGameObject()
                           ->setName("KinMover")
                           ->addComponent<Rigidbody>(KINEMATIC, false)
                           ->addComponent<BoxCollider>(20.0f, 20.0f)
                           ->setPosition({5.0f, 0.0f});
        auto* counter = new CollisionCounterBehavior();
        dynObj->getComponent<ScriptComponent>()->addBehavior(counter);
        auto* dynRb = dynObj->getComponent<Rigidbody>();
        auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        const auto& grid = physics->getGrid();

        runtime.simulateFrame(kTimeStep);
        const ColliderPair* pair = grid.getCandidatePairPool().find(
            dynObj->getComponent<BoxCollider>(), kinObj->getComponent<BoxCollider>());
        require(pair != nullptr && pair->getCollision() != nullptr && pair->isInSolver() &&
                    physics->getActiveContactCount() == 1 && counter->enterCount == 1 &&
                    counter->exitCount == 0,
                "Kinematic-dynamic setup expected an active solver contact.");

        dynRb->setIsSleeping(true);
        require(dynRb->getIsSleeping(),
                "Expected dynamic partner to be sleeping before kinematic removal.");

        kinObj->setPosition({5000.0f, 0.0f});
        runtime.simulateFrame(kTimeStep);
        require(counter->exitCount == 1 && physics->getActiveContactCount() == 0 &&
                    grid.getCandidatePairCount() == 0 && !dynRb->getIsSleeping(),
                "Kinematic-dynamic pair removal must emit exit, clear solver contact, and wake "
                "sleeping dynamic partner.");

        runtime.simulateFrame(kTimeStep);
        require(physics->getActiveContactCount() == 0,
                "Post-removal step must keep zero active contacts for kinematic-dynamic pair.");
    }

    // 4. hasCollision == true (kinematic-static): kinematicSolverPairs cleanup and exit event.
    {
        Runtime runtime(test_support::physicsOnly());
        auto* staticObj = createStaticBox(runtime, "KinStaticFloor", 0.0f, 0.0f, 20.0f, 20.0f)
                              ->addComponent<ScriptComponent>();
        auto* kinObj = runtime.createGameObject()
                           ->setName("KinStaticMover")
                           ->addComponent<Rigidbody>(KINEMATIC, false)
                           ->addComponent<BoxCollider>(20.0f, 20.0f)
                           ->setPosition({5.0f, 0.0f});
        auto* counter = new CollisionCounterBehavior();
        staticObj->getComponent<ScriptComponent>()->addBehavior(counter);
        auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        const auto& grid = physics->getGrid();

        runtime.simulateFrame(kTimeStep);
        const ColliderPair* pair = grid.getCandidatePairPool().find(
            staticObj->getComponent<BoxCollider>(), kinObj->getComponent<BoxCollider>());
        require(pair != nullptr && pair->getCollision() != nullptr && pair->isInSolver() &&
                    physics->getActiveContactCount() == 1 && counter->enterCount == 1 &&
                    counter->exitCount == 0,
                "Kinematic-static setup expected an active kinematic solver contact.");

        kinObj->setPosition({5000.0f, 0.0f});
        runtime.simulateFrame(kTimeStep);
        require(counter->exitCount == 1 && physics->getActiveContactCount() == 0 &&
                    grid.getCandidatePairCount() == 0,
                "Kinematic-static pair removal must emit exit and clear kinematic solver contact.");

        runtime.simulateFrame(kTimeStep);
        require(physics->getActiveContactCount() == 0,
                "Post-removal step must keep zero active contacts for kinematic-static pair.");
    }
}

}  // namespace

int main() {
    test_support::headlessEnvironment();

    try {
        runDestroyedVictimCleanupScenario();
        runNonPrimaryRemovalCoverageScenario();
        runDirectAabbDeltaFlush();
        runGridBatchRemoval();
        runColliderParticipationBoundary();
        runFlatHashMapSingleProbeEraseAndPrefetch();
        runCandidatePairRemovedFastAndSlowPaths();
        for (size_t workers : {size_t(1), size_t(6)}) {
            tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
            runMultiWitnessTransitions();
            runEqualEndpointsAndMigration();
        }

        std::cout << "[PASS] collider_pair_cleanup_test\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "[FAIL] collider_pair_cleanup_test: " << exception.what() << '\n';
        return 1;
    }
}
