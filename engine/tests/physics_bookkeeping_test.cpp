#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolver_simd.h"
#include "physics/solvercontactmath.h"
#include "test_support.h"
#if PLATFORMATOR_ENABLE_WORK_PROBES
#include "runtime_work_probe.h"
#endif
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <functional>
#include <iostream>
#include <unordered_set>
#include <vector>

using namespace test_support;

namespace {
void baselineControls(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    require(physics->getGrid().getPendingNarrowPhasePairs().empty(),
            "Empty runtime has no pair work");
    auto* object = runtime.createGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
    runtime.simulateFrame(dt);
    require(object->getComponent<Rigidbody>()->getIsRegisteredInPhysicsManager(),
            "The live body is registered before physical consumers run");
    require(object->getPosition().isZero(), "A zero-velocity gravity-free body stays at rest");
    require(physics->getGrid().getPendingNarrowPhasePairs().empty(),
            "A body without shape has no contact work");
}

void bodyTypeMassProperties() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(4, 2)->addComponent<Rigidbody>(
            DYNAMIC, false);
    auto* body = object->getComponent<Rigidbody>();
    body->setMass(2)->setVelocity({3, 4})->setForce({1, 2})->setTorque(4)->setAngularVelocity(2);
    body->setBodyType(KINEMATIC);
    require(body->getInverseMass() == 0 && body->getInverseMomentOfInertia() == 0 &&
                body->getVelocity() == Eigen::Vector2f(3, 4) && body->getAngularVelocity() == 2 &&
                body->getForce().isZero() && body->getTorque() == 0,
            "Kinematic transition preserves motion but clears forces and inverse mass");
    body->setBodyType(STATIC);
    require(body->getVelocity().isZero() && body->getAngularVelocity() == 0,
            "Static transition stops both kinds of motion");
    object->setScale({2, 3});
    body->setMass(4)->setBodyType(DYNAMIC);
    require(body->getInverseMass() == 0.25f &&
                body->getInverseMomentOfInertia() == 1.0f / body->getMomentOfInertia(),
            "Dynamic transition recomputes both cached inverses from the current shape and mass");
}

void queueLifecycle(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    const auto pending = [&]() -> const auto& {
        return physics->getGrid().getPendingNarrowPhasePairs();
    };
    const auto verifyQueue = [&] {
        std::unordered_set<const ColliderPair*> distinct;
        for (size_t i = 0; i < pending().size(); ++i) {
            const auto* pair = pending()[i];
            require(pair->getIsQueuedForNarrowPhase() && pair->getNarrowPhaseQueueIndex() == i,
                    "Queued entries have their actual slot, including swap-repaired entries");
            require(distinct.insert(pair).second, "A pair is queued at most once");
        }
    };
    for (int i = 0; i < 131; ++i) {
        auto* a = runtime.createGameObject()
                      ->setPosition({float(i * 40), 0})
                      ->addComponent<BoxCollider>(4, 4);
        runtime.createGameObject()
            ->setPosition({float(i * 40 + 1), 0})
            ->addComponent<BoxCollider>(4, 4);
        a->getComponent<BoxCollider>()->setIsTrigger(true);
    }
    manager.commitMutations();
    require(pending().size() == 131, "The fixture has one independent queued pair per group");
    verifyQueue();
    auto* first = pending().front()->getObjectA()->getGameObject();
    for (int i = 0; i < 3; ++i) {
        first->setPosition({float(i % 2), 0});
        manager.commitMutations();
        require(pending().size() == 131, "Repeated sync does not duplicate pending pairs");
        verifyQueue();
    }
    for (int removal = 0; removal < 3; ++removal) {
        const auto before = pending().size();
        const size_t index = removal == 0 ? 0 : removal == 1 ? before / 2 : before - 1;
        pending()[index]->getObjectB()->setCollisionMask(0);
        manager.commitMutations();
        require(pending().size() == before - 1, "Excluded pre-evaluation pair is cancelled once");
        verifyQueue();
    }
    require(pending().size() == 128, "Parallel-path fixture retains 128 actual changed pairs");
    physics->checkForCollisions();
    require(pending().empty() && physics->getActiveContactCount() == 128 &&
                physics->getPendingPhysicsEvents().empty(),
            "Cancellation removes unconfirmed work and unobserved surviving pairs skip event "
            "recording");
    physics->handlePendingPhysicsEvents(dt);
    std::vector<GameObject*> endpoints;
    physics->forEachContactPair([&](const ColliderPair* pair) {
        require(!pair->getIsQueuedForNarrowPhase() && pair->getNarrowPhaseQueueIndex() == SIZE_MAX,
                "Consumed entries retain no live queue membership");
        endpoints.push_back(pair->getObjectB()->getGameObject());
    });
    for (auto* endpoint : endpoints) {
        endpoint->setPosition(endpoint->getPosition() + Eigen::Vector2f(0.25f, 0));
    }
    manager.commitMutations();
    require(pending().size() == 128, "A consumed surviving pair can be queued again");
    verifyQueue();
    physics->checkForCollisions();
    require(pending().empty() && physics->getPendingPhysicsEvents().empty(),
            "Reevaluation of confirmed overlaps produces no duplicate Enter");
    physics->checkForCollisions();
    require(pending().empty(), "Empty evaluation batch is valid");
}

void contactMembershipRemoval(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    for (int i = 0; i < 5; ++i) {
        auto* a = runtime.createGameObject()
                      ->setPosition({float(i * 40), 0})
                      ->addComponent<BoxCollider>(4, 4);
        a->getComponent<BoxCollider>()->setIsTrigger(true);
        runtime.createGameObject()
            ->setPosition({float(i * 40 + 1), 0})
            ->addComponent<BoxCollider>(4, 4);
    }
    manager.commitMutations();
    physics->checkForCollisions();
    require(physics->getActiveContactCount() == 5, "Fixture starts with five independent contacts");
    for (int removal = 0; removal < 3; ++removal) {
        std::vector<ColliderPair*> pairs;
        physics->forEachContactPair([&](ColliderPair* pair) { pairs.push_back(pair); });
        const size_t before = pairs.size();
        const size_t index = removal == 0 ? 0 : removal == 1 ? before / 2 : before - 1;
        pairs[index]->getObjectA()->setCollisionMask(0);
        manager.commitMutations();
        physics->checkForCollisions();
        require(physics->getActiveContactCount() == before - 1,
                "Removing first, middle and last contacts preserves all other memberships");
    }
}

void bodyMembershipRemoval(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    std::vector<GameObject*> objects;
    for (int i = 0; i < 5; ++i) {
        auto* object = runtime.createGameObject()->addComponent<Rigidbody>(KINEMATIC, false);
        object->getComponent<Rigidbody>()->setVelocity({12, 0});
        objects.push_back(object);
    }
    runtime.simulateFrame(dt);
    for (int removal : {0, 2, 3}) {
        objects[removal]->setActive(false);
        std::vector<float> before;
        for (auto* object : objects) {
            before.push_back(object->getPosition().x());
        }
        runtime.simulateFrame(dt);
        for (size_t i = 0; i < objects.size(); ++i) {
            const float expected = objects[i]->getActive() ? 0.1f : 0.0f;
            require(std::abs(objects[i]->getPosition().x() - before[i] - expected) < 1e-5f,
                    "Removing active body memberships preserves movement for all survivors");
        }
    }
}

void bodyParticipation(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<Rigidbody>(KINEMATIC, false);
    auto* body = object->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);
    body->setVelocity({12, 0});
    runtime.simulateFrame(dt);
    require(std::abs(object->getPosition().x() - 0.1f) < 1e-5f,
            "Kinematic motion begins after zero velocity");
    body->setVelocity({0, 0})->setAngularVelocity(3);
    const auto position = object->getPosition();
    runtime.simulateFrame(dt);
    require((object->getPosition() - position).norm() < 1e-5f &&
                std::abs(object->getRotation() - 0.025f) < 1e-5f,
            "Angular-only kinematic motion remains eligible without translation");
    body->setAngularVelocity(0);
    const auto rotation = object->getRotation();
    runtime.simulateFrame(dt);
    require(object->getRotation() == rotation && object->getPosition() == position,
            "Stopping both kinematic velocities removes movement work");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        body->setBodyType(DYNAMIC)->setBodyType(STATIC)->setBodyType(KINEMATIC);
        body->setVelocity({24, 0})->setVelocity({0, 0})->setVelocity({24, 0});
    });
    require(std::abs(object->getPosition().x() - position.x() - 0.2f) < 1e-5f,
            "Repeated cancelling type/velocity changes use the final participation exactly once");
    body->setBodyType(STATIC)->setVelocity({100, 0});
    const auto stopped = object->getPosition();
    runtime.simulateFrame(dt);
    require(object->getPosition() == stopped, "Static bodies do not integrate a velocity request");
    body->setBodyType(DYNAMIC)->setVelocity({12, 0});
    runtime.simulateFrame(dt);
    require(std::abs(object->getPosition().x() - stopped.x() - 0.1f) < 1e-5f,
            "A live static-to-dynamic transition resumes movement");
    body->setIsSleeping(true);
    const auto sleeping = object->getPosition();
    runtime.simulateFrame(dt);
    require(object->getPosition() == sleeping, "Sleeping bodies leave active movement");
    body->setVelocity({12, 0});
    runtime.simulateFrame(dt);
    require(
        !body->getIsSleeping() && std::abs(object->getPosition().x() - sleeping.x() - 0.1f) < 1e-5f,
        "Velocity wake restores active movement");
    body->setVelocity({0, 0})->setGravity(false);
    for (int i = 0; i < 40; ++i) {
        runtime.simulateFrame(dt);
    }
    require(body->getIsSleeping(),
            "A quiet gravity-free unsupported body remains eligible to sleep");
    body->setGravity(true);
    runtime.simulateFrame(dt);
    require(!body->getIsSleeping() &&
                body->getVelocity().dot(
                    platformator_detail::RuntimeAccess::physicsManager()->getGravityVector()) > 0,
            "Gravity change wakes and integrates an unsupported body");
    auto* victim = runtime.createGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
    const auto victimId = victim->getId();
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        victim->getComponent<Rigidbody>()->setBodyType(KINEMATIC)->setVelocity({100, 0});
        victim->destroy();
    });
    require(runtime.getObjectById(victimId) == nullptr,
            "Retirement cancels pending participation before freeing");
    runtime.simulateFrame(dt);
}

void sameValuesAndWakeThresholds(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
    auto* body = object->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);

    body->setIsSleeping(true);
    body->setMass(body->getMass())
        ->setFriction(body->getFriction())
        ->setRestitution(body->getRestitution())
        ->setGravity(body->getGravity());
    require(body->getIsSleeping(),
            "Unchanged mass/material/gravity assignments keep a sleeping body asleep");
    body->setVelocity({0, 0})->setAngularVelocity(0)->setForce({0, 0})->setTorque(0);
    require(body->getIsSleeping(),
            "Zero motion and force assignments do not cross wake thresholds");

    body->setVelocity({0.0001f, 0})->setForce({0.0001f, 0})->addForce({0.0001f, 0});
    body->setAngularVelocity(0.00001f)->setTorque(0.00001f);
    require(body->getIsSleeping() && body->getVelocity().isZero(0) && body->getForce().isZero(0) &&
                body->getAngularVelocity() == 0.0f && body->getTorque() == 0.0f,
            "Sub-threshold motion, force and torque assignments preserve sleep without storing "
            "dormant motion");
    body->setVelocity({1, 0});
    require(!body->getIsSleeping(), "Above-threshold velocity wakes a sleeping body");
    body->setIsSleeping(true)->setForce({1, 0});
    require(!body->getIsSleeping(), "Above-threshold force wakes a sleeping body");
    body->setIsSleeping(true)->setAngularVelocity(1);
    require(!body->getIsSleeping(), "Above-threshold angular velocity wakes a sleeping body");
    body->setIsSleeping(true)->setTorque(1);
    require(!body->getIsSleeping(), "Above-threshold torque wakes a sleeping body");

    auto* kinematic = runtime.createGameObject()->addComponent<Rigidbody>(KINEMATIC, false);
    auto* kinematicBody = kinematic->getComponent<Rigidbody>();
    kinematicBody->setVelocity({12, 0});
    runtime.simulateFrame(dt);
    const float before = kinematic->getX();
    kinematicBody->setVelocity({12, 0});
    runtime.simulateFrame(dt);
    require(std::abs(kinematic->getX() - before - 0.1f) < 1e-5f,
            "An unchanged kinematic velocity keeps the body in movement participation");
    kinematicBody->setVelocity({24, 0});
    runtime.simulateFrame(dt);
    require(std::abs(kinematic->getX() - before - 0.3f) < 1e-5f,
            "Changed kinematic velocity updates movement participation");
}

void sleepTransitionsAndGroups(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    std::vector<Rigidbody*> bodies;
    for (int i = 0; i < 3; ++i) {
        auto* object = runtime.createGameObject()
                           ->setPosition({i * 0.995f, 0})
                           ->addComponent<BoxCollider>(1, 1)
                           ->addComponent<Rigidbody>(DYNAMIC, false);
        bodies.push_back(object->getComponent<Rigidbody>());
    }
    runtime.simulateFrame(dt);
    require(platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount() == 2,
            "Timer fixture establishes a real connected chain");

    bodies[0]->setSleepTimer(0.20);
    bodies[1]->setSleepTimer(0.05);
    bodies[2]->setSleepTimer(0.15);
    runtime.simulateFrame(dt);
    for (auto* body : bodies) {
        require(!body->getIsSleeping() && std::abs(body->getSleepTimer() - (0.05 + dt)) < 1e-12,
                "Connected awake bodies share their minimum prior quiet time");
    }

    auto* body = bodies.front();
    const double quietTime = body->getSleepTimer();
    body->wakeUp()->setIsSleeping(false);
    require(body->getSleepTimer() == quietTime, "No-op waking preserves accrued quiet time");
    body->setVelocity({10, 0})->setForce({3, 4})->setAngularVelocity(2)->setTorque(4);
    body->setIsSleeping(true);
    require(body->getVelocity().isZero() && body->getForce().isZero() &&
                body->getAngularVelocity() == 0 && body->getTorque() == 0 &&
                body->getSleepTimer() == 0,
            "Sleep entry clears motion and accumulated force and resets time");
    body->setSleepTimer(0.03)->setIsSleeping(true);
    require(body->getSleepTimer() == 0.03, "Repeated sleep requests are also no-ops");
    body->wakeUp();
    require(body->getSleepTimer() == 0 && body->getVelocity().isZero(),
            "Actual waking resets time without motion");

    body->setAngularVelocity(1);
    runtime.simulateFrame(dt);
    for (auto* member : bodies) {
        require(!member->getIsSleeping() && member->getSleepTimer() == 0,
                "One moving connected member resets the whole group's quiet time");
    }
}

std::vector<std::array<uint32_t, 3>> solveAgainstSharedKinematicFloor(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    constexpr int bodyCount = 384;
    auto* floor = runtime.createGameObject()
                      ->setPosition({float(bodyCount * 10), 9.5f})
                      ->addComponent<BoxCollider>(float(bodyCount * 20 + 20), 10)
                      ->addComponent<Rigidbody>(KINEMATIC, false);
    floor->getComponent<Rigidbody>()->setVelocity({12, 0});
    std::vector<Rigidbody*> bodies;
    for (int i = 0; i < bodyCount; ++i) {
        auto* object = runtime.createGameObject()
                           ->setPosition({float(i * 20), 0})
                           ->addComponent<BoxCollider>(10, 10)
                           ->addComponent<Rigidbody>(DYNAMIC, true);
        auto* body = object->getComponent<Rigidbody>();
        body->setVelocity({float(i % 5), 15})->setAngularVelocity(float(i % 3));
        bodies.push_back(body);
    }
    runtime.simulateFrame(dt);

    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    require(physics->getActiveContactCount() == bodyCount,
            "Each dynamic body contacts the shared kinematic floor");
    std::vector<std::array<uint32_t, 3>> state;
    for (const auto* body : bodies) {
        const auto& v = body->getVelocity();
        require(v.y() < 0, "The shared floor actually resolves each contact");
        state.push_back(std::bit_cast<std::array<uint32_t, 3>>(
            std::array{v.x(), v.y(), body->getAngularVelocity()}));
    }
    return state;
}

struct SolverResult {
    std::vector<std::array<uint32_t, 6>> motion;
    std::vector<std::array<uint32_t, 7>> contacts;
    bool operator==(const SolverResult&) const = default;
};

SolverResult captureSolverResult(const PhysicsManager& physics,
                                 const std::vector<Rigidbody*>& bodies) {
    SolverResult result;
    for (const auto* body : bodies) {
        const auto& v = body->getVelocity();
        const auto p = body->getGameObject()->getPosition();
        result.motion.push_back(std::bit_cast<std::array<uint32_t, 6>>(
            std::array{v.x(), v.y(), body->getAngularVelocity(), p.x(), p.y(),
                       body->getGameObject()->getRotation()}));
    }
    physics.forEachContactPair([&](const ColliderPair* pair) {
        const auto& points = pair->getCollision()->getContactPoints();
        require(points.count <= 2, "Each pair has at most two contact points");
        const auto a = pair->getObjectA()->getId(), b = pair->getObjectB()->getId();
        std::array<uint32_t, 7> contact{uint32_t(std::min(a, b)), uint32_t(std::max(a, b)),
                                        uint32_t(points.count)};
        for (size_t i = 0; i < points.count; ++i) {
            contact[3 + 2 * i] = std::bit_cast<uint32_t>(points.points[i].accumulatedNormalImpulse);
            contact[4 + 2 * i] =
                std::bit_cast<uint32_t>(points.points[i].accumulatedTangentImpulse);
        }
        result.contacts.push_back(contact);
    });
    std::sort(result.contacts.begin(), result.contacts.end());
    return result;
}

Rigidbody* addSolverBox(platformator::Runtime& runtime, float x, float y, float width,
                        BodyType type) {
    return runtime.createGameObject()
        ->setPosition({x, y})
        ->addComponent<BoxCollider>(width, 10.f)
        ->addComponent<Rigidbody>(type, false)
        ->getComponent<Rigidbody>();
}

SolverResult solveWithCancelledCaller(size_t workers, bool cancel) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    constexpr int count = 128;
    for (float y : {-9.5f, 9.5f}) {
        addSolverBox(runtime, count * 10.f, y, count * 20.f + 20, STATIC);
    }
    std::vector<Rigidbody*> bodies;
    for (int i = 0; i < count; ++i) {
        bodies.push_back(addSolverBox(runtime, i * 20.f, 0, 10, DYNAMIC)->setVelocity({0, 15}));
    }

    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.checkForCollisions();
    require(physics.getActiveContactCount() == count * 2,
            "Cancellation fixture starts with 256 cached contacts");
    require(physics.getGrid().getPendingNarrowPhasePairs().empty(),
            "Narrow phase needs no worker batch");

    tbb::task_group caller;
    const auto status = caller.run_and_wait([&] {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            if (cancel) {
                caller.cancel();
            }
        });
    });
    require(status == (cancel ? tbb::canceled : tbb::complete),
            "The outer task reports its own cancellation");
    require(bodies.front()->getVelocity().y() < 0, "The simulation still applies contact impulses");
    return captureSolverResult(physics, bodies);
}

constexpr size_t cancellationTriggerPairs = 80;

void addCancellationTriggerPairs(platformator::Runtime& runtime,
                                 size_t count = cancellationTriggerPairs) {
    for (size_t i = 0; i < count; ++i) {
        const float x = float(i * 40);
        runtime.createGameObject()->setPosition({x, 0})->addComponent<CircleCollider>(2.f);
        runtime.createGameObject()
            ->setPosition({x + 2, 0})
            ->addComponent<CircleCollider>(2.f)
            ->getComponent<CircleCollider>()
            ->setIsTrigger(true);
    }
}

void simulateWithCancelledCaller(platformator::Runtime& runtime,
                                 const std::function<void()>& setup = {}) {
    tbb::task_group caller;
    const auto status = caller.run_and_wait([&] {
        auto* callerContext = tbb::task::current_context();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            require(tbb::task::current_context() == callerContext,
                    "User hook keeps its caller's context");
            if (setup) {
                setup();
            }
            caller.cancel();
        });
    });
    require(status == tbb::canceled, "The parent still reports cancellation");
}

void cancellationPreservesMotionAndPendingContacts(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    std::vector<Rigidbody*> bodies;
    for (int i = 0; i < 300; ++i) {
        bodies.push_back(runtime.createGameObject()
                             ->addComponent<Rigidbody>(DYNAMIC, true)
                             ->getComponent<Rigidbody>());
    }
    addCancellationTriggerPairs(runtime);

    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics.getGrid();
    const auto queued = grid.getPendingNarrowPhasePairs();
    require(queued.size() == cancellationTriggerPairs,
            "Trigger contacts are queued before the cancelled step");
    simulateWithCancelledCaller(runtime);

    require(std::ranges::all_of(bodies,
                                [](const auto* body) {
                                    return body->getVelocity().y() > 0 &&
                                           body->getGameObject()->getPosition().y() > 0;
                                }),
            "The physics phase integrates forces and movement for all bodies");
    require(physics.getActiveContactCount() == cancellationTriggerPairs,
            "Narrow phase processes all pending pairs");
    require(grid.getPendingNarrowPhasePairs().empty() &&
                std::ranges::none_of(
                    queued, [](const auto* pair) { return pair->getIsQueuedForNarrowPhase(); }),
            "The consumed queue and its per-pair markers agree");
    runtime.simulateFrame(dt);
    require(physics.getActiveContactCount() == cancellationTriggerPairs,
            "The next step keeps all trigger contacts");
}

void cancellationPreservesDeferredGridFlush(size_t workers) {
    constexpr size_t deferredPairCount =
        600;  // Two collider operations per pair exceed the parallel queue threshold.
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());

    struct AddPairsOnUpdate : test_support::Behavior {
        void update(double) override {
            if (added) {
                return;
            }
            added = true;
            addCancellationTriggerPairs(getRuntime(), deferredPairCount);
        }

        bool added = false;
    };

    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(new AddPairsOnUpdate);
    simulateWithCancelledCaller(runtime);
    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    require(physics.getGrid().hasPendingOperations() &&
                physics.getGrid().getPendingNarrowPhasePairs().empty(),
            "Retirement-only cleanup leaves newly added pairs queued until the next step");
    simulateWithCancelledCaller(runtime);
    require(physics.getActiveContactCount() == deferredPairCount,
            "All deferred trigger pairs flush and reach narrow phase on the following step even "
            "under cancellation");
}

enum class ColumnPlatform { None, Distant, Touching };

std::vector<SolverResult> solveConnectedColumns(size_t workers, bool sparse = false,
                                                bool solverOnly = false,
                                                ColumnPlatform platform = ColumnPlatform::None) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    constexpr int columns = 144;
    addSolverBox(runtime, columns * 10.f, -9.5f, columns * 20.f + 20, STATIC);
    std::vector<Rigidbody*> bodies;
    for (int column = 0; column < columns; ++column) {
        for (int row = 0; row < 4; ++row) {
            bodies.push_back(addSolverBox(runtime, column * 20.f, row * 9.5f, 10, DYNAMIC)
                                 ->setVelocity({float(column % 5), float(10 + row)}));
        }
    }
    // The cap connects all columns after their independent constraints have entered the solver.
    bodies.push_back(addSolverBox(runtime, columns * 10.f, 38.f, columns * 20.f + 20, DYNAMIC));
    if (platform != ColumnPlatform::None) {
        const float y = platform == ColumnPlatform::Touching ? 47.5f : 1000.f;
        addSolverBox(runtime, columns * 10.f, y, 10.f, KINEMATIC)->setVelocity({20.f, 0.f});
    }
    if (sparse) {
        for (int i = 0; i < 3000; ++i) {
            runtime.createGameObject()->addComponent<Rigidbody>(STATIC, false);
        }
    }

    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.checkForCollisions();
    require(
        physics.getActiveContactCount() == columns * 5 + (platform == ColumnPlatform::Touching),
        "The cap connects all four-body columns and the platform contributes only when touching");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.solverGraphDispatches = 0;
    platformator_test::work.solverWideBlocks = 0;
#endif
    std::vector<SolverResult> results;
    for (int step = 0; step < 2; ++step) {
        if (solverOnly) {
            // Cancel only around the solver to exercise the global solver context in isolation.
            tbb::task_group caller;
            require(caller.run_and_wait([&] {
                caller.cancel();
                physics.solveDynamics(dt);
            }) == tbb::canceled,
                    "The enclosing task was cancelled");
        } else {
            runtime.simulateFrame(dt);
        }
        results.push_back(captureSolverResult(physics, bodies));
    }
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.solverGraphDispatches == 2,
            "Both steps dispatch the global graph exactly once");
    require((platformator_test::work.solverWideBlocks > 0) ==
                platformator_solver_simd::cpuSupportsAVX2(),
            "A moving platform must leave independent SIMD batches eligible");
#endif
    return results;
}

void checkSolverDeltasAfterContactLoss(bool reuseRegistrationSlot) {
    platformator::Runtime runtime(physicsOnly());
    for (int i = 0; i < 2048; ++i) {
        runtime.createGameObject()->addComponent<Rigidbody>(STATIC, false);
    }
    addSolverBox(runtime, 0.f, 9.5f, 10.f, STATIC);
    auto* body = addSolverBox(runtime, 0.f, 0.f, 10.f, DYNAMIC);
    body->setVelocity({0.f, 15.f});
    runtime.simulateFrame(dt);
    auto* object = body->getGameObject();
    object->setPosition({500.f, 0.f});
    if (reuseRegistrationSlot) {
        body = object->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
    } else {
        // Publish the teleport and drop the prior contact before solving.
        runtime.simulateFrame(dt);
        object->setPosition({500.f, 0.f});
    }
    body->setVelocity({0.f, 0.f})->setForce({120.f, 0.f});
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.solverDeltaSlotsInitialized = 0;
#endif
    runtime.simulateFrame(dt);
    require(std::abs(body->getVelocity().x() - 1.f) < 0.0001f &&
                std::abs(object->getX() - (500.f + static_cast<float>(dt))) < 0.0001f,
            "Contact loss and a reused slot must both integrate fresh forces and movement");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.solverDeltaSlotsInitialized == 0,
            "The contact-free step must initialize no registered-body solver slots");
#endif
}

void checkDetachedIslandBodyIntegration(size_t workers, bool singleChain) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    const int chainLength = singleChain ? 262 : 33;
    const int chainCount = singleChain ? 1 : 9;
    GameObject* detached = nullptr;
    GameObject* extraContact = nullptr;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (int chain = 0; chain < chainCount; ++chain) {
            const float y = 20.0f * chain;
            for (int i = 0; i < chainLength; ++i) {
                auto* object = runtime.createGameObject()
                                   ->setPosition({2.0f * i, y})
                                   ->addComponent<CircleCollider>(1.0f)
                                   ->addComponent<Rigidbody>(DYNAMIC, false);
                if (chain == 0 && i == chainLength - 1) {
                    detached = object;
                }
            }
        }
        extraContact = runtime.createGameObject()
                           ->setPosition({-2.0f, 0.0f})
                           ->addComponent<CircleCollider>(1.0f)
                           ->addComponent<Rigidbody>(STATIC, false);
    });
    runtime.simulateFrame(dt);
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    const auto chainContacts = static_cast<size_t>(chainCount * (chainLength - 1));
    require(physics->getActiveContactCount() == chainContacts + 1,
            "All chain contacts must be established");
    runtime.destroyGameObject(extraContact);
    // Removing a contact without disconnecting the first chain starts its split cooldown.
    runtime.simulateFrame(dt);
    require(physics->getActiveContactCount() == chainContacts, "The chains must remain connected");

    auto* body = detached->getComponent<Rigidbody>();
    auto* freeBody = runtime.createGameObject()
                         ->setPosition({0.0f, -600.0f})
                         ->addComponent<CircleCollider>(1.0f)
                         ->addComponent<Rigidbody>(DYNAMIC, false);
    // Detach the body in step 1 (removing its last contact while the island remains in split
    // cooldown), then verify in step 2 that the detached island member integrates identically to a
    // free body.
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { detached->setPosition({0.0f, -300.0f}); });
    require(physics->getActiveContactCount() == chainContacts - 1,
            "The last contact must be removed");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        detached->setPosition({0.0f, -300.0f})->setRotation(0.0f);
        freeBody->setPosition({0.0f, -600.0f})->setRotation(0.0f);
        body->setVelocity(Eigen::Vector2f::Zero())
            ->setAngularVelocity(0.0f)
            ->setForce({120.0f, 0.0f})
            ->setTorque(120.0f);
        freeBody->getComponent<Rigidbody>()
            ->setVelocity(Eigen::Vector2f::Zero())
            ->setAngularVelocity(0.0f)
            ->setForce({120.0f, 0.0f})
            ->setTorque(120.0f);
    });
    require(std::abs(body->getVelocity().x() - 1.0f) < 1e-6f &&
                std::abs(detached->getX() - freeBody->getX()) < 1e-6f &&
                std::abs(detached->getRotation() - freeBody->getRotation()) < 1e-6f,
            "A detached body awaiting an island split must integrate like a free body");
}

void movingUnsupportedNeighborKeepsIslandAwake() {
    platformator::Runtime runtime(physicsOnly());
    auto* quiet = runtime.createGameObject()
                      ->addComponent<BoxCollider>(2, 2)
                      ->addComponent<Rigidbody>(DYNAMIC, false)
                      ->getComponent<Rigidbody>();
    auto* neighbor = runtime.createGameObject()
                         ->setPosition({2, 0})
                         ->addComponent<BoxCollider>(2, 2)
                         ->addComponent<Rigidbody>(DYNAMIC, true)
                         ->getComponent<Rigidbody>();
    quiet->setFriction(0);
    neighbor->setFriction(0);
    for (int i = 0; i < 100; ++i) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            neighbor->getGameObject()->setPosition({2, 0});
            neighbor->setVelocity({0, 2 * LINEAR_SLEEP_THRESHOLD});
        });
        require(!neighbor->hasSupportContact() && !quiet->getIsSleeping() &&
                    quiet->getSleepTimer() == 0.0,
                "An unsupported moving neighbor resets the island's quiet time");
    }
}

void checkStationaryKinematicContact() {
    platformator::Runtime runtime(physicsOnly());
    auto* body = runtime.createGameObject()
                     ->addComponent<CircleCollider>(1)
                     ->addComponent<Rigidbody>(DYNAMIC, false)
                     ->getComponent<Rigidbody>();
    auto* platform = runtime.createGameObject()
                         ->setPosition({0, 2})
                         ->addComponent<CircleCollider>(1)
                         ->addComponent<Rigidbody>(KINEMATIC, false)
                         ->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);
    body->setIsSleeping(true);
    runtime.simulateFrame(dt);
    auto* pm = platformator_detail::RuntimeAccess::physicsManager();
    const auto findSingleContact = [&]() -> ColliderPair* {
        ColliderPair* found = nullptr;
        pm->forEachContactPair([&](ColliderPair* pair) { found = pair; });
        return found;
    };
    ColliderPair* contact = findSingleContact();
    require(pm->getActiveContactCount() == 1 && contact != nullptr && !contact->isInSolver() &&
                body->getIsSleeping(),
            "A stationary kinematic may stay in contact without keeping its sleeping neighbor in "
            "the solver");
    platform->setVelocity({0, -0.01f});
    runtime.simulateFrame(dt);
    contact = findSingleContact();
    require(!body->getIsSleeping() && pm->getActiveContactCount() == 1 && contact != nullptr &&
                contact->isInSolver(),
            "Restarting the kinematic must restore solver participation and wake its neighbor");
}

void gridSizingSampleBound() {
#if PLATFORMATOR_ENABLE_WORK_PROBES
    for (size_t population : {511, 512, 513, 1023}) {
        platformator::Runtime runtime(physicsOnly());
        platformator_test::work.gridSizingSampleVisits = 0;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t index = 0; index < population; ++index) {
                runtime.createGameObject()
                    ->setPosition({static_cast<float>(index) * 100.f, 0.f})
                    ->addComponent<BoxCollider>(1.f, 1.f);
            }
        });
        require(platformator_test::work.gridSizingSampleVisits == std::min<size_t>(512, population),
                "Initial sizing samples at most 512 representative entries");
    }
#endif
}

void gridSizingIsFixedPerScene() {
    platformator::Runtime runtime(physicsOnly());
    const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    std::vector<BoxCollider*> colliders;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (int index = 0; index < 130; ++index) {
            auto* object = runtime.createGameObject()
                               ->setPosition({25.f, 25.f})
                               ->addComponent<BoxCollider>(8.f, 8.f);
            auto* collider = object->getComponent<BoxCollider>();
            collider->setCollisionMask(0);
            colliders.push_back(collider);
        }
    });
    require(physics->getGridCellSize() == 50.f, "The first batch determines the scene's cell size");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (auto* collider : colliders) {
            collider->setWidth(1.f);
            collider->setHeight(1.f);
        }
    });
    for (int step = 0; step < 128; ++step) {
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { colliders.front()->setOffset({step % 2 ? 0.25f : 0.5f, 0.f}); });
    }
    require(physics->getGridCellSize() == 50.f,
            "Dense geometry changes must keep the initial size");

    const auto setActive = [&](bool active) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (auto* collider : colliders) {
                collider->getGameObject()->setActive(active);
            }
        });
    };
    setActive(false);
    require(physics->getGrid().getCells().empty(), "Deactivating all colliders empties the grid");
    setActive(true);
    require(physics->getGridCellSize() == 50.f, "Repopulating the same scene must keep its size");

    const auto path = std::filesystem::absolute("grid-sizing.scene");
    runtime.saveScene(path.string());
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.gridSizingSampleVisits = 0;
#endif
    runtime.loadScene(path.string());
    std::filesystem::remove(path);
    require(physics->getGridCellSize() == 12.5f, "Reloading selects a size for the new geometry");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.gridSizingSampleVisits == colliders.size(),
            "Scene loading must reuse the size selected during validation");
#endif
    runtime.clearScene();
    require(physics->getGridCellSize() == GRID_CELL_SIZE, "Clearing resets the default size");
}

void gridSizingFallsBackForDistantColliders() {
    platformator::Runtime runtime(physicsOnly());
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (int i = 0; i < 32; ++i) {
            runtime.createGameObject()
                ->setPosition({i == 31 ? 1.0e11f : i * 100.f, 0.f})
                ->addComponent<BoxCollider>(1.f, 1.f);
        }
    });
    const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    require(physics->getGridCellSize() == GRID_CELL_SIZE,
            "Small cells that overflow a distant cell index must fall back to the default");
}

std::vector<SolverResult> solveUnbalancedIslands(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto addStaticBody = [&] {
        return runtime.createGameObject()->addComponent<Rigidbody>(STATIC, false);
    };
    auto* firstFiller = addStaticBody();
    addSolverBox(runtime, 0, 9.5f, 10, STATIC);
    std::vector<Rigidbody*> bodies{addSolverBox(runtime, 0, 0, 10, DYNAMIC)};
    for (int count : {128, 127}) {
        const float origin = count == 128 ? 100.f : 4000.f;
        for (int i = 0; i < count; ++i) {
            bodies.push_back(addSolverBox(runtime, origin + i * 20.f, 0, 10, DYNAMIC));
        }
        bodies.push_back(
            addSolverBox(runtime, origin + count * 10.f, 9.5f, count * 20.f + 20, DYNAMIC));
    }

    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    std::vector<SolverResult> results;
    const auto step = [&] {
        for (auto* body : bodies) {
            body->setVelocity({0, body->getGameObject()->getY() == 0 ? 15.f : 0.f});
        }
        physics.checkForCollisions();
        require(physics.getActiveContactCount() == 256,
                "Expected islands with 1, 128, and 127 constraints");
#if PLATFORMATOR_ENABLE_WORK_PROBES
        platformator_test::work.solverConstraints = 0;
        platformator_test::work.solverOverflowContacts = 0;
        platformator_test::work.solverGraphDispatches = 0;
#endif
        runtime.simulateFrame(dt);
#if PLATFORMATOR_ENABLE_WORK_PROBES
        require(platformator_test::work.solverGraphDispatches == 1 &&
                    platformator_test::work.solverConstraints == 256 &&
                    platformator_test::work.solverOverflowContacts == 223,
                "Disconnected islands share a graph and each dynamic rail gets 16 parallel colors");
#endif
        results.push_back(captureSolverResult(physics, bodies));
    };
    step();
    std::vector<GameObject*> fillers;
    for (int i = 0; i < 1200; ++i) {
        fillers.push_back(addStaticBody());
    }
    step();
    // Swap removal can reassign a previously initialized registered-body slot.
    auto* rail = bodies.back()->getGameObject();
    rail->removeComponent(RIGID_BODY);
    bodies.back() = rail->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
    firstFiller->destroy();
    step();
    for (auto* filler : fillers) {
        filler->destroy();
    }
    step();
    return results;
}

SolverResult solveIslandsWithTailOutlier(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    std::vector<Rigidbody*> bodies;
    float origin = 0.0f;
    for (int contacts : {1, 20, 20, 20, 20, 20, 20, 20, 116}) {
        for (int i = 0; i < contacts; ++i) {
            bodies.push_back(addSolverBox(runtime, origin + i * 20.f, 0.f, 10.f, DYNAMIC)
                                 ->setVelocity({0.f, 15.f}));
        }
        bodies.push_back(addSolverBox(runtime, origin + contacts * 10.f, 9.5f,
                                      contacts * 20.f + 20.f, contacts == 1 ? STATIC : DYNAMIC));
        origin += 3000.f;
    }

    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.checkForCollisions();
    require(physics.getActiveContactCount() == 257,
            "Fixture must contain the one-contact island, seven small islands and the outlier");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.solverConstraints = 0;
    platformator_test::work.solverOverflowContacts = 0;
    platformator_test::work.solverGraphDispatches = 0;
#endif
    runtime.simulateFrame(dt);
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.solverGraphDispatches == 1 &&
                platformator_test::work.solverConstraints == 257 &&
                platformator_test::work.solverOverflowContacts == 128,
            "Disconnected islands share a graph and each dynamic rail gets 16 parallel colors");
#endif
    return captureSolverResult(physics, bodies);
}

void checkColorReuseAcrossIslandChanges() {
    platformator::Runtime runtime(physicsOnly());
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    // Each rail uses all 16 colors for its own contacts before the rails meet.
    std::array<Rigidbody*, 2> rails;
    std::array<Rigidbody*, 2> ends;
    for (int side = 0; side < 2; ++side) {
        const float x = side * 321.f;
        rails[side] = addSolverBox(runtime, x, 0, 320, DYNAMIC);
        for (int i = 0; i < 16; ++i) {
            ends[side] = addSolverBox(runtime, x - 150.f + 20.f * i, -9.5f, 10, DYNAMIC);
        }
    }
    const auto check = [&](float x, size_t contacts, size_t overflow) {
        rails[1]->getGameObject()->setPosition({x, 0});
        physics.checkForCollisions();
        require(physics.getActiveContactCount() == contacts,
                "Rail contact count changed unexpectedly");
#if PLATFORMATOR_ENABLE_WORK_PROBES
        platformator_test::work.solverConstraints = 0;
        platformator_test::work.solverOverflowContacts = 0;
#endif
        // Solve without advancing positions so only explicit edits change connectivity.
        physics.solveDynamics(dt);
#if PLATFORMATOR_ENABLE_WORK_PROBES
        require(platformator_test::work.solverConstraints == contacts &&
                    platformator_test::work.solverOverflowContacts == overflow,
                "Merging and splitting must preserve color reservations and release removed ones");
#else
        (void)overflow;
#endif
    };
    check(321.f, 32, 0);
    check(319.5f, 33, 1);
    check(321.f, 32, 0);
    for (auto* body : ends) {
        body->getGameObject()->destroy();
    }
    check(319.5f, 31, 0);
}

SolverResult staticFloorBecomesDynamic(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    constexpr int count = 144;
    auto* floor = addSolverBox(runtime, count * 10.f, 9.5f, count * 20.f + 20.f, STATIC);
    std::vector<Rigidbody*> bodies{floor};
    for (int i = 0; i < count; ++i) {
        bodies.push_back(
            addSolverBox(runtime, i * 20.f, 0.f, 10.f, DYNAMIC)->setVelocity({float(i % 5), 15.f}));
    }
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    physics.checkForCollisions();
    require(physics.getActiveContactCount() == count,
            "Fixture establishes independent contacts on the static floor");
    runtime.simulateFrame(dt);

    // Converting the shared static floor to DYNAMIC must re-color all existing contacts against it.
    floor->setBodyType(DYNAMIC)->setMass(100.f);
    runtime.simulateFrame(dt);
    runtime.simulateFrame(dt);
    require(floor->getVelocity().allFinite() && floor->getGameObject()->getPosition().allFinite(),
            "Converted dynamic floor must stay finite");
    return captureSolverResult(physics, bodies);
}

void midStepLifecycleAndSleepRegressions() {
    // 1. Mid-step Rigidbody add + same-step remove must not leave a dangling pointer in
    // island.bodies.
    {
        platformator::Runtime runtime(physicsOnly());
        addSolverBox(runtime, 0.f, 9.5f, 100.f, STATIC);
        addSolverBox(runtime, -20.f, 0.f, 10.f, DYNAMIC)->setVelocity({0.f, 5.f});
        addSolverBox(runtime, 0.f, 0.f, 10.f, DYNAMIC)->setVelocity({0.f, 5.f});
        auto* transient = runtime.createGameObject()
                              ->setPosition({0.f, 0.f})
                              ->addComponent<BoxCollider>(10.f, 10.f);

        struct RemoveBodyOnUpdate : test_support::Behavior {
            void update(double) override {
                if (getGameObject()->getComponent<Rigidbody>() != nullptr) {
                    getGameObject()->removeComponent(RIGID_BODY);
                }
            }
        };

        transient->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
            new RemoveBodyOnUpdate());
        runtime.simulateFrame(dt);
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { transient->addComponent<Rigidbody>(DYNAMIC, false); });
        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }
    }

    // 2. Removing a floor's collider mid-step must not solve phantom contacts in that same step.
    {
        platformator::Runtime runtime(physicsOnly());
        auto* floor = runtime.createGameObject()
                          ->setPosition({0.f, 9.5f})
                          ->addComponent<BoxCollider>(40.f, 10.f)
                          ->addComponent<Rigidbody>(STATIC, false);
        auto* box = runtime.createGameObject()
                        ->setPosition({0.f, 0.f})
                        ->addComponent<BoxCollider>(10.f, 10.f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* body = box->getComponent<Rigidbody>();
        body->setVelocity({0.f, 60.f});
        runtime.simulateFrame(dt);
        body->setVelocity({0.f, 60.f});
        const float yBefore = box->getY();
        runtime.simulateFrameWithCustomCallback(dt,
                                                [&](double) { floor->removeComponent(COLLIDER); });
        require(body->getVelocity().y() > 50.f && box->getY() > yBefore + 0.4f,
                "Removing a floor collider in StepHook must not bounce the falling box off a "
                "phantom contact");
    }

    // 3. Non-dynamic bodies cannot be put to sleep, and a dynamic body riding a slow moving
    // kinematic stays awake.
    {
        platformator::Runtime runtime(physicsOnly());
        auto* platform = addSolverBox(runtime, 0.f, 10.f, 200.f, KINEMATIC);
        auto* staticWall = addSolverBox(runtime, 500.f, 10.f, 20.f, STATIC);
        platform->setIsSleeping(true);
        staticWall->setIsSleeping(true);
        require(!platform->getIsSleeping() && !staticWall->getIsSleeping(),
                "STATIC and KINEMATIC bodies must reject setIsSleeping(true)");

        platform->setVelocity({2.f, 0.f});  // Well below LINEAR_SLEEP_THRESHOLD (5.0)
        auto* rider = addSolverBox(runtime, 0.f, 0.f, 10.f, DYNAMIC);
        rider->setGravity(true);
        for (int step = 0; step < 60; ++step) {
            runtime.simulateFrame(dt);
        }
        require(!rider->getIsSleeping(),
                "A dynamic body riding a slow moving kinematic platform must not be put to sleep");
    }
}

void heavyMassSoftComplianceAndWarmStartEquivalence() {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, 1);

    auto runHeavyStackBatch = [](int stackCount) {
        platformator::Runtime runtime(physicsOnly());
        std::vector<Rigidbody*> topBodies;
        std::vector<Rigidbody*> bottomBodies;
        for (int i = 0; i < stackCount; ++i) {
            const float x = static_cast<float>(i) * 400.0f;
            runtime.createGameObject()
                ->setPosition({x, 100.0f})
                ->addComponent<BoxCollider>(120.0f, 20.0f)
                ->addComponent<Rigidbody>(STATIC, false);
            auto* bottom = runtime.createGameObject()
                               ->setPosition({x, 80.0f})
                               ->addComponent<BoxCollider>(20.0f, 20.0f)
                               ->addComponent<Rigidbody>(DYNAMIC, true)
                               ->getComponent<Rigidbody>();
            bottom->setMass(25.0f)->setFriction(0.6f)->setRestitution(0.0f);
            auto* top = runtime.createGameObject()
                            ->setPosition({x, 60.0f})
                            ->addComponent<BoxCollider>(20.0f, 20.0f)
                            ->addComponent<Rigidbody>(DYNAMIC, true)
                            ->getComponent<Rigidbody>();
            top->setMass(25.0f)->setFriction(0.6f)->setRestitution(0.0f);
            bottomBodies.push_back(bottom);
            topBodies.push_back(top);
        }

        for (int step = 0; step < 20; ++step) {
            runtime.simulateFrame(dt);
        }

        const float h = static_cast<float>(dt) / static_cast<float>(COLLISION_SOLVER_SUBSTEPS);
        const float expectedTopImpulse = 25.0f * GRAVITY_VECTOR_Y * h;
        const float expectedBottomImpulse = 50.0f * GRAVITY_VECTOR_Y * h;

        float firstTopY = topBodies[0]->getGameObject()->getY();
        float firstBottomY = bottomBodies[0]->getGameObject()->getY();
        float firstTopVy = topBodies[0]->getVelocity().y();
        float firstBottomVy = bottomBodies[0]->getVelocity().y();

        for (int i = 0; i < stackCount; ++i) {
            require(!topBodies[i]->getIsSleeping() && !bottomBodies[i]->getIsSleeping(),
                    "Heavy stack should still be actively solving before SLEEP_DELAY");
            require(std::abs(topBodies[i]->getVelocity().y()) < 0.25f &&
                        std::abs(bottomBodies[i]->getVelocity().y()) < 0.25f,
                    "Heavy resting stack must settle without upward warm-start bounce or "
                    "compliance collapse");
            require(std::abs(topBodies[i]->getGameObject()->getY() - 60.0f) < 0.5f &&
                        std::abs(bottomBodies[i]->getGameObject()->getY() - 80.0f) < 0.5f,
                    "Heavy resting stack must stay supported without sinking through the floor");
        }

        float bottomFloorImpulse = 0.0f;
        float midStackImpulse = 0.0f;
        platformator_detail::RuntimeAccess::physicsManager()->forEachContactPair(
            [&](const ColliderPair* pair) {
                const Collision* col = pair->getCollision();
                if (col == nullptr) {
                    return;
                }
                const auto* rbA = pair->getObjectA()->getAttachedRigidbody();
                const auto* rbB = pair->getObjectB()->getAttachedRigidbody();
                float sum = 0.0f;
                for (uint32_t k = 0; k < col->getContactPoints().count; ++k) {
                    sum += col->getContactPoints().points[k].accumulatedNormalImpulse;
                }
                if ((rbA == bottomBodies[0] && rbB == topBodies[0]) ||
                    (rbB == bottomBodies[0] && rbA == topBodies[0])) {
                    midStackImpulse = sum;
                } else if ((rbA == bottomBodies[0] && rbB->getBodyType() == STATIC) ||
                           (rbB == bottomBodies[0] && rbA->getBodyType() == STATIC)) {
                    bottomFloorImpulse = sum;
                }
            });
        require(std::abs(midStackImpulse - expectedTopImpulse) < expectedTopImpulse * 0.05f,
                "Stored contact impulse on upper heavy box must match single-substep weight m*g*h");
        require(
            std::abs(bottomFloorImpulse - expectedBottomImpulse) < expectedBottomImpulse * 0.05f,
            "Stored contact impulse on lower heavy box must match single-substep total weight "
            "2*m*g*h");

        for (int step = 0; step < 20; ++step) {
            runtime.simulateFrame(dt);
        }
        for (int i = 0; i < stackCount; ++i) {
            require(topBodies[i]->getIsSleeping() && bottomBodies[i]->getIsSleeping(),
                    "Heavy resting stack must cleanly fall asleep after SLEEP_DELAY");
        }
        return std::array<float, 4>{firstTopY, firstBottomY, firstTopVy, firstBottomVy};
    };

    const auto scalarResult = runHeavyStackBatch(1);
    const auto wideResult = runHeavyStackBatch(8);
    for (size_t i = 0; i < scalarResult.size(); ++i) {
        require(std::abs(scalarResult[i] - wideResult[i]) < 1e-3f,
                "Scalar and 8-wide AVX2 soft-step solver paths must agree on heavy resting stacks");
    }
}

void transitiveWakeAndLowSpeedImpact() {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, 1);
    platformator::Runtime runtime(physicsOnly());
    auto* mover = runtime.createGameObject()
                      ->setPosition({0.0f, 0.0f})
                      ->addComponent<BoxCollider>(20.0f, 20.0f)
                      ->addComponent<Rigidbody>(DYNAMIC, false);
    auto* sleeperB = runtime.createGameObject()
                         ->setPosition({19.99f, 0.0f})
                         ->addComponent<BoxCollider>(20.0f, 20.0f)
                         ->addComponent<Rigidbody>(DYNAMIC, false);
    auto* sleeperC = runtime.createGameObject()
                         ->setPosition({39.98f, 0.0f})
                         ->addComponent<BoxCollider>(20.0f, 20.0f)
                         ->addComponent<Rigidbody>(DYNAMIC, false);
    runtime.simulateFrame(dt);

    auto* rbA = mover->getComponent<Rigidbody>();
    auto* rbB = sleeperB->getComponent<Rigidbody>();
    auto* rbC = sleeperC->getComponent<Rigidbody>();
    rbB->setIsSleeping(true);
    rbC->setIsSleeping(true);
    // Deliberately slower than LINEAR_SLEEP_THRESHOLD (5.0f).
    rbA->setVelocity({2.0f, 0.0f});

    runtime.simulateFrame(dt);
    require(!rbB->getIsSleeping() && !rbC->getIsSleeping(),
            "Low-speed dynamic contact must transitively wake connected sleeping chain in the same "
            "frame");
    require(rbC->getVelocity().x() > 0.1f,
            "Downstream sleeper woken in the same frame must respond dynamically instead of acting "
            "as a static wall");
}

void referenceFaceChangeClearsWarmStart() {
    platformator::Runtime runtime(physicsOnly());
    runtime.createGameObject()
        ->setPosition({0.0f, 0.0f})
        ->addComponent<BoxCollider>(40.0f, 40.0f)
        ->addComponent<Rigidbody>(STATIC, false);
    auto* incObj = runtime.createGameObject()
                       ->setPosition({0.0f, -26.5f})
                       ->setRotation(0.7853981634f)
                       ->addComponent<BoxCollider>(10.0f, 10.0f)
                       ->addComponent<Rigidbody>(DYNAMIC, false);
    incObj->getComponent<BoxCollider>()->setIsTrigger(true);
    runtime.simulateFrame(dt);

    auto* pm = platformator_detail::RuntimeAccess::physicsManager();
    require(pm->getActiveContactCount() == 1,
            "Rotated box overlapping top face should form 1 contact");
    ColliderPair* pair = nullptr;
    pm->forEachContactPair([&](ColliderPair* p) { pair = p; });
    require(pair != nullptr, "Single contact pair must exist");
    auto* collision = pair->getCollision();
    require(collision != nullptr && collision->getContactPoints().count == 1,
            "45-degree corner contact against top face should have 1 unclipped contact point");
    collision->getContactPoints().points[0].accumulatedNormalImpulse = 42.0f;

    // Move directly onto the right face of the same reference box without separating.
    incObj->setPosition({26.5f, 0.0f});
    runtime.simulateFrame(dt);
    require(pm->getActiveContactCount() == 1 && pair->getCollision() != nullptr &&
                pair->getCollision()->getContactPoints().count == 1,
            "Rotated box overlapping right face should still collide with 1 contact point");
    require(
        pair->getCollision()->getContactPoints().points[0].accumulatedNormalImpulse == 0.0f,
        "Switching reference faces on the same box must not carry over stale warm-start impulses");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        bodyTypeMassProperties();
        const auto material = platformator_detail::mixContactMaterial(1e20f, 4e20f, 0.25f, 0.5f);
        require(std::abs(material.friction / 2e20f - 1.f) < 1e-6f && material.restitution == 0.5f,
                "Friction mixing must retain a finite geometric mean when the product overflows");
        for (size_t workers : {size_t(1), size_t(6)}) {
            baselineControls(workers);
            queueLifecycle(workers);
            contactMembershipRemoval(workers);
            bodyMembershipRemoval(workers);
            bodyParticipation(workers);
            sameValuesAndWakeThresholds(workers);
            sleepTransitionsAndGroups(workers);
            cancellationPreservesMotionAndPendingContacts(workers);
            cancellationPreservesDeferredGridFlush(workers);
            checkDetachedIslandBodyIntegration(workers, false);
            checkDetachedIslandBodyIntegration(workers, true);
        }
        const auto serial = solveAgainstSharedKinematicFloor(1);
        require(serial == solveAgainstSharedKinematicFloor(6),
                "Solving independent contacts in parallel preserves velocities exactly");
        require(solveWithCancelledCaller(1, false) == solveWithCancelledCaller(6, true),
                "Caller cancellation preserves solver velocities and cached impulses");
        const auto connectedSerial = solveConnectedColumns(1);
        require(connectedSerial == solveConnectedColumns(6) &&
                    connectedSerial == solveConnectedColumns(6, true),
                "Dense and sparse ordered batches preserve serial velocities and cached impulses");
        require(solveConnectedColumns(1, false, true) == solveConnectedColumns(6, false, true),
                "The ordered solver is isolated from cancellation without the runtime's own task "
                "context");
        require(
            connectedSerial == solveConnectedColumns(1, false, false, ColumnPlatform::Distant) &&
                connectedSerial == solveConnectedColumns(6, false, false, ColumnPlatform::Distant),
            "A distant moving platform must leave the pile trajectory unchanged");
        require(solveConnectedColumns(1, false, false, ColumnPlatform::Touching) ==
                    solveConnectedColumns(6, false, false, ColumnPlatform::Touching),
                "Solving with a moving platform must remain deterministic");
        require(solveUnbalancedIslands(1) == solveUnbalancedIslands(6),
                "Dense and sparse body registration preserve serial outputs across registered slot "
                "changes");
        require(solveIslandsWithTailOutlier(1) == solveIslandsWithTailOutlier(6),
                "The mixed-island graph must preserve deterministic motion and impulses");
        checkSolverDeltasAfterContactLoss(false);
        checkSolverDeltasAfterContactLoss(true);
        movingUnsupportedNeighborKeepsIslandAwake();
        checkStationaryKinematicContact();
        gridSizingSampleBound();
        gridSizingIsFixedPerScene();
        gridSizingFallsBackForDistantColliders();
        checkColorReuseAcrossIslandChanges();
        require(staticFloorBecomesDynamic(1) == staticFloorBecomesDynamic(6),
                "Converting a shared static floor to dynamic must preserve deterministic colored "
                "solving");
        midStepLifecycleAndSleepRegressions();
        heavyMassSoftComplianceAndWarmStartEquivalence();
        transitiveWakeAndLowSpeedImpact();
        referenceFaceChangeClearsWarmStart();
        std::cout << "[PASS] physics bookkeeping contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
