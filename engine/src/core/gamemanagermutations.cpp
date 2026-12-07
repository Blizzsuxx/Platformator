#include "core/gamemanager.h"

#include <algorithm>
#include <cassert>
#include <exception>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/membership.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

// ============================================================================
// Transform Synchronization
// ============================================================================

void GameManager::queueTransform(GameObject *object)
{
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, true);
}

void GameManager::cancelTransform(GameObject *object)
{
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, false);
}

void GameManager::synchronizeNode(GameObject *node)
{
    const Eigen::Vector2f nextPosition =
        node->parent ? (node->parent->worldPosition + node->position).eval() : node->position;
    if (node->worldPosition != nextPosition)
    {
        node->updateCollider();
        if (auto *body = node->getComponent<Rigidbody>())
        {
            body->wakeUp();
        }
        invalidateSpriteVisibility(*node);
        node->worldPosition = nextPosition;
    }
    node->immediateWorldPosition = nextPosition;
    PLATFORMATOR_WORK_ADD(transformVisits, 1);
}

void GameManager::synchronizeSubtree(GameObject *object)
{
    synchronizeNode(object);
    if (object->children.empty())
    {
        return;
    }

    transformStack.clear();
    for (auto it = object->children.rbegin(); it != object->children.rend(); ++it)
    {
        transformStack.push_back(*it);
    }
    while (!transformStack.empty())
    {
        GameObject *node = transformStack.back();
        transformStack.pop_back();
        synchronizeNode(node);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it)
        {
            transformStack.push_back(*it);
        }
    }
}

void GameManager::invalidateSpriteVisibility(const GameObject &object) noexcept
{
    if (window->isSpriteVisibilityDirty())
        return;

    const auto *sprite = object.getComponent<Sprite>();
    if (sprite && sprite->getIsRegisteredInWindow())
        window->invalidateSpriteVisibility();
}

bool GameManager::hasDirtyAncestor(GameObject *object, uint64_t cleanStamp) noexcept
{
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
}

void GameManager::synchronizeTransforms()
{
    if (dirtyTransforms.empty())
    {
        return;
    }

    const uint64_t cleanStamp = ++transformStamp;
    // Keep transformQueueIndex intact during filtering so ancestor checks see every dirty node.
    // Top-most dirty roots have strictly disjoint subtrees, so every affected node is visited once.
    for (auto *object : dirtyTransforms)
    {
        if (!hasDirtyAncestor(object, cleanStamp))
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

bool GameManager::wantsSystemRegistration(const Component &component)
{
    const auto *owner = component.getGameObject();
    return !component.isRetired() && owner->getActive() && !owner->isRetired();
}

void GameManager::queueReconciliation(Component *component)
{
    component->callbackEligible = false;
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

bool GameManager::reconcilePhysicsRegistration(Component *component)
{
    const ComponentType type = component->getType();
    if (type != COLLIDER && type != RIGID_BODY)
    {
        return false;
    }
    const bool registered = wantsSystemRegistration(*component);
    if (registered != component->systemsRegistered)
    {
        component->systemsRegistered = registered;
        try
        {
            if (type == COLLIDER)
            {
                if (registered)
                    physicsManager->addColliderComponent(static_cast<Collider *>(component));
                else
                    physicsManager->removeColliderComponent(static_cast<Collider *>(component));
            }
            else
            {
                if (registered)
                    physicsManager->addRigidBodyComponent(static_cast<Rigidbody *>(component));
                else
                    physicsManager->removeRigidBodyComponent(static_cast<Rigidbody *>(component));
            }
        }
        catch (...)
        {
            component->systemsRegistered = !registered;
            throw;
        }
    }
    component->callbackEligible = registered;
    return true;
}

void GameManager::drainPhysicsReconciliations(std::vector<Component *> &pending)
{
    size_t keep = 0;
    size_t current = 0;
    try
    {
        for (; current < pending.size(); ++current)
        {
            Component *component = pending[current];
            if (reconcilePhysicsRegistration(component))
            {
                PLATFORMATOR_WORK_ADD(reconciliations, 1);
                component->reconcileQueued = false;
            }
            else
            {
                pending[keep++] = component;
            }
        }
    }
    catch (...)
    {
        pending.erase(pending.begin() + keep, pending.begin() + current);
        throw;
    }
    pending.resize(keep);
}

void GameManager::reconcilePhysicsBeforeStep()
{
    drainPhysicsReconciliations(reconciliationDrain);
    drainPhysicsReconciliations(reconciliations);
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

void GameManager::destroyBehavior(Behavior *behavior, std::exception_ptr &error)
{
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
    for (auto *behavior : script->behaviors)
    {
        destroyBehavior(behavior, error);
    }
    for (auto *behavior : script->pendingBehaviors)
    {
        destroyBehavior(behavior, error);
    }
}

void GameManager::reconcilePending(std::exception_ptr &error, bool flushGrid)
{
    do
    {
        while (!reconciliationDrain.empty() || !reconciliations.empty())
        {
            if (reconciliationDrain.empty())
            {
                reconciliationDrain.swap(reconciliations);
            }
            auto current = reconciliationDrain.begin();
            try
            {
                for (; current != reconciliationDrain.end(); ++current)
                {
                    auto *component = *current;
                    PLATFORMATOR_WORK_ADD(reconciliations, 1);
                    if (!reconcilePhysicsRegistration(component))
                    {
                        const bool desired = wantsSystemRegistration(*component);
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
                    }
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

        // Advance stage so any retirement-triggered exits sort after earlier step enters on failure.
        physicsManager->advanceEventStage();

        // Pending physics work may still refer to components awaiting retirement.
        if (flushGrid)
        {
            physicsManager->flushPendingColliderOperations();
        }
        else
        {
            physicsManager->flushRetiredColliders();
        }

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
    } while (!reconciliations.empty() || !dirtyTransforms.empty() ||
             (flushGrid ? physicsManager->hasPendingColliderOperations() : physicsManager->hasPendingRetirements()));
}

template <typename Fn>
void GameManager::forEachRetiredObject(const std::vector<GameObject *> *extraObjects, Fn &&fn) const
{
    for (auto *object : gameObjectsToDelete)
        fn(object);
    if (extraObjects != nullptr)
    {
        for (auto *object : *extraObjects)
            fn(object);
    }
}

void GameManager::deliverRetirementDestructionCallbacks(std::exception_ptr &error,
                                                        const std::vector<GameObject *> *extraObjects)
{
    bool anyScripts = std::any_of(retiredComponents.begin(), retiredComponents.end(), [](const Component *c) {
        return c->getType() == ComponentType::SCRIPT;
    });
    if (!anyScripts)
    {
        forEachRetiredObject(extraObjects, [&](const GameObject *object) {
            anyScripts |= object->components[ComponentType::SCRIPT] != nullptr;
        });
    }
    if (!anyScripts)
    {
        return;
    }

    // Move the whole batch into the callback phase before invoking any script.
    for (auto *component : retiredComponents)
        component->lifecycle = ObjectLifecycle::DestroyCallbacks;
    forEachRetiredObject(extraObjects, [](GameObject *object) {
        object->lifecycle = ObjectLifecycle::DestroyCallbacks;
        for (auto *component : object->components)
        {
            if (component)
                component->lifecycle = ObjectLifecycle::DestroyCallbacks;
        }
    });

    for (auto *component : retiredComponents)
    {
        if (component->getType() == ComponentType::SCRIPT)
            runDestructionCallbacks(static_cast<ScriptComponent *>(component), error);
    }
    forEachRetiredObject(extraObjects, [&](GameObject *object) {
        if (auto *script = object->getComponent<ScriptComponent>())
            runDestructionCallbacks(script, error);
    });
}

void GameManager::detachAndEraseComponent(Component *component)
{
    if (physicsManager && component->getType() == ComponentType::RIGID_BODY)
        physicsManager->detachBodyFromPersistentIsland(static_cast<Rigidbody *>(component));
    registry.erase(*component);
}

void GameManager::deleteRetiredEntities(const std::vector<GameObject *> *extraObjects)
{
    for (auto *component : retiredComponents)
    {
        detachAndEraseComponent(component);
        delete component;
    }
    retiredComponents.clear();

    forEachRetiredObject(extraObjects, [&](GameObject *object) {
        for (auto *component : object->components)
        {
            if (component)
                detachAndEraseComponent(component);
        }
        registry.erase(*object);
        delete object;
    });
    gameObjectsToDelete.clear();
}

void GameManager::drainRetirements(std::exception_ptr &error, const std::vector<GameObject *> *extraObjects)
{
    if (retiredComponents.empty() && gameObjectsToDelete.empty() && (extraObjects == nullptr || extraObjects->empty()))
    {
        return;
    }

    PLATFORMATOR_BENCH_SCOPE(Retirement);
    deliverRetirementDestructionCallbacks(error, extraObjects);
    // All callbacks finish before any batch allocation is freed.
    deleteRetiredEntities(extraObjects);
}

void GameManager::commitLocalMutations(bool flushGrid)
{
    PhaseGuard commitPhase(*this, Phase::MutationCommit);
    std::exception_ptr error;
    try
    {
        reconcilePending(error, flushGrid);
    }
    catch (...)
    {
        if (error)
        {
            std::rethrow_exception(error);
        }
        throw;
    }
    drainRetirements(error);
    if (error)
    {
        std::rethrow_exception(error);
    }
}

void GameManager::commitMutations(bool flushGrid)
{
    if (!pendingSceneRequest)
    {
        commitLocalMutations(flushGrid);
    }
    if (pendingSceneRequest)
    {
        auto selected = std::move(*pendingSceneRequest);
        pendingSceneRequest.reset();
        commitSceneTransition(std::move(selected), flushGrid);
    }
}

