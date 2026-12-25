#include "core/gamemanager.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "benchmark/benchmark.h"
#include "core/callbackerror.h"
#include "core/constants.h"
#include "core/membership.h"
#include "core/simulationclock.h"
#include "platformator/animator.h"
#include "platformator/audio.h"
#include "platformator/camera.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"
#include "scene/referenceresolver.h"

GameManager::GameManager(const WindowSettings& windowSettings, const DebugSettings& debugSettings)
    : window(std::make_unique<SDLWindow>(windowSettings, debugSettings)),
      audioManager(std::make_unique<AudioManager>(windowSettings.headless)),
      physicsManager(std::make_unique<PhysicsManager>()),
      assets(*this) {
    if (!window->attachAudioManager(audioManager.get())) {
        window->attachAudioManager(nullptr);
        throw std::runtime_error("Failed to attach audio manager to SDLWindow");
    }
}

GameManager::~GameManager() {
    shutdown();
    window->attachAudioManager(nullptr);
}

void GameManager::tagAssetRuntime(platformator_detail::AssetResource& asset) const {
    asset.runtimeSerial = registry.serial();
}

void GameManager::createMainCameraIfNoMainCameraExists() {
    assertCanMutate();
    if (window->getMainCamera()) {
        return;
    }
    createGameObject()->setName("Main Camera")->addComponent<Camera>();
}

void GameManager::registerIdentity(BaseObject& object, platformator_detail::ObjectKind kind) {
    assignFileId(object);
    registry.add(object, kind);
    idToObjectMap.insertOrAssign(object.getId(), &object);
}

void GameManager::ensureNotFailed() {
    if (isInFailedRecovery()) {
        phase = Phase::Failed;
        throwCannotMutate();
    }
}

void GameManager::assertIdleMainThread() const {
    if (std::this_thread::get_id() != mainThread) {
        throw std::logic_error("Simulation steps require an idle runtime on its main thread");
    }
    if (isInFailedRecovery()) {
        throwCannotMutate();
    }
    if (!isIdle()) {
        throw std::logic_error("Simulation steps require an idle runtime on its main thread");
    }
}

void GameManager::registerGameObject(GameObject& object) {
    registerIdentity(object, platformator_detail::ObjectKind::GameObject);
    gameObjects.push_back(&object);
    object.gameManagerIndex = gameObjects.size() - 1;
}

GameObject* GameManager::createGameObject() {
    assertCanMutate();
    auto gameObject = proceduralStorage.construct<GameObject>();
    registerGameObject(*gameObject);
    return gameObject.release();
}

void GameManager::destroyGameObject(GameObject* gameObject) {
    assertCanMutate();
    if (!gameObject) {
        throw std::invalid_argument("Cannot destroy a null GameObject");
    }
    if (gameObject->getHandle().runtimeSerial != registry.serial()) {
        throw std::invalid_argument("GameObject belongs to a different runtime");
    }
    removeGameObject(gameObject);
    flushIfIdle();
}

void GameManager::registerGameObjectSubtree(
    std::span<platformator_detail::ProceduralStorage::Owned<GameObject>> subtree) {
    // No callbacks run during registration. The new identities and queues form a suffix
    // that can be discarded without retiring or calling onDestroy on partial clones.
    const auto firstObject = gameObjects.size();
    const auto firstPhysics = pendingPhysicsComponents.size();
    const auto firstOther = pendingOtherComponents.size();
    const auto firstId = nextFileId;
    try {
        for (const auto& object : subtree) {
            object->resolveWorldPosition();
            registerGameObject(*object);
            for (auto* component : object->components) {
                if (component) {
                    registerIdentity(*component,
                                     platformator_detail::componentObjectKind(*component));
                    queueReconciliation(component);
                }
            }
        }
    } catch (...) {
        const auto discard = [&](BaseObject& object) {
            idToObjectMap.erase(object.getId());
            registry.erase(object);
        };
        while (gameObjects.size() > firstObject) {
            auto* object = gameObjects.back();
            gameObjects.pop_back();
            for (auto* component : object->components) {
                if (component && component->getHandle()) {
                    discard(*component);
                }
            }
            discard(*object);
        }
        pendingPhysicsComponents.resize(firstPhysics);
        pendingOtherComponents.resize(firstOther);
        nextFileId = firstId;
        throw;
    }
    for (auto& object : subtree) {
        object.release();
    }
}

void GameManager::retireGameObjectNode(GameObject* node) {
    node->detachFromParent();
    indexedRemove(gameObjects, node, &GameObject::gameManagerIndex);
    indexedRemove(dirtyTransforms, node, &GameObject::transformQueueIndex);
    idToObjectMap.erase(node->getId());
    registry.retire(*node);
    for (Component* component : node->components) {
        if (!component) {
            continue;
        }
        retireComponentIdentity(component);
        idToObjectMap.erase(component->getId());
        queueReconciliation(component);
    }
    gameObjectsToDelete.push_back(node);
}

void GameManager::removeGameObject(GameObject* gameObject) {
    if (!gameObject->isLive()) {
        return;
    }

    // Detaching the last child exposes its previous sibling. This walks reverse
    // pre-order without recursion or storing the subtree, and stops at the requested root.
    auto* node = gameObject;
    while (true) {
        while (!node->children.empty()) {
            node = node->children.back();
        }
        auto* parent = node->parent;
        retireGameObjectNode(node);
        if (node == gameObject) {
            return;
        }
        node = parent;
    }
}

GameObject* GameManager::getGameObject(const std::string& name) const {
    for (GameObject* gameObject : gameObjects) {
        if (gameObject->getName() == name) {
            return gameObject;
        }
    }
    return nullptr;
}

PhysicsManager* GameManager::getPhysicsManager() const {
    return physicsManager.get();
}

SDLWindow* GameManager::getWindow() const {
    return window.get();
}

AudioManager* GameManager::getAudioManager() const {
    return audioManager.get();
}

BaseObject* GameManager::getObjectById(int id) const {
    return idToObjectMap.find(id);
}

BaseObject* GameManager::resolveHandle(platformator::ObjectHandle handle,
                                       platformator_detail::ObjectKind kind) const {
    return registry.get(handle, kind);
}

void GameManager::assignFileId(BaseObject& object) {
    if (object.getId() < 0) {
        if (nextFileId > std::numeric_limits<int>::max()) {
            throw std::overflow_error("Scene file IDs exhausted");
        }
        object.setId(static_cast<int>(nextFileId++));
    } else {
        if (BaseObject* found = idToObjectMap.find(object.getId());
            found != nullptr && found != &object) {
            throw std::invalid_argument("Duplicate registered file ID: " +
                                        std::to_string(object.getId()));
        }
        nextFileId = std::max(nextFileId, static_cast<int64_t>(object.getId()) + 1);
    }
}

[[noreturn]] void GameManager::throwCannotMutate() const {
    if (std::this_thread::get_id() != mainThread) {
        throw std::logic_error("Structural mutation is main-thread-only");
    }
    if (isInFailedRecovery()) {
        throw std::logic_error(
            "Runtime is in a failed recovery state; clear the scene or shut down");
    }
    throw std::logic_error(
        "Structural mutation is forbidden during preparation, saving, retirement, or shutdown");
}

// ============================================================================
// Simulation Loop & Frame Stepping
// ============================================================================

void GameManager::assertValidTimeDelta(double timeDelta) {
    if (!std::isfinite(timeDelta) || timeDelta <= 0) {
        throw std::invalid_argument("Simulation timestep must be finite and positive");
    }
}

void GameManager::runSimulationStep(double timeDelta,
                                    const std::function<void(double)>& customCallback) {
    ensureNotFailed();
    std::exception_ptr error;
    window->clearDebugObjects();
    try {
        // Callbacks can edit objects throughout the step. Registration and deletion are deferred.
        PhaseGuard simulation(*this, Phase::Simulation);
        startPendingScripts();
        if (customCallback) {
            customCallback(timeDelta);
        }

        runFixedUpdate(timeDelta);
        reconcileComponents(pendingPhysicsComponents);
        physicsManager->step(timeDelta);
        physicsManager->handlePendingPhysicsEvents(timeDelta);

        runUpdate(timeDelta);
        updateAnimatorComponents(timeDelta);
        runLateUpdate(timeDelta);
        audioManager->update(window->isSimulationPaused());
    } catch (...) {
        error = std::current_exception();
    }

    if (physicsManager->hasFailedTransaction()) {
        phase = Phase::Failed;
    } else {
        platformator_detail::captureFirstException(
            error, [&] { commitMutationsAndSceneChanges(CommitPoint::AfterStep); });
        if (physicsManager->hasFailedTransaction()) {
            phase = Phase::Failed;
        }
    }

    if (!error) {
        simulationStepNumber++;
    }

    PLATFORMATOR_BENCH_SET_COUNTER(ObjectCount, gameObjects.size());

    if (error) {
        std::rethrow_exception(error);
    }
}

void GameManager::loop(const std::function<bool(SDLWindow&)>& ownerThreadService,
                       const std::function<void(std::uint64_t)>& afterSimulationStep) {
    assertIdleMainThread();
    platformator_detail::SimulationClock clock(FIXED_TIME_STEP, MAXIMUM_CATCH_UP_STEPS);
    auto previous = std::chrono::steady_clock::now();
    while (window->isRunning()) {
        if (ownerThreadService && !ownerThreadService(*window)) {
            break;
        }
        ensureNotFailed();
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - previous).count();
        previous = now;
        window->handleSDLEvents();
        if (!window->isRunning()) {
            break;
        }
        const AdvanceRequestGuard clearAdvance{*window};
        const auto steps = clock.advance(elapsed, window->getSimulationMode());
        for (unsigned i = 0; i < steps && window->isRunning(); ++i) {
            runSimulationStep(FIXED_TIME_STEP);
            if (afterSimulationStep) {
                afterSimulationStep(simulationStepNumber);
            }
            ensureNotFailed();
        }
        if (!window->isRunning()) {
            break;
        }
        ensureNotFailed();
        if (steps == 0) {
            updateWithoutSimulation();
        }
        renderFrame();
        if (!window->isVSyncEnabled()) {
            std::this_thread::sleep_until(
                now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                          std::chrono::duration<double>(FRAME_TIME)));
        }
    }
}

void GameManager::simulateFrame(double timeDelta,
                                const std::function<void(double)>& customCallback) {
    assertIdleMainThread();
    assertValidTimeDelta(timeDelta);
    runSimulationStep(timeDelta, customCallback);
}

bool GameManager::simulateAndRenderFrame(double timeDelta,
                                         const std::function<void(double)>& customCallback) {
    assertIdleMainThread();
    if (!window->isRunning()) {
        return false;
    }

    window->handleSDLEvents();
    if (!window->isRunning()) {
        return false;
    }

    const AdvanceRequestGuard clearAdvance{*window};

    if (window->getSimulationMode() != platformator_detail::SimulationMode::Paused) {
        assertValidTimeDelta(timeDelta);
        PLATFORMATOR_BENCH_STEP();
        runSimulationStep(timeDelta, customCallback);
    } else {
        updateWithoutSimulation();
    }
    renderFrame();
    return window->isRunning();
}

void GameManager::updateWithoutSimulation() {
    synchronizeTransforms();
    audioManager->update(window->isSimulationPaused());
}

void GameManager::renderFrame() {
    PhaseGuard renderPhase(*this, Phase::Rendering);
    window->render();
}

// ============================================================================
// Component Subsystem Registration & Script Dispatch
// ============================================================================

void GameManager::prepareComponentAttachment(GameObject& object, Component& component,
                                             Component* old) {
    auto* previousOwner = component.getGameObject();
    registerIdentity(component, platformator_detail::componentObjectKind(component));
    try {
        component.setGameObject(&object);
    } catch (...) {
        if (component.getType() == SCRIPT) {
            static_cast<ScriptComponent&>(component).ScriptComponent::setGameObject(previousOwner);
        } else {
            component.gameObject = previousOwner;
        }
        idToObjectMap.erase(component.getId());
        registry.erase(component);
        throw;
    }
    if (old) {
        retireComponent(old);
    }
    queueReconciliation(&component);
}

void GameManager::registerComponent(Component* component) {
    switch (component->getType()) {
        case ComponentType::COLLIDER:
            physicsManager->addColliderComponent(static_cast<Collider*>(component));
            break;
        case ComponentType::RIGID_BODY:
            physicsManager->addRigidBodyComponent(static_cast<Rigidbody*>(component));
            break;
        case ComponentType::ANIMATOR:
            indexedAdd(animatorComponents, static_cast<Animator*>(component),
                       &Animator::gameManagerIndex);
            break;
        case ComponentType::SCRIPT: {
            auto* script = static_cast<ScriptComponent*>(component);
            setScriptUpdateLists(script, script->activeUpdateMask);
            queueScriptStart(script);
            break;
        }
        case ComponentType::AUDIO: {
            auto* audio = static_cast<Audio*>(component);
            audio->ensureTrack();
            if (audio->getAutoPlay()) {
                audio->play();
            }
            break;
        }
        case ComponentType::SPRITE:
            window->addSpriteComponent(static_cast<Sprite*>(component));
            break;
        case ComponentType::CAMERA:
            window->setMainCamera(static_cast<Camera*>(component));
            break;
        default:
            break;
    }
    // Publish only after registration succeeds. A failed registration stays queued.
    component->systemsRegistered = true;
}

void GameManager::unregisterComponent(Component* component) {
    switch (component->getType()) {
        case ComponentType::COLLIDER:
            physicsManager->removeColliderComponent(static_cast<Collider*>(component));
            break;
        case ComponentType::RIGID_BODY:
            physicsManager->removeRigidBodyComponent(static_cast<Rigidbody*>(component));
            break;
        case ComponentType::ANIMATOR:
            indexedRemove(animatorComponents, static_cast<Animator*>(component),
                          &Animator::gameManagerIndex);
            break;
        case ComponentType::SCRIPT:
            setScriptUpdateLists(static_cast<ScriptComponent*>(component), 0);
            break;
        case ComponentType::AUDIO:
            static_cast<Audio*>(component)->stop();
            break;
        case ComponentType::SPRITE:
            window->removeSpriteComponent(static_cast<Sprite*>(component));
            break;
        case ComponentType::CAMERA:
            if (window->getMainCamera() == component) {
                window->setMainCamera(nullptr);
            }
            break;
        default:
            break;
    }
    component->systemsRegistered = false;
}

void GameManager::setScriptUpdateLists(ScriptComponent* script, uint8_t mask) {
    indexedSet(fixedUpdateScripts, script, &ScriptComponent::fixedUpdateListIndex,
               (mask & BEHAVIOR_UPDATE_FIXED) != 0);
    indexedSet(updateScripts, script, &ScriptComponent::updateListIndex,
               (mask & BEHAVIOR_UPDATE_FRAME) != 0);
    indexedSet(lateUpdateScripts, script, &ScriptComponent::lateUpdateListIndex,
               (mask & BEHAVIOR_UPDATE_LATE) != 0);
}

void GameManager::runFixedUpdate(double timeDelta) {
    for (auto* script : fixedUpdateScripts) {
        script->fixedUpdate(timeDelta);
    }
}

void GameManager::runUpdate(double timeDelta) {
    for (auto* script : updateScripts) {
        script->update(timeDelta);
    }
}

void GameManager::runLateUpdate(double timeDelta) {
    for (auto* script : lateUpdateScripts) {
        script->lateUpdate(timeDelta);
    }
}

void GameManager::updateAnimatorComponents(double timeDelta) {
    for (Animator* animator : animatorComponents) {
        if (!animator->getIsCallbackEligible()) {
            continue;
        }
        assert(!animator->isRetired() && animator->getGameObject()->getActive());
        animator->update(timeDelta);
    }
}

void GameManager::startPendingScripts() {
    if (pendingStartScripts.empty()) {
        return;
    }
    // Resolve the whole queue before the first start. Callbacks can append or cancel
    // scripts in either pass, so use indices and skip cancelled slots.
    platformator_detail::ActiveReferenceResolver resolver(*this);
    for (size_t i = 0; i < pendingStartScripts.size(); ++i) {
        if (auto* script = pendingStartScripts[i]) {
            script->resolveStartupReferences(resolver);
        }
    }

    for (size_t i = 0; i < pendingStartScripts.size(); ++i) {
        auto* script = pendingStartScripts[i];
        if (!script) {
            continue;
        }
        script->startPendingBehaviors(resolver);
        if (script->canDispatch()) {
            setScriptUpdateLists(script, script->activeUpdateMask);
        }
        cancelScriptStart(script);
    }
    pendingStartScripts.clear();
    cancelledStarts = 0;
}

void GameManager::queueScriptStart(ScriptComponent* script) {
    if (script->getPendingBehaviors().empty() ||
        script->pendingStartIndex != ScriptComponent::INVALID_LIST_INDEX) {
        return;
    }
    pendingStartScripts.push_back(script);
    script->pendingStartIndex = static_cast<uint32_t>(pendingStartScripts.size() - 1);
}

void GameManager::cancelScriptStart(ScriptComponent* script) {
    // Do not swap-remove: this can be called while startPendingScripts() iterates by index.
    const auto index = script->pendingStartIndex;
    if (index == ScriptComponent::INVALID_LIST_INDEX) {
        return;
    }
    pendingStartScripts[index] = nullptr;
    script->pendingStartIndex = ScriptComponent::INVALID_LIST_INDEX;
    ++cancelledStarts;

    // Paused runtimes may see many activation changes before the next startup pass.
    // Compact only outside traversal and preserve the surviving scripts' order.
    if (isIdle() && cancelledStarts * 2 >= pendingStartScripts.size()) {
        std::erase(pendingStartScripts, nullptr);
        for (size_t i = 0; i < pendingStartScripts.size(); ++i) {
            pendingStartScripts[i]->pendingStartIndex = static_cast<uint32_t>(i);
        }
        cancelledStarts = 0;
    }
}
