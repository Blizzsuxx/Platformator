#include "core/gamemanager.h"
#include "core/simulationclock.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "benchmark/benchmark.h"
#include "core/constants.h"
#include "core/membership.h"
#include "core/vectorcapacity.h"
#include "physics/physicstaskcontext.h"
#include "platformator/animator.h"
#include "platformator/audio.h"
#include "platformator/camera.h"
#include "platformator/collider.h"
#include "platformator/rigidbody.h"
#include "platformator/runtime.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"
#include "scene/referenceresolver.h"

namespace
{
template <typename MemberFn>
void dispatchScriptUpdate(const std::vector<ScriptComponent *> &scripts, MemberFn fn, double timeDelta)
{
    for (ScriptComponent *scriptComponent : scripts)
    {
        if (scriptComponent->canDispatch())
        {
            (scriptComponent->*fn)(timeDelta);
        }
    }
}
} // namespace

GameManager::GameManager(const WindowSettings &windowSettings, const DebugSettings &debugSettings)
    : window(std::make_unique<SDLWindow>(windowSettings, debugSettings)),
      audioManager(std::make_unique<AudioManager>(windowSettings.headless)),
      physicsManager(std::make_unique<PhysicsManager>()), assets(*this)
{
    if (!window->attachAudioManager(audioManager.get()))
    {
        window->attachAudioManager(nullptr);
        audioManager.reset();
        window.reset();
        throw std::runtime_error("Failed to attach audio manager to SDLWindow");
    }
    PLATFORMATOR_BENCH_RESET();
}

GameManager::~GameManager()
{
    shutdown();
    physicsManager.reset();
    if (window)
    {
        window->attachAudioManager(nullptr);
    }
    audioManager.reset();
    window.reset();
}

void GameManager::tagAssetRuntime(Asset &asset) const
{
    asset.runtimeSerial = registry.serial();
}

void GameManager::createMainCameraIfNoMainCameraExists()
{
    assertCanMutate();
    if (window->getMainCamera())
    {
        return;
    }
    createGameObject()->setName("Main Camera")->addComponent<Camera>();
}

void GameManager::registerIdentity(BaseObject &object, platformator_detail::ObjectKind kind)
{
    const ObjectLifecycle previousLifecycle = object.lifecycle;
    registry.add(object, kind);
    try
    {
        idToObjectMap.insertOrAssign(object.getId(), &object);
    }
    catch (...)
    {
        registry.erase(object);
        object.lifecycle = previousLifecycle;
        throw;
    }
}

void GameManager::assertIdleMainThread() const
{
    if (!isIdle() || std::this_thread::get_id() != mainThread)
    {
        throw std::logic_error("Simulation steps require an idle runtime on its main thread");
    }
}

GameObject *GameManager::createGameObject()
{
    assertCanMutate();
    auto cleanup = [](GameObject *object) { delete object; };
    std::unique_ptr<GameObject, decltype(cleanup)> gameObject(new GameObject(), cleanup);
    assignFileId(*gameObject);
    platformator_detail::reserveForAppend(gameObjects, 1);
    registerIdentity(*gameObject, platformator_detail::ObjectKind::GameObject);
    gameObjects.push_back(gameObject.get());
    gameObject->setGameManagerIteratorIndex(gameObjects.size() - 1);
    return gameObject.release();
}

void GameManager::destroyGameObject(GameObject *gameObject)
{
    assertCanMutate();
    if (!gameObject)
    {
        throw std::invalid_argument("Cannot destroy a null GameObject");
    }
    if (gameObject->getHandle().runtimeSerial != registry.serial())
    {
        throw std::invalid_argument("GameObject belongs to a different runtime");
    }
    removeGameObject(gameObject);
    flushIfIdle();
}

void GameManager::registerGameObjectSubtree(std::span<GameObject *const> subtree)
{
    if (subtree.empty())
    {
        return;
    }

    const size_t initialGameObjectCount = gameObjects.size();
    const size_t initialReconciliationCount = reconciliations.size();
    const int64_t initialNextFileId = nextFileId;
    try
    {
        size_t totalComponents = 0;
        for (GameObject *obj : subtree)
        {
            for (Component *component : obj->components)
            {
                if (component != nullptr)
                {
                    ++totalComponents;
                }
            }
        }

        platformator_detail::reserveForAppend(gameObjects, subtree.size());
        platformator_detail::reserveForAppend(reconciliations, totalComponents);
        idToObjectMap.reserve(idToObjectMap.size() + subtree.size() + totalComponents);

        std::vector<std::pair<BaseObject *, int>> assignedIds;
        assignedIds.reserve(subtree.size() + totalComponents);
        const auto assignTrackedFileId = [&](BaseObject &entity) {
            const int previousId = entity.getId();
            assignFileId(entity);
            assignedIds.emplace_back(&entity, previousId);
        };

        try
        {
            for (GameObject *obj : subtree)
            {
                assignTrackedFileId(*obj);
                gameObjects.push_back(obj);
                obj->setGameManagerIteratorIndex(gameObjects.size() - 1);
                registry.add(*obj, platformator_detail::ObjectKind::GameObject);
                idToObjectMap.insertOrAssign(obj->getId(), obj);
                for (Component *component : obj->components)
                {
                    if (component != nullptr)
                    {
                        assignTrackedFileId(*component);
                        notifyComponentAdded(component);
                    }
                }
            }
        }
        catch (...)
        {
            for (auto it = assignedIds.rbegin(); it != assignedIds.rend(); ++it)
            {
                if (it->first->getHandle() && idToObjectMap.find(it->first->getId()) == it->first)
                {
                    idToObjectMap.erase(it->first->getId());
                }
                it->first->id = it->second;
            }
            throw;
        }
    }
    catch (...)
    {
        const auto rollbackIdentity = [&](BaseObject &entity) {
            if (entity.getHandle())
            {
                if (idToObjectMap.find(entity.getId()) == &entity)
                {
                    idToObjectMap.erase(entity.getId());
                }
                registry.erase(entity);
                entity.lifecycle = ObjectLifecycle::Staged;
            }
        };
        while (reconciliations.size() > initialReconciliationCount)
        {
            reconciliations.back()->reconcileQueued = false;
            reconciliations.pop_back();
        }
        while (gameObjects.size() > initialGameObjectCount)
        {
            GameObject *obj = gameObjects.back();
            gameObjects.pop_back();
            obj->setGameManagerIteratorIndex(SIZE_MAX);
            for (Component *component : obj->components)
            {
                if (component != nullptr)
                {
                    rollbackIdentity(*component);
                }
            }
            rollbackIdentity(*obj);
        }
        nextFileId = initialNextFileId;
        throw;
    }
}

void GameManager::removeGameObject(GameObject *gameObject)
{
    if (!gameObject->getIsRegisteredInGameManager())
    {
        return;
    }

    size_t reconcileCount = 0;
    size_t bodyChangeCount = 0;
    const auto countNodeComponents = [&](const GameObject *node) {
        for (const Component *component : node->components)
        {
            if (!component)
            {
                continue;
            }
            if (!component->reconcileQueued)
            {
                ++reconcileCount;
            }
            if (component->getType() == ComponentType::RIGID_BODY && physicsManager)
            {
                const auto *body = static_cast<const Rigidbody *>(component);
                if (physicsManager->needsBodyParticipationChangeSlot(body))
                {
                    ++bodyChangeCount;
                }
            }
        }
    };

    const auto retireNode = [&](GameObject *node) {
        if (node->getParent() != nullptr)
        {
            node->detachFromParent();
        }
        membership(gameObjects, node, &GameObject::gameManagerIteratorIndex, false);
        cancelTransform(node);
        idToObjectMap.erase(node->getId());
        startDeletingGameObject(node);
    };

    if (gameObject->getChildren().empty())
    {
        countNodeComponents(gameObject);
        platformator_detail::reserveForAppend(gameObjectsToDelete, 1);
        if (reconcileCount > 0)
        {
            platformator_detail::reserveForAppend(reconciliations, reconcileCount);
        }
        if (physicsManager && bodyChangeCount > 0)
        {
            physicsManager->reserveBodyParticipationChanges(bodyChangeCount);
        }
        retireNode(gameObject);
        return;
    }

    std::vector<GameObject *> subtree;
    std::vector<GameObject *> stack;
    stack.push_back(gameObject);
    while (!stack.empty())
    {
        GameObject *node = stack.back();
        stack.pop_back();
        if (!node->getIsRegisteredInGameManager())
        {
            continue;
        }
        subtree.push_back(node);
        countNodeComponents(node);
        const auto &children = node->getChildren();
        for (auto it = children.rbegin(); it != children.rend(); ++it)
        {
            stack.push_back(*it);
        }
    }

    platformator_detail::reserveForAppend(gameObjectsToDelete, subtree.size());
    if (reconcileCount > 0)
    {
        platformator_detail::reserveForAppend(reconciliations, reconcileCount);
    }
    if (physicsManager && bodyChangeCount > 0)
    {
        physicsManager->reserveBodyParticipationChanges(bodyChangeCount);
    }

    // Reverse pre-order detaches and retires every descendant before its parent.
    for (auto it = subtree.rbegin(); it != subtree.rend(); ++it)
    {
        retireNode(*it);
    }
}

void GameManager::startDeletingGameObject(GameObject *gameObject)
{
    registry.retire(*gameObject);
    for (Component *component : gameObject->components)
    {
        if (!component)
        {
            continue;
        }
        registry.retire(*component);
        idToObjectMap.erase(component->getId());
        queueReconciliation(component);
    }
    gameObjectsToDelete.push_back(gameObject);
}

GameObject *GameManager::getGameObject(const std::string &name) const
{
    for (GameObject *gameObject : gameObjects)
    {
        if (gameObject->getName() == name)
        {
            return gameObject;
        }
    }
    return nullptr;
}

const std::vector<GameObject *> &GameManager::getGameObjects() const
{
    return gameObjects;
}

PhysicsManager *GameManager::getPhysicsManager() const
{
    return physicsManager.get();
}

SDLWindow *GameManager::getWindow() const
{
    return window.get();
}

AudioManager *GameManager::getAudioManager() const
{
    return audioManager.get();
}

BaseObject *GameManager::getObjectById(int id) const
{
    return idToObjectMap.find(id);
}

BaseObject *GameManager::resolveHandle(platformator::ObjectHandle handle, platformator_detail::ObjectKind kind) const
{
    return registry.get(handle, kind);
}

void GameManager::assignFileId(BaseObject &object)
{
    if (object.getId() < 0)
    {
        if (nextFileId > std::numeric_limits<int>::max())
        {
            throw std::overflow_error("Scene file IDs exhausted");
        }
        object.setId(static_cast<int>(nextFileId++));
    }
    else
    {
        if (BaseObject *found = idToObjectMap.find(object.getId()); found != nullptr && found != &object)
        {
            throw std::invalid_argument("Duplicate registered file ID: " + std::to_string(object.getId()));
        }
        nextFileId = std::max(nextFileId, static_cast<int64_t>(object.getId()) + 1);
    }
}

[[noreturn]] void GameManager::throwCannotMutate() const
{
    if (std::this_thread::get_id() != mainThread)
    {
        throw std::logic_error("Structural mutation is main-thread-only");
    }
    throw std::logic_error("Structural mutation is forbidden during preparation, saving, onDestroy, or shutdown");
}

// ============================================================================
// Simulation Loop & Frame Stepping
// ============================================================================

void GameManager::runSimulationStep(double timeDelta, const std::function<void(double)> &customCallback)
{
    assertIdleMainThread();
    if (!std::isfinite(timeDelta) || timeDelta <= 0)
    {
        throw std::invalid_argument("Simulation timestep must be finite and positive");
    }
    if (simulationStepNumber == std::numeric_limits<std::uint64_t>::max())
    {
        throw std::overflow_error("Simulation step number is exhausted");
    }

    auto stage = [&](Phase next, auto &&work) {
        PhaseGuard guard(*this, next);
        work();
    };

    std::exception_ptr error;
    if (window)
    {
        window->clearDebugObjects();
    }
    PLATFORMATOR_BENCH_FRAME_BEGIN();
    try
    {
        stage(Phase::Starting, [&] { startPendingScripts(); });
        stage(Phase::StepHook, [&] {
            if (customCallback)
            {
                PLATFORMATOR_BENCH_SCOPE(StepHook);
                customCallback(timeDelta);
            }
        });
        stage(Phase::FixedUpdate, [&] { fixedUpdateScriptComponents(timeDelta); });
        stage(Phase::Physics, [&] {
            PLATFORMATOR_BENCH_SCOPE(Physics);
            platformator_detail::runPhysicsWork([&] {
                synchronizeTransforms();
                physicsManager->checkForCollisions();
                physicsManager->reconcileChangedBodies();
                physicsManager->stepDynamics(timeDelta);
                synchronizeTransforms();
            });
        });
        stage(Phase::CollisionDispatch, [&] { physicsManager->handlePendingPhysicsEvents(timeDelta); });
        stage(Phase::Update, [&] { updateScriptComponents(timeDelta); });
        stage(Phase::Animation, [&] { updateAnimatorComponents(timeDelta); });
        stage(Phase::LateUpdate, [&] { lateUpdateScriptComponents(timeDelta); });
    }
    catch (...)
    {
        error = std::current_exception();
    }

    try
    {
        PLATFORMATOR_BENCH_SCOPE(Cleanup);
        audioManager->update(window->isSimulationPaused());
        commitMutations();
    }
    catch (...)
    {
        if (!error)
        {
            error = std::current_exception();
        }
    }

    if (!error)
    {
        ++simulationStepNumber;
    }

    PLATFORMATOR_BENCH_SET_COUNTER(ObjectCount, gameObjects.size());
    PLATFORMATOR_BENCH_FRAME_END();

    if (error)
    {
        std::rethrow_exception(error);
    }
}

void GameManager::loop(const std::function<bool(SDLWindow &)> &ownerThreadService,
                       const std::function<void(std::uint64_t)> &afterSimulationStep)
{
    assertCanMutate();
    if (!isIdle())
    {
        throw std::logic_error("Interactive run requires an idle runtime");
    }
    platformator_detail::SimulationClock clock(FIXED_TIME_STEP, MAXIMUM_CATCH_UP_STEPS);
    auto previous = std::chrono::steady_clock::now();
    while (window->isRunning())
    {
        if (ownerThreadService && !ownerThreadService(*window))
        {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - previous).count();
        previous = now;
        window->handleSDLEvents();
        if (!window->isRunning())
        {
            break;
        }
        const bool paused = window->isSimulationPaused();
        const auto steps = clock.advance(elapsed, paused, paused && window->shouldSimulateFrame());
        for (unsigned i = 0; i < steps && window->isRunning(); ++i)
        {
            window->clearDebugObjects();
            runSimulationStep(FIXED_TIME_STEP);
            if (afterSimulationStep)
            {
                afterSimulationStep(simulationStepNumber);
            }
        }
        if (!window->isRunning())
        {
            window->clearAdvanceFrameRequest();
            break;
        }
        finishRenderedFrame(steps != 0);
        std::this_thread::sleep_until(now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                std::chrono::duration<double>(FRAME_TIME)));
    }
}

bool GameManager::simulateAndRenderFrame(double timeDelta, const std::function<void(double)> &customCallback)
{
    assertIdleMainThread();
    if (!window->isRunning())
    {
        return false;
    }

    window->handleSDLEvents();
    if (!window->isRunning())
    {
        return false;
    }

    struct ClearAdvanceGuard
    {
        SDLWindow *window;
        ~ClearAdvanceGuard()
        {
            window->clearAdvanceFrameRequest();
        }
    } clearAdvanceGuard{window.get()};

    const bool shouldSimulate = window->shouldSimulateFrame();
    if (shouldSimulate)
    {
        window->clearDebugObjects();
        runSimulationStep(timeDelta, customCallback);
    }
    finishRenderedFrame(shouldSimulate);
    return window->isRunning();
}

void GameManager::finishRenderedFrame(bool ranSimulationStep)
{
    // Simulation steps synchronize transforms and update audio themselves.
    // Frames without a step still publish queued transform edits and update audio.
    if (!ranSimulationStep)
    {
        if (!dirtyTransforms.empty())
        {
            synchronizeTransforms();
        }
        audioManager->update(window->isSimulationPaused());
    }
    {
        PhaseGuard renderPhase(*this, Phase::Rendering);
        window->render();
    }
    window->clearAdvanceFrameRequest();
}

// ============================================================================
// Component Subsystem Registration & Script Dispatch
// ============================================================================

void GameManager::registerComponentIdentity(Component *component)
{
    registerIdentity(*component, platformator_detail::componentObjectKind(*component));
}

void GameManager::prepareComponentAttachment(GameObject &object, Component &component, Component *old)
{
    using platformator_detail::reserveForAppend;
    reserveForAppend(reconciliations, old && !old->reconcileQueued ? 2 : 1);
    if (old)
        reserveForAppend(retiredComponents, 1);
    if (component.getType() == RIGID_BODY)
        physicsManager->reserveAttachmentWork(static_cast<Rigidbody *>(old), object.getComponent<Collider>());

    const auto previousNextId = nextFileId;
    const auto previousId = component.id;
    const auto previousLifecycle = component.lifecycle;
    const auto previousOwner = component.getGameObject();
    auto attachmentNextId = previousNextId;
    try
    {
        assignFileId(component);
        attachmentNextId = nextFileId;
        registerComponentIdentity(&component);
        component.setGameObject(&object);
    }
    catch (...)
    {
        if (component.getHandle())
        {
            idToObjectMap.erase(component.getId());
            registry.erase(component);
        }
        component.lifecycle = previousLifecycle;
        component.id = previousId;
        component.gameObject = previousOwner;
        if (nextFileId == attachmentNextId)
            nextFileId = previousNextId;
        throw;
    }
}

void GameManager::notifyComponentAdded(Component *component)
{
    if (!component->getHandle())
    {
        platformator_detail::reserveForAppend(reconciliations, 1);
        registerComponentIdentity(component);
    }
    queueReconciliation(component);
}

void GameManager::setComponentSystemsRegistration(Component *component, bool registered)
{
    switch (component->getType())
    {
    case ComponentType::ANIMATOR:
        membership(animatorComponents, static_cast<Animator *>(component), &Animator::gameManagerIndex, registered);
        break;
    case ComponentType::SCRIPT: {
        auto *script = static_cast<ScriptComponent *>(component);
        if (registered)
        {
            try
            {
                setScriptUpdateLists(script, script->activeUpdateMask);
                queueScriptStart(script);
            }
            catch (...)
            {
                setScriptUpdateLists(script, 0);
                script->callbackEligible = false;
                throw;
            }
        }
        else
        {
            setScriptUpdateLists(script, 0);
        }
        break;
    }
    case ComponentType::AUDIO: {
        auto *audio = static_cast<Audio *>(component);
        if (registered)
        {
            audio->ensureTrack();
            if (audio->getAutoPlay())
            {
                audio->play();
            }
        }
        else
        {
            audio->stop();
        }
        break;
    }
    case ComponentType::COLLIDER:
        if (registered)
            physicsManager->addColliderComponent(static_cast<Collider *>(component));
        else
            physicsManager->removeColliderComponent(static_cast<Collider *>(component));
        break;
    case ComponentType::RIGID_BODY:
        if (registered)
            physicsManager->addRigidBodyComponent(static_cast<Rigidbody *>(component));
        else
            physicsManager->removeRigidBodyComponent(static_cast<Rigidbody *>(component));
        break;
    case ComponentType::SPRITE:
        if (registered)
            window->addSpriteComponent(static_cast<Sprite *>(component));
        else
            window->removeSpriteComponent(static_cast<Sprite *>(component));
        break;
    case ComponentType::CAMERA: {
        auto *camera = static_cast<Camera *>(component);
        if (registered)
            window->setMainCamera(camera);
        else if (window->getMainCamera() == camera)
            window->setMainCamera(nullptr);
        break;
    }
    default:
        break;
    }
}

void GameManager::setScriptUpdateLists(ScriptComponent *script, uint8_t mask)
{
    membership(fixedUpdateScripts, script, &ScriptComponent::fixedUpdateListIndex,
               (mask & BEHAVIOR_UPDATE_FIXED) != 0);
    membership(updateScripts, script, &ScriptComponent::updateListIndex, (mask & BEHAVIOR_UPDATE_FRAME) != 0);
    membership(lateUpdateScripts, script, &ScriptComponent::lateUpdateListIndex, (mask & BEHAVIOR_UPDATE_LATE) != 0);
}

void GameManager::fixedUpdateScriptComponents(double timeDelta)
{
    dispatchScriptUpdate(fixedUpdateScripts, &ScriptComponent::fixedUpdate, timeDelta);
}

void GameManager::updateScriptComponents(double timeDelta)
{
    dispatchScriptUpdate(updateScripts, &ScriptComponent::update, timeDelta);
}

void GameManager::lateUpdateScriptComponents(double timeDelta)
{
    dispatchScriptUpdate(lateUpdateScripts, &ScriptComponent::lateUpdate, timeDelta);
}

void GameManager::updateAnimatorComponents(double timeDelta)
{
    for (Animator *animator : animatorComponents)
    {
        if (!animator->getIsCallbackEligible())
        {
            continue;
        }
        assert(!animator->isRetired() && animator->getGameObject()->getActive());
        animator->update(timeDelta);
    }
}

void GameManager::startPendingScripts()
{
    if (pendingStartScripts.empty())
    {
        return;
    }
    platformator_detail::ActiveReferenceResolver resolver(*this);
    // Callbacks can append or cancel script entries, so retain no queue iterators.
    for (size_t i = 0; i < pendingStartScripts.size(); ++i)
    {
        auto *script = pendingStartScripts[i];
        if (!script) // Canceled queue entry.
        {
            continue;
        }
        script->startPendingBehaviors(resolver);
        if (script->isRegisteredWithSystems())
        {
            setScriptUpdateLists(script, script->activeUpdateMask);
        }
        cancelScriptStart(script);
    }
    pendingStartScripts.clear();
}

void GameManager::queueScriptStart(ScriptComponent *script)
{
    if (script->pendingBehaviors.empty() || script->pendingStartIndex != SIZE_MAX)
    {
        return;
    }
    pendingStartScripts.push_back(script);
    script->pendingStartIndex = pendingStartScripts.size() - 1;
}

void GameManager::cancelScriptStart(ScriptComponent *script)
{
    // Do not swap-remove: this can be called while startPendingScripts() iterates by index.
    const auto index = script->pendingStartIndex;
    if (index == SIZE_MAX)
    {
        return;
    }
    pendingStartScripts[index] = nullptr;
    script->pendingStartIndex = SIZE_MAX;
}

