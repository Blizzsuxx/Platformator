#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <functional>

#include "platformator/camera.h"
#include "platformator/debugsettings.h"
#include "rendering/debugdraw.h"
#include "rendering/spriterenderer.h"
#include "platformator/windowsettings.h"

class AudioManager;
class Sprite;

class SDLWindow
{
  public:
    struct RenderCullingPolicy
    {
        platformator_detail::RenderCullingMode requestedMode = platformator_detail::RenderCullingMode::CachedLinear;
        platformator_detail::RenderCullingMode effectiveMode = platformator_detail::RenderCullingMode::CachedLinear;
        bool cullingEnabled = true;
        bool headless = false;
    };

#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    using BenchmarkSpriteOrderMode = platformator_detail::SpriteRenderer::BenchmarkSpriteOrderMode;
    using BenchmarkOrderTiming = platformator_detail::SpriteRenderer::BenchmarkOrderTiming;
#endif

    using RenderFallbackCounts = platformator_detail::SpriteRenderer::RenderFallbackCounts;

    SDLWindow(const WindowSettings &windowSettings, const DebugSettings &debugSettings);
    ~SDLWindow();

    static platformator_detail::RenderCullingMode resolveRequestedRenderCullingModeFromEnvironment();
    static RenderCullingPolicy resolveRenderCullingPolicy(const WindowSettings &windowSettings);
    static const char *renderCullingModeName(platformator_detail::RenderCullingMode mode) noexcept;
    static const char *effectiveRenderPolicyName(const RenderCullingPolicy &policy) noexcept;
    RenderCullingPolicy getRenderCullingPolicy() const noexcept;
    RenderFallbackCounts getObservedRenderFallbackCounts() const noexcept;

    void handleSDLEvents();
    void setEditorKey(SDL_Scancode key, bool down) noexcept
    {
        if (key > SDL_SCANCODE_UNKNOWN && key < SDL_SCANCODE_COUNT)
            editorKeys[static_cast<std::size_t>(key)] = down;
    }
    void releaseEditorInput() noexcept
    {
        editorKeys.fill(false);
        editorMouseButtons = 0;
        editorMouseActive = false;
    }
    bool isKeyDown(SDL_Scancode key) const noexcept
    {
        return key > SDL_SCANCODE_UNKNOWN && key < SDL_SCANCODE_COUNT &&
            (editorKeys[static_cast<std::size_t>(key)] || SDL_GetKeyboardState(nullptr)[key]);
    }
    void setEditorMouse(float x, float y, int button = 0, bool down = false) noexcept
    {
        editorMouseX = x;
        editorMouseY = y;
        editorMouseActive = true;
        if (button > 0 && button <= 5)
        {
            if (down)
                editorMouseButtons |= SDL_BUTTON_MASK(button);
            else
                editorMouseButtons &= ~SDL_BUTTON_MASK(button);
        }
    }
    SDL_MouseButtonFlags getMouseState(float *x, float *y) const noexcept
    {
        if (!editorMouseActive)
            return SDL_GetMouseState(x, y);
        if (x)
            *x = editorMouseX;
        if (y)
            *y = editorMouseY;
        return editorMouseButtons;
    }
    void render();
    bool isRunning() const;

    void setMainCamera(Camera *mainCamera);

    SDL_Window *getWindow() const;
    SDL_Renderer *getRenderer() const;
    bool attachAudioManager(AudioManager *audioManager) noexcept;
    int getRenderWidth() const;
    int getRenderHeight() const;
    bool isHeadless() const;
    SDL_Color getClearColor() const noexcept;
    void setClearColor(const SDL_Color &color) noexcept;
    void setClearColor(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) noexcept;

    void addSpriteComponent(Sprite *sprite)
    {
        spriteRenderer.add(sprite);
    }
    void removeSpriteComponent(Sprite *sprite)
    {
        spriteRenderer.remove(sprite);
    }
    void notifySpriteGeometryChanged(Sprite *sprite) noexcept
    {
        spriteRenderer.geometryChanged(sprite);
    }
    void notifySpriteOrderChanged(const Sprite &sprite) noexcept
    {
        spriteRenderer.orderChanged(sprite);
    }
#if PLATFORMATOR_ENABLE_BENCHMARK_ORDER_MODES
    void setBenchmarkSpriteOrderMode(BenchmarkSpriteOrderMode mode) noexcept
    {
        spriteRenderer.setBenchmarkSpriteOrderMode(mode);
    }
    BenchmarkOrderTiming consumeBenchmarkOrderTiming() noexcept
    {
        return spriteRenderer.consumeBenchmarkOrderTiming();
    }
    BenchmarkOrderTiming consumeBenchmarkSelectionTiming() noexcept
    {
        return spriteRenderer.consumeBenchmarkSelectionTiming();
    }
#endif
    void clearSceneComponents() noexcept;

    bool shouldSimulateFrame() const;
    bool shouldUseFixedStepDelta() const;
    void clearAdvanceFrameRequest();
    bool enableEditorSessionControls() noexcept;
    bool setEditorSessionPaused(bool paused) noexcept;
    bool requestEditorSessionStep() noexcept;
    bool isEditorSessionPaused() const noexcept;
    void setEditorSessionFrameCapture(std::function<void(SDL_Renderer *, int, int)> callback);
    void clearDebugObjects();
    Camera *getMainCamera() const;

  private:
    std::array<bool, SDL_SCANCODE_COUNT> editorKeys{};
    SDL_MouseButtonFlags editorMouseButtons = 0;
    float editorMouseX = 0.0f;
    float editorMouseY = 0.0f;
    bool editorMouseActive = false;
    SDL_Window *window;
    SDL_Renderer *renderer;
    AudioManager *audioManager = nullptr;
    Camera *mainCamera;
    DebugDraw &debugDraw;
    WindowSettings windowSettings;
    int renderWidth;
    int renderHeight;
    bool quit;
    bool paused;
    bool advanceFrameRequested;
    bool isSoftwareRenderer = false;
    bool editorSessionControlsEnabled = false;
    std::function<void(SDL_Renderer *, int, int)> editorSessionFrameCapture;
    platformator_detail::SpriteRenderer spriteRenderer;

    bool init();
    bool pauseControlsEnabled() const noexcept;
    bool setPaused(bool value) noexcept;
    void close();
    void updateRenderSize();
#if PLATFORMATOR_ENABLE_DEBUG_TOOLS
    void handleDebugKeyEvent(SDL_Keycode key);
#endif
};
