#pragma once

#include "buildconfig.h"

#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
#include <chrono>
#endif
#include <vector>

#include <Eigen/Dense>
#include <SDL3/SDL.h>

#include "platformator/debugsettings.h"

class BoxCollider;
class CircleCollider;
class Collision;
struct GridCellKey;

namespace platformator_detail
{
struct SpriteRenderView;
}

#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
class DebugObject
{
  public:
    DebugObject(std::vector<Eigen::Vector2f> vertices, Uint8 r, Uint8 g, Uint8 b, Uint8 a, bool closed = true);

    std::vector<Eigen::Vector2f> vertices;
    Uint8 r, g, b, a;
    bool closed;
};
#endif

class DebugDraw
{
  public:
    static DebugDraw &getInstance()
    {
        static DebugDraw instance;
        return instance;
    }

    DebugDraw(const DebugDraw &) = delete;
    DebugDraw &operator=(const DebugDraw &) = delete;

    void addBoxColliderDebugObject(const BoxCollider &collider);
    void addCircleColliderDebugObject(const CircleCollider &collider);
    void addGridCellDebugObject(const GridCellKey &cellKey);
    void addCollisionDebugObject(const Collision &collision);
    void collectPhysicsDebugObjects();
    void setSettings(const DebugSettings &debugSettings);

    void clearDebugObjects();

    void toggleShowColliders();
    void toggleShowCollisionPoints();
    void toggleShowCollisionNormals();
    void toggleShowGridCells();
    void toggleShowFps();

    bool isShowingColliders() const noexcept;
    bool isShowingGridCells() const noexcept;

  private:
#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
    DebugDraw();
#else
    DebugDraw() = default;
#endif
    ~DebugDraw() = default;

    void render(SDL_Renderer *renderer, const platformator_detail::SpriteRenderView &view);

#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
    void addDebugObject(std::vector<Eigen::Vector2f> &&vertices, Uint8 r, Uint8 g, Uint8 b, Uint8 a, bool closed);
    void addPhysicsDebugObject(std::vector<Eigen::Vector2f> &&vertices, Uint8 r, Uint8 g, Uint8 b, Uint8 a,
                               bool closed);
    void resetFpsSampling(bool clearDisplayed) noexcept;
    void renderFpsOverlay(SDL_Renderer *renderer);

    std::vector<DebugObject> debugObjectsBuffer;
    std::vector<DebugObject> physicsDebugObjectsBuffer;

    bool showColliders;
    bool showCollisionPoints;
    bool showCollisionNormals;
    bool showGridCells;
    bool showFps;

    bool hasLastFrameTime;
    std::chrono::steady_clock::time_point lastFrameTime;
    double fpsSampleAccumSeconds;
    int fpsSampleFrames;
    double displayedFps;
    double displayedFrameMs;
#endif

    friend class SDLWindow;
};

#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
inline bool DebugDraw::isShowingColliders() const noexcept
{
    return showColliders;
}

inline bool DebugDraw::isShowingGridCells() const noexcept
{
    return showGridCells;
}
#else
inline void DebugDraw::addBoxColliderDebugObject(const BoxCollider &) {}
inline void DebugDraw::addCircleColliderDebugObject(const CircleCollider &) {}
inline void DebugDraw::addGridCellDebugObject(const GridCellKey &) {}
inline void DebugDraw::addCollisionDebugObject(const Collision &) {}
inline void DebugDraw::collectPhysicsDebugObjects() {}
inline void DebugDraw::setSettings(const DebugSettings &) {}
inline void DebugDraw::clearDebugObjects() {}
inline void DebugDraw::toggleShowColliders() {}
inline void DebugDraw::toggleShowCollisionPoints() {}
inline void DebugDraw::toggleShowCollisionNormals() {}
inline void DebugDraw::toggleShowGridCells() {}
inline void DebugDraw::toggleShowFps() {}
inline bool DebugDraw::isShowingColliders() const noexcept { return false; }
inline bool DebugDraw::isShowingGridCells() const noexcept { return false; }
inline void DebugDraw::render(SDL_Renderer *, const platformator_detail::SpriteRenderView &) {}
#endif
