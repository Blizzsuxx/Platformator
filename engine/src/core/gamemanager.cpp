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
struct ClearAdvanceRequest
{
    SDLWindow &window;
    ~ClearAdvanceRequest() { window.clearAdvanceFrameRequest(); }
};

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
    registry.add(object, kind);
    idToObjectMap.insertOrAssign(object.getId(), &object);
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

    for (GameObject *obj : subtree)
    {
        assignFileId(*obj);
        gameObjects.push_back(obj);
        obj->setGameManagerIteratorIndex(gameObjects.size() - 1);
        registerIdentity(*obj, platformator_detail::ObjectKind::GameObject);
        for (Component *component : obj->components)
        {
            if (component != nullptr)
            {
                assignFileId(*component);
                notifyComponentAdded(component);
            }
        }
    }
}

void GameManager::removeGameObject(GameObject *gameObject)
{
    if (!gameObject->getIsRegisteredInGameManager())
    {
        return;
    }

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
        retireNode(gameObject);
        return;
    }

    destroySubtree.clear();
    transformStack.clear();
    transformStack.push_back(gameObject);
    while (!transformStack.empty())
    {
        GameObject *node = transformStack.back();
        transformStack.pop_back();
        if (!node->getIsRegisteredInGameManager())
        {
            continue;
        }
        destroySubtree.push_back(node);
        const auto &children = node->getChildren();
        for (auto it = children.rbegin(); it != children.rend(); ++it)
        {
            transformStack.push_back(*it);
        }
    }

    // Reverse pre-order detaches and retires every descendant before its parent.
    for (auto it = destroySubtree.rbegin(); it != destroySubtree.rend(); ++it)
    {
        retireNode(*it);
    }
    destroySubtree.clear();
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

    auto stage = [&](Phase next, auto &&work) {
        PhaseGuard guard(*this, next);
        work();
    };

    std::exception_ptr error;
    window->clearDebugObjects();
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
                reconcilePhysicsBeforeStep();
                if (!physicsManager->getGrid().getPendingNarrowPhasePairs()->empty() &&
                    (!dirtyTransforms.empty() || physicsManager->getGrid().hasPendingOperations()))
                {
                    // Idle setup added overlapping colliders and then moved them before the first step.
                    synchronizeTransforms();
                    physicsManager->checkForCollisions();
                    physicsManager->advanceEventStage();
                }
                else
                {
                    physicsManager->prepareForSolve();
                }
                physicsManager->advanceBodies(timeDelta);
                synchronizeTransforms();
                physicsManager->checkForCollisions();
                physicsManager->finishStep(timeDelta);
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
        commitMutations(/*flushGrid=*/false);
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
        const ClearAdvanceRequest clearAdvance{*window};
        const bool paused = window->isSimulationPaused();
        const auto steps = clock.advance(elapsed, paused, paused && window->shouldSimulateFrame());
        for (unsigned i = 0; i < steps && window->isRunning(); ++i)
        {
            runSimulationStep(FIXED_TIME_STEP);
            if (afterSimulationStep)
            {
                afterSimulationStep(simulationStepNumber);
            }
        }
        if (!window->isRunning())
        {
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

    const ClearAdvanceRequest clearAdvance{*window};

    const bool shouldSimulate = window->shouldSimulateFrame();
    if (shouldSimulate)
    {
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
}

// ============================================================================
// Component Subsystem Registration & Script Dispatch
// ============================================================================

void GameManager::registerComponentIdentity(Component *component)
{
    registerIdentity(*component, platformator_detail::componentObjectKind(*component));
}

void GameManager::prepareComponentAttachment(GameObject &object, Component &component, Component *)
{
    assignFileId(component);
    registerComponentIdentity(&component);
    component.setGameObject(&object);
}

void GameManager::notifyComponentAdded(Component *component)
{
    if (!component->getHandle())
    {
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
            setScriptUpdateLists(script, script->activeUpdateMask);
            queueScriptStart(script);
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
        if (script->isRegisteredWithSystems() && script->canDispatch())
        {
            setScriptUpdateLists(script, script->activeUpdateMask);
        }
        cancelScriptStart(script);
    }
    pendingStartScripts.clear();
}

void GameManager::queueScriptStart(ScriptComponent *script)
{
    if (script->pendingBehaviors.empty() || script->pendingStartIndex != ScriptComponent::INVALID_LIST_INDEX)
    {
        return;
    }
    pendingStartScripts.push_back(script);
    script->pendingStartIndex = static_cast<uint32_t>(pendingStartScripts.size() - 1);
}

void GameManager::cancelScriptStart(ScriptComponent *script)
{
    // Do not swap-remove: this can be called while startPendingScripts() iterates by index.
    const auto index = script->pendingStartIndex;
    if (index == ScriptComponent::INVALID_LIST_INDEX)
    {
        return;
    }
    pendingStartScripts[index] = nullptr;
    script->pendingStartIndex = ScriptComponent::INVALID_LIST_INDEX;
}

