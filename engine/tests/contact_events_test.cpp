#include <oneapi/tbb/global_control.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/scriptcomponent.h>

#include <cmath>
#include <functional>
#include <iostream>
#include <string_view>
#include <vector>

#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "runtime_work_probe.h"
#include "test_support.h"

using namespace test_support;
template <typename T>
concept HasStayCallback = requires(T& value, const Collision* contact, Collider* other) {
    value.onCollisionStay(contact, other, 0.0);
};
template <typename T>
concept HasStayEvent = requires { T::COLLISION_STAY; };
static_assert(!HasStayCallback<::Behavior>);
static_assert(!HasStayEvent<PhysicsEvent>);

namespace {
struct Counts {
    int enters = 0, exits = 0;
};

struct Listener : test_support::Behavior {
    explicit Listener(Counts& counts) : counts(counts) {}

    void onCollisionEnter(const Collision* collision, Collider* other, double) override {
        require(collision && other && other->getGameObject(), "Enter payload must be live");
        ++counts.enters;
        if (enterAction) {
            enterAction();
        }
    }

    void onCollisionExit(Collider* other, double) override {
        require(other && other->getGameObject(),
                "Exit endpoint must remain readable through dispatch");
        ++counts.exits;
        if (exitAction) {
            exitAction();
        }
    }

    Counts& counts;
    std::function<void()> enterAction, exitAction;
};

Listener* attach(GameObject* object, Counts& counts) {
    if (!object->getComponent<ScriptComponent>()) {
        object->addComponent<ScriptComponent>();
    }
    auto* listener = new Listener(counts);
    object->getComponent<ScriptComponent>()->addBehavior(listener);
    return listener;
}

std::vector<std::string> collect(PhysicsManager* physics) {
    std::vector<std::string> result;
    for (const auto& event : physics->getPendingPhysicsEvents()) {
        require(event.colliderA->getHandle() < event.colliderB->getHandle(),
                "Canonical endpoints include generations");
        if (event.type == PhysicsEvent::COLLISION_ENTER) {
            require(event.collision.has_value(), "Confirmed Enter has contact payload");
        }
        if (event.type == PhysicsEvent::COLLISION_EXIT) {
            require(!event.collision.has_value(), "Exit does not retain contact memory");
        }
        result.push_back(std::to_string(int(event.type)) + ":" +
                         event.colliderA->getGameObject()->getName() + "/" +
                         event.colliderB->getGameObject()->getName());
    }
    return result;
}

std::vector<std::string> transitions(size_t workers, int recipients) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    Counts aCounts, bCounts;
    platformator::Runtime runtime(physicsOnly());
    std::vector<GameObject*> targets;
    for (int i = 0; i < 128; ++i) {
        auto* a = runtime.createGameObject()
                      ->setName("a" + std::to_string(i))
                      ->setPosition({float(i) * 20, 0})
                      ->addComponent<CircleCollider>(2);
        auto* b = runtime.createGameObject()
                      ->setName("b" + std::to_string(i))
                      ->setPosition({float(i) * 20 + 3, 3})
                      ->addComponent<CircleCollider>(2);
        a->getComponent<CircleCollider>()->setIsTrigger(true);
        b->getComponent<CircleCollider>()->setIsTrigger(true);
        if (recipients > 0) {
            attach(a, aCounts);
        }
        if (recipients > 1) {
            attach(b, bCounts);
        }
        targets.push_back(b);
    }
    runtime.simulateFrame(dt);  // Startup and separated-shape candidate publication.
    require(aCounts.enters == 0 && bCounts.enters == 0,
            "AABB overlap is not confirmed circle contact");
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    for (int i = 0; i < 128; ++i) {
        targets[i]->setPosition({float(i) * 20 + 2, 2});
    }
    platformator_detail::RuntimeAccess::gameManager().commitMutationsAndSceneChanges();
    physics->synchronizeTransformsAndRefreshCollisions();
    auto enters = collect(physics);
    require(enters.size() == (recipients > 0 ? 128 : 0),
            "Every observed absent-to-present contact generates Enter; unobserved pairs skip event "
            "recording");
    for (const auto& event : physics->getPendingPhysicsEvents()) {
        require(event.type == PhysicsEvent::COLLISION_ENTER, "Only entry edges");
    }
    physics->handlePendingPhysicsEvents(dt);
    require(aCounts.enters == (recipients > 0 ? 128 : 0) &&
                bCounts.enters == (recipients > 1 ? 128 : 0),
            "Pair generation differs from endpoint delivery");
    for (int i = 0; i < 128; ++i) {
        targets[i]->setPosition({float(i) * 20 + 1, 2});
    }
    physics->synchronizeTransformsAndRefreshCollisions();
    require(physics->getPendingPhysicsEvents().empty() && physics->getActiveContactCount() == 128,
            "Recomputed trigger overlaps retain contact membership without transition events");
    // Movement leaves AABB candidates overlapping but separates circle geometry.
    for (int i = 0; i < 128; ++i) {
        targets[i]->setPosition({float(i) * 20 + 3, 3});
    }
    platformator_detail::RuntimeAccess::gameManager().commitMutationsAndSceneChanges();
    physics->synchronizeTransformsAndRefreshCollisions();
    auto exits = collect(physics);
    require(exits.size() == (recipients > 0 ? 128 : 0),
            "Every observed geometric ending generates exactly one Exit");
    for (const auto& event : physics->getPendingPhysicsEvents()) {
        require(event.type == PhysicsEvent::COLLISION_EXIT, "Only exit edges");
    }
    physics->handlePendingPhysicsEvents(dt);
    require(
        aCounts.exits == (recipients > 0 ? 128 : 0) && bCounts.exits == (recipients > 1 ? 128 : 0),
        "Each eligible endpoint receives Exit once");
    enters.insert(enters.end(), exits.begin(), exits.end());
    return enters;
}

void mixedTransitionOrder() {
    Counts counts;
    std::vector<std::string> trace;
    platformator::Runtime runtime(physicsOnly());
    // Give the entering pair lower handles so pair-only sorting would put Enter first.
    auto* newA = runtime.createGameObject()->setPosition({50, 0})->addComponent<CircleCollider>(2);
    auto* newB = runtime.createGameObject()->setPosition({53, 3})->addComponent<CircleCollider>(2);
    auto* oldA = runtime.createGameObject()->addComponent<CircleCollider>(2);
    auto* oldB = runtime.createGameObject()->setPosition({2, 2})->addComponent<CircleCollider>(2);
    auto* newListenerA = attach(newA, counts);
    auto* newListenerB = attach(newB, counts);
    auto* oldListenerA = attach(oldA, counts);
    auto* oldListenerB = attach(oldB, counts);
    runtime.simulateFrame(dt);
    newListenerA->enterAction = [&] { trace.push_back("enter:newA"); };
    newListenerB->enterAction = [&] { trace.push_back("enter:newB"); };
    oldListenerA->exitAction = [&] { trace.push_back("exit:oldA"); };
    oldListenerB->exitAction = [&] { trace.push_back("exit:oldB"); };
    newB->setPosition({52, 2});
    oldB->setPosition({3, 3});
    platformator_detail::RuntimeAccess::gameManager().commitMutationsAndSceneChanges();
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    physics->synchronizeTransformsAndRefreshCollisions();
    require(physics->getPendingPhysicsEvents().size() == 2,
            "Mixed batch contains one ending and one beginning");
    physics->handlePendingPhysicsEvents(dt);
    require(trace == std::vector<std::string>{"exit:oldA", "exit:oldB", "enter:newA", "enter:newB"},
            "Exit family precedes Enter, with canonical endpoint delivery inside each pair");
    std::cout << "mixed batch:";
    for (const auto& entry : trace) {
        std::cout << ' ' << entry;
    }
    std::cout << '\n';
}

void eventsRecordedDuringDispatch() {
    struct Recorder : test_support::Behavior {
        std::function<void(const Collision&)> onEnter;

        void onCollisionEnter(const Collision* collision, Collider*, double) override {
            onEnter(*collision);
        }
    };

    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->addComponent<CircleCollider>(2)
                  ->addComponent<ScriptComponent>();
    auto* b = runtime.createGameObject()->setPosition({100, 0})->addComponent<CircleCollider>(2);
    auto* listener = a->getComponent<ScriptComponent>()->addBehavior(new Recorder());
    runtime.simulateFrame(dt);

    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    const ColliderPair pair(a->getComponent<Collider>(), b->getComponent<Collider>());
    constexpr int count = 32;
    const auto record = [&](int sequence) {
        Collision payload(pair.getObjectA(), pair.getObjectB());
        payload.setNormal({static_cast<float>(sequence), 0.0f});
        physics->recordContactTransition(PhysicsEvent::COLLISION_ENTER, &pair, &payload);
    };
    std::vector<int> trace;
    listener->onEnter = [&](const Collision& payload) {
        const auto sequence = static_cast<int>(payload.getNormal().x());
        if (trace.empty()) {
            require(physics->getPendingPhysicsEvents().empty(),
                    "Dispatch must own the current batch outside the pending queue");
            record(count);
            require(physics->getPendingPhysicsEvents().front().stage == 0,
                    "Events recorded during a callback must start a fresh stage");
            require(payload.getNormal().x() == static_cast<float>(sequence),
                    "Recording an event must preserve the current collision payload");
        }
        trace.push_back(sequence);
    };
    for (int i = 0; i < count; ++i) {
        record(i);
    }
    platformator_detail::RuntimeAccess::gameManager().commitMutationsAndSceneChanges();

    require(trace.size() == count + 1 && physics->getPendingPhysicsEvents().empty(),
            "The same commit must deliver the new event after the original batch");
    for (int i = 0; i <= count; ++i) {
        require(trace[i] == i, "Equal-key events must dispatch in insertion order");
    }
}

void movingBodyKeepsIslandAwakeAcrossSleeper() {
    platformator::Runtime runtime(physicsOnly());
    const auto makeBody = [&](float x) {
        return runtime.createGameObject()
            ->setPosition({x, 0})
            ->addComponent<CircleCollider>(2)
            ->addComponent<Rigidbody>(DYNAMIC, false)
            ->getComponent<Rigidbody>();
    };
    auto* quiet = makeBody(0);
    auto* sleeping = makeBody(3);
    auto* moving = makeBody(6);
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    physics->synchronizeTransformsAndRefreshCollisions();
    sleeping->setIsSleeping(true);
    moving->setVelocity({2 * LINEAR_SLEEP_THRESHOLD, 0})->setSleepTimer(dt);
    quiet->setSleepTimer(SLEEP_DELAY - dt / 2);
    physics->synchronizeTransformsAndRefreshCollisions();

    size_t solverPairs = 0;
    physics->forEachContactPair(
        [&](const ColliderPair* pair) { solverPairs += pair->isInSolver(); });
    require(solverPairs == 2, "The sleeping middle body must connect both solver contacts");
    physics->updateSleepingStates(dt);
    require(!quiet->getIsSleeping() && quiet->getSleepTimer() == 0.0 && sleeping->getIsSleeping(),
            "Motion resets the whole island's quiet time across an already sleeping body");
    require(!moving->getIsSleeping() && moving->getSleepTimer() == 0.0,
            "The moving component must stay awake and reset its timer");
}

void quiet() {
    Counts counts;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    attach(a, counts);
    runtime.simulateFrame(dt);
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    for (int i = 0; i < 100; ++i) {
        physics->synchronizeTransformsAndRefreshCollisions();
        require(physics->getPendingPhysicsEvents().empty(),
                "Persistent contacts generate no recurring event");
        physics->handlePendingPhysicsEvents(dt);
    }
    require(counts.enters == 1 && counts.exits == 0, "Quiet contacts are silent after Enter");
    b->setPosition({1000, 0});
    runtime.simulateFrame(dt);
    require(counts.exits == 1, "Separation exits once");
    b->setPosition({0, 0});
    runtime.simulateFrame(dt);
    require(counts.enters == 2, "Re-contact produces a real new Enter");
}

void lateScript() {
    Counts early, late, replacement, additional;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    runtime.simulateFrame(dt);
    attach(a, late);
    attach(b, early);
    runtime.simulateFrame(dt);
    require(late.enters == 0 && early.enters == 0, "Late startup does not replay Enter");
    attach(a, additional);
    runtime.simulateFrame(dt);
    require(additional.enters == 0, "Adding a behavior to a live script does not replay Enter");
    a->removeComponent(SCRIPT);
    attach(a, replacement);
    runtime.simulateFrame(dt);
    require(replacement.enters == 0, "Replacing a script does not change contacts");
    b->getComponent<BoxCollider>()->setCollisionMask(0);
    runtime.simulateFrame(dt);
    require(replacement.exits == 1 && early.exits == 1,
            "Late recipients receive the actual Exit without Enter");
}

void retirementDuringEnter() {
    Counts first, second;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* listener = attach(a, first);
    attach(b, second);
    listener->enterAction = [&] { b->destroy(); };
    runtime.simulateFrame(dt);
    require(first.enters == 1 && second.enters == 0 && first.exits == 1,
            "Retirement suppresses later Enter while cleanup Exit retains readable endpoints");
}

void colliderReplacementBeforePhysics() {
    Counts first, second;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    attach(a, first);
    attach(b, second);
    runtime.simulateFrame(dt);
    runtime.simulateFrameWithCustomCallback(dt,
                                            [&](double) { a->addComponent<CircleCollider>(10); });
    require(first.enters == 2 && first.exits == 0 && second.enters == 2 && second.exits == 1,
            "Replacement starts its contact in the same step and only the survivor receives the "
            "retired collider's Exit");
}

void eligibilityAtDelivery() {
    Counts first, second;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* listener = attach(a, first);
    attach(b, second);
    listener->enterAction = [&] { b->removeComponent(SCRIPT); };
    runtime.simulateFrame(dt);
    require(first.enters == 1 && second.enters == 0,
            "Eligibility is checked independently at each endpoint delivery");
    attach(b, second);
    runtime.simulateFrame(dt);
    require(second.enters == 0, "New recipient does not replay the skipped event");
    b->setPosition({1000, 0});
    runtime.simulateFrame(dt);
    require(first.exits == 1 && second.exits == 1, "Replacement receives the actual future ending");
}

void colliderReplacementDuringDelivery() {
    Counts first, second;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* listener = attach(a, first);
    attach(b, second);
    listener->enterAction = [&] { b->addComponent<CircleCollider>(10); };

    runtime.simulateFrame(dt);
    require(first.enters == 1 && first.exits == 1 && second.enters == 0 && second.exits == 0,
            "Replacing the second collider must skip its old callbacks even if its script is live");
    listener->enterAction = {};
    runtime.simulateFrame(dt);
    require(first.enters == 2 && second.enters == 1,
            "The replacement collider must receive its own contact on the next step");
}

void cleanupFailure() {
    Counts counts;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    const auto id = b->getId();
    auto* listener = attach(a, counts);
    runtime.simulateFrame(dt);
    listener->exitAction = [] { throw std::runtime_error("intentional cleanup error"); };
    bool failed = false;
    try {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { b->destroy(); });
    } catch (const std::runtime_error&) {
        failed = true;
    }
    require(failed && counts.exits == 1 && runtime.getObjectById(id) == nullptr,
            "Cleanup errors cannot prevent retirement or duplicate the ending");
    require(platformator_detail::RuntimeAccess::physicsManager()->getPendingPhysicsEvents().empty(),
            "Cleanup failure drains its batch");
    runtime.simulateFrame(dt);
}

void mutationAndFailure() {
    Counts first, second;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    auto* listener = attach(a, first);
    attach(b, second);
    listener->enterAction = [&] {
        a->removeComponent(SCRIPT);
        throw std::runtime_error("intentional endpoint error");
    };
    bool failed = false;
    try {
        runtime.simulateFrame(dt);
    } catch (const std::runtime_error&) {
        failed = true;
    }
    require(failed && first.enters == 1 && second.enters == 1,
            "Endpoint failure must not suppress the other delivery");
    require(platformator_detail::RuntimeAccess::physicsManager()->getPendingPhysicsEvents().empty(),
            "Failed batch is drained");
    b->setPosition({1000, 0});
    runtime.simulateFrame(dt);
    require(first.exits == 0 && second.exits == 1,
            "Retired script is skipped while survivor receives Exit");
}

void cleanupCallbackGeometryWriteSettledImmediately() {
    Counts counts;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->setPosition({0.0f, 0.0f})
                  ->addComponent<BoxCollider>(20.0f, 20.0f);
    auto* b = runtime.createGameObject()
                  ->setPosition({0.0f, 0.0f})
                  ->addComponent<BoxCollider>(20.0f, 20.0f);
    auto* c = runtime.createGameObject()
                  ->setPosition({500.0f, 0.0f})
                  ->addComponent<BoxCollider>(20.0f, 20.0f);

    auto* listener = attach(b, counts);
    runtime.simulateFrame(dt);  // step 1: establish initial contact
    require(counts.enters == 1 && !runtime.raycast({180.0f, 0.0f}, {1.0f, 0.0f}, 40.0f).has_value(),
            "Setup must establish initial contact before cleanup mutation");

    struct RetireOnUpdate : test_support::Behavior {
        void update(double) override {
            getGameObject()->destroy();
        }
    };

    // Retire after physics to exercise transform writes during the cleanup exit drain.
    listener->exitAction = [&] { c->setPosition({200.0f, 0.0f}); };
    a->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new RetireOnUpdate);
    runtime.simulateFrame(dt);
    require(
        counts.exits == 1 && c->getX() == 200.0f &&
            !runtime.raycast({180.0f, 0.0f}, {1.0f, 0.0f}, 40.0f).has_value(),
        "Cleanup exit must sync transform without running an extra Grid flush for moved colliders");
    runtime.simulateFrame(dt);
    require(runtime.raycast({180.0f, 0.0f}, {1.0f, 0.0f}, 40.0f).has_value(),
            "Transform write queued by cleanup collision exit must publish before the next solve");
}

void exitVelocityChangeReconcilesBeforeDestruction() {
    struct RetireAfterPhysics : test_support::Behavior {
        explicit RetireAfterPhysics(bool& settled) : settled(settled) {}

        bool& settled;

        void update(double) override {
            getGameObject()->destroy();
        }

        void onDestroy() override {
            auto* physics = platformator_detail::RuntimeAccess::physicsManager();
            physics->forEachContactPair(
                [&](const ColliderPair* pair) { settled |= pair->isInSolver(); });
        }
    };

    Counts counts;
    bool settled = false;
    platformator::Runtime runtime(physicsOnly());
    auto* sleeper = runtime.createGameObject()
                        ->addComponent<CircleCollider>(1)
                        ->addComponent<Rigidbody>(DYNAMIC, false)
                        ->getComponent<Rigidbody>();
    auto* platform = runtime.createGameObject()
                         ->setPosition({0, 2})
                         ->addComponent<CircleCollider>(1)
                         ->addComponent<Rigidbody>(KINEMATIC, false)
                         ->getComponent<Rigidbody>();
    auto* victim =
        runtime.createGameObject()->setPosition({100, 0})->addComponent<BoxCollider>(2, 2);
    auto* listener = attach(
        runtime.createGameObject()->setPosition({100, 0})->addComponent<BoxCollider>(2, 2), counts);
    runtime.simulateFrame(dt);
    sleeper->setIsSleeping(true);
    runtime.simulateFrame(dt);
    require(sleeper->getIsSleeping(), "Setup requires a sleeping contact");

    listener->exitAction = [&] { platform->setVelocity({0, -0.01f}); };
    victim->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new RetireAfterPhysics(settled));
    runtime.simulateFrame(dt);
    require(counts.exits == 1 && settled && platform->getGameObject()->getY() == 2,
            "A velocity-only exit edit must restore solver participation before destruction "
            "without moving the platform");
}

void idleRegistrationPreservesDeferredMovement() {
    struct MoveOnce : test_support::Behavior {
        void update(double) override {
            if (!moved) {
                moved = true;
                getGameObject()->setPosition({500, 0});
            }
        }

        bool moved = false;
    };

    Counts counts;
    platformator::Runtime runtime(physicsOnly());
    auto* mover = runtime.createGameObject()
                      ->addComponent<BoxCollider>(2, 2)
                      ->addComponent<ScriptComponent>();
    mover->getComponent<ScriptComponent>()->addBehavior(new MoveOnce);
    attach(runtime.createGameObject()->addComponent<BoxCollider>(2, 2), counts);
    runtime.simulateFrame(dt);
    require(counts.enters == 1 && mover->getX() == 500, "Setup must leave a late move queued");

    runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* fresh =
        runtime.createGameObject()->setPosition({800, 0})->addComponent<BoxCollider>(2, 2);
    auto hit = runtime.raycast({795, 0}, {1, 0}, 10);
    require(hit && hit->gameObject == fresh, "Idle additions must be visible immediately");
    require(counts.exits == 0 && !runtime.raycast({495, 0}, {1, 0}, 10),
            "Unrelated idle edits must not publish late geometry or send an early exit");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) { mover->setPosition({0, 0}); });
    require(counts.enters == 1 && counts.exits == 0,
            "Moving back before the solve must preserve the original contact");
}

void postStepSeparationExitBeforeUpdateWithStepDt() {
    struct Probe : test_support::Behavior {
        int enters = 0;
        int exits = 0;
        bool sawExitBeforeUpdate = false;
        double exitDt = -1.0;

        void onCollisionEnter(const Collision*, Collider*, double) override {
            ++enters;
        }

        void onCollisionExit(Collider*, double timeDelta) override {
            ++exits;
            exitDt = timeDelta;
        }

        void update(double) override {
            if (exits == 1) {
                sawExitBeforeUpdate = true;
            }
        }
    };

    platformator::Runtime runtime(physicsOnly());
    auto* sensor = runtime.createGameObject()
                       ->setPosition({0.0f, 0.0f})
                       ->addComponent<BoxCollider>(10.0f, 10.0f);
    sensor->getComponent<BoxCollider>()->setIsTrigger(true);
    auto* probe = new Probe();
    sensor->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(probe);

    auto* mover = runtime.createGameObject()
                      ->setPosition({0.0f, 0.0f})
                      ->addComponent<BoxCollider>(10.0f, 10.0f)
                      ->addComponent<Rigidbody>(KINEMATIC, false);
    // Establish initial contact on step 1.
    runtime.simulateFrame(dt);
    require(probe->enters == 1 && probe->exits == 0,
            "Setup must establish initial trigger overlap");

    // Move fast enough during stepDynamics() to leave the fat AABB in a single step.
    mover->getComponent<Rigidbody>()->setVelocity({20000.0f, 0.0f});
    runtime.simulateFrame(dt);
    require(probe->exits == 1 && probe->sawExitBeforeUpdate && std::abs(probe->exitDt - dt) < 1e-12,
            "Post-step witness-loss exit must fire before Update with the simulation step dt");
}

void retirementDrainsColliderResponses() {
    struct InspectedBox : BoxCollider {
        InspectedBox(bool& destroyed, bool& responseQueued)
            : destroyed(destroyed), responseQueued(responseQueued) {}

        ~InspectedBox() override {
            destroyed = true;
            responseQueued = (flags & RESPONSE_QUEUED) != 0;
        }

        bool& destroyed;
        bool& responseQueued;
    };

    struct ChangeTriggerAndRetire : test_support::Behavior {
        void update(double) override {
            getGameObject()->getComponent<Collider>()->setIsTrigger(true);
            getGameObject()->destroy();
        }
    };

    bool destroyed = false;
    bool responseQueued = false;
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<ScriptComponent>();
    object->addComponent(new InspectedBox(destroyed, responseQueued));
    object->getComponent<ScriptComponent>()->addBehavior(new ChangeTriggerAndRetire);
    runtime.simulateFrame(dt);
    require(destroyed && !responseQueued,
            "Retirement must drain pending collider responses before deletion");
    runtime.simulateFrame(dt);
}

void sceneClearUnbindsBeforeOnDestroy() {
    struct ObserveRemoval : test_support::Behavior {
        explicit ObserveRemoval(bool& sawUnbound) : sawUnbound(sawUnbound) {}

        void onDestroy() override {
            sawUnbound = !getGameObject()->getComponent<Collider>()->getIsRegisteredInGrid();
        }

        bool& sawUnbound;
    };

    bool sawUnbound = false;
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()
                       ->addComponent<BoxCollider>(10, 10)
                       ->addComponent<ScriptComponent>();
    object->getComponent<ScriptComponent>()->addBehavior(new ObserveRemoval(sawUnbound));
    runtime.simulateFrame(dt);
    require(object->getComponent<Collider>()->getIsRegisteredInGrid(),
            "Fixture collider must be bound");
    runtime.clearScene();
    require(sawUnbound, "Scene teardown must unbind a stationary collider before onDestroy");
}

void sceneClearAfterRemovingSleepingIslandBody() {
    struct RemoveSleepingBodyAndClear : test_support::Behavior {
        RemoveSleepingBodyAndClear(GameObject* sleepingObj, bool& triggered)
            : sleepingObj(sleepingObj), triggered(triggered) {}

        GameObject* sleepingObj;
        bool& triggered;

        void update(double) override {
            if (triggered || sleepingObj == nullptr) {
                return;
            }
            auto* rb = sleepingObj->getComponent<Rigidbody>();
            if (rb != nullptr && rb->getIsSleeping() &&
                platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount() ==
                    1) {
                triggered = true;
                sleepingObj->removeComponent(RIGID_BODY);
                getRuntime().requestClearScene();
            }
        }
    };

    bool triggered = false;
    platformator::Runtime runtime(physicsOnly());
    auto* sleeper = runtime.createGameObject()
                        ->setName("Sleeper")
                        ->setPosition({0.0f, 0.0f})
                        ->addComponent<BoxCollider>(10.0f, 10.0f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
    sleeper->getComponent<Rigidbody>()->setIsSleeping(true);

    auto* mover = runtime.createGameObject()
                      ->setPosition({15.0f, 0.0f})
                      ->addComponent<BoxCollider>(10.0f, 10.0f)
                      ->addComponent<Rigidbody>(DYNAMIC, false);
    mover->getComponent<Rigidbody>()->setVelocity({-720.0f, 0.0f});

    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(new RemoveSleepingBodyAndClear(sleeper, triggered));

    runtime.simulateFrame(dt);
    require(triggered && runtime.getGameObject("Sleeper") == nullptr,
            "Clearing a scene after removing a sleeping island body must reset its island state "
            "cleanly");
}

void bothKinematicEndpointsMove() {
    platformator::Runtime runtime(physicsOnly());
    const auto box = [&](float x) {
        return runtime.createGameObject()
            ->setPosition({x, 0})
            ->addComponent<BoxCollider>(10, 10)
            ->addComponent<Rigidbody>(KINEMATIC, false);
    };
    auto* left = box(0);
    auto* right = box(8);
    runtime.simulateFrame(dt);

    const float correction = (2.0f - COLLISION_ALLOWED_PENETRATION) / 2.0f;
    require(std::abs(left->getX() + correction) < 1e-5f &&
                std::abs(right->getX() - (8.0f + correction)) < 1e-5f,
            "Both kinematic endpoints must receive their half of the position correction");
}

enum class CorrectionResult { Separation, NewContact, TransientTrigger };

void kinematicCorrection(CorrectionResult result) {
    Counts counts;
    std::vector<PhysicsEvent::EventType> events;
    platformator::Runtime runtime(physicsOnly());
    auto box = [&](float x, BodyType type, uint64_t group, uint64_t mask) {
        auto* object = runtime.createGameObject()
                           ->setPosition({x, 0})
                           ->addComponent<BoxCollider>(10, 10)
                           ->addComponent<Rigidbody>(type, false);
        auto* collider = object->getComponent<Collider>();
        collider->setCollisionGroup(group);
        collider->setCollisionMask(mask);
        return object;
    };
    // The wall pushes the kinematic box left by 1.99. Only the box can touch the probe.
    auto* mover = box(0, KINEMATIC, 1, 2 | 4);
    box(8, STATIC, 2, 1);
    auto* probe = box(result == CorrectionResult::Separation ? 10.f : -11.f, DYNAMIC, 4, 1);
    auto* body = probe->getComponent<Rigidbody>();
    auto* listener = attach(probe, counts);
    listener->enterAction = [&] { events.push_back(PhysicsEvent::COLLISION_ENTER); };
    listener->exitAction = [&] { events.push_back(PhysicsEvent::COLLISION_EXIT); };
    if (result == CorrectionResult::TransientTrigger) {
        probe->getComponent<Collider>()->setIsTrigger(true);
        // Move another 22 units left after correction to clear the far side of the trigger.
        mover->getComponent<Rigidbody>()->setVelocity({-22.f / float(dt), 0});
    } else if (result == CorrectionResult::Separation) {
        body->setVelocity({-30, 0});
    }
    runtime.simulateFrame(dt);
    if (result == CorrectionResult::TransientTrigger) {
        require(events == std::vector{PhysicsEvent::COLLISION_ENTER, PhysicsEvent::COLLISION_EXIT},
                "Correction Enter must precede movement Exit in the same step");
    } else if (result == CorrectionResult::NewContact) {
        require(body->getVelocity().x() < 0 && probe->getX() < -11.f &&
                    events == std::vector{PhysicsEvent::COLLISION_ENTER},
                "A contact created by correction must push the dynamic body immediately");
    } else {
        require(
            body->getVelocity().x() == -30.f && std::abs(probe->getX() - 9.75f) < 1e-5f &&
                events == std::vector{PhysicsEvent::COLLISION_ENTER, PhysicsEvent::COLLISION_EXIT},
            "A contact separated by correction must exit without a stale impulse");
    }
}

enum class ContactEdit { MoveWall, DisableMask, Teleport, CrossTrigger };

void preSolveEdits(ContactEdit edit, bool distantContact) {
    Counts counts;
    std::vector<PhysicsEvent::EventType> events;
    platformator::Runtime runtime(physicsOnly());
    auto box = [&](float x, float y, BodyType type) {
        return runtime.createGameObject()
            ->setPosition({x, y})
            ->addComponent<BoxCollider>(10, 10)
            ->addComponent<Rigidbody>(type, false);
    };
    if (distantContact) {
        box(5000, 0, KINEMATIC);
        box(5000, 10, STATIC);
    }

    const bool waking = edit == ContactEdit::MoveWall || edit == ContactEdit::DisableMask;
    const bool trigger = edit == ContactEdit::CrossTrigger;
    auto* mover = box(waking ? 0.f : -100.f, 0, DYNAMIC);
    auto* wall = box(10, 0, STATIC);
    auto* body = mover->getComponent<Rigidbody>();
    mover->getComponent<Collider>()->setIsTrigger(trigger);
    auto* listener = attach(mover, counts);
    listener->enterAction = [&] { events.push_back(PhysicsEvent::COLLISION_ENTER); };
    listener->exitAction = [&] { events.push_back(PhysicsEvent::COLLISION_EXIT); };
    for (int i = 0; i < (waking ? 40 : 2); ++i) {
        runtime.simulateFrame(dt);
    }
    if (waking) {
        require(body->getIsSleeping() && counts.enters == 1, "Expected a sleeping wall contact");
    }
    events.clear();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        if (edit == ContactEdit::MoveWall) {
            wall->setPosition({100, 0});
        } else if (edit == ContactEdit::DisableMask) {
            wall->getComponent<Collider>()->setCollisionMask(0);
        } else {
            mover->setPosition({1, 0});
        }
        body->setVelocity({trigger ? -600.f : 120.f, 0});
    });

    if (waking) {
        require(std::abs(mover->getX() - 1.f) < 1e-5f && body->getVelocity().x() == 120.f &&
                    events == std::vector{PhysicsEvent::COLLISION_EXIT},
                "A removed contact must not apply an impulse when the body wakes");
    } else if (trigger) {
        require(events == std::vector{PhysicsEvent::COLLISION_ENTER, PhysicsEvent::COLLISION_EXIT},
                "A transient trigger overlap must enter before exiting in the same step");
    } else {
        require(mover->getX() < 1.f && body->getVelocity().x() <= 0 && counts.enters == 1,
                "A teleported body must resolve its new contact immediately");
    }
}

void fixedUpdateRetirementPreventsGhostSolveAndUpdateMoveSkipsCleanupFlush() {
    struct Driver : test_support::Behavior {
        GameObject* wall = nullptr;
        GameObject* mover = nullptr;
        int step = 0;

        void fixedUpdate(double) override {
            ++step;
            if (step == 2 && wall != nullptr) {
                wall->destroy();
                wall = nullptr;
            }
        }

        void update(double) override {
            if (step == 2 && mover != nullptr) {
                mover->setPosition({300.0f, 0.0f});
            }
        }
    };

    platformator::Runtime runtime(physicsOnly());
    auto* box = runtime.createGameObject()
                    ->setPosition({0.0f, 0.0f})
                    ->addComponent<BoxCollider>(10.0f, 10.0f)
                    ->addComponent<Rigidbody>(DYNAMIC, false);
    auto* wall = runtime.createGameObject()
                     ->setPosition({8.0f, 0.0f})
                     ->addComponent<BoxCollider>(10.0f, 10.0f)
                     ->addComponent<Rigidbody>(STATIC, false);
    auto* mover = runtime.createGameObject()
                      ->setPosition({200.0f, 0.0f})
                      ->addComponent<BoxCollider>(10.0f, 10.0f);
    auto* driver = new Driver;
    driver->wall = wall;
    driver->mover = mover;
    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(driver);

    // Step 1 establishes overlap; stop the box cleanly while still overlapping for step 2.
    runtime.simulateFrame(dt);
    box->setPosition({0.0f, 0.0f});
    box->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
    // Ensure overlap manifold exists at (0, 0) vs wall at (8, 0) entering step 2.
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();

    runtime.simulateFrame(dt);
    require(
        box->getX() == 0.0f && box->getComponent<Rigidbody>()->getVelocity().x() == 0.0f,
        "A wall destroyed in FixedUpdate must unbind before Solve so it produces no ghost impulse");
    require(mover->getX() == 300.0f &&
                mover->getComponent<Collider>()->getCachedWorldPosition().x() == 200.0f &&
                grid.getPendingNarrowPhasePairs().empty(),
            "An Update move must remain queued across retirement-only cleanup without triggering "
            "an extra Grid flush");

    runtime.simulateFrame(dt);
    require(mover->getComponent<Collider>()->getCachedWorldPosition().x() == 300.0f,
            "The queued Update move must publish before the next solve");
}
}  // namespace

int main(int argc, char** argv) {
    headlessEnvironment();
    try {
        const auto reference = transitions(1, 1);
        for (auto workers : {size_t(1), size_t(6)}) {
            require(transitions(workers, 0).empty(), "Unobserved pairs must skip event recording");
            for (int recipients : {1, 2}) {
                require(transitions(workers, recipients) == reference,
                        "Observed histories depend on neither recipient count nor workers");
            }
        }
        if (argc < 2 || std::string(argv[1]) != "--transitions-only") {
            for (auto workers : {size_t(1), size_t(6)}) {
                tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
                bothKinematicEndpointsMove();
                kinematicCorrection(CorrectionResult::Separation);
                kinematicCorrection(CorrectionResult::NewContact);
                kinematicCorrection(CorrectionResult::TransientTrigger);
                for (auto edit : {ContactEdit::MoveWall, ContactEdit::DisableMask,
                                  ContactEdit::Teleport, ContactEdit::CrossTrigger}) {
                    preSolveEdits(edit, false);
                    preSolveEdits(edit, true);
                }
            }
            mixedTransitionOrder();
            eventsRecordedDuringDispatch();
            movingBodyKeepsIslandAwakeAcrossSleeper();
            quiet();
            lateScript();
            retirementDuringEnter();
            colliderReplacementBeforePhysics();
            eligibilityAtDelivery();
            colliderReplacementDuringDelivery();
            cleanupFailure();
            mutationAndFailure();
            cleanupCallbackGeometryWriteSettledImmediately();
            exitVelocityChangeReconcilesBeforeDestruction();
            idleRegistrationPreservesDeferredMovement();
            postStepSeparationExitBeforeUpdateWithStepDt();
            retirementDrainsColliderResponses();
            sceneClearUnbindsBeforeOnDestroy();
            sceneClearAfterRemovingSleepingIslandBody();
            fixedUpdateRetirementPreventsGhostSolveAndUpdateMoveSkipsCleanupFlush();
        }
        std::cout << "[PASS] contact transitions, recipients, silence, script lifecycle\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
