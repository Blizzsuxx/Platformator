#include "platformator/scriptcomponent.h"

#include "platformator/collider.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "core/vectorcapacity.h"
#include "platformator/runtime.h"
#include <cassert>
#include <cstdio>

ScriptComponent::ScriptComponent() : Component(ComponentType::SCRIPT)
{
}

ScriptComponent::ScriptComponent(GameObject *gameObject)
    : Component(gameObject, ComponentType::SCRIPT)
{
}

ScriptComponent::~ScriptComponent()
{
    for (auto *behavior : behaviors)
        delete behavior;
    for (auto *behavior : pendingBehaviors)
        delete behavior;
}

Component *ScriptComponent::clone() const
{
    auto cloned = std::make_unique<ScriptComponent>();
    const auto attachClone = [&](const Behavior *behavior) {
        std::unique_ptr<Behavior> copy(behavior->clone());
        cloned->addBehavior(copy.get());
        copy.release();
    };
    for (const auto *behavior : behaviors)
        attachClone(behavior);
    for (const auto *behavior : pendingBehaviors)
        attachClone(behavior);
    return cloned.release();
}

const std::vector<Behavior *> &ScriptComponent::getBehaviors() const
{
    return behaviors;
}

Behavior *ScriptComponent::addBehavior(Behavior *behavior)
{
    auto *runtime = platformator::Runtime::tryGetCurrent();
    if (runtime && getLifecycle() != ObjectLifecycle::Staged)
        platformator_detail::RuntimeAccess::gameManager().assertCanMutate();
    if (!behavior || isRetired())
        throw std::invalid_argument("Cannot attach behavior to retired script, or attach null");
    if (behavior->scriptComponent)
        throw std::invalid_argument("Behavior already has an owner");
    pendingBehaviors.push_back(behavior);
    try
    {
        if (isRegisteredWithSystems() && getIsCallbackEligible())
            platformator_detail::RuntimeAccess::gameManager().queueScriptStart(this);
    }
    catch (...)
    {
        pendingBehaviors.pop_back();
        throw;
    }
    behavior->scriptComponent = this;
    behavior->setGameObject(getGameObject());
    return behavior;
}

void ScriptComponent::startPendingBehaviors(platformator::ReferenceResolver &resolver)
{
    size_t processed = 0;
    const auto promoteProcessed = [&] {
        for (size_t i = 0; i < processed; ++i)
        {
            auto *behavior = pendingBehaviors[i];
            const uint8_t mask = behavior->getUpdateMask();
            behavior->detectedUpdateMask = mask;
            activeUpdateMask |= mask;
        }
        behaviors.insert(behaviors.end(), pendingBehaviors.begin(), pendingBehaviors.begin() + processed);
        pendingBehaviors.erase(pendingBehaviors.begin(), pendingBehaviors.begin() + processed);
        resolvedPendingCount = resolvedPendingCount > processed ? resolvedPendingCount - processed : 0;
    };
    const auto reportFailure = [&](const Behavior &behavior, const char *message) noexcept {
        try
        {
            std::fprintf(stderr, "Behavior '%s' on '%s' initialization failed: %s\n", behavior.getTypeName().c_str(),
                         getGameObject()->getName().c_str(), message);
        }
        catch (...)
        {
            std::fprintf(stderr, "Behavior initialization failed: %s\n", message);
        }
    };
    try
    {
        for (; canDispatch() && processed < pendingBehaviors.size(); ++processed)
        {
            // Callbacks may append more pending behaviors. Reserve each promotion before its callbacks run.
            platformator_detail::reserveForAppend(behaviors, processed + 1);
            auto *behavior = pendingBehaviors[processed];
            try
            {
                if (processed >= resolvedPendingCount)
                    behavior->resolveReferences(resolver);
                behavior->start();
            }
            catch (const std::exception &error)
            {
                reportFailure(*behavior, error.what());
            }
            catch (...)
            {
                reportFailure(*behavior, "unknown exception");
            }
        }
    }
    catch (...)
    {
        promoteProcessed();
        throw;
    }
    promoteProcessed();
}

template <typename PhaseFn> void ScriptComponent::dispatchBehaviorPhase(uint8_t phaseMask, PhaseFn &&invoke)
{
    // Dispatch only the behaviors present at the start of this phase.
    const size_t count = behaviors.size();
    for (size_t i = 0; i < count && canDispatch(); ++i)
    {
        if ((behaviors[i]->detectedUpdateMask & phaseMask) != 0)
            invoke(*behaviors[i]);
    }
}

void ScriptComponent::update(double timeDelta)
{
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_FRAME, [timeDelta](Behavior &b) { b.update(timeDelta); });
}

void ScriptComponent::fixedUpdate(double timeDelta)
{
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_FIXED, [timeDelta](Behavior &b) { b.fixedUpdate(timeDelta); });
}

void ScriptComponent::lateUpdate(double timeDelta)
{
    dispatchBehaviorPhase(BEHAVIOR_UPDATE_LATE, [timeDelta](Behavior &b) { b.lateUpdate(timeDelta); });
}

void ScriptComponent::setGameObject(GameObject *gameObject)
{
    Component::setGameObject(gameObject);

    for (auto *behavior : behaviors)
        behavior->setGameObject(gameObject);
    for (auto *behavior : pendingBehaviors)
        behavior->setGameObject(gameObject);
}

void ScriptComponent::dispatchCollisionEnter(const Collision *collision, Collider *other, double timeDelta)
{
    const size_t count = behaviors.size();
    for (size_t i = 0; i < count && canDispatch(); ++i)
        behaviors[i]->onCollisionEnter(collision, other, timeDelta);
}

void ScriptComponent::dispatchCollisionExit(Collider *other, double timeDelta)
{
    const size_t count = behaviors.size();
    for (size_t i = 0; i < count && canDispatch(); ++i)
        behaviors[i]->onCollisionExit(other, timeDelta);
}

size_t ScriptComponent::getGameManagerIndex() const
{
    return isRegisteredWithSystems() ? 0 : SIZE_MAX;
}

bool ScriptComponent::canDispatch() const
{
    if (!getIsCallbackEligible())
    {
        return false;
    }
    assert(!isRetired() && getGameObject() != nullptr && getGameObject()->getActive() &&
           !getGameObject()->isRetired() && getGameObject()->getComponent<ScriptComponent>() == this);
    return true;
}
