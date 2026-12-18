#include <oneapi/tbb/global_control.h>
#include <platformator/boxcollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <cmath>
#include <iostream>

#include "test_support.h"

using namespace test_support;

namespace {
struct Events : test_support::Behavior {
    int enter = 0, exit = 0;
    std::vector<int> trace;

    void onCollisionEnter(const Collision*, Collider* other, double) override {
        ++enter;
        trace.push_back(other->getId());
    }

    void onCollisionExit(Collider* other, double) override {
        require(other->getGameObject() != nullptr, "Exit other must remain readable");
        ++exit;
    }
};

std::vector<int> supports(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()
                       ->addComponent<BoxCollider>(2048, 20)
                       ->addComponent<Rigidbody>(DYNAMIC, false)
                       ->addComponent<ScriptComponent>();
    auto* body = object->getComponent<Rigidbody>();
    auto* events = new Events();
    object->getComponent<ScriptComponent>()->addBehavior(events);
    std::vector<GameObject*> floors;
    for (int i = 0; i < 128; ++i) {
        floors.push_back(runtime.createGameObject()
                             ->setPosition({-1016.f + i * 16.f, 19})
                             ->addComponent<BoxCollider>(15, 20)
                             ->addComponent<Rigidbody>(STATIC, false));
    }
    const auto freeze = [&](double) {
        object->setPosition({0, 0})->setRotation(0);
        body->setVelocity({0, 0})->setAngularVelocity(0);
    };
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 128,
            "Frozen 128-support layout must count every contribution exactly");
    const auto trace = events->trace;
    for (int i = 0; i < 4; ++i) {
        runtime.simulateFrameWithCustomCallback(dt, freeze);
        require(body->getSupportContactCount() == 128,
                "Repeated manifold updates cannot drift support counts");
    }
    auto* floor = floors[0]->getComponent<BoxCollider>();
    floor->setCollisionMask(0);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 127,
            "Filter removal must balance exactly one support");
    floor->setCollisionMask(1);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 128,
            "Unchanged geometry must regain re-enabled support");
    floor->setIsTrigger(true);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 127,
            "Triggers retain overlap without contributing support");
    floor->setIsTrigger(false);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 128, "Trigger response change must restore support");
    floors[0]->setActive(false)->setActive(true);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 128,
            "Off/on coalescing cannot lose collider membership");
    floors[0]->removeComponent(RIGID_BODY);
    runtime.simulateFrameWithCustomCallback(dt, freeze);
    require(body->getSupportContactCount() == 127,
            "Removing a body must remove its old support relationship");
    require(object->getPosition().allFinite() && body->getVelocity().allFinite() &&
                std::isfinite(object->getRotation()) && std::isfinite(body->getAngularVelocity()),
            "Support churn must preserve finite physical state at each worker count");
    return trace;
}

void referenceSwaps() {
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->addComponent<BoxCollider>(40, 20)
                  ->addComponent<Rigidbody>(DYNAMIC, false)
                  ->addComponent<ScriptComponent>();
    auto* b = runtime.createGameObject()
                  ->setPosition({0, 15})
                  ->addComponent<BoxCollider>(40, 20)
                  ->addComponent<Rigidbody>(STATIC, false);
    for (int i = 0; i < 20; ++i) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->setPosition({0, 0})->setRotation(i % 2 ? 0 : 0.4f);
            b->setRotation(i % 2 ? 0.4f : 0);
            a->getComponent<Rigidbody>()->setVelocity({0, 0})->setAngularVelocity(0);
        });
        require(
            a->getComponent<Rigidbody>()->getSupportContactCount() == 1,
            "Reference/incident changes cannot drop or duplicate canonical support contributions");
    }
}

void supportDirectionChangesDuringContact() {
    platformator::Runtime runtime(physicsOnly());
    auto* actor = runtime.createGameObject()
                      ->addComponent<BoxCollider>(20, 20)
                      ->addComponent<Rigidbody>(KINEMATIC, false)
                      ->addComponent<ScriptComponent>();
    auto* events = actor->getComponent<ScriptComponent>()->addBehavior(new Events);
    auto* body = actor->getComponent<Rigidbody>();
    auto* obstacle = runtime.createGameObject()
                         ->setPosition({0, 19.5f})
                         ->addComponent<BoxCollider>(20, 20)
                         ->addComponent<Rigidbody>(STATIC, false);
    runtime.simulateFrame(dt);
    require(body->hasSupportContact() && body->getSupportContactCount() == 1,
            "The floor supports the actor");
    obstacle->setPosition(actor->getPosition() + Eigen::Vector2f(19.5f, 0));
    runtime.simulateFrame(dt);
    require(!body->hasSupportContact() && body->getSupportContactCount() == 0,
            "A contact that turned into a wall no longer supports the actor");
    require(events->enter == 1 && events->exit == 0,
            "Changing the normal must preserve the original contact");
}

void stationary() {
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->addComponent<BoxCollider>(20, 20)
                  ->addComponent<ScriptComponent>();
    auto* events = new Events();
    a->getComponent<ScriptComponent>()->addBehavior(events);
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    for (int i = 0; i < 3; ++i) {
        runtime.simulateFrame(dt);
    }
    require(events->enter == 1 && events->exit == 0,
            "Stationary observed contacts remain silent without geometry work");
    b->getComponent<BoxCollider>()->setCollisionMask(0);
    runtime.simulateFrame(dt);
    require(events->exit == 1, "Mask removal must exit once");
    b->getComponent<BoxCollider>()->setCollisionMask(1);
    runtime.simulateFrame(dt);
    require(events->enter == 2, "Re-enabled unchanged overlap must enter again");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        b->setActive(false)->setActive(true);
        b->getComponent<BoxCollider>()->setCollisionMask(0);
        b->getComponent<BoxCollider>()->setCollisionMask(1);
    });
    require(events->enter == 2 && events->exit == 1,
            "Net-unchanged toggles cannot manufacture exit/enter");
    b->destroy();
    require(events->exit == 2,
            "Eligible survivor receives the retirement exit synchronously while idle");
}

void scriptsPreserveSleepingSupport() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
            DYNAMIC, false);
    auto* floor = runtime.createGameObject()
                      ->setPosition({0, 19})
                      ->addComponent<BoxCollider>(40, 20)
                      ->addComponent<Rigidbody>(STATIC, false);
    runtime.simulateFrame(dt);
    auto* body = object->getComponent<Rigidbody>();
    require(body->getSupportContactCount() == 1,
            "Control contact contributes one physical support");
    body->setIsSleeping(true);
    object->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new Events);
    runtime.simulateFrame(dt);
    object->removeComponent(SCRIPT);
    object->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new Events);
    runtime.simulateFrame(dt);
    require(body->getIsSleeping() && body->getSupportContactCount() == 1,
            "Script replacement preserves sleeping physical support");
    object->removeComponent(RIGID_BODY);
    object->addComponent<Rigidbody>(DYNAMIC, false);
    runtime.simulateFrame(dt);
    body = object->getComponent<Rigidbody>();
    require(body->getSupportContactCount() == 1,
            "Body replacement transfers support without geometry movement");
    body->setIsSleeping(true);
    floor->removeComponent(COLLIDER);
    require(!body->getIsSleeping() && body->getSupportContactCount() == 0,
            "Losing final support wakes the replacement body");
}

void prePhysicsDeactivationRemovesSupport() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
            DYNAMIC, true);
    auto* floor = runtime.createGameObject()
                      ->setPosition({0, 19})
                      ->addComponent<BoxCollider>(40, 20)
                      ->addComponent<Rigidbody>(STATIC, false);

    struct ObserveSupportLoss : Events {
        Rigidbody* body = nullptr;

        void update(double) override {
            if (body) {
                require(exit == 1 && body->getSupportContactCount() == 0 && !body->getIsSleeping(),
                        "Disabling a stationary floor before physics must end contact and wake its "
                        "sleeper before Update");
                body = nullptr;
            }
        }
    };

    auto* observer = new ObserveSupportLoss;
    object->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(observer);
    auto* body = object->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);
    body->setIsSleeping(true);
    runtime.simulateFrame(dt);
    require(body->getIsSleeping() && body->getSupportContactCount() == 1,
            "Fixture must start with a sleeping body and one support.");

    observer->body = body;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) { floor->setActive(false); });
    require(observer->body == nullptr && observer->exit == 1,
            "The observer must see the transition during the disabled floor's first physics step.");
}

void solidContactTransferWakesSleeper(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
            DYNAMIC, false);
    auto* a = runtime.createGameObject()
                  ->setPosition({0, 19})
                  ->addComponent<BoxCollider>(40, 20)
                  ->addComponent<Rigidbody>(STATIC, false);
    auto* b = runtime.createGameObject()
                  ->setPosition({0, 19})
                  ->addComponent<BoxCollider>(40, 20)
                  ->addComponent<Rigidbody>(STATIC, false);
    b->getComponent<BoxCollider>()->setIsTrigger(true);
    runtime.simulateFrame(dt);
    auto* body = object->getComponent<Rigidbody>();
    require(body->getSupportContactCount() == 1, "Transfer control starts with one real support");
    body->setIsSleeping(true);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        a->getComponent<BoxCollider>()->setIsTrigger(true);
        b->getComponent<BoxCollider>()->setIsTrigger(false);
    });
    require(body->getSupportContactCount() == 1 && !body->getIsSleeping(),
            "Disabling a solid contact wakes the body even when another contact takes its place");
    body->setIsSleeping(true);
    b->getComponent<BoxCollider>()->setIsTrigger(true);
    runtime.simulateFrame(dt);
    require(body->getSupportContactCount() == 0 && !body->getIsSleeping(),
            "Disabling the remaining solid contact wakes the body again");
}

void partialSupportLossWakesSleeper() {
    platformator::Runtime runtime(physicsOnly());
    auto* body = runtime.createGameObject()
                     ->addComponent<BoxCollider>(50, 20)
                     ->addComponent<Rigidbody>(DYNAMIC, true)
                     ->getComponent<Rigidbody>();
    auto* pillar = runtime.createGameObject()
                       ->setPosition({-16, 19})
                       ->addComponent<BoxCollider>(12, 20)
                       ->addComponent<Rigidbody>(STATIC, false);
    runtime.createGameObject()
        ->setPosition({16, 19})
        ->addComponent<BoxCollider>(12, 20)
        ->addComponent<Rigidbody>(STATIC, false);
    runtime.simulateFrame(dt);
    body->setIsSleeping(true);
    require(body->getSupportContactCount() == 2, "The sleeping plank starts on two pillars");
    pillar->destroy();
    require(body->getSupportContactCount() == 1 && !body->getIsSleeping(),
            "Removing one pillar must wake the plank while its other support remains");
}

void losingContactBeforeSleep() {
    for (int frames : {28, 29, 30}) {
        platformator::Runtime runtime(physicsOnly());
        auto* floor = runtime.createGameObject()
                          ->setPosition({0, 20})
                          ->addComponent<BoxCollider>(200, 20)
                          ->addComponent<Rigidbody>(STATIC, false);
        auto* box =
            runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
                DYNAMIC, true);
        auto* body = box->getComponent<Rigidbody>();
        for (int i = 0; i < frames; ++i) {
            runtime.simulateFrame(dt);
        }
        require(body->hasSupportContact() && !body->getIsSleeping() && body->getSleepTimer() > 0.2,
                "The box must be resting just short of sleep");
        floor->destroy();
        require(!body->hasSupportContact() && body->getSleepTimer() == 0.0,
                "Losing support must interrupt an awake body's quiet time");
        for (int i = 0; i < 120; ++i) {
            runtime.simulateFrame(dt);
        }
        require(!body->getIsSleeping() && box->getY() > 40,
                "The box must keep falling after its floor disappears");
    }
}

void makingTriggerSolidWakesSleeper(bool triggerOnSleeper) {
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()
                       ->addComponent<BoxCollider>(20, 20)
                       ->addComponent<Rigidbody>(DYNAMIC, false)
                       ->addComponent<ScriptComponent>();
    auto* events = new Events;
    object->getComponent<ScriptComponent>()->addBehavior(events);
    auto* floor = runtime.createGameObject()
                      ->setPosition({0, 19})
                      ->addComponent<BoxCollider>(40, 20)
                      ->addComponent<Rigidbody>(STATIC, false)
                      ->getComponent<BoxCollider>();
    auto* trigger = triggerOnSleeper ? object->getComponent<BoxCollider>() : floor;
    trigger->setIsTrigger(true);
    runtime.simulateFrame(dt);
    auto* body = object->getComponent<Rigidbody>()->setIsSleeping(true);
    runtime.simulateFrame(dt);
    require(events->enter == 1 && body->getIsSleeping() && !body->hasSupportContact(),
            "The sleeping box overlaps the floor without support");

    trigger->setIsTrigger(false);
    runtime.simulateFrame(dt);
    require(!body->getIsSleeping() && body->getSupportContactCount() == 1 && object->getY() < 0,
            "Making either collider solid must wake the box and resolve penetration");
}

void addingStaticBodyWakesSleeper() {
    platformator::Runtime runtime(physicsOnly());
    auto* body = runtime.createGameObject()
                     ->addComponent<BoxCollider>(20, 20)
                     ->addComponent<Rigidbody>(DYNAMIC, true)
                     ->getComponent<Rigidbody>();
    auto* floor = runtime.createGameObject()->setPosition({0, 19})->addComponent<BoxCollider>(40, 20);
    runtime.simulateFrame(dt);
    body->setIsSleeping(true);
    require(body->getSupportContactCount() == 0,
            "The overlapping collider provides no support before attaching a body");

    floor->addComponent<Rigidbody>(STATIC, false);
    require(!body->getIsSleeping() && body->getSupportContactCount() == 1,
            "Attaching a static body to an overlapping collider must wake its neighbor");
}

void makingSupportDynamicWakesSleeper() {
    for (const auto supportType : {STATIC, KINEMATIC}) {
        platformator::Runtime runtime(physicsOnly());
        auto* body = runtime.createGameObject()
                         ->addComponent<BoxCollider>(20, 20)
                         ->addComponent<Rigidbody>(DYNAMIC, true)
                         ->getComponent<Rigidbody>();
        auto* support = runtime.createGameObject()
                            ->setPosition({0, 19})
                            ->addComponent<BoxCollider>(40, 20)
                            ->addComponent<Rigidbody>(supportType, false)
                            ->getComponent<Rigidbody>();
        runtime.simulateFrame(dt);
        body->setIsSleeping(true);
        require(body->getSupportContactCount() == 1, "The sleeping box starts supported");

        runtime.simulateFrameWithCustomCallback(dt, [&](double) { support->setBodyType(DYNAMIC); });
        require(!body->getIsSleeping() && body->getSupportContactCount() == 1,
                "Changing a stationary zero-gravity support to dynamic must wake its neighbor");
    }
}

void editedFloorWakesSleeper(BodyType floorType) {
    enum class Edit { Move, Rotate, Resize, Spawn };
    for (const auto edit : {Edit::Move, Edit::Rotate, Edit::Resize, Edit::Spawn}) {
        platformator::Runtime runtime(physicsOnly());
        auto* body = runtime.createGameObject()
                         ->addComponent<BoxCollider>(20, 20)
                         ->addComponent<Rigidbody>(DYNAMIC, true)
                         ->getComponent<Rigidbody>();
        const auto addFloor = [&] {
            return runtime.createGameObject()
                ->setPosition({0, 19})
                ->addComponent<BoxCollider>(60, 20)
                ->addComponent<Rigidbody>(floorType, false);
        };
        auto* floor = edit == Edit::Spawn ? nullptr : addFloor();
        if (floor) {
            runtime.simulateFrame(dt);
            require(body->getSupportContactCount() == 1, "The box starts on the floor");
        }
        body->setIsSleeping(true);
        if (edit == Edit::Spawn) {
            addFloor();
        }
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            switch (edit) {
                case Edit::Move:
                    floor->setPosition({0, 17});
                    break;
                case Edit::Rotate:
                    floor->setRotation(0.2f);
                    break;
                case Edit::Resize:
                    floor->getComponent<BoxCollider>()->setHeight(24);
                    break;
                case Edit::Spawn:
                    break;
            }
        });
        require(!body->getIsSleeping() && body->getSupportContactCount() == 1,
                "An upward move, tilt, resize, or spawn of a stationary floor must wake its box");
    }
}

void unchangedStackStaysAsleep() {
    platformator::Runtime runtime(physicsOnly());
    runtime.createGameObject()
        ->setPosition({0, 19})
        ->addComponent<BoxCollider>(60, 20)
        ->addComponent<Rigidbody>(STATIC, false);
    auto* bottom = runtime.createGameObject()
                       ->addComponent<BoxCollider>(20, 20)
                       ->addComponent<Rigidbody>(DYNAMIC, true)
                       ->getComponent<Rigidbody>();
    auto* top = runtime.createGameObject()
                    ->setPosition({0, -19})
                    ->addComponent<BoxCollider>(20, 20)
                    ->addComponent<Rigidbody>(DYNAMIC, true)
                    ->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);
    require(bottom->getSupportContactCount() == 1 && top->getSupportContactCount() == 1,
            "Both boxes must start supported");
    bottom->setIsSleeping(true);
    top->setIsSleeping(true);
    for (int step = 0; step < 4; ++step) {
        runtime.simulateFrame(dt);
        require(bottom->getIsSleeping() && top->getIsSleeping(),
                "An unchanged floor must leave its sleeping stack asleep");
    }
}

struct RetiredSupportObserver : test_support::Behavior {
    RetiredSupportObserver(Rigidbody* oldBody, GameObject* object, bool& observed)
        : oldBody(oldBody), object(object), observed(observed) {}

    void onDestroy() override {
        require(oldBody->getSupportContactCount() == 0,
                "Old recipient loses its contribution before the retirement batch frees it");
        auto* current = object->getComponent<Rigidbody>();
        require(current && current != oldBody && current->getSupportContactCount() == 1,
                "Unmoved contact credits the exact replacement body before destruction callbacks");
        observed = true;
    }

    Rigidbody* oldBody;
    GameObject* object;
    bool& observed;
};

void replacementBeforeFree(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    bool observed = false;
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
            DYNAMIC, false);
    runtime.createGameObject()
        ->setPosition({0, 19})
        ->addComponent<BoxCollider>(40, 20)
        ->addComponent<Rigidbody>(STATIC, false);
    runtime.simulateFrame(dt);
    auto* oldBody = object->getComponent<Rigidbody>();
    require(oldBody->getSupportContactCount() == 1, "Replacement control begins supported");
    object->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new RetiredSupportObserver(oldBody, object, observed));
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        object->removeComponent(RIGID_BODY);
        object->removeComponent(SCRIPT);
        object->addComponent<Rigidbody>(DYNAMIC, false);
    });
    require(observed, "Support transfer was observed at the real destruction-before-free boundary");
}

void impactWakeResumesMovement(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    for (const auto type : {DYNAMIC, KINEMATIC}) {
        platformator::Runtime runtime(physicsOnly());
        auto* sleeper =
            runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
                DYNAMIC, false);
        auto* incoming = runtime.createGameObject()
                             ->setPosition({19.995f, 0})
                             ->addComponent<BoxCollider>(20, 20)
                             ->addComponent<Rigidbody>(type, false);
        runtime.simulateFrame(dt);
        auto* body = sleeper->getComponent<Rigidbody>();
        body->setIsSleeping(true);
        const float before = sleeper->getX();
        incoming->getComponent<Rigidbody>()->setVelocity({type == DYNAMIC ? -20.f : -0.0005f, 0});

        runtime.simulateFrame(dt);
        require(!body->getIsSleeping(),
                "Dynamic impact and tiny moving-kinematic contact both wake sleepers");
        require(sleeper->getX() < before,
                "A body woken after integration resumes movement in this step");
        require(body->getSupportContactCount() == 0,
                "Horizontal impact must not manufacture support");
    }
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        const auto reference = supports(1);
        for (int i = 0; i < 5; ++i) {
            const auto parallel = supports(6);
            require(parallel == reference,
                    "Canonical event order must not depend on worker completion");
        }
        stationary();
        supportDirectionChangesDuringContact();
        scriptsPreserveSleepingSupport();
        prePhysicsDeactivationRemovesSupport();
        referenceSwaps();
        partialSupportLossWakesSleeper();
        losingContactBeforeSleep();
        makingTriggerSolidWakesSleeper(false);
        makingTriggerSolidWakesSleeper(true);
        addingStaticBodyWakesSleeper();
        makingSupportDynamicWakesSleeper();
        editedFloorWakesSleeper(STATIC);
        editedFloorWakesSleeper(KINEMATIC);
        unchangedStackStaysAsleep();
        for (size_t workers : {size_t(1), size_t(6)}) {
            impactWakeResumesMovement(workers);
            solidContactTransferWakesSleeper(workers);
            replacementBeforeFree(workers);
        }
        std::cout << "[PASS] support accounting and persistent contacts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
