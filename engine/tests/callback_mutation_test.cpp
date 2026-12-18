#include <platformator/animator.h>
#include <platformator/boxcollider.h>
#include <platformator/objectreference.h>
#include <platformator/scriptcomponent.h>

#include <functional>
#include <iostream>
#include <limits>

#include "test_support.h"

using namespace test_support;

namespace {
enum class Phase { Start, Fixed, Update, Late, Enter, Exit };

struct Counts {
    int starts = 0, fixed = 0, updates = 0, late = 0, destroyed = 0;
};

struct Counter : test_support::Behavior {
    explicit Counter(Counts& counts) : counts(counts) {}

    void start() override {
        ++counts.starts;
    }

    void fixedUpdate(double) override {
        ++counts.fixed;
    }

    void update(double) override {
        ++counts.updates;
    }

    void lateUpdate(double) override {
        ++counts.late;
    }

    void onDestroy() override {
        ++counts.destroyed;
    }

    Counts& counts;
};

struct Action : test_support::Behavior {
    Action(Phase phase, std::function<void()> action) : phase(phase), action(std::move(action)) {}

    void fire(Phase current) {
        if (phase == current && !ran) {
            ran = true;
            action();
        }
    }

    void start() override {
        fire(Phase::Start);
    }

    void fixedUpdate(double) override {
        fire(Phase::Fixed);
    }

    void update(double) override {
        fire(Phase::Update);
    }

    void lateUpdate(double) override {
        fire(Phase::Late);
    }

    void onCollisionEnter(const Collision*, Collider*, double) override {
        fire(Phase::Enter);
    }

    void onCollisionExit(Collider*, double) override {
        fire(Phase::Exit);
    }

    Phase phase;
    std::function<void()> action;
    bool ran = false;
};

struct StartupCounts : Counts {
    int resolutions = 0;
    int destructed = 0;
};

struct StartupProbe : Counter {
    enum class Failure { None, Resolve, Start, Unknown };

    StartupProbe(StartupCounts& counts, Failure failure = Failure::None)
        : Counter(counts), startupCounts(counts), failure(failure) {}

    ~StartupProbe() override {
        ++startupCounts.destructed;
    }

    void resolveReferences(platformator::ReferenceResolver&) override {
        ++startupCounts.resolutions;
        if (failure == Failure::Resolve) {
            throw std::runtime_error("resolve failure");
        }
    }

    void start() override {
        Counter::start();
        if (failure == Failure::Start) {
            throw std::runtime_error("start failure");
        }
        if (failure == Failure::Unknown) {
            throw 42;
        }
    }

    StartupCounts& startupCounts;
    Failure failure;
};

void startupFailures() {
    using Failure = StartupProbe::Failure;
    for (auto failure : {Failure::Resolve, Failure::Start, Failure::Unknown}) {
        StartupCounts earlier, first, failed, later;
        platformator::Runtime runtime;
        runtime.createGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(new StartupProbe(earlier));
        auto* script = runtime.createGameObject()
                           ->addComponent<ScriptComponent>()
                           ->getComponent<ScriptComponent>();
        auto* firstBehavior = script->addBehavior(new StartupProbe(first));
        auto* failedBehavior = script->addBehavior(new StartupProbe(failed, failure));
        runtime.createGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(new StartupProbe(later));

        const bool resolveFailure = failure == Failure::Resolve;
        bool propagated = false;
        try {
            runtime.simulateFrame(dt);
        } catch (const std::runtime_error& error) {
            propagated =
                failure != Failure::Unknown &&
                std::string(error.what()) == (resolveFailure ? "resolve failure" : "start failure");
        } catch (int value) {
            propagated = failure == Failure::Unknown && value == 42;
        }
        require(propagated, "simulateFrame propagates the original startup exception");
        require(earlier.resolutions == 1 && first.resolutions == 1 && failed.resolutions == 1 &&
                    later.resolutions == (resolveFailure ? 0 : 1),
                "A resolution failure skips the remaining resolvers");
        const int expectedStarts = resolveFailure ? 0 : 1;
        require(earlier.starts == expectedStarts && first.starts == expectedStarts &&
                    failed.starts == expectedStarts && later.starts == 0,
                "A startup failure skips the remaining starts");
        const auto& pending = script->getPendingBehaviors();
        require(script->getBehaviors().empty() && pending.size() == 2 &&
                    pending.front() == firstBehavior && pending.back() == failedBehavior,
                "A failed startup batch stays pending with its original owner");
        for (const auto* counts : {&earlier, &first, &failed, &later}) {
            require(counts->fixed == 0 && counts->updates == 0 && counts->late == 0,
                    "A startup failure skips the remaining simulation phases");
            require(counts->destroyed == 0 && counts->destructed == 0,
                    "A startup failure leaves behaviors owned until teardown");
        }

        runtime.clearScene();
        for (const auto* counts : {&earlier, &first, &failed, &later}) {
            require(counts->destroyed == 1 && counts->destructed == 1,
                    "Scene teardown calls onDestroy and frees each behavior once");
        }
    }
}

void retryAfterStartFailure() {
    StartupCounts first, failed, later;
    platformator::Runtime runtime(physicsOnly());
    auto* script = runtime.createGameObject()
                       ->addComponent<ScriptComponent>()
                       ->getComponent<ScriptComponent>();
    script->addBehavior(new StartupProbe(first));
    auto* failing = script->addBehavior(new StartupProbe(failed, StartupProbe::Failure::Start));
    script->addBehavior(new StartupProbe(later));
    try {
        runtime.simulateFrame(dt);
    } catch (const std::runtime_error& error) {
        require(std::string(error.what()) == "start failure", "Unexpected startup exception");
    }
    require(first.starts == 1 && failed.starts == 1 && later.starts == 0 && first.updates == 0,
            "A failed batch stops before dispatch");
    failing->failure = StartupProbe::Failure::None;
    runtime.simulateFrame(dt);
    require(first.starts == 1 && failed.starts == 2 && later.starts == 1,
            "Retry resumes at the throwing behavior without replaying successful starts");
    require(script->getPendingBehaviors().empty() && script->getBehaviors().size() == 3,
            "The recovered batch transfers all behaviors exactly once");
    for (const auto* counts : {&first, &failed, &later}) {
        require(counts->resolutions == 1 && counts->fixed == 1 && counts->updates == 1 &&
                    counts->late == 1,
                "Retry preserves resolved references and enables ordinary dispatch");
    }
}

struct ReferenceStartupProbe : test_support::Behavior {
    explicit ReferenceStartupProbe(int targetId) : target(targetId) {}

    void resolveReferences(platformator::ReferenceResolver& resolver) override {
        target.resolve(resolver);
    }

    void start() override {
        targetAtStart = target.get();
    }

    ObjectReference<GameObject> target;
    GameObject* targetAtStart = nullptr;
};

void startupResolvesBeforeStarting() {
    Counts existing;
    platformator::Runtime runtime;
    auto* target = runtime.createGameObject();
    auto* activeScript = runtime.createGameObject()
                             ->addComponent<ScriptComponent>()
                             ->getComponent<ScriptComponent>();
    activeScript->addBehavior(new Counter(existing));
    runtime.simulateFrame(dt);

    auto* first = runtime.createGameObject()
                      ->addComponent<ScriptComponent>()
                      ->getComponent<ScriptComponent>();
    ReferenceStartupProbe* secondProbe = nullptr;
    ReferenceStartupProbe* addedDuringStart = nullptr;
    first->addBehavior(new Action(Phase::Start, [&] {
        require(secondProbe->target.get() == target && secondProbe->targetAtStart == nullptr,
                "An earlier start can read a later script's reference before that script starts");
        addedDuringStart = activeScript->addBehavior(new ReferenceStartupProbe(target->getId()));
    }));
    auto* second = runtime.createGameObject()
                       ->addComponent<ScriptComponent>()
                       ->getComponent<ScriptComponent>();
    secondProbe = second->addBehavior(new ReferenceStartupProbe(target->getId()));

    runtime.simulateFrame(dt);
    require(secondProbe->targetAtStart == target,
            "The later script starts with its reference bound");
    require(
        addedDuringStart && addedDuringStart->targetAtStart == target,
        "An active script resolves and starts behaviors appended during start in the same step");
}

struct StartOrder : test_support::Behavior {
    StartOrder(std::vector<int>& trace, int id) : trace(trace), id(id) {}

    void start() override {
        trace.push_back(id);
    }

    std::vector<int>& trace;
    int id;
};

void idleStartupCancellations() {
    std::vector<int> trace;
    platformator::Runtime runtime;
    const auto queueScript = [&](int id) {
        auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
        owner->getComponent<ScriptComponent>()->addBehavior(new StartOrder(trace, id));
        return owner;
    };
    queueScript(1);
    auto* middle = queueScript(2);
    auto* last = queueScript(3);
    for (int i = 0; i < 100; ++i) {
        middle->setActive(false)->setActive(true);
    }
    last->setActive(false);
    runtime.simulateFrame(dt);
    require(trace == std::vector<int>{1, 2}, "Cancellation preserves the surviving startup order");
    last->setActive(true);
    runtime.simulateFrame(dt);
    require(trace == std::vector<int>{1, 2, 3}, "Reactivation starts only the cancelled script");
}

void scriptStartupQueue() {
    std::vector<int> trace;
    Counts deferred, interrupted;
    platformator::Runtime runtime;
    auto* first = runtime.createGameObject()
                      ->addComponent<ScriptComponent>()
                      ->getComponent<ScriptComponent>();
    auto* second = runtime.createGameObject()
                       ->addComponent<ScriptComponent>()
                       ->getComponent<ScriptComponent>();
    first->addBehavior(new StartOrder(trace, 1));
    second->addBehavior(new StartOrder(trace, 2));
    first->addBehavior(new StartOrder(trace, 3));
    runtime.simulateFrame(dt);
    require(trace == std::vector<int>{1, 3, 2},
            "Queued scripts start their pending behaviors together, once each");
    auto* deferredOwner = runtime.createGameObject()->addComponent<ScriptComponent>();
    first->addBehavior(new Action(Phase::Start, [&] { deferredOwner->setActive(false); }));
    deferredOwner->getComponent<ScriptComponent>()->addBehavior(new Counter(deferred));
    runtime.simulateFrame(dt);
    require(deferred.starts == 0 && deferred.updates == 0 &&
                deferredOwner->getComponent<ScriptComponent>()->getPendingBehaviors().size() == 1,
            "Deactivation during the batch must preserve unattempted pending behaviors");
    deferredOwner->setActive(true);
    runtime.simulateFrame(dt);
    require(deferred.starts == 1 && deferred.updates == 1,
            "Activation queues only remaining pending work");
    require(first->getPendingBehaviors().empty() && second->getPendingBehaviors().empty(),
            "Completed scripts leave no unattempted prefix behind");
    auto* interruptedOwner = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* interruptedScript = interruptedOwner->getComponent<ScriptComponent>();
    interruptedScript->addBehavior(
        new Action(Phase::Start, [&] { interruptedOwner->setActive(false); }));
    interruptedScript->addBehavior(new Counter(interrupted));
    runtime.simulateFrame(dt);
    require(interrupted.starts == 0 && interruptedScript->getBehaviors().size() == 1 &&
                interruptedScript->getPendingBehaviors().size() == 1,
            "Interrupted startup transfers only attempted entries and preserves the unprocessed "
            "suffix");
    interruptedOwner->setActive(true);
    runtime.simulateFrame(dt);
    require(interrupted.starts == 1 && interrupted.updates == 1 &&
                interruptedScript->getPendingBehaviors().empty(),
            "Activation starts the retained suffix once");
}

void reactivationDuringStartupRestoresUpdateLists() {
    Counts counts;
    platformator::Runtime runtime(physicsOnly());
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* script = owner->getComponent<ScriptComponent>();
    script->addBehavior(new Counter(counts));
    script->addBehavior(new Action(Phase::Start, [&] { owner->setActive(false); }));
    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(new Action(Phase::Start, [&] {
            require(!owner->getActive() && script->getPendingBehaviors().empty(),
                    "The script must finish starting and deactivate before reactivation");
            owner->setActive(true);
        }));

    runtime.simulateFrame(dt);
    require(owner->getActive() && counts.starts == 1 && counts.fixed == 0 &&
                counts.updates == 0 && counts.late == 0,
            "The script must resume dispatch only after reconciliation");

    runtime.simulateFrame(dt);
    require(counts.starts == 1 && counts.fixed == 1 && counts.updates == 1 && counts.late == 1,
            "Same-frame reactivation must restore all three update lists");
}

void additionsWithinActiveScripts() {
    Counts existing, ownStart, otherStart, earlierStart, ownFixed, otherFixed;
    platformator::Runtime runtime;
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* other = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* script = owner->getComponent<ScriptComponent>();
    auto* otherScript = other->getComponent<ScriptComponent>();
    script->addBehavior(new Action(Phase::Start, [&] {
        script->addBehavior(new Counter(ownStart));
        otherScript->addBehavior(new Counter(otherStart));
    }));
    otherScript->addBehavior(new Counter(existing));
    otherScript->addBehavior(
        new Action(Phase::Start, [&] { script->addBehavior(new Counter(earlierStart)); }));
    runtime.simulateFrame(dt);
    require(existing.starts == 1 && existing.updates == 1 && ownStart.starts == 1 &&
                ownStart.updates == 1 && otherStart.starts == 1 && otherStart.updates == 1 &&
                earlierStart.starts == 1 && earlierStart.updates == 1,
            "Startup drains additions to current, later queued, and already processed scripts");
    require(
        script->getPendingBehaviors().empty() && otherScript->getPendingBehaviors().empty(),
        "Requeued already-processed scripts drain their new pending work in the same startup pass");
    runtime.simulateFrame(dt);
    require(ownStart.starts == 1 && ownStart.updates == 2 && otherStart.starts == 1 &&
                otherStart.updates == 2 && earlierStart.starts == 1 && earlierStart.updates == 2,
            "Behaviors added during startup initialize once before ordinary dispatch");
    script->addBehavior(new Action(Phase::Fixed, [&] {
        script->addBehavior(new Counter(ownFixed));
        otherScript->addBehavior(new Counter(otherFixed));
    }));
    runtime.simulateFrame(dt);
    require(ownFixed.starts == 0 && ownFixed.fixed == 0 && ownFixed.updates == 0 &&
                ownFixed.late == 0 && otherFixed.starts == 0 && otherFixed.fixed == 0 &&
                otherFixed.updates == 0 && otherFixed.late == 0,
            "Pending additions cannot receive later-phase callbacks before startup");
    runtime.simulateFrame(dt);
    require(ownFixed.starts == 1 && ownFixed.fixed == 1 && ownFixed.updates == 1 &&
                ownFixed.late == 1 && otherFixed.starts == 1 && otherFixed.updates == 1,
            "Promoted behaviors initialize once before ordinary callbacks");
}

void replaceDuring(Phase phase) {
    Counts oldCounts, replacementCounts, survivorCounts;
    platformator::Runtime runtime;
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* old = owner->getComponent<ScriptComponent>();
    ObjectReference<ScriptComponent> retired(old);
    bool replaced = false;
    old->addBehavior(new Action(phase, [&] {
        owner->addComponent<ScriptComponent>();
        auto* replacement = owner->getComponent<ScriptComponent>();
        require(replacement != old && !retired,
                "Replacement slot and reference retirement must be immediate");
        replacement->addBehavior(new Counter(replacementCounts));
        require(old->getGameObject() == owner,
                "Executing replaced script allocation must remain readable");
        replaced = true;
    }));
    old->addBehavior(new Counter(oldCounts));
    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(new Counter(survivorCounts));
    GameObject* other = nullptr;
    if (phase == Phase::Enter || phase == Phase::Exit) {
        owner->addComponent<BoxCollider>(20, 20);
        other = runtime.createGameObject()->addComponent<BoxCollider>(20, 20);
    }
    runtime.simulateFrame(dt);
    if (phase == Phase::Exit) {
        other->setPosition({1000.f, 0});
        runtime.simulateFrame(dt);
    }
    require(replaced && oldCounts.destroyed == 1 && replacementCounts.starts == 0,
            "Self replacement must retire once and defer new starts");
    if (phase == Phase::Start) {
        require(oldCounts.starts == 0, "Replacement must cancel remaining starts");
    }
    if (phase == Phase::Update || phase == Phase::Enter) {
        require(oldCounts.updates == 0 && oldCounts.late == 0,
                "Remaining behaviors/phases must skip replaced script");
    }
    const auto previous = survivorCounts.updates;
    runtime.simulateFrame(dt);
    require(replacementCounts.starts == 1 && replacementCounts.updates == 1 &&
                survivorCounts.updates == previous + 1,
            "Replacement starts once and dense-list removal cannot skip survivors");
}

void removeAndToggle() {
    Counts counts;
    platformator::Runtime runtime;
    auto* owner = runtime.createGameObject()->addComponent<ScriptComponent>();
    owner->getComponent<ScriptComponent>()->addBehavior(new Action(Phase::Fixed, [&] {
        require(owner->removeComponent(SCRIPT) && !owner->getComponent<ScriptComponent>(),
                "Removal detaches the slot immediately");
    }));
    owner->getComponent<ScriptComponent>()->addBehavior(new Counter(counts));
    runtime.simulateFrame(dt);
    require(counts.fixed == 0 && counts.updates == 0 && counts.destroyed == 1,
            "Self removal suppresses remaining dispatch");
    owner->setActive(false)->addComponent<ScriptComponent>();
    owner->getComponent<ScriptComponent>()->addBehavior(new Counter(counts));
    runtime.simulateFrame(dt);
    require(counts.starts == 1, "Inactive scripts cannot start");
    owner->setActive(true);
    runtime.simulateFrame(dt);
    require(counts.starts == 2 && counts.updates == 1,
            "Activation starts before ordinary dispatch");
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (int i = 0; i < 10; ++i) {
            owner->setActive(false)->setActive(true);
        }
    });
    require(counts.updates == 1, "Re-enable cannot rejoin the running dispatch");
    runtime.simulateFrame(dt);
    require(counts.starts == 2 && counts.updates == 2,
            "Coalesced toggles preserve membership and start once");
}

void growAndDestroy() {
    Counts additions, victimCounts, survivorCounts;
    platformator::Runtime runtime;
    auto* driver = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* victim = runtime.createGameObject()->addComponent<ScriptComponent>();
    auto* survivor = runtime.createGameObject()->addComponent<ScriptComponent>();
    driver->getComponent<ScriptComponent>()->addBehavior(new Action(Phase::Update, [&] {
        victim->destroy();
        victim->destroy();
        for (int i = 0; i < 100; ++i) {
            runtime.createGameObject()
                ->addComponent<ScriptComponent>()
                ->getComponent<ScriptComponent>()
                ->addBehavior(new Counter(additions));
        }
    }));
    victim->getComponent<ScriptComponent>()->addBehavior(new Counter(victimCounts));
    survivor->getComponent<ScriptComponent>()->addBehavior(new Counter(survivorCounts));
    runtime.simulateFrame(dt);
    require(victimCounts.updates == 0 && victimCounts.destroyed == 1 &&
                survivorCounts.updates == 1 && additions.updates == 0,
            "Destroy/growth must preserve exactly-once survivor dispatch");
    runtime.simulateFrame(dt);
    require(additions.starts == 100 && additions.updates == 100 && survivorCounts.updates == 2,
            "Additions join next step");
}

void animationMutation() {
    AnimationClip first({AnimationFrame({}, 0.005f)}, false);
    AnimationClip second({AnimationFrame({}, 0.005f)}, false);
    int callbacks = 0, appended = 0;
    platformator::Runtime runtime;
    auto* owner = runtime.createGameObject()->addComponent<Animator>();
    auto* animator = owner->getComponent<Animator>();
    animator->addOnClipEndCallback([&] {
        ++callbacks;
        for (int i = 0; i < 100; ++i) {
            animator->addOnClipEndCallback([&] { ++appended; });
        }
        animator->play(second);
    });
    animator->addOnClipEndCallback([&] {
        ++callbacks;
        owner->removeComponent(ANIMATOR);
    });
    animator->addOnClipEndCallback(
        [&] { throw std::runtime_error("Callback after retirement must be suppressed"); });
    animator->play(first);
    runtime.simulateFrame(dt);
    require(callbacks == 2 && appended == 0 && !owner->getComponent<Animator>(),
            "Animation callbacks need stable storage and retirement gates");
}

void animationCatchUpIsBounded() {
    AnimationClip clip({AnimationFrame({}, 0.1f)}, true);
    platformator::Runtime runtime;
    auto* animator = runtime.createGameObject()->addComponent<Animator>()->getComponent<Animator>();
    int callbacks = 0;
    animator->addOnClipEndCallback([&] { ++callbacks; });
    animator->play(clip);
    animator->setPlaybackSpeed(std::numeric_limits<float>::max());

    runtime.simulateFrame(0.125);
    require(callbacks == 1024, "Animation catch-up must cap callbacks per update");

    animator->stop();
    animator->setPlaybackSpeed(1.0f);
    animator->play(clip);
    runtime.simulateFrame(0.125);
    require(callbacks == 1025, "Restarting must clear the catch-up backlog");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        for (auto phase :
             {Phase::Start, Phase::Fixed, Phase::Update, Phase::Late, Phase::Enter, Phase::Exit}) {
            replaceDuring(phase);
        }
        removeAndToggle();
        growAndDestroy();
        startupFailures();
        retryAfterStartFailure();
        startupResolvesBeforeStarting();
        scriptStartupQueue();
        idleStartupCancellations();
        reactivationDuringStartupRestoresUpdateLists();
        additionsWithinActiveScripts();
        animationMutation();
        animationCatchUpIsBounded();
        std::cout << "[PASS] callback mutation contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
