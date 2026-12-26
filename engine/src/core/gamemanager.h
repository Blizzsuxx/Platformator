#pragma once

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "assets/assetstore.h"
#include "audio/audiomanager.h"
#include "core/flatmap.h"
#include "core/objectregistry.h"
#include "core/proceduralstorage.h"
#include "physics/physicsmanager.h"
#include "platformator/debugsettings.h"
#include "platformator/scene.h"
#include "platformator/windowsettings.h"
#include "rendering/sdlwindow.h"

class Animator;
class ScriptComponent;

namespace platformator {
class Runtime;
}  // namespace platformator

namespace platformator_detail {
class RuntimeAccess;
}  // namespace platformator_detail

namespace platformator_editor_detail {
class EditorPreviewAccess;
}

enum class CommitPoint { Immediate, AfterStep };

class GameManager {
    friend class SceneBuildContext;
    friend class platformator_detail::TemplateResource;
    friend class platformator::Runtime;
    friend class platformator_detail::AssetStore;
    friend class platformator_detail::RuntimeAccess;
    friend class GameObject;
    friend class Collider;
    friend class ScriptComponent;
    friend class PhysicsManager;
    friend class platformator_editor_detail::EditorPreviewAccess;

   public:
    enum class Phase {
        Idle,
        Simulation,
        MutationCommit,
        PreparingScene,
        DestructionCallbacks,
        Rendering,
        Saving,
        Failed,
        Shutdown
    };

    GameManager(const GameManager&) = delete;
    GameManager& operator=(const GameManager&) = delete;

    GameManager(const WindowSettings& windowSettings, const DebugSettings& debugSettings);
    ~GameManager();

    void assertCanMutate() const {
        if (std::this_thread::get_id() != mainThread || isInFailedRecovery() ||
            phase == Phase::Shutdown || phase == Phase::PreparingScene ||
            phase == Phase::DestructionCallbacks || phase == Phase::Saving) {
            throwCannotMutate();
        }
    }

    void commitMutationsAndSceneChanges(CommitPoint point = CommitPoint::Immediate);
    void flushIfIdle();
    void shutdown();
    void clearObjects();
    void requestScene(std::optional<std::string> path);

    bool isIdle() const {
        return phase == Phase::Idle;
    }

    // ------------------------------------------------------------------------
    // Object Queries & Subsystem Access
    // ------------------------------------------------------------------------
    BaseObject* resolveHandle(platformator::ObjectHandle handle,
                              platformator_detail::ObjectKind kind) const;
    BaseObject* getObjectById(int id) const;
    GameObject* getGameObject(const std::string& name) const;
    std::vector<GameObject*> collectRootObjects() const;
    GameObject* createGameObject();
    void destroyGameObject(GameObject* gameObject);
    SDLWindow* getWindow() const;
    AudioManager* getAudioManager() const;

    // ------------------------------------------------------------------------
    // Simulation Loop & Stepping
    // ------------------------------------------------------------------------
    void loop(const std::function<bool(SDLWindow&)>& ownerThreadService = {},
              const std::function<void(std::uint64_t)>& afterSimulationStep = {});
    void simulateFrame(double timeDelta, const std::function<void(double)>& customCallback = {});
    bool simulateAndRenderFrame(double timeDelta,
                                const std::function<void(double)>& customCallback = {});

    // ------------------------------------------------------------------------
    // Assets & Scenes
    // ------------------------------------------------------------------------
    platformator_detail::AssetStore& assetStore() noexcept {
        return assets;
    }

    const std::string& getCurrentSceneFilePath() const noexcept {
        return currentSceneFilePath;
    }

    void setCurrentSceneFilePath(std::string path) noexcept {
        currentSceneFilePath = std::move(path);
    }

    void loadScene(const Scene& scene);
    std::filesystem::path saveScene(const Scene& scene,
                                    const std::vector<GameObject*>* roots = nullptr);

   private:
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    friend struct GridUnwindTestAccess;
#endif
    class PhaseGuard {
       public:
        PhaseGuard(GameManager& manager, Phase next, bool allowFromFailed = false)
            : manager(manager), previous(manager.phase) {
            if (!allowFromFailed && manager.isInFailedRecovery()) {
                manager.phase = Phase::Failed;
                manager.throwCannotMutate();
            }
            manager.phase = next;
        }

        ~PhaseGuard() {
            if (manager.phase != Phase::Failed && manager.phase != Phase::Shutdown) {
                manager.phase = previous;
            }
        }

       private:
        GameManager& manager;
        Phase previous;
    };

    struct SceneRequest {
        // A null path requests clearing; no pending request means no scene work.
        std::optional<std::string> path;
    };

    struct AdvanceRequestGuard {
        SDLWindow& window;

        ~AdvanceRequestGuard() {
            window.clearAdvanceFrameRequest();
        }
    };

    // ------------------------------------------------------------------------
    // Runtime State
    // ------------------------------------------------------------------------
    Phase phase = Phase::Idle;
    std::thread::id mainThread = std::this_thread::get_id();
    platformator_detail::ObjectRegistry registry;
    std::uint64_t simulationStepNumber = 0;

    std::optional<SceneRequest> pendingSceneRequest;
    std::string currentSceneFilePath;
    int64_t nextFileId = 0;

    // Procedural typed storage pools (declared before subsystems/entities so blocks outlive all
    // managed objects during reverse-order destruction).
    platformator_detail::ProceduralStorage proceduralStorage;

    // Owned subsystems
    std::unique_ptr<SDLWindow> window;
    std::unique_ptr<AudioManager> audioManager;
    std::unique_ptr<PhysicsManager> physicsManager;
    platformator_detail::AssetStore assets;

    // Registered objects & per-phase dispatch lists
    std::vector<GameObject*> gameObjects;
    std::vector<Animator*> animatorComponents;
    std::vector<ScriptComponent*> fixedUpdateScripts;
    std::vector<ScriptComponent*> updateScripts;
    std::vector<ScriptComponent*> lateUpdateScripts;
    platformator_detail::FlatIdMap idToObjectMap;

    // Deferred mutation queues (drained by commitMutationsAndSceneChanges)
    std::vector<Component*> pendingPhysicsComponents;
    std::vector<Component*> pendingOtherComponents;
    bool hasRetiringScripts = false;
    std::vector<Component*> retiredComponents;
    std::vector<GameObject*> gameObjectsToDelete;
    std::vector<ScriptComponent*> pendingStartScripts;
    size_t cancelledStarts = 0;
    std::vector<GameObject*> dirtyTransforms;
    uint64_t transformStamp = 0;
    std::vector<GameObject*> transformStack;

    // AssetStore helpers
    void tagAssetRuntime(platformator_detail::AssetResource& asset) const;

    // Object & scene lifecycle
    void assignFileId(BaseObject& object);
    void registerIdentity(BaseObject& object, platformator_detail::ObjectKind kind);
    bool isInFailedRecovery() const noexcept {
        return phase == Phase::Failed || (physicsManager && physicsManager->hasFailedTransaction());
    }
    void ensureNotFailed();
    void assertIdleMainThread() const;
    void createMainCameraIfNoMainCameraExists();
    [[noreturn]] void throwCannotMutate() const;
    void registerGameObject(GameObject& object);
    void registerGameObjectSubtree(
        std::span<platformator_detail::ProceduralStorage::Owned<GameObject>> subtree);
    void removeGameObject(GameObject* gameObject);
    void retireGameObjectNode(GameObject* node);
    void clearAllSceneObjects(std::exception_ptr& error);
    void retireSceneComponent(Component* component);
    void commitLocalMutations(CommitPoint point);
    void commitSceneTransition(SceneRequest selected, CommitPoint point);
    void drainPendingMutations(std::exception_ptr& error, CommitPoint point);

    static bool isPhysicsComponent(ComponentType type) noexcept {
        return type == COLLIDER || type == RIGID_BODY;
    }

    void reconcileComponents(std::vector<Component*>& queue);
    void drainRetirements(std::exception_ptr& error,
                          std::span<GameObject* const> extraObjects = {});
    void deliverRetirementDestructionCallbacks(std::exception_ptr& error,
                                               std::span<GameObject* const> extraObjects = {});
    void deleteRetiredEntities(std::span<GameObject* const> extraObjects = {});
    void retireComponentIdentity(Component* component);
    template <typename Fn>
    void forEachRetiredObject(std::span<GameObject* const> extraObjects, Fn&& fn) const;

    // Component subsystem registration
    static bool wantsSystemRegistration(const Component& component);
    void prepareComponentAttachment(GameObject& object, Component& component, Component* old);
    void queueReconciliation(Component* component);
    void retireComponent(Component* component);
    void setScriptUpdateLists(ScriptComponent* script, uint8_t mask);
    void registerComponent(Component* component);
    void unregisterComponent(Component* component);

    // Transform synchronization
    void queueTransform(GameObject* object);
    bool hasPendingTransforms() const noexcept {
        return !dirtyTransforms.empty();
    }
    void synchronizeTransforms();
    static bool hasDirtyAncestor(GameObject* object, uint64_t cleanStamp) noexcept;
    void synchronizeSubtree(GameObject* object);
    void synchronizeNode(GameObject* node);
    bool isSpriteVisibilityDirty() const noexcept {
        return window->isSpriteVisibilityDirty();
    }

    bool hasRegisteredSprites() const noexcept {
        return window->hasRegisteredSprites();
    }
    void invalidateSpriteVisibility(const GameObject& object) noexcept;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    enum class SpriteVisibilityResult : uint8_t { AlreadyDirty, NoSprite, Invalidated };
    SpriteVisibilityResult invalidateSpriteVisibilityTracked(const GameObject& object) noexcept;
#endif

    // Simulation step & script dispatch
    static void assertValidTimeDelta(double timeDelta);
    void runSimulationStep(double timeDelta,
                           const std::function<void(double)>& customCallback = {});
    void runFixedUpdate(double timeDelta);
    void runUpdate(double timeDelta);
    void runLateUpdate(double timeDelta);
    void updateWithoutSimulation();
    void renderFrame();
    PhysicsManager* getPhysicsManager() const;
    void updateAnimatorComponents(double timeDelta);
    void startPendingScripts();
    void queueScriptStart(ScriptComponent* script);
    void cancelScriptStart(ScriptComponent* script);
};
