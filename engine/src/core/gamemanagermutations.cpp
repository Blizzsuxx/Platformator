#include <algorithm>
#include <cassert>
#include <exception>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/gamemanager.h"
#include "core/membership.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

// ============================================================================
// Transform Synchronization
// ============================================================================

void GameManager::queueTransform(GameObject* object) {
    membership(dirtyTransforms, object, &GameObject::transformQueueIndex, true);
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
    reconciliations.push_back(component);
    component->reconcileQueued = true;
    if (component->getType() == ComponentType::SCRIPT) {
        cancelScriptStart(static_cast<ScriptComponent*>(component));
    }
}

void GameManager::reconcileComponents(bool physicsOnly) {
    // Before physics retain the other components in enqueue order. An indexed walk
    // also tolerates new work appended while registering a component.
    size_t keep = 0;
    size_t current = 0;
    try {
        for (; current < reconciliations.size(); ++current) {
            Component* component = reconciliations[current];
            const auto type = component->getType();
            if (physicsOnly && type != COLLIDER && type != RIGID_BODY) {
                reconciliations[keep++] = component;
                continue;
            }
            PLATFORMATOR_WORK_ADD(reconciliations, 1);
            const bool desired = wantsSystemRegistration(*component);
            // A script can gain behaviors or finish startup during a disable/enable pair.
            if (desired != component->systemsRegistered || (desired && type == SCRIPT)) {
                applyRegistration(component, desired);
                component->systemsRegistered = desired;
            }
            component->reconcileQueued = false;
        }
    } catch (...) {
        // Keep skipped entries, the failed registration (e.g. SDL audio) and its suffix.
        reconciliations.erase(reconciliations.begin() + keep, reconciliations.begin() + current);
        throw;
    }
    reconciliations.resize(keep);
}

void GameManager::retireComponent(Component* component) {
    assert(!component->isRetired());
    retiredComponents.push_back(component);
    queueReconciliation(component);
    registry.retire(*component);
    idToObjectMap.erase(component->getId());
}

void GameManager::flushIfIdle() {
    if (isIdle()) {
        commitLocalMutations();
    }
}

void GameManager::runDestructionCallbacks(ScriptComponent* script, std::exception_ptr& error) {
    if (script->destructionDelivered) {
        return;
    }
    script->destructionDelivered = true;
    const auto invokeDestroy = [&](Behavior* behavior) {
        try {
            behavior->onDestroy();
        } catch (...) {
            if (!error) {
                error = std::current_exception();
            }
        }
    };
    for (auto* behavior : script->behaviors) {
        invokeDestroy(behavior);
    }
    for (auto* behavior : script->pendingBehaviors) {
        invokeDestroy(behavior);
    }
}

void GameManager::reconcilePending(std::exception_ptr& error, bool flushGrid) {
    do {
        reconcileComponents(/*physicsOnly=*/false);
        synchronizeTransforms();

        // Advance stage so any retirement-triggered exits sort after earlier step enters on
        // failure.
        physicsManager->advanceEventStage();

        // Pending physics work may still refer to components awaiting retirement.
        if (flushGrid) {
            physicsManager->flushPendingColliderOperations();
        } else {
            physicsManager->flushRetiredColliders();
        }

        if (!physicsManager->getPendingPhysicsEvents().empty()) {
            try {
                PhaseGuard exitPhase(*this, Phase::CollisionDispatch);
                physicsManager->handlePendingPhysicsEvents(0.0);
            } catch (...) {
                if (!error) {
                    error = std::current_exception();
                }
            }
        }
    } while (!reconciliations.empty() || !dirtyTransforms.empty() ||
             !physicsManager->getPendingPhysicsEvents().empty() ||
             (flushGrid ? physicsManager->hasPendingColliderOperations()
                        : physicsManager->hasPendingRetirements()));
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
    bool anyScripts =
        std::any_of(retiredComponents.begin(), retiredComponents.end(),
                    [](const Component* c) { return c->getType() == ComponentType::SCRIPT; });
    if (!anyScripts) {
        forEachRetiredObject(extraObjects, [&](const GameObject* object) {
            anyScripts |= object->components[ComponentType::SCRIPT] != nullptr;
        });
    }
    if (!anyScripts) {
        return;
    }

    PhaseGuard callbackPhase(*this, Phase::DestructionCallbacks);
    // Move the whole batch into the callback phase before invoking any script.
    for (auto* component : retiredComponents) {
        component->lifecycle = ObjectLifecycle::DestroyCallbacks;
    }
    forEachRetiredObject(extraObjects, [](GameObject* object) {
        object->lifecycle = ObjectLifecycle::DestroyCallbacks;
        for (auto* component : object->components) {
            if (component) {
                component->lifecycle = ObjectLifecycle::DestroyCallbacks;
            }
        }
    });

    for (auto* component : retiredComponents) {
        if (component->getType() == ComponentType::SCRIPT) {
            runDestructionCallbacks(static_cast<ScriptComponent*>(component), error);
        }
    }
    forEachRetiredObject(extraObjects, [&](GameObject* object) {
        if (auto* script = object->getComponent<ScriptComponent>()) {
            runDestructionCallbacks(script, error);
        }
    });
}

void GameManager::detachAndEraseComponent(Component* component) {
    if (component->getType() == ComponentType::RIGID_BODY) {
        physicsManager->detachBodyFromPersistentIsland(static_cast<Rigidbody*>(component));
    }
    registry.erase(*component);
}

void GameManager::deleteRetiredEntities(std::span<GameObject* const> extraObjects) {
    for (auto* component : retiredComponents) {
        detachAndEraseComponent(component);
        delete component;
    }
    retiredComponents.clear();

    forEachRetiredObject(extraObjects, [&](GameObject* object) {
        for (auto* component : object->components) {
            if (component) {
                detachAndEraseComponent(component);
            }
        }
        registry.erase(*object);
        delete object;
    });
    gameObjectsToDelete.clear();
}

void GameManager::drainRetirements(std::exception_ptr& error,
                                   std::span<GameObject* const> extraObjects) {
    if (retiredComponents.empty() && gameObjectsToDelete.empty() && extraObjects.empty()) {
        return;
    }

    PLATFORMATOR_BENCH_SCOPE(Retirement);
    deliverRetirementDestructionCallbacks(error, extraObjects);
    // All callbacks finish before any batch allocation is freed.
    deleteRetiredEntities(extraObjects);
}

void GameManager::commitLocalMutations(bool flushGrid) {
    PhaseGuard commitPhase(*this, Phase::MutationCommit);
    std::exception_ptr error;
    try {
        reconcilePending(error, flushGrid);
    } catch (...) {
        if (error) {
            std::rethrow_exception(error);
        }
        throw;
    }
    drainRetirements(error);
    if (error) {
        std::rethrow_exception(error);
    }
}

void GameManager::commitMutations(bool flushGrid) {
    if (!pendingSceneRequest) {
        commitLocalMutations(flushGrid);
    }
    if (pendingSceneRequest) {
        auto selected = std::move(*pendingSceneRequest);
        pendingSceneRequest.reset();
        commitSceneTransition(std::move(selected), flushGrid);
    }
}
