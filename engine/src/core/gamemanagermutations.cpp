#include <algorithm>
#include <cassert>
#include <exception>

#include "benchmark/workprobe.h"
#include "core/callbackerror.h"
#include "core/gamemanager.h"
#include "core/membership.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

// ============================================================================
// Transform Synchronization
// ============================================================================

void GameManager::queueTransform(GameObject* object) {
    indexedAdd(dirtyTransforms, object, &GameObject::transformQueueIndex);
}

void GameManager::synchronizeNode(GameObject* node) {
    assert(node->parent == nullptr || !node->parent->worldDirty);
    node->worldPosition =
        node->parent ? (node->parent->worldPosition + node->position).eval() : node->position;
    node->worldDirty = false;
    // The transform queue owns these notifications even if a read has already resolved the cache.
    node->updateCollider();
    if (auto* body = node->getComponent<Rigidbody>()) {
        body->wakeUp();
    }
    invalidateSpriteVisibility(*node);
    PLATFORMATOR_WORK_ADD(transformVisits, 1);
}

void GameManager::synchronizeSubtree(GameObject* object) {
    synchronizeNode(object);
    if (object->children.empty()) {
        return;
    }

    transformStack.clear();
    for (auto it = object->children.rbegin(); it != object->children.rend(); ++it) {
        transformStack.push_back(*it);
    }
    while (!transformStack.empty()) {
        GameObject* node = transformStack.back();
        transformStack.pop_back();
        synchronizeNode(node);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) {
            transformStack.push_back(*it);
        }
    }
}

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
GameManager::SpriteVisibilityResult GameManager::invalidateSpriteVisibilityTracked(
    const GameObject& object) noexcept {
    if (window->isSpriteVisibilityDirty()) {
        return SpriteVisibilityResult::AlreadyDirty;
    }

    const auto* sprite = object.getComponent<Sprite>();
    if (sprite && sprite->getIsRegisteredInWindow()) {
        window->invalidateSpriteVisibility();
        return SpriteVisibilityResult::Invalidated;
    }
    return SpriteVisibilityResult::NoSprite;
}
#endif

void GameManager::invalidateSpriteVisibility(const GameObject& object) noexcept {
    if (window->isSpriteVisibilityDirty()) {
        return;
    }

    const auto* sprite = object.getComponent<Sprite>();
    if (sprite && sprite->getIsRegisteredInWindow()) {
        window->invalidateSpriteVisibility();
    }
}

bool GameManager::hasDirtyAncestor(GameObject* object, uint64_t cleanStamp) noexcept {
    GameObject* ancestor = object->parent;
    while (ancestor != nullptr) {
        if (ancestor->transformQueueIndex != SIZE_MAX) {
            return true;
        }
        if (ancestor->transformStamp == cleanStamp) {
            return false;
        }
        ancestor = ancestor->parent;
    }
    for (ancestor = object->parent; ancestor != nullptr && ancestor->transformStamp != cleanStamp;
         ancestor = ancestor->parent) {
        ancestor->transformStamp = cleanStamp;
    }
    return false;
}

void GameManager::synchronizeTransforms() {
    if (dirtyTransforms.empty()) {
        return;
    }

    const uint64_t cleanStamp = ++transformStamp;
    // Keep transformQueueIndex intact during filtering so ancestor checks see every dirty node.
    // Top-most dirty roots have strictly disjoint subtrees, so every affected node is visited once.
    for (auto* object : dirtyTransforms) {
        if (!hasDirtyAncestor(object, cleanStamp)) {
            synchronizeSubtree(object);
        }
    }
    for (auto* object : dirtyTransforms) {
        object->transformQueueIndex = SIZE_MAX;
    }
    dirtyTransforms.clear();
}

// ============================================================================
// Mutation Reconciliation, Retirement & Scene Transitions
// ============================================================================

bool GameManager::wantsSystemRegistration(const Component& component) {
    const auto* owner = component.getGameObject();
    return !component.isRetired() && owner->getActive() && !owner->isRetired();
}

void GameManager::queueReconciliation(Component* component) {
    if (component->reconcileQueued) {
        return;
    }
    auto& queue = isPhysicsComponent(component->getType()) ? pendingPhysicsComponents
                                                           : pendingOtherComponents;
    queue.push_back(component);
    component->reconcileQueued = true;
    if (component->getType() == ComponentType::SCRIPT) {
        cancelScriptStart(static_cast<ScriptComponent*>(component));
    }
}

void GameManager::reconcileComponents(std::vector<Component*>& queue) {
    size_t current = 0;
    try {
        for (; current < queue.size(); ++current) {
            Component* component = queue[current];
            PLATFORMATOR_WORK_ADD(reconciliations, 1);
            const bool desired = wantsSystemRegistration(*component);
            // A script can gain behaviors or finish startup during a disable/enable pair.
            if (desired && (!component->systemsRegistered || component->getType() == SCRIPT)) {
                registerComponent(component);
            } else if (!desired && component->systemsRegistered) {
                unregisterComponent(component);
            }
            component->reconcileQueued = false;
        }
    } catch (...) {
        // Keep the failed registration and any unprocessed entries for the next commit.
        queue.erase(queue.begin(), queue.begin() + current);
        throw;
    }
    queue.clear();
}

void GameManager::retireComponentIdentity(Component* component) {
    registry.retire(*component);
    hasRetiringScripts |= component->getType() == SCRIPT;
}

void GameManager::retireComponent(Component* component) {
    assert(!component->isRetired());
    retiredComponents.push_back(component);
    queueReconciliation(component);
    retireComponentIdentity(component);
    idToObjectMap.erase(component->getId());
}

void GameManager::flushIfIdle() {
    if (isIdle()) {
        commitLocalMutations(CommitPoint::Immediate);
    }
}

void GameManager::drainPendingMutations(std::exception_ptr& error, CommitPoint point) {
    for (;;) {
        reconcileComponents(pendingPhysicsComponents);
        reconcileComponents(pendingOtherComponents);
        synchronizeTransforms();
        physicsManager->commitPhysicsChanges(point);
        if (!physicsManager->hasPendingEvents()) {
            return;
        }
        // Callbacks can change any subsystem. Settle their edits before freeing retired objects.
        platformator_detail::captureFirstException(
            error, [&] { physicsManager->handlePendingPhysicsEvents(0.0); });
    }
}

template <typename Fn>
void GameManager::forEachRetiredObject(std::span<GameObject* const> extraObjects, Fn&& fn) const {
    for (auto* object : gameObjectsToDelete) {
        fn(object);
    }
    for (auto* object : extraObjects) {
        fn(object);
    }
}

void GameManager::deliverRetirementDestructionCallbacks(std::exception_ptr& error,
                                                        std::span<GameObject* const> extraObjects) {
    if (!hasRetiringScripts) {
        return;
    }
    hasRetiringScripts = false;

    for (auto* component : retiredComponents) {
        if (component->getType() == ComponentType::SCRIPT) {
            static_cast<ScriptComponent*>(component)->dispatchDestroy(error);
        }
    }
    forEachRetiredObject(extraObjects, [&](GameObject* object) {
        if (auto* script = object->getComponent<ScriptComponent>()) {
            script->dispatchDestroy(error);
        }
    });
}

void GameManager::deleteRetiredEntities(std::span<GameObject* const> extraObjects) {
    for (auto* component : retiredComponents) {
        registry.erase(*component);
        proceduralStorage.destroy(component);
    }
    retiredComponents.clear();

    forEachRetiredObject(extraObjects, [&](GameObject* object) {
        for (auto* component : object->components) {
            if (component) {
                registry.erase(*component);
            }
        }
        registry.erase(*object);
        proceduralStorage.destroy(object);
    });
    gameObjectsToDelete.clear();
    proceduralStorage.releaseEmptyPools();
}

void GameManager::drainRetirements(std::exception_ptr& error,
                                   std::span<GameObject* const> extraObjects) {
    if (retiredComponents.empty() && gameObjectsToDelete.empty() && extraObjects.empty()) {
        return;
    }

    // User-defined C++ destructors can reenter the runtime while the retirement
    // queues are being iterated. Keep structural mutation blocked until they finish.
    PhaseGuard retirement(*this, Phase::DestructionCallbacks);
    deliverRetirementDestructionCallbacks(error, extraObjects);
    // All callbacks finish before any batch allocation is freed.
    deleteRetiredEntities(extraObjects);
}

void GameManager::commitLocalMutations(CommitPoint point) {
    ensureNotFailed();
    PhaseGuard commitPhase(*this, Phase::MutationCommit);
    std::exception_ptr error;
    try {
        drainPendingMutations(error, point);
    } catch (...) {
        if (physicsManager->hasFailedTransaction()) {
            phase = Phase::Failed;
        }
        if (error) {
            std::rethrow_exception(error);
        }
        throw;
    }
    if (physicsManager->hasFailedTransaction()) {
        phase = Phase::Failed;
        if (error) {
            std::rethrow_exception(error);
        }
        return;
    }
    drainRetirements(error);
    if (error) {
        std::rethrow_exception(error);
    }
}

void GameManager::commitMutationsAndSceneChanges(CommitPoint point) {
    ensureNotFailed();
    if (!pendingSceneRequest) {
        commitLocalMutations(point);
    }
    // A cleanup callback may have requested a scene change during the local commit.
    if (pendingSceneRequest) {
        ensureNotFailed();
        auto selected = std::move(*pendingSceneRequest);
        pendingSceneRequest.reset();
        commitSceneTransition(std::move(selected), point);
    }
}
