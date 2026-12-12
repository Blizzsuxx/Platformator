#include "core/gamemanager.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "benchmark/benchmark.h"
#include "core/constants.h"
#include "core/membership.h"
#include "core/simulationclock.h"
#include "physics/physicstaskcontext.h"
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
    PLATFORMATOR_BENCH_RESET();
}

GameManager::~GameManager() {
    shutdown();
    window->attachAudioManager(nullptr);
}

void GameManager::tagAssetRuntime(Asset& asset) const {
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

void GameManager::assertIdleMainThread() const {
    if (std::this_thread::get_id() != mainThread || !isIdle()) {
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
    GameObject::Owned gameObject(new GameObject());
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

void GameManager::registerGameObjectSubtree(std::span<GameObject::Owned> subtree) {
    // No callbacks run during registration. The new identities and queues form a suffix
    // that can be discarded without retiring or calling onDestroy on partial clones.
    const auto firstObject = gameObjects.size();
    const auto firstComponent = reconciliations.size();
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
        reconciliations.resize(firstComponent);
        nextFileId = firstId;
        throw;
    }
    for (auto& object : subtree) {
        object.release();
    }
}

void GameManager::retireGameObjectNode(GameObject* node) {
    node->detachFromParent();
    membership(gameObjects, node, &GameObject::gameManagerIndex, false);
    membership(dirtyTransforms, node, &GameObject::transformQueueIndex, false);
    idToObjectMap.erase(node->getId());
    registry.retire(*node);
    for (Component* component : node->components) {
        if (!component) {
            continue;
        }
        registry.retire(*component);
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
    throw std::logic_error(
        "Structural mutation is forbidden during preparation, saving, onDestroy, or shutdown");
}

// ============================================================================
// Simulation Loop & Frame Stepping
// ============================================================================

void GameManager::runPhysicsStep(double timeDelta) {
    PLATFORMATOR_BENCH_SCOPE(Physics);
    platformator_detail::runPhysicsWork([&] {
        reconcileComponents(/*physicsOnly=*/true);
        physicsManager->step(timeDelta);
    });
}

void GameManager::assertValidTimeDelta(double timeDelta) {
    if (!std::isfinite(timeDelta) || timeDelta <= 0) {
        throw std::invalid_argument("Simulation timestep must be finite and positive");
    }
}

void GameManager::runSimulationStep(double timeDelta,
                                    const std::function<void(double)>& customCallback) {
    std::exception_ptr error;
    window->clearDebugObjects();
    PLATFORMATOR_BENCH_FRAME_BEGIN();
    try {
        {
            PhaseGuard guard(*this, Phase::Starting);
            startPendingScripts();
        }
        if (customCallback) {
            PhaseGuard guard(*this, Phase::StepHook);
            PLATFORMATOR_BENCH_SCOPE(StepHook);
            customCallback(timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::FixedUpdate);
            dispatchScriptUpdate(fixedUpdateScripts, &ScriptComponent::fixedUpdate, timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::Physics);
            runPhysicsStep(timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::CollisionDispatch);
            physicsManager->handlePendingPhysicsEvents(timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::Update);
            dispatchScriptUpdate(updateScripts, &ScriptComponent::update, timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::Animation);
            updateAnimatorComponents(timeDelta);
        }
        {
            PhaseGuard guard(*this, Phase::LateUpdate);
            dispatchScriptUpdate(lateUpdateScripts, &ScriptComponent::lateUpdate, timeDelta);
            audioManager->update(window->isSimulationPaused());
        }
    } catch (...) {
        error = std::current_exception();
    }

    try {
        PLATFORMATOR_BENCH_SCOPE(Cleanup);
        commitMutations(/*flushGrid=*/false);
    } catch (...) {
        if (!error) {
            error = std::current_exception();
        }
    }

    if (!error) {
        simulationStepNumber++;
    }

    PLATFORMATOR_BENCH_SET_COUNTER(ObjectCount, gameObjects.size());
    PLATFORMATOR_BENCH_FRAME_END();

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
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - previous).count();
        previous = now;
        window->handleSDLEvents();
        if (!window->isRunning()) {
            break;
        }
        const AdvanceRequestGuard clearAdvance{*window};
        const bool paused = window->isSimulationPaused();
        const auto steps = clock.advance(elapsed, paused, paused && window->shouldSimulateFrame());
        for (unsigned i = 0; i < steps && window->isRunning(); ++i) {
            runSimulationStep(FIXED_TIME_STEP);
            if (afterSimulationStep) {
                afterSimulationStep(simulationStepNumber);
            }
        }
        if (!window->isRunning()) {
            break;
        }
        finishRenderedFrame(steps != 0);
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

    const bool shouldSimulate = window->shouldSimulateFrame();
    if (shouldSimulate) {
        assertValidTimeDelta(timeDelta);
        runSimulationStep(timeDelta, customCallback);
    }
    finishRenderedFrame(shouldSimulate);
    return window->isRunning();
}

void GameManager::finishRenderedFrame(bool ranSimulationStep) {
    // Simulation steps synchronize transforms and update audio themselves.
    // Frames without a step still publish queued transform edits and update audio.
    if (!ranSimulationStep) {
        synchronizeTransforms();
        audioManager->update(window->isSimulationPaused());
    }
    {
        PhaseGuard renderPhase(*this, Phase::Rendering);
        window->render();
    }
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

void GameManager::applyRegistration(Component* component, bool registered) {
    switch (component->getType()) {
        case ComponentType::COLLIDER:
            if (registered) {
                physicsManager->addColliderComponent(static_cast<Collider*>(component));
            } else {
                physicsManager->removeColliderComponent(static_cast<Collider*>(component));
            }
            break;
        case ComponentType::RIGID_BODY:
            if (registered) {
                physicsManager->addRigidBodyComponent(static_cast<Rigidbody*>(component));
            } else {
                // Removal reconciles participation immediately against the new state.
                component->systemsRegistered = false;
                physicsManager->removeRigidBodyComponent(static_cast<Rigidbody*>(component));
            }
            break;
        case ComponentType::ANIMATOR:
            membership(animatorComponents, static_cast<Animator*>(component),
                       &Animator::gameManagerIndex, registered);
            break;
        case ComponentType::SCRIPT: {
            auto* script = static_cast<ScriptComponent*>(component);
            if (registered) {
                setScriptUpdateLists(script, script->activeUpdateMask);
                queueScriptStart(script);
            } else {
                setScriptUpdateLists(script, 0);
            }
            break;
        }
        case ComponentType::AUDIO: {
            auto* audio = static_cast<Audio*>(component);
            if (registered) {
                audio->ensureTrack();
                if (audio->getAutoPlay()) {
                    audio->play();
                }
            } else {
                audio->stop();
            }
            break;
        }
        case ComponentType::SPRITE:
            if (registered) {
                window->addSpriteComponent(static_cast<Sprite*>(component));
            } else {
                window->removeSpriteComponent(static_cast<Sprite*>(component));
            }
            break;
        case ComponentType::CAMERA: {
            auto* camera = static_cast<Camera*>(component);
            if (registered) {
                window->setMainCamera(camera);
            } else if (window->getMainCamera() == camera) {
                window->setMainCamera(nullptr);
            }
            break;
        }
        default:
            break;
    }
}

void GameManager::setScriptUpdateLists(ScriptComponent* script, uint8_t mask) {
    membership(fixedUpdateScripts, script, &ScriptComponent::fixedUpdateListIndex,
               (mask & BEHAVIOR_UPDATE_FIXED) != 0);
    membership(updateScripts, script, &ScriptComponent::updateListIndex,
               (mask & BEHAVIOR_UPDATE_FRAME) != 0);
    membership(lateUpdateScripts, script, &ScriptComponent::lateUpdateListIndex,
               (mask & BEHAVIOR_UPDATE_LATE) != 0);
}

template <typename MemberFn>
void GameManager::dispatchScriptUpdate(const std::vector<ScriptComponent*>& scripts, MemberFn fn,
                                       double timeDelta) {
    for (ScriptComponent* scriptComponent : scripts) {
        if (scriptComponent->canDispatch()) {
            (scriptComponent->*fn)(timeDelta);
        }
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
    platformator_detail::ActiveReferenceResolver resolver(*this);
    for (size_t i = 0; i < pendingStartScripts.size(); ++i) {
        auto* script = pendingStartScripts[i];
        if (script && script->canDispatch()) {
            script->resolvePendingReferences(resolver);
        }
    }

    for (size_t i = 0; i < pendingStartScripts.size(); ++i) {
        auto* script = pendingStartScripts[i];
        if (!script) {
            continue;
        }
        while (!script->pendingBehaviors.empty() && script->canDispatch()) {
            if (script->hasUnresolvedPendingBehaviors()) {
                script->resolvePendingReferences(resolver);
            }
            script->startPendingBehaviors();
        }
        if (script->canDispatch()) {
            setScriptUpdateLists(script, script->activeUpdateMask);
        }
        cancelScriptStart(script);
    }
    pendingStartScripts.clear();
}

void GameManager::queueScriptStart(ScriptComponent* script) {
    if (script->pendingBehaviors.empty() ||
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
}
