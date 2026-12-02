#include "core/gamemanager.h"

#include <cassert>
#include <exception>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/membership.h"
#include "core/vectorcapacity.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

// ============================================================================
// Transform Synchronization
// ============================================================================

void GameManager::applyLocalPosition(GameObject *object, const Eigen::Vector2f &localPosition)
{
    // Queue transform work before publishing localPosition so an allocation failure leaves state untouched.
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, true);
    object->position = localPosition;
    object->refreshImmediatePositions();
}

void GameManager::queueTransform(GameObject *object, bool refreshImmediate)
{
    if (refreshImmediate)
    {
        object->refreshImmediatePositions();
    }
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, true);
}

void GameManager::reserveTransformWork(const GameObject &object)
{
    if (object.transformQueueIndex == SIZE_MAX)
        platformator_detail::reserveForAppend(dirtyTransforms, 1);
}

void GameManager::cancelTransform(GameObject *object)
{
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, false);
}

void GameManager::synchronizeSubtree(GameObject *object)
{
    const auto synchronizeNode = [this](GameObject *node) {
        const auto previous = node->worldPosition;
        node->worldPosition = node->parent ? (node->parent->worldPosition + node->position).eval() : node->position;
        node->immediateWorldPosition = node->worldPosition;
        if (previous != node->worldPosition)
        {
            publishRenderGeometryChange(node);
            if (auto *body = node->getComponent<Rigidbody>())
            {
                body->wakeUp();
            }
            node->updateCollider();
        }
        PLATFORMATOR_WORK_ADD(transformVisits, 1);
    };

    synchronizeNode(object);
    if (object->children.empty())
    {
        return;
    }

    std::vector<GameObject *> stack;
    stack.reserve(object->children.size());
    for (auto it = object->children.rbegin(); it != object->children.rend(); ++it)
    {
        stack.push_back(*it);
    }
    while (!stack.empty())
    {
        GameObject *node = stack.back();
        stack.pop_back();
        synchronizeNode(node);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            stack.push_back(*it);
        }
    }
}

void GameManager::publishRenderGeometryChange(GameObject *object)
{
    if (object == nullptr || !object->getIsRegisteredInGameManager())
    {
        return;
    }
    if (auto *sprite = object->getComponent<Sprite>())
    {
        window->notifySpriteGeometryChanged(sprite);
    }
}

void GameManager::synchronizeTransforms()
{
    if (dirtyTransforms.empty())
    {
        return;
    }

    const uint64_t cleanStamp = ++transformStamp;
    auto hasDirtyAncestor = [cleanStamp](GameObject *object) -> bool {
        GameObject *ancestor = object->parent;
        while (ancestor != nullptr)
        {
            if (ancestor->transformQueueIndex != SIZE_MAX)
            {
                return true;
            }
            if (ancestor->transformStamp == cleanStamp)
            {
                return false;
            }
            ancestor = ancestor->parent;
        }
        for (ancestor = object->parent; ancestor != nullptr && ancestor->transformStamp != cleanStamp;
             ancestor = ancestor->parent)
        {
            ancestor->transformStamp = cleanStamp;
        }
        return false;
    };

    // Keep transformQueueIndex intact during filtering so ancestor checks see every dirty node.
    // Top-most dirty roots have strictly disjoint subtrees, so every affected node is visited once.
    for (auto *object : dirtyTransforms)
    {
        if (!hasDirtyAncestor(object))
        {
            synchronizeSubtree(object);
        }
    }
    for (auto *object : dirtyTransforms)
    {
        object->transformQueueIndex = SIZE_MAX;
    }
    dirtyTransforms.clear();
}

// ============================================================================
// Mutation Reconciliation, Retirement & Scene Transitions
// ============================================================================

void GameManager::reserveActivationWork(GameObject &object)
{
    size_t added = 0;
    for (const auto *component : object.components)
        added += component && !component->reconcileQueued;
    platformator_detail::reserveForAppend(reconciliations, added);
    if (physicsManager)
        physicsManager->reserveBodyParticipationChange(object.getComponent<Rigidbody>());
}

void GameManager::queueReconciliation(Component *component)
{
    component->callbackEligible = false;
    // Notify PhysicsManager immediately so bodies retired or deactivated during
    // StepHook/FixedUpdate are ejected by reconcileChangedBodies() before stepDynamics().
    if (component->getType() == RIGID_BODY && static_cast<Rigidbody *>(component)->getIsRegisteredInPhysicsManager())
    {
        physicsManager->queueBodyParticipationChange(static_cast<Rigidbody *>(component));
    }
    if (component->reconcileQueued)
    {
        return;
    }
    reconciliations.push_back(component);
    component->reconcileQueued = true;
    if (component->getType() == ComponentType::SCRIPT)
    {
        cancelScriptStart(static_cast<ScriptComponent *>(component));
    }
}

void GameManager::reserveComponentRetirement(GameObject &object, Component *component)
{
    platformator_detail::reserveForAppend(retiredComponents, 1);
    if (!component->reconcileQueued)
    {
        platformator_detail::reserveForAppend(reconciliations, 1);
    }
    if (physicsManager && component->getType() == ComponentType::RIGID_BODY)
    {
        physicsManager->reserveAttachmentWork(static_cast<Rigidbody *>(component), object.getComponent<Collider>());
    }
}

void GameManager::retireComponent(Component *component)
{
    assert(!component->isRetired());
    registry.retire(*component);
    idToObjectMap.erase(component->getId());
    retiredComponents.push_back(component);
    queueReconciliation(component);
}

void GameManager::flushIfIdle()
{
    if (isIdle())
    {
        commitLocalMutations();
    }
}

void GameManager::runDestructionCallbacks(ScriptComponent *script, std::exception_ptr &error)
{
    if (script->destructionDelivered)
    {
        return;
    }
    script->destructionDelivered = true;
    script->lifecycle = ObjectLifecycle::DestroyCallbacks;
    PhaseGuard callbackPhase(*this, Phase::DestructionCallbacks);
    cancelScriptStart(script);
    const auto destroy = [&](Behavior *behavior) {
        try
        {
            behavior->onDestroy();
        }
        catch (...)
        {
            if (!error)
            {
                error = std::current_exception();
            }
        }
    };
    for (auto *behavior : script->behaviors)
    {
        destroy(behavior);
    }
    for (auto *behavior : script->pendingBehaviors)
    {
        destroy(behavior);
    }
}

void GameManager::reconcilePending(std::exception_ptr &error)
{
    do
    {
        while (!reconciliationDrain.empty() || !reconciliations.empty())
        {
            if (reconciliationDrain.empty())
                reconciliationDrain.swap(reconciliations);
            auto current = reconciliationDrain.begin();
            try
            {
                for (; current != reconciliationDrain.end(); ++current)
                {
                    auto *component = *current;
                    PLATFORMATOR_WORK_ADD(reconciliations, 1);
                    const auto *owner = component->getGameObject();
                    const bool desired = !component->isRetired() && owner->getActive() && !owner->isRetired();
                    if (desired != component->systemsRegistered)
                    {
                        setComponentSystemsRegistration(component, desired);
                        component->systemsRegistered = desired;
                    }
                    else if (desired && component->getType() == ComponentType::SCRIPT)
                    {
                        queueScriptStart(static_cast<ScriptComponent *>(component));
                    }
                    component->callbackEligible = desired;
                    component->reconcileQueued = false;
                }
            }
            catch (...)
            {
                // Keep this entry and the remaining batch queued ahead of newly requested work.
                reconciliationDrain.erase(reconciliationDrain.begin(), current);
                throw;
            }
            reconciliationDrain.clear();
        }

        if (!dirtyTransforms.empty())
        {
            synchronizeTransforms();
        }

        // Old support recipients remain allocated until this grid/support flush and notification drain.
        physicsManager->flushPendingColliderOperations();
        if (!physicsManager->getPendingPhysicsEvents().empty())
        {
            try
            {
                PhaseGuard exitPhase(*this, Phase::CollisionDispatch);
                physicsManager->handlePendingPhysicsEvents(0.0);
            }
            catch (...)
            {
                if (!error)
                {
                    error = std::current_exception();
                }
            }
        }
    } while (!reconciliations.empty() || !dirtyTransforms.empty() || physicsManager->hasPendingColliderOperations());
}

bool GameManager::hasRetiredScripts(const std::vector<GameObject *> *extraObjects) const
{
    for (auto *component : retiredComponents)
    {
        if (component->getType() == ComponentType::SCRIPT)
        {
            return true;
        }
    }
    for (auto *object : gameObjectsToDelete)
    {
        if (object->components[ComponentType::SCRIPT] != nullptr)
        {
            return true;
        }
    }
    if (extraObjects != nullptr)
    {
        for (auto *object : *extraObjects)
        {
            if (object->components[ComponentType::SCRIPT] != nullptr)
            {
                return true;
            }
        }
    }
    return false;
}

void GameManager::deliverRetirementDestructionCallbacks(std::exception_ptr &error,
                                                        const std::vector<GameObject *> *extraObjects)
{
    const auto enterDestroyCallbacks = [](GameObject *object) {
        object->lifecycle = ObjectLifecycle::DestroyCallbacks;
        for (auto *component : object->components)
        {
            if (component)
            {
                component->lifecycle = ObjectLifecycle::DestroyCallbacks;
            }
        }
    };

    // Move the whole batch into the callback phase before invoking any script.
    for (auto *component : retiredComponents)
    {
        component->lifecycle = ObjectLifecycle::DestroyCallbacks;
    }
    for (auto *object : gameObjectsToDelete)
    {
        enterDestroyCallbacks(object);
    }
    if (extraObjects != nullptr)
    {
        for (auto *object : *extraObjects)
        {
            enterDestroyCallbacks(object);
        }
    }

    for (auto *component : retiredComponents)
    {
        if (component->getType() == ComponentType::SCRIPT)
        {
            runDestructionCallbacks(static_cast<ScriptComponent *>(component), error);
        }
    }
    for (auto *object : gameObjectsToDelete)
    {
        if (auto *script = object->getComponent<ScriptComponent>())
        {
            runDestructionCallbacks(script, error);
        }
    }
    if (extraObjects != nullptr)
    {
        for (auto *object : *extraObjects)
        {
            if (auto *script = object->getComponent<ScriptComponent>())
            {
                runDestructionCallbacks(script, error);
            }
        }
    }
}

void GameManager::deleteRetiredEntities(const std::vector<GameObject *> *extraObjects)
{
    for (auto *component : retiredComponents)
    {
        if (physicsManager && component->getType() == ComponentType::RIGID_BODY)
        {
            physicsManager->detachRetiredBody(static_cast<Rigidbody *>(component));
        }
        registry.erase(*component);
        delete component;
    }
    retiredComponents.clear();

    const auto deleteObject = [this](GameObject *object) {
        for (auto *component : object->components)
        {
            if (component)
            {
                if (physicsManager && component->getType() == ComponentType::RIGID_BODY)
                {
                    physicsManager->detachRetiredBody(static_cast<Rigidbody *>(component));
                }
                registry.erase(*component);
            }
        }
        registry.erase(*object);
        delete object;
    };

    for (auto *object : gameObjectsToDelete)
    {
        deleteObject(object);
    }
    gameObjectsToDelete.clear();

    if (extraObjects != nullptr)
    {
        for (auto *object : *extraObjects)
        {
            deleteObject(object);
        }
    }
}

void GameManager::drainRetirements(std::exception_ptr &error, const std::vector<GameObject *> *extraObjects)
{
    if (retiredComponents.empty() && gameObjectsToDelete.empty() && (extraObjects == nullptr || extraObjects->empty()))
    {
        return;
    }

    PLATFORMATOR_BENCH_SCOPE(Retirement);
    if (hasRetiredScripts(extraObjects))
    {
        deliverRetirementDestructionCallbacks(error, extraObjects);
    }
    // All callbacks finish before any batch allocation is freed.
    deleteRetiredEntities(extraObjects);
}

void GameManager::commitLocalMutations()
{
    PhaseGuard commitPhase(*this, Phase::MutationCommit);
    std::exception_ptr error;
    reconcilePending(error);
    drainRetirements(error);
    if (error)
    {
        std::rethrow_exception(error);
    }
}

void GameManager::commitMutations()
{
    if (!pendingSceneRequest)
    {
        commitLocalMutations();
    }
    if (pendingSceneRequest)
    {
        auto selected = std::move(*pendingSceneRequest);
        pendingSceneRequest.reset();
        commitSceneTransition(std::move(selected));
    }
}

