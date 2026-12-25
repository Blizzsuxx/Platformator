#include "platformator/scriptcomponent.h"

#include <cassert>
#include <stdexcept>
#include <utility>

#include "core/callbackerror.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "platformator/runtime.h"

ScriptComponent::ScriptComponent() : Component(ComponentType::SCRIPT) {}

ScriptComponent::ScriptComponent(GameObject* gameObject)
    : Component(gameObject, ComponentType::SCRIPT) {}

template <typename Fn>
void ScriptComponent::forEachOwnedBehavior(Fn&& invoke) const {
    for (auto* behavior : behaviors) {
        invoke(behavior);
    }
    for (auto* behavior : pendingBehaviors) {
        invoke(behavior);
    }
}

ScriptComponent::~ScriptComponent() {
    // Destructors may query the script while its behaviors are being released.
    auto ownedBehaviors = std::exchange(behaviors, {});
    auto ownedPending = std::exchange(pendingBehaviors, {});
    for (Behavior* behavior : ownedBehaviors) {
        delete behavior;
    }
    for (Behavior* behavior : ownedPending) {
        delete behavior;
    }
}

Component* ScriptComponent::clone() const {
    auto cloned = std::make_unique<ScriptComponent>();
    forEachOwnedBehavior([&](const Behavior* behavior) {
        std::unique_ptr<Behavior> copy(behavior->clone());
        cloned->addBehavior(copy.get());
        copy.release();
    });
    return cloned.release();
}

const std::vector<Behavior*>& ScriptComponent::getBehaviors() const {
    return behaviors;
}

Behavior* ScriptComponent::addBehavior(Behavior* behavior) {
    auto* runtime = platformator::Runtime::tryGetCurrent();
    if (runtime && getLifecycle() != ObjectLifecycle::Staged) {
        platformator_detail::RuntimeAccess::gameManager().assertCanMutate();
    }
    if (!behavior || isRetired()) {
        throw std::invalid_argument("Cannot attach behavior to retired script, or attach null");
    }
    if (behavior->scriptComponent) {
        throw std::invalid_argument("Behavior already has an owner");
    }
    pendingBehaviors.push_back(behavior);
    if (getIsCallbackEligible()) {
        platformator_detail::RuntimeAccess::gameManager().queueScriptStart(this);
    }
    behavior->scriptComponent = this;
    behavior->setGameObject(getGameObject());
    return behavior;
}

void ScriptComponent::resolveNextBehavior(platformator::ReferenceResolver& resolver) {
    pendingBehaviors[resolvedPendingCount]->resolveReferences(resolver);
    ++resolvedPendingCount;
}

void ScriptComponent::resolveBuildReferences(platformator::ReferenceResolver& resolver) {
    // Scene builds and template clones include inactive scripts.
    while (resolvedPendingCount < pendingBehaviors.size()) {
        resolveNextBehavior(resolver);
    }
}

void ScriptComponent::resolveStartupReferences(platformator::ReferenceResolver& resolver) {
    // A callback can interrupt startup. Resume at the first unresolved behavior.
    while (resolvedPendingCount < pendingBehaviors.size() && canDispatch()) {
        resolveNextBehavior(resolver);
    }
}

void ScriptComponent::startPendingBehaviors(platformator::ReferenceResolver& resolver) {
    while (!pendingBehaviors.empty() && canDispatch()) {
        // A previous start callback may have appended more behaviors to this script.
        resolveStartupReferences(resolver);
        // On failure, resume at the throwing behavior without replaying successful starts.
        while (startedPendingCount < resolvedPendingCount && canDispatch()) {
            pendingBehaviors[startedPendingCount]->start();
            ++startedPendingCount;
        }
        publishStartedBehaviors();
    }
}

void ScriptComponent::publishStartedBehaviors() {
    for (size_t i = 0; i < startedPendingCount; ++i) {
        auto* behavior = pendingBehaviors[i];
        const uint8_t mask = behavior->getUpdateMask();
        behavior->detectedUpdateMask = mask;
        activeUpdateMask |= mask;
    }
    const auto firstUnstarted = pendingBehaviors.begin() + startedPendingCount;
    behaviors.insert(behaviors.end(), pendingBehaviors.begin(), firstUnstarted);
    pendingBehaviors.erase(pendingBehaviors.begin(), firstUnstarted);
    resolvedPendingCount -= startedPendingCount;
    startedPendingCount = 0;
}

template <typename Fn>
void ScriptComponent::forEachDispatchableBehavior(Fn&& invoke) {
    // Update lists stay fixed during a step. Check eligibility before the first callback
    // and after each one, since a callback can retire this script or disable its owner.
    const size_t count = behaviors.size();
    for (size_t i = 0; i < count && canDispatch(); ++i) {
        invoke(*behaviors[i]);
    }
}

template <typename PhaseFn>
void ScriptComponent::dispatchBehaviorPhase(uint8_t phaseMask, PhaseFn&& invoke) {
    forEachDispatchableBehavior([&](Behavior& behavior) {
        if ((behavior.detectedUpdateMask & phaseMask) != 0) {
            invoke(behavior);
        }
    });
}

void ScriptComponent::update(double timeDelta) {
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_FRAME, [timeDelta](Behavior& b) { b.update(timeDelta); });
}

void ScriptComponent::fixedUpdate(double timeDelta) {
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_FIXED,
                          [timeDelta](Behavior& b) { b.fixedUpdate(timeDelta); });
}

void ScriptComponent::lateUpdate(double timeDelta) {
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_LATE,
                          [timeDelta](Behavior& b) { b.lateUpdate(timeDelta); });
}

void ScriptComponent::setGameObject(GameObject* gameObject) {
    Component::setGameObject(gameObject);
    forEachOwnedBehavior([&](Behavior* behavior) { behavior->setGameObject(gameObject); });
}

void ScriptComponent::dispatchDestroy(std::exception_ptr& error) {
    if (destructionDelivered) {
        return;
    }
    destructionDelivered = true;
    forEachOwnedBehavior([&](Behavior* behavior) {
        platformator_detail::captureFirstException(error, [&] { behavior->onDestroy(); });
    });
}

void ScriptComponent::dispatchCollisionEnter(const Collision* collision, Collider* other,
                                             double timeDelta) {
    forEachDispatchableBehavior(
        [&](Behavior& b) { b.onCollisionEnter(collision, other, timeDelta); });
}

void ScriptComponent::dispatchCollisionExit(Collider* other, double timeDelta) {
    forEachDispatchableBehavior([&](Behavior& b) { b.onCollisionExit(other, timeDelta); });
}

bool ScriptComponent::canDispatch() const {
    if (!getIsCallbackEligible()) {
        return false;
    }
    assert(!isRetired() && getGameObject() != nullptr && getGameObject()->getActive() &&
           !getGameObject()->isRetired() &&
           getGameObject()->getComponent<ScriptComponent>() == this);
    return true;
}
