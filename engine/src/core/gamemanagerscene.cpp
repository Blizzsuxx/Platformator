#include <algorithm>
#include <cstdio>
#include <exception>
#include <stdexcept>

#include "core/gamemanager.h"
#include "platformator/audio.h"
#include "platformator/scene.h"
#include "scene/scenebuilder.h"

// ============================================================================
// Scene & Object Management
// ============================================================================

void GameManager::loadScene(const Scene& scene) {
    requestScene(scene.filePath);
    if (isIdle()) {
        commitMutationsAndSceneChanges();
    }
}

std::vector<GameObject*> GameManager::collectRootObjects() const {
    std::vector<GameObject*> rootObjects;
    rootObjects.reserve(gameObjects.size());
    for (GameObject* gameObject : gameObjects) {
        if (gameObject->getParent() == nullptr) {
            rootObjects.push_back(gameObject);
        }
    }
    return rootObjects;
}

std::filesystem::path GameManager::saveScene(const Scene& scene,
                                             const std::vector<GameObject*>* roots) {
    assertCanMutate();
    if (!isIdle()) {
        throw std::logic_error("Scene save requires an idle runtime");
    }
    if (scene.filePath.empty()) {
        throw std::invalid_argument("Scene save path is empty");
    }
    PhaseGuard saving(*this, Phase::Saving);
    return roots ? scene.writeScene(*roots) : scene.writeScene(collectRootObjects());
}

void GameManager::clearObjects() {
    if (std::this_thread::get_id() != mainThread) {
        throwCannotMutate();
    }
    if (isInFailedRecovery()) {
        phase = Phase::Failed;
        pendingSceneRequest.reset();
        std::exception_ptr error;
        {
            PhaseGuard recoveryPhase(*this, Phase::MutationCommit, true);
            clearAllSceneObjects(error);
            nextFileId = 0;
            currentSceneFilePath.clear();
        }
        if (phase != Phase::Shutdown && !physicsManager->hasFailedTransaction()) {
            phase = Phase::Idle;
        }
        if (error) {
            std::rethrow_exception(error);
        }
        return;
    }
    requestScene(std::nullopt);
    if (isIdle()) {
        commitMutationsAndSceneChanges();
    }
}

void GameManager::requestScene(std::optional<std::string> path) {
    assertCanMutate();
    if (path && path->empty()) {
        throw std::invalid_argument("Scene path is empty");
    }
    pendingSceneRequest = SceneRequest{std::move(path)};
}

void GameManager::retireSceneComponent(Component* component) {
    retireComponentIdentity(component);
    component->reconcileQueued = false;
    component->systemsRegistered = false;
    if (component->getType() == ComponentType::RIGID_BODY) {
        PhysicsManager::resetBodyState(static_cast<Rigidbody&>(*component));
    } else if (component->getType() == ComponentType::AUDIO) {
        static_cast<Audio*>(component)->stop();
    }
}

void GameManager::clearAllSceneObjects(std::exception_ptr& error) {
    // Bulk whole-scene teardown: zero live survivors exist, so skip per-collider
    // broadphase removal, exit-event sorting, and per-sprite culling updates.
    for (Component* component : retiredComponents) {
        retireSceneComponent(component);
    }
    // Swap out gameObjects without allocating so shutdown/destructor teardown stays noexcept.
    std::vector<GameObject*> clearingObjects;
    clearingObjects.swap(gameObjects);
    for (const auto* batch : {&gameObjectsToDelete, &clearingObjects}) {
        for (GameObject* object : *batch) {
            registry.retire(*object);
            object->gameManagerIndex = SIZE_MAX;
            object->transformQueueIndex = SIZE_MAX;
            for (auto* component : object->components) {
                if (component) {
                    retireSceneComponent(component);
                }
            }
        }
    }
    idToObjectMap.clear();
    dirtyTransforms.clear();
    pendingPhysicsComponents.clear();
    pendingOtherComponents.clear();
    fixedUpdateScripts.clear();
    updateScripts.clear();
    lateUpdateScripts.clear();
    animatorComponents.clear();
    // Every queued script belongs to this batch and will be deleted.
    pendingStartScripts.clear();
    cancelledStarts = 0;

    physicsManager->clearAll();
    window->clearSceneComponents();
    drainRetirements(error, clearingObjects);
}

void GameManager::commitSceneTransition(SceneRequest selected, CommitPoint point) {
    ensureNotFailed();
    PhaseGuard commitPhase(*this, Phase::MutationCommit);
    std::exception_ptr error;

    std::unique_ptr<SceneBuildContext> prepared;
    if (selected.path) {
        PhaseGuard preparePhase(*this, Phase::PreparingScene);
        try {
            auto candidate = std::make_unique<SceneBuildContext>(*this);
            candidate->prepare(*selected.path);
            pendingPhysicsComponents.reserve(candidate->physicsComponentCount);
            pendingOtherComponents.reserve(candidate->otherComponentCount);
            animatorComponents.reserve(candidate->animatorCount);
            prepared = std::move(candidate);
        } catch (...) {
            error = std::current_exception();
        }
    }

    if (error) {
        // Preparation failed: preserve the current scene, but still drain ordinary
        // mutations/retirements unless physics enters a failed recovery state.
        try {
            drainPendingMutations(error, point);
        } catch (...) {
            if (physicsManager->hasFailedTransaction()) {
                phase = Phase::Failed;
                std::rethrow_exception(error);
            }
            throw;
        }
        if (physicsManager->hasFailedTransaction()) {
            phase = Phase::Failed;
            std::rethrow_exception(error);
        }
        drainRetirements(error);
        std::rethrow_exception(error);
    }

    clearAllSceneObjects(error);
    if (!prepared) {
        nextFileId = 0;
        currentSceneFilePath.clear();
    } else {
        physicsManager->grid.initializeCellSize(prepared->gridCellSize);
        gameObjects.swap(prepared->objects);
        idToObjectMap.swap(prepared->ids);
        nextFileId = prepared->nextFileId;
        for (size_t i = 0; i < gameObjects.size(); ++i) {
            auto* object = gameObjects[i];
            registry.publish(*object);
            object->gameManagerIndex = i;
            for (auto* component : object->components) {
                if (component) {
                    registry.publish(*component);
                    queueReconciliation(component);
                }
            }
        }
        currentSceneFilePath = std::move(prepared->path);
        try {
            drainPendingMutations(error, CommitPoint::Immediate);
        } catch (...) {
            if (physicsManager->hasFailedTransaction()) {
                phase = Phase::Failed;
            }
            throw;
        }
        if (physicsManager->hasFailedTransaction()) {
            phase = Phase::Failed;
        }
    }
    if (error) {
        std::rethrow_exception(error);
    }
}

void GameManager::shutdown() {
    if (phase == Phase::Shutdown) {
        return;
    }
    phase = Phase::Shutdown;
    pendingSceneRequest.reset();
    std::exception_ptr error;
    clearAllSceneObjects(error);
    if (error) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& caught) {
            std::fprintf(stderr, "Runtime shutdown callback failed: %s\n", caught.what());
        } catch (...) {
            std::fprintf(stderr, "Runtime shutdown callback failed\n");
        }
    }
    audioManager->clearTransientAudio();
    assets.freeAll();
}
