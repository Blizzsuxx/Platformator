#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "core/simulationclock.h"
#include "platformator/camera.h"
#include "platformator/debugsettings.h"
#include "platformator/windowsettings.h"
#include "rendering/debugdraw.h"
#include "rendering/spriterenderer.h"

class AudioManager;
class Sprite;

class SDLWindow {
   public:
    SDLWindow(const WindowSettings& windowSettings, const DebugSettings& debugSettings);
    SDLWindow(const SDLWindow&) = delete;
    SDLWindow& operator=(const SDLWindow&) = delete;
    SDLWindow(SDLWindow&&) = delete;
    SDLWindow& operator=(SDLWindow&&) = delete;
    ~SDLWindow();

    void handleSDLEvents();

    void setEditorKey(SDL_Scancode key, bool down) noexcept {
        if (key > SDL_SCANCODE_UNKNOWN && key < SDL_SCANCODE_COUNT) {
            editorKeys[static_cast<std::size_t>(key)] = down;
        }
    }

    void releaseEditorInput() noexcept {
        editorKeys.fill(false);
        editorMouseButtons = 0;
        editorMouseActive = false;
    }

    bool isKeyDown(SDL_Scancode key) const noexcept {
        if (key <= SDL_SCANCODE_UNKNOWN || key >= SDL_SCANCODE_COUNT) {
            return false;
        }
        if (editorKeys[static_cast<std::size_t>(key)]) {
            return true;
        }
        int numKeys = 0;
        const bool* state = SDL_GetKeyboardState(&numKeys);
        return state != nullptr && static_cast<int>(key) < numKeys && state[key];
    }

    void setEditorMouse(float x, float y, int button = 0, bool down = false) noexcept {
        editorMouseX = x;
        editorMouseY = y;
        editorMouseActive = true;
        if (button > 0 && button <= 5) {
            if (down) {
                editorMouseButtons |= SDL_BUTTON_MASK(button);
            } else {
                editorMouseButtons &= ~SDL_BUTTON_MASK(button);
            }
        }
    }

    SDL_MouseButtonFlags getMouseState(float* x, float* y) const noexcept {
        if (!editorMouseActive) {
            return SDL_GetMouseState(x, y);
        }
        if (x) {
            *x = editorMouseX;
        }
        if (y) {
            *y = editorMouseY;
        }
        return editorMouseButtons;
    }

    void render();
    bool requestScreenshot(std::string path);
    bool isRunning() const;

    bool isVSyncEnabled() const noexcept {
        return vsyncEnabled;
    }

    void setMainCamera(Camera* mainCamera);

    SDL_Window* getWindow() const;
    SDL_Renderer* getRenderer() const;
    bool attachAudioManager(AudioManager* audioManager) noexcept;
    int getRenderWidth() const;
    int getRenderHeight() const;
    bool isHeadless() const;
    SDL_Color getClearColor() const noexcept;
    void setClearColor(const SDL_Color& color) noexcept;
    void setClearColor(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                       std::uint8_t a = 255) noexcept;

    void addSpriteComponent(Sprite* sprite) {
        spriteRenderer.add(sprite);
    }

    void removeSpriteComponent(Sprite* sprite) {
        spriteRenderer.remove(sprite);
    }

    void notifySpriteOrderChanged() noexcept {
        spriteRenderer.orderChanged();
    }

    void invalidateSpriteVisibility() noexcept {
        spriteRenderer.invalidateVisibility();
    }

    bool isSpriteVisibilityDirty() const noexcept {
        return spriteRenderer.isVisibilityDirty();
    }

    bool hasRegisteredSprites() const noexcept {
        return spriteRenderer.hasRegisteredSprites();
    }

    void clearSceneComponents() noexcept;

    platformator_detail::SimulationMode getSimulationMode() const;
    bool isSimulationPaused() const;
    void clearAdvanceFrameRequest();
    bool enableEditorSessionControls() noexcept;
    bool setEditorSessionPaused(bool paused) noexcept;
    bool requestEditorSessionStep() noexcept;
    bool isEditorSessionPaused() const noexcept;
    void setEditorSessionFrameCapture(std::function<void(SDL_Renderer*, int, int)> callback);
    void clearDebugObjects();
    DebugDraw& getDebugDraw() noexcept {
        return debugDraw;
    }
    Camera* getMainCamera() const;

   private:
    std::array<bool, SDL_SCANCODE_COUNT> editorKeys{};
    SDL_MouseButtonFlags editorMouseButtons = 0;
    float editorMouseX = 0.0f;
    float editorMouseY = 0.0f;
    bool editorMouseActive = false;
    SDL_Window* window;
    SDL_Renderer* renderer;
    AudioManager* audioManager = nullptr;
    Camera* mainCamera;
    DebugDraw debugDraw;
    WindowSettings windowSettings;
    int renderWidth;
    int renderHeight;
    bool quit;
    bool paused;
    bool advanceFrameRequested;
    bool isSoftwareRenderer = false;
    bool vsyncEnabled = false;
    bool editorSessionControlsEnabled = false;
    SDL_InitFlags initializedSubsystems = 0;
    std::function<void(SDL_Renderer*, int, int)> editorSessionFrameCapture;
    std::string screenshotPath;
    platformator_detail::SpriteRenderer spriteRenderer;

    bool init();
    bool pauseControlsEnabled() const noexcept;
    bool setPaused(bool value) noexcept;
    void close();
    void updateRenderSize();
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    void handleDebugKeyEvent(SDL_Keycode key);
#endif
};
