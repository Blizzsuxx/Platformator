#include "platformator/scriptcomponent.h"

#include <cassert>
#include <stdexcept>

#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "platformator/runtime.h"

ScriptComponent::ScriptComponent() : Component(ComponentType::SCRIPT) {}

ScriptComponent::ScriptComponent(GameObject* gameObject)
    : Component(gameObject, ComponentType::SCRIPT) {}

ScriptComponent::~ScriptComponent() {
    for (auto* behavior : behaviors) {
        delete behavior;
    }
    for (auto* behavior : pendingBehaviors) {
        delete behavior;
    }
}

Component* ScriptComponent::clone() const {
    auto cloned = std::make_unique<ScriptComponent>();
    const auto attachClone = [&](const Behavior* behavior) {
        std::unique_ptr<Behavior> copy(behavior->clone());
        cloned->addBehavior(copy.get());
        copy.release();
    };
    for (const auto* behavior : behaviors) {
        attachClone(behavior);
    }
    for (const auto* behavior : pendingBehaviors) {
        attachClone(behavior);
    }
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

void ScriptComponent::resolvePendingReferences(platformator::ReferenceResolver& resolver,
                                               bool starting) {
    // Scene builds and template clones resolve inactive scripts too. Startup can be
    // interrupted by a callback and resumes at the first unresolved behavior.
    while (hasUnresolvedPendingBehaviors() && (!starting || canDispatch())) {
        pendingBehaviors[resolvedPendingCount]->resolveReferences(resolver);
        ++resolvedPendingCount;
    }
}

void ScriptComponent::startPendingBehaviors() {
    // Keep the batch pending on failure, but never repeat a successful start on retry.
    while (startedPendingCount < resolvedPendingCount && canDispatch()) {
        pendingBehaviors[startedPendingCount]->start();
        ++startedPendingCount;
    }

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

    for (auto* behavior : behaviors) {
        behavior->setGameObject(gameObject);
    }
    for (auto* behavior : pendingBehaviors) {
        behavior->setGameObject(gameObject);
    }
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
