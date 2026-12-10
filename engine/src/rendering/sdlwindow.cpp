#include "rendering/sdlwindow.h"

#include <SDL3_image/SDL_image.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "audio/audiomanager.h"
#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "rendering/spriterendergeometry.h"

namespace {
bool hasDefaultRenderMapping(SDL_Renderer* renderer, int expectedWidth, int expectedHeight) {
    if (renderer == nullptr || expectedWidth <= 0 || expectedHeight <= 0) {
        return false;
    }

    if (SDL_GetRenderTarget(renderer) != nullptr || SDL_RenderViewportSet(renderer)) {
        return false;
    }

    SDL_Rect viewport{};
    if (!SDL_GetRenderViewport(renderer, &viewport) || viewport.x != 0 || viewport.y != 0 ||
        viewport.w != expectedWidth || viewport.h != expectedHeight) {
        return false;
    }

    float scaleX = 0.0f;
    float scaleY = 0.0f;
    if (!SDL_GetRenderScale(renderer, &scaleX, &scaleY) || scaleX != 1.0f || scaleY != 1.0f) {
        return false;
    }

    int logicalWidth = 0;
    int logicalHeight = 0;
    SDL_RendererLogicalPresentation logicalMode = SDL_LOGICAL_PRESENTATION_DISABLED;
    if (!SDL_GetRenderLogicalPresentation(renderer, &logicalWidth, &logicalHeight, &logicalMode) ||
        logicalMode != SDL_LOGICAL_PRESENTATION_DISABLED || logicalWidth != 0 ||
        logicalHeight != 0) {
        return false;
    }

    int outputWidth = 0;
    int outputHeight = 0;
    int currentWidth = 0;
    int currentHeight = 0;
    if (!SDL_GetRenderOutputSize(renderer, &outputWidth, &outputHeight) ||
        !SDL_GetCurrentRenderOutputSize(renderer, &currentWidth, &currentHeight)) {
        return false;
    }

    return outputWidth == expectedWidth && outputHeight == expectedHeight &&
           currentWidth == expectedWidth && currentHeight == expectedHeight;
}
}  // namespace

SDLWindow::SDLWindow(const WindowSettings& windowSettings, const DebugSettings& debugSettings)
    : window(nullptr),
      renderer(nullptr),
      audioManager(nullptr),
      mainCamera(nullptr),
      debugDraw(DebugDraw::getInstance()),
      windowSettings(windowSettings),
      renderWidth(windowSettings.width),
      renderHeight(windowSettings.height),
      quit(false),
      paused(debugSettings.startPaused),
      advanceFrameRequested(false) {
    try {
        debugDraw.setSettings(debugSettings);

        if (!init()) {
            const std::string error = SDL_GetError();
            throw std::runtime_error("Cannot initialize Platformator backends: " + error);
        }

        if (renderer != nullptr) {
            spriteRenderer.initialize();
        }
    } catch (...) {
        close();
        throw;
    }
}

SDLWindow::~SDLWindow() {
    close();
}

bool SDLWindow::init() {
    if (windowSettings.headless) {
        if (!SDL_Init(SDL_INIT_EVENTS)) {
            return false;
        }
        initializedSubsystems = SDL_INIT_EVENTS;
        renderWidth = std::max(1, windowSettings.width);
        renderHeight = std::max(1, windowSettings.height);
        return true;
    }
    const SDL_InitFlags initFlags = SDL_INIT_VIDEO;

    if (!SDL_Init(initFlags)) {
        PLATFORMATOR_LOG("SDL could not initialize! SDL_Error: %s\n", SDL_GetError());
        return false;
    }
    initializedSubsystems = initFlags;

    SDL_WindowFlags windowFlags = SDL_WINDOW_RESIZABLE;
    if (windowSettings.hidden) {
        windowFlags |= SDL_WINDOW_HIDDEN;
    }
    if (windowSettings.highPixelDensity) {
        windowFlags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    }
    const int windowWidth = std::max(1, windowSettings.width);
    const int windowHeight = std::max(1, windowSettings.height);
    window = SDL_CreateWindow("Platformator", windowWidth, windowHeight, windowFlags);
    if (window == nullptr) {
        PLATFORMATOR_LOG("Window could not be created! SDL_Error: %s\n", SDL_GetError());
        return false;
    }

    if (windowSettings.keepAspectRatio) {
        const float aspectRatio =
            static_cast<float>(windowWidth) / static_cast<float>(windowHeight);
        SDL_SetWindowAspectRatio(window, aspectRatio, aspectRatio);
    }

    renderer = SDL_CreateRenderer(window, nullptr);
    if (renderer == nullptr) {
        PLATFORMATOR_LOG("Renderer could not be created! SDL_Error: %s\n", SDL_GetError());
        return false;
    }
    const bool vsyncSet = SDL_SetRenderVSync(renderer, 1);

    if (windowSettings.fullscreen) {
        SDL_SetWindowFullscreen(window, true);
        SDL_SyncWindow(window);
    } else if (windowSettings.maximizeOnStartup) {
        SDL_MaximizeWindow(window);
        SDL_SyncWindow(window);
    }

    updateRenderSize();

    const char* rendererName = SDL_GetRendererName(renderer);
    if (rendererName == nullptr) {
        rendererName = "Unknown Renderer";
    }
    isSoftwareRenderer = (std::string_view(rendererName) == "software");
    vsyncEnabled = !isSoftwareRenderer && !windowSettings.hidden && vsyncSet;

    PLATFORMATOR_LOG("Renderer Used: %s\n", rendererName);
    SDL_SetWindowTitle(window, ("Platformator: " + std::string(rendererName)).c_str());

    return true;
}

void SDLWindow::close() {
    debugDraw.clearDebugObjects();
    spriteRenderer.shutdown();

    if (renderer != nullptr) {
        SDL_DestroyRenderer(renderer);
        renderer = nullptr;
    }
    vsyncEnabled = false;

    if (window != nullptr) {
        SDL_DestroyWindow(window);
        window = nullptr;
    }

    mainCamera = nullptr;

    if (initializedSubsystems != 0) {
        SDL_QuitSubSystem(initializedSubsystems);
        initializedSubsystems = 0;
        if (SDL_WasInit(0) == 0) {
            SDL_Quit();
        }
    }
}

#if PLATFORMATOR_ENABLE_DEBUG_DRAW
void SDLWindow::handleDebugKeyEvent(SDL_Keycode key) {
    switch (key) {
        case SDLK_F1:
            debugDraw.toggleShowColliders();
            break;
        case SDLK_F2:
            debugDraw.toggleShowCollisionPoints();
            break;
        case SDLK_F3:
            debugDraw.toggleShowCollisionNormals();
            break;
        case SDLK_F4:
            debugDraw.toggleShowGridCells();
            break;
        case SDLK_F5:
            if (editorSessionControlsEnabled) {
                break;
            }
            if (setPaused(!paused)) {
                PLATFORMATOR_LOG("Simulation: %s\n", paused ? "paused" : "running");
            } else {
                PLATFORMATOR_LOG("Could not change game pause state: %s\n", SDL_GetError());
            }
            break;
        case SDLK_F6:
            if (editorSessionControlsEnabled) {
                break;
            }
            if (paused) {
                advanceFrameRequested = true;
                PLATFORMATOR_LOG("Advancing one frame\n");
            }
            break;
        case SDLK_F9:
            debugDraw.toggleShowFps();
            break;
        default:
            break;
    }
}
#endif

void SDLWindow::handleSDLEvents() {
    SDL_Event event{};
    while (SDL_PollEvent(&event) != 0) {
        if (event.type == SDL_EVENT_QUIT) {
            quit = true;
        } else if (windowSettings.headless) {
            continue;
        } else if ((event.type == SDL_EVENT_WINDOW_RESIZED ||
                    event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) &&
                   event.window.windowID == SDL_GetWindowID(window)) {
            updateRenderSize();
        }
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
        else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
            handleDebugKeyEvent(event.key.key);
        }
#endif
    }
}

void SDLWindow::render() {
    if (renderer == nullptr) {
        return;
    }
    PLATFORMATOR_BENCH_SCOPE(Render);
    spriteRenderer.publishCapacityObservation();

    SDL_SetRenderDrawColor(renderer, windowSettings.clearColor.r, windowSettings.clearColor.g,
                           windowSettings.clearColor.b, windowSettings.clearColor.a);
    SDL_RenderClear(renderer);
    if (mainCamera != nullptr) {
        debugDraw.collectPhysicsDebugObjects();

        PLATFORMATOR_RENDER_ELIGIBILITY_CHECK();
        const bool cullingEligible = hasDefaultRenderMapping(renderer, renderWidth, renderHeight);
        const auto renderView =
            mainCamera->prepareRenderView(renderWidth, renderHeight, cullingEligible);

        spriteRenderer.render(renderer, isSoftwareRenderer, *mainCamera, renderView);

        debugDraw.render(renderer, renderView);
    }

    PLATFORMATOR_RENDER_BEFORE_PRESENT(renderer, renderWidth, renderHeight);
    if (editorSessionFrameCapture) {
        editorSessionFrameCapture(renderer, renderWidth, renderHeight);
    }
    if (!screenshotPath.empty()) {
        const std::string path = std::exchange(screenshotPath, {});
        SDL_Surface* image = SDL_RenderReadPixels(renderer, nullptr);
        if (image == nullptr || !IMG_SavePNG(image, path.c_str())) {
            SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Cannot save screenshot to '%s': %s",
                         path.c_str(), SDL_GetError());
        }
        SDL_DestroySurface(image);
    }
    SDL_RenderPresent(renderer);
}

bool SDLWindow::requestScreenshot(std::string path) {
    if (renderer == nullptr || quit) {
        return SDL_SetError("Screenshots require a running renderer");
    }
    if (path.empty()) {
        return SDL_SetError("Screenshot path cannot be empty");
    }
    if (!screenshotPath.empty()) {
        return SDL_SetError("A screenshot is already queued for the next frame");
    }

    screenshotPath = std::move(path);
    return true;
}

void SDLWindow::clearDebugObjects() {
    debugDraw.clearDebugObjects();
}

void SDLWindow::clearSceneComponents() noexcept {
    debugDraw.clearDebugObjects();
    spriteRenderer.clear();
    mainCamera = nullptr;
}

SDL_Window* SDLWindow::getWindow() const {
    return window;
}

SDL_Renderer* SDLWindow::getRenderer() const {
    return renderer;
}

bool SDLWindow::attachAudioManager(AudioManager* manager) noexcept {
    audioManager = manager;
    if (audioManager == nullptr) {
        return true;
    }
    return setPaused(paused);
}

int SDLWindow::getRenderWidth() const {
    return renderWidth;
}

int SDLWindow::getRenderHeight() const {
    return renderHeight;
}

bool SDLWindow::isHeadless() const {
    return windowSettings.headless;
}

SDL_Color SDLWindow::getClearColor() const noexcept {
    return windowSettings.clearColor;
}

void SDLWindow::setClearColor(const SDL_Color& color) noexcept {
    windowSettings.clearColor = color;
}

void SDLWindow::setClearColor(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                              std::uint8_t a) noexcept {
    windowSettings.clearColor = SDL_Color{r, g, b, a};
}

bool SDLWindow::isRunning() const {
    return !quit;
}

bool SDLWindow::pauseControlsEnabled() const noexcept {
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    return true;
#else
    return editorSessionControlsEnabled;
#endif
}

bool SDLWindow::isSimulationPaused() const {
    return pauseControlsEnabled() && paused;
}

bool SDLWindow::shouldSimulateFrame() const {
    return !isSimulationPaused() || advanceFrameRequested;
}

void SDLWindow::clearAdvanceFrameRequest() {
    advanceFrameRequested = false;
}

bool SDLWindow::enableEditorSessionControls() noexcept {
    editorSessionControlsEnabled = true;
    if (!setPaused(paused)) {
        editorSessionControlsEnabled = false;
        return false;
    }
    return true;
}

bool SDLWindow::setEditorSessionPaused(bool value) noexcept {
    if (!editorSessionControlsEnabled) {
        return false;
    }
    return setPaused(value);
}

bool SDLWindow::setPaused(bool value) noexcept {
    const bool pauseAudio = pauseControlsEnabled() && value;
    if (audioManager != nullptr && !audioManager->setPaused(pauseAudio)) {
        return false;
    }
    paused = value;
    advanceFrameRequested = false;
    return true;
}

bool SDLWindow::requestEditorSessionStep() noexcept {
    if (!editorSessionControlsEnabled || !paused || advanceFrameRequested) {
        return false;
    }
    advanceFrameRequested = true;
    return true;
}

bool SDLWindow::isEditorSessionPaused() const noexcept {
    return editorSessionControlsEnabled && paused;
}

void SDLWindow::setEditorSessionFrameCapture(
    std::function<void(SDL_Renderer*, int, int)> callback) {
    editorSessionFrameCapture = std::move(callback);
}

void SDLWindow::setMainCamera(Camera* mainCamera) {
    this->mainCamera = mainCamera;
}

Camera* SDLWindow::getMainCamera() const {
    return mainCamera;
}

void SDLWindow::updateRenderSize() {
    if (renderer != nullptr && SDL_GetRenderOutputSize(renderer, &renderWidth, &renderHeight)) {
        renderWidth = std::max(1, renderWidth);
        renderHeight = std::max(1, renderHeight);
        return;
    }

    if (window != nullptr && SDL_GetWindowSizeInPixels(window, &renderWidth, &renderHeight)) {
        renderWidth = std::max(1, renderWidth);
        renderHeight = std::max(1, renderHeight);
    }
}
