#pragma once

#include "buildconfig.h"

#if PLATFORMATOR_ENABLE_DEBUG_DRAW
#include <chrono>
#endif
#include <SDL3/SDL.h>

#include <Eigen/Dense>
#include <vector>

#include "platformator/debugsettings.h"

class BoxCollider;
class CircleCollider;
class Collision;
struct GridCellKey;

namespace platformator_detail {
struct SpriteRenderView;
}

class DebugDraw {
   public:
    static DebugDraw& getInstance() {
        static DebugDraw instance;
        return instance;
    }

    DebugDraw(const DebugDraw&) = delete;
    DebugDraw& operator=(const DebugDraw&) = delete;

    void addCollisionDebugObject(const Collision& collision);
    void collectPhysicsDebugObjects();
    void setSettings(const DebugSettings& debugSettings);

    void clearDebugObjects();

    void toggleShowColliders();
    void toggleShowCollisionPoints();
    void toggleShowCollisionNormals();
    void toggleShowGridCells();
    void toggleShowFps();

   private:
    DebugDraw() = default;
    ~DebugDraw() = default;

    void render(SDL_Renderer* renderer, const platformator_detail::SpriteRenderView& view);

#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    struct DebugObject {
        std::vector<Eigen::Vector2f> vertices;
        Uint8 r = 0, g = 0, b = 0, a = 0;
        bool closed = true;
    };

    void addBoxColliderDebugObject(const BoxCollider& collider);
    void addCircleColliderDebugObject(const CircleCollider& collider);
    void addGridCellDebugObject(const GridCellKey& cellKey, float cellSize);
    void resetFpsSampling(bool clearDisplayed) noexcept;
    void renderFpsOverlay(SDL_Renderer* renderer);

    std::vector<DebugObject> debugObjectsBuffer;
    std::vector<DebugObject> physicsDebugObjectsBuffer;
    std::vector<SDL_FPoint> linePoints;

    bool showColliders = false;
    bool showCollisionPoints = false;
    bool showCollisionNormals = false;
    bool showGridCells = false;
    bool showFps = false;

    bool hasLastFrameTime = false;
    std::chrono::steady_clock::time_point lastFrameTime{};
    double fpsSampleAccumSeconds = 0.0;
    int fpsSampleFrames = 0;
    double displayedFps = 0.0;
    double displayedFrameMs = 0.0;
#endif

    friend class SDLWindow;
};

#if !PLATFORMATOR_ENABLE_DEBUG_DRAW
inline void DebugDraw::addCollisionDebugObject(const Collision&) {}

inline void DebugDraw::collectPhysicsDebugObjects() {}

inline void DebugDraw::setSettings(const DebugSettings&) {}

inline void DebugDraw::clearDebugObjects() {}

inline void DebugDraw::toggleShowColliders() {}

inline void DebugDraw::toggleShowCollisionPoints() {}

inline void DebugDraw::toggleShowCollisionNormals() {}

inline void DebugDraw::toggleShowGridCells() {}

inline void DebugDraw::toggleShowFps() {}

inline void DebugDraw::render(SDL_Renderer*, const platformator_detail::SpriteRenderView&) {}
#endif
