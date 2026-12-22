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

#include "core/constants.h"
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
}  // namespace

int main() {
    test_support::headlessEnvironment();

    try {
        runDestroyedVictimCleanupScenario();
        runNonPrimaryRemovalCoverageScenario();
        runDirectAabbDeltaFlush();
        runGridBatchRemoval();
        runColliderParticipationBoundary();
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
