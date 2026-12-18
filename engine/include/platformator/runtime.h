#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platformator/assets.h"
#include "platformator/collisiontypes.h"
#include "platformator/objecthandle.h"
#include "platformator/runtimeoptions.h"

class BaseObject;
class Camera;
class GameManager;
class GameObject;
class Scene;
class PathManager;

namespace platformator_detail {
class RuntimeAccess;
}

namespace platformator {
class Runtime {
   public:
    explicit Runtime(const RuntimeOptions& runtimeOptions = RuntimeOptions{});
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    ~Runtime();

    // --- Active instance & paths -------------------------------------------
    static Runtime& current();
    static Runtime* tryGetCurrent();
    uint64_t getRuntimeSerial() const;
    const std::filesystem::path& getAssetRoot() const;

    // --- Objects & scenes --------------------------------------------------
    GameObject* createGameObject();
    void destroyGameObject(GameObject* gameObject);
    // clearScene and loadScene commit immediately when idle. During a step they
    // defer to cleanup. The request variants always defer, and the last request wins.
    void clearScene();
    void requestClearScene();
    void requestLoadScene(const std::string& sceneFilePath);
    GameObject* getGameObject(const std::string& name) const;
    const std::vector<GameObject*>& getAllGameObjects() const;
    BaseObject* getObjectById(int id) const;
    BaseObject* resolveHandle(ObjectHandle handle, platformator_detail::ObjectKind kind) const;
    Camera* getMainCamera() const;
    void createMainCameraIfNoMainCameraExists();
    void loadScene(const Scene& scene);
    void loadScene(const std::string& sceneFilePath);
    void saveScene(const Scene& scene);
    void saveScene();
    void saveScene(const std::string& sceneFilePath);

    // --- Asset loading -----------------------------------------------------
    // Nonempty asset requests must exist and load successfully; failures throw.
    // Copies share one cached resource until the last value is released. Runtime
    // shutdown invalidates outstanding values before destroying the SDL backends.
    AnimationClip loadAnimationClip(const std::string& filePath) const;
    AudioClip loadAudio(const std::string& filePath) const;
    Template loadTemplate(const std::string& filePath) const;
    Texture loadTexture(const std::string& filePath) const;

    // --- Execution & stepping ----------------------------------------------
    // Stop and release all independent fire-and-forget tracks.
    void stopTransientAudio();
    void run();
    // Runs the normal interactive loop and invokes a bounded, nonblocking
    // owner-thread service before each frame.
    void runWithOwnerService(const std::function<bool()>& ownerThreadService);
    // Original spelling retained for existing callers.
    void run_with_owner_service(const std::function<bool()>& ownerThreadService);
    void simulateFrame(double timeDelta);
    bool simulateAndRenderFrame(double timeDelta);
    // Both hooks run after pending scripts start and before fixedUpdate and physics.
    void simulateFrameWithCustomCallback(double timeDelta,
                                         const std::function<void(double)>& prePhysicsStepHook);
    bool simulateAndRenderFrameWithCustomCallback(
        double timeDelta, const std::function<void(double)>& prePhysicsStepHook);

    // --- Input, window & renderer ------------------------------------------
    // Poll native or embedded Game view input. Call on the runtime owner thread.
    bool isKeyDown(SDL_Scancode key) const;
    SDL_MouseButtonFlags getMouseState(float* x = nullptr, float* y = nullptr) const;
    SDL_Window* getWindowHandle() const;
    SDL_Renderer* getRenderer() const;
    // On the runtime owner thread, queue a PNG of the next rendered frame.
    // Returns false if the request cannot be queued. Save failures are logged by SDL.
    bool requestScreenshot(std::string path);
    SDL_Color getClearColor() const;
    void setClearColor(const SDL_Color& color);
    void setClearColor(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255);

    // --- Physics queries ---------------------------------------------------
    // Queries the last published Grid, AABB, and collider geometry (raycast
    // itself is read-only and does not flush pending edits).
    // Each simulation step publishes geometry after solving and integration, so
    // CollisionDispatch, Update, LateUpdate, afterSimulationStep, and owner-thread
    // callers after simulateFrame* / simulateAndRenderFrame* see fresh post-solve
    // geometry. Pending edits publish before solving to refresh solver contacts.
    // New or moved colliders written in Update/LateUpdate publish on the next step.
    // Retired or deactivated colliders are unbound immediately at step cleanup.
    // Idle structural edits publish immediately, leaving unrelated late edits queued.
    // Scene replacement publishes the new scene in full.
    // Thread-safe for concurrent read-only queries on a stable scene while no mutations occur.
    std::optional<RaycastHit> raycast(const Eigen::Vector2f& origin,
                                      const Eigen::Vector2f& direction, float maxDistance,
                                      uint64_t collisionMask = ~uint64_t{0},
                                      bool includeTriggers = false) const;
    bool raycast(const Eigen::Vector2f& origin, const Eigen::Vector2f& direction, float maxDistance,
                 RaycastHit& outHit, uint64_t collisionMask = ~uint64_t{0},
                 bool includeTriggers = false) const;
    std::vector<RaycastHit> raycastAll(const Eigen::Vector2f& origin,
                                       const Eigen::Vector2f& direction, float maxDistance,
                                       uint64_t collisionMask = ~uint64_t{0},
                                       bool includeTriggers = false) const;

   private:
    friend class platformator_detail::RuntimeAccess;

    static std::atomic<Runtime*>& activeRuntime();

    std::unique_ptr<PathManager> paths;
    std::unique_ptr<GameManager> gameManager;
    uint64_t smokeStepLimit = 0;
};
}  // namespace platformator

#include "platformator/runner.h"
