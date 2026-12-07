#pragma once

#include "assets/assetstore.h"
#include "audio/audiomanager.h"
#include "core/flatmap.h"
#include "core/objectregistry.h"
#include "physics/physicsmanager.h"
#include "platformator/debugsettings.h"
#include "platformator/scene.h"
#include "platformator/windowsettings.h"
#include "rendering/sdlwindow.h"

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

class Animator;
class Asset;
class Behavior;
class ScriptComponent;

namespace platformator
{
class Runtime;
} // namespace platformator

namespace platformator_detail
{
class RuntimeAccess;
} // namespace platformator_detail

namespace platformator_editor_detail
{
class EditorPreviewAccess;
}

class GameManager
{
    friend class SceneBuildContext;
    friend class Template;
    friend class platformator::Runtime;
    friend class platformator_detail::AssetStore;
    friend class platformator_detail::RuntimeAccess;
    friend class GameObject;
    friend class Collider;
    friend class ScriptComponent;
    friend class PhysicsManager;
    friend class platformator_editor_detail::EditorPreviewAccess;

  public:
    enum class Phase
    {
        Idle,
        Starting,
        StepHook,
        FixedUpdate,
        Physics,
        CollisionDispatch,
        Update,
        Animation,
        LateUpdate,
        MutationCommit,
        PreparingScene,
        DestructionCallbacks,
        Rendering,
        Saving,
        Shutdown
    };

    class PhaseGuard
    {
      public:
        PhaseGuard(GameManager &manager, Phase next) : manager(manager), previous(manager.phase)
        {
            manager.phase = next;
        }

        ~PhaseGuard()
        {
            manager.phase = previous;
        }

      private:
        GameManager &manager;
        Phase previous;
    };

    GameManager(const GameManager &) = delete;
    GameManager &operator=(const GameManager &) = delete;

    GameManager(const WindowSettings &windowSettings, const DebugSettings &debugSettings);
    ~GameManager();

    void assertCanMutate() const
    {
        if (std::this_thread::get_id() != mainThread || shuttingDown || phase == Phase::PreparingScene ||
            phase == Phase::DestructionCallbacks || phase == Phase::Saving)
        {
            throwCannotMutate();
        }
    }
    void commitLocalMutations(bool flushGrid = true);
    void commitMutations(bool flushGrid = true);
    void flushIfIdle();
    void shutdown();
    void clearObjects();
    void requestScene(std::optional<std::string> path);

    bool isIdle() const
    {
        return phase == Phase::Idle;
    }

    // ------------------------------------------------------------------------
    // Object Queries & Subsystem Access
    // ------------------------------------------------------------------------
    BaseObject *resolveHandle(platformator::ObjectHandle handle, platformator_detail::ObjectKind kind) const;
    BaseObject *getObjectById(int id) const;
    GameObject *getGameObject(const std::string &name) const;
    std::vector<GameObject *> collectRootObjects() const;
    GameObject *createGameObject();
    void destroyGameObject(GameObject *gameObject);
    SDLWindow *getWindow() const;
    AudioManager *getAudioManager() const;

    // ------------------------------------------------------------------------
    // Simulation Loop & Stepping
    // ------------------------------------------------------------------------
    void loop(const std::function<bool(SDLWindow &)> &ownerThreadService = {},
              const std::function<void(std::uint64_t)> &afterSimulationStep = {});
    void runSimulationStep(double timeDelta, const std::function<void(double)> &customCallback = {});
    bool simulateAndRenderFrame(double timeDelta, const std::function<void(double)> &customCallback = {});

    // ------------------------------------------------------------------------
    // Assets & Scenes
    // ------------------------------------------------------------------------
    platformator_detail::AssetStore &assetStore() noexcept
    {
        return assets;
    }

    const std::string &getCurrentSceneFilePath() const noexcept
    {
        return currentSceneFilePath;
    }
    void setCurrentSceneFilePath(std::string path) noexcept
    {
        currentSceneFilePath = std::move(path);
    }

    void loadScene(const Scene &scene);
    std::filesystem::path saveScene(const Scene &scene, const std::vector<GameObject *> *roots = nullptr);

  private:
    struct SceneRequest
    {
        // A null path requests clearing; no pending request means no scene work.
        std::optional<std::string> path;
    };

    struct AdvanceRequestGuard
    {
        SDLWindow &window;
        ~AdvanceRequestGuard() { window.clearAdvanceFrameRequest(); }
    };

    // ------------------------------------------------------------------------
    // Runtime State
    // ------------------------------------------------------------------------
    Phase phase = Phase::Idle;
    std::thread::id mainThread = std::this_thread::get_id();
    platformator_detail::ObjectRegistry registry;
    bool shutdownComplete = false;
    bool shuttingDown = false;
    std::uint64_t simulationStepNumber = 0;

    std::optional<SceneRequest> pendingSceneRequest;
    std::string currentSceneFilePath;
    int64_t nextFileId = 0;

    // Owned subsystems
    std::unique_ptr<SDLWindow> window;
    std::unique_ptr<AudioManager> audioManager;
    std::unique_ptr<PhysicsManager> physicsManager;
    platformator_detail::AssetStore assets;

    // Registered objects & per-phase dispatch lists
    std::vector<GameObject *> gameObjects;
    std::vector<Animator *> animatorComponents;
    std::vector<ScriptComponent *> fixedUpdateScripts;
    std::vector<ScriptComponent *> updateScripts;
    std::vector<ScriptComponent *> lateUpdateScripts;
    platformator_detail::FlatIdMap idToObjectMap;

    // Deferred mutation queues (drained by commitMutations)
    std::vector<Component *> reconciliations;
    std::vector<Component *> reconciliationDrain;
    std::vector<Component *> retiredComponents;
    std::vector<GameObject *> gameObjectsToDelete;
    std::vector<ScriptComponent *> pendingStartScripts;
    std::vector<GameObject *> dirtyTransforms;
    uint64_t transformStamp = 0;
    std::vector<GameObject *> transformStack;
    std::vector<GameObject *> destroySubtree;

    // AssetStore helpers
    void tagAssetRuntime(Asset &asset) const;
    void loadTemplateDocument(Template &tpl, const nlohmann::json &document);

    // Object & scene lifecycle
    void assignFileId(BaseObject &object);
    void registerIdentity(BaseObject &object, platformator_detail::ObjectKind kind);
    void assertIdleMainThread() const;
    void createMainCameraIfNoMainCameraExists();
    [[noreturn]] void throwCannotMutate() const;
    void registerGameObject(GameObject &object);
    void registerGameObjectSubtree(std::span<GameObject *const> subtree);
    void removeGameObject(GameObject *gameObject);
    void retireGameObjectNode(GameObject *node);
    void startDeletingGameObject(GameObject *gameObject);
    void clearAllSceneObjects(std::exception_ptr &error);
    static void silenceComponent(Component *component);
    void silenceObjectComponents(GameObject *object, bool retire);
    void commitSceneTransition(SceneRequest selected, bool flushGrid = true);
    void reconcilePending(std::exception_ptr &error, bool flushGrid = true);
    void reconcilePhysicsBeforeStep();
    void drainPhysicsReconciliations(std::vector<Component *> &pending);
    void drainRetirements(std::exception_ptr &error, const std::vector<GameObject *> *extraObjects = nullptr);
    void deliverRetirementDestructionCallbacks(std::exception_ptr &error,
                                               const std::vector<GameObject *> *extraObjects = nullptr);
    void deleteRetiredEntities(const std::vector<GameObject *> *extraObjects = nullptr);
    void detachAndEraseComponent(Component *component);
    void runDestructionCallbacks(ScriptComponent *script, std::exception_ptr &error);
    static void destroyBehavior(Behavior *behavior, std::exception_ptr &error);
    template <typename Fn> void forEachRetiredObject(const std::vector<GameObject *> *extraObjects, Fn &&fn) const;

    // Component subsystem registration
    static bool wantsSystemRegistration(const Component &component);
    void notifyComponentAdded(Component *component);
    void registerComponentIdentity(Component *component);
    void prepareComponentAttachment(GameObject &object, Component &component, Component *old);
    void queueReconciliation(Component *component);
    void retireComponent(Component *component);
    void setScriptUpdateLists(ScriptComponent *script, uint8_t mask);
    void setComponentSystemsRegistration(Component *component, bool registered);
    bool reconcilePhysicsRegistration(Component *component);

    // Transform synchronization
    void queueTransform(GameObject *object);
    void cancelTransform(GameObject *object);
    void synchronizeTransforms();
    static bool hasDirtyAncestor(GameObject *object, uint64_t cleanStamp) noexcept;
    void synchronizeSubtree(GameObject *object);
    void synchronizeNode(GameObject *node);
    void invalidateSpriteVisibility(const GameObject &object) noexcept;

    // Simulation step & script dispatch
    void runPhysicsStep(double timeDelta);
    void finishRenderedFrame(bool ranSimulationStep);
    PhysicsManager *getPhysicsManager() const;
    template <typename MemberFn>
    static void dispatchScriptUpdate(const std::vector<ScriptComponent *> &scripts, MemberFn fn, double timeDelta);
    void updateAnimatorComponents(double timeDelta);
    void startPendingScripts();
    void queueScriptStart(ScriptComponent *script);
    void cancelScriptStart(ScriptComponent *script);

    const std::vector<GameObject *> &getGameObjects() const;
};
