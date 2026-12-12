#include <SDL3/SDL_events.h>
#include <SDL3_image/SDL_image.h>
#include <platformator/animator.h>
#include <platformator/audio.h>
#include <platformator/boxcollider.h>
#include <platformator/camera.h>
#include <platformator/collision.h>
#include <platformator/scriptcomponent.h>
#include <platformator/sprite.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>

#include "buildconfig.h"
#include "core/runtimeaccess.h"
#include "core/simulationclock.h"
#include "rendering/sdlwindow.h"
#include "runtime_work_probe.h"
#include "scene/referenceresolver.h"
#include "scene/scenecomponentio.h"
#include "test_support.h"

using namespace test_support;

namespace {
template <typename Runtime>
concept HasPublicWindowService = requires(Runtime& runtime) {
    runtime.run_with_owner_service([](SDLWindow&) { return false; }, [](std::uint64_t) {});
};

static_assert(!HasPublicWindowService<platformator::Runtime>);

struct Trace : test_support::Behavior {
    explicit Trace(std::string& trace) : trace(trace) {}

    void start() override {
        trace += 'S';
    }

    void fixedUpdate(double) override {
        trace += 'F';
    }

    void update(double) override {
        trace += 'U';
    }

    void lateUpdate(double) override {
        trace += 'L';
    }

    std::string& trace;
};

size_t partition(int pieces) {
    platformator_detail::SimulationClock clock(dt, 8);
    size_t steps = 0;
    for (int i = 0; i < pieces; ++i) {
        steps += clock.advance(4 * dt / pieces, false, false);
    }
    require(clock.droppedSteps() == 0, "Equivalent partitions cannot drop time below the cap");
    return steps;
}
}  // namespace

namespace {
void addVisibleRenderFixture(platformator::Runtime& runtime) {
    runtime.createMainCameraIfNoMainCameraExists();
    runtime.createGameObject()
        ->setPosition({80.0f, 70.0f})
        ->addComponent<Sprite>(runtime.loadTexture("assets/textures/black_square.png"),
                               SDL_FLIP_NONE, 32.0f, 32.0f);
}

void requireVisibleCullingWork(const std::string& label) {
#if PLATFORMATOR_ENABLE_WORK_PROBES
    // A cached visible-rank list avoids repeating per-sprite visibility checks
    // on later frames. Both a fresh check and a cache hit must still submit the
    // active sprite through this frame's prepared view.
    require(platformator_test::work.renderViewPreparations == 1 &&
                platformator_test::work.renderVisibilityChecks <= 1 &&
                platformator_test::work.renderSubmittedSprites == 1,
            label + " must render its active visible sprite through one culling view (views=" +
                std::to_string(platformator_test::work.renderViewPreparations) +
                ", visibility=" + std::to_string(platformator_test::work.renderVisibilityChecks) +
                ", submissions=" + std::to_string(platformator_test::work.renderSubmittedSprites) +
                ")");
#else
    (void)label;
#endif
}

void renderedPausePaths() {
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
    RuntimeOptions options;
    options.debugSettings.startPaused = true;
    options.debugSettings.showColliders = true;
    options.debugSettings.showGridCells = true;
    platformator::Runtime runtime(options);
    addVisibleRenderFixture(runtime);
    int hooks = 0;

    platformator_test::work = {};
    require(runtime.simulateAndRenderFrame(std::numeric_limits<double>::quiet_NaN()),
            "Paused plain rendering does not validate a skipped simulation dt");
    requireVisibleCullingWork("paused rendering");
    platformator_test::work = {};
    require(runtime.simulateAndRenderFrameWithCustomCallback(dt, [&](double) { ++hooks; }) &&
                hooks == 0,
            "Paused rendering skips its hook");
    requireVisibleCullingWork("paused custom rendering");

    SDL_Event advance{};
    advance.type = SDL_EVENT_KEY_DOWN;
    advance.key.key = SDLK_F6;
    require(SDL_PushEvent(&advance), "Manual advance event must queue");
    platformator_test::work = {};
    require(runtime.simulateAndRenderFrameWithCustomCallback(dt, [&](double) { ++hooks; }) &&
                hooks == 1,
            "A manual advance runs the custom hook once");
    requireVisibleCullingWork("manual-advance debug overlay rendering");
    platformator_test::work = {};
    require(runtime.simulateAndRenderFrameWithCustomCallback(dt, [&](double) { ++hooks; }) &&
                hooks == 1,
            "The manual advance request is cleared after rendering");
    requireVisibleCullingWork("paused rendering after manual advance");
#endif
}

void renderedCullingWithoutDebugDraw() {
    platformator::Runtime runtime;
    addVisibleRenderFixture(runtime);
    platformator_test::work = {};
    require(runtime.simulateAndRenderFrame(dt),
            "Debug-tools-off runtime must render its visible fixture");
    requireVisibleCullingWork("debug-tools-off rendering");
}

#if PLATFORMATOR_ENABLE_DEBUG_DRAW && PLATFORMATOR_ENABLE_WORK_PROBES
void debugOverlayKeepsSegmentsSeparate() {
    RuntimeOptions options;
    options.windowSettings.hidden = true;
    options.debugSettings.showColliders = true;
    options.debugSettings.showCollisionPoints = true;
    platformator::Runtime runtime(options);
    runtime.createMainCameraIfNoMainCameraExists();
    runtime.getMainCamera()->setCamera(
        {0, 0, float(options.windowSettings.width), float(options.windowSettings.height)});
    runtime.createGameObject()->setPosition({34, 40})->addComponent<BoxCollider>(20, 20);
    runtime.createGameObject()->setPosition({104, 40})->addComponent<BoxCollider>(20, 20);

    Collision contact;
    contact.getContactPoints().count = 1;
    contact.getContactPoints().points[0].point.point = {60, 80};
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> image(nullptr, SDL_DestroySurface);
    platformator_test::RenderObservation observation;
    observation.readbackContext = &image;
    observation.beforePresent = [](SDL_Renderer* renderer, int, int, void* context) {
        static_cast<decltype(image)*>(context)->reset(SDL_RenderReadPixels(renderer, nullptr));
    };
    platformator_test::ScopedRenderObservation scope(observation);
    auto& debugDraw = platformator_detail::RuntimeAccess::window()->getDebugDraw();
    require(runtime.simulateAndRenderFrameWithCustomCallback(
                dt, [&](double) { debugDraw.addCollisionDebugObject(contact); }) &&
                image,
            "Debug overlay frame must be readable");

    const auto pixel = [&](int x, int y) {
        std::array<Uint8, 3> rgb{};
        require(SDL_ReadSurfacePixel(image.get(), x, y, &rgb[0], &rgb[1], &rgb[2], nullptr),
                "Debug overlay pixel must be readable");
        return rgb;
    };
    constexpr std::array<Uint8, 3> white{255, 255, 255};
    const auto edge = pixel(24, 40);
    require(edge[0] < 64 && edge[1] == 255 && edge[2] < 64,
            "The closed collider outline must include its final edge");
    require(pixel(65, 30) == white, "Separate collider outlines must leave the gap clear");
    require(pixel(58, 78) == std::array<Uint8, 3>{255, 0x20, 0x20},
            "Collision point must draw its diagonal segment");
    require(pixel(57, 86) == white, "Separate collision segments must leave the gap clear");
}
#endif

void captureNextRenderedFrame() {
    RuntimeOptions options;
    options.windowSettings.hidden = true;
    platformator::Runtime runtime(options);
    addVisibleRenderFixture(runtime);

    const char* path = "runtime-step-screenshot.png";
    std::filesystem::remove(path);
    require(runtime.simulateAndRenderFrameWithCustomCallback(
                dt,
                [&](double) {
                    require(runtime.requestScreenshot(path),
                            "A simulation callback can request a screenshot");
                }),
            "Hidden runtime must render a frame under the SDL dummy drivers");

    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> image(IMG_Load(path),
                                                                      SDL_DestroySurface);
    std::filesystem::remove(path);
    require(image && image->w == options.windowSettings.width &&
                image->h == options.windowSettings.height,
            "Screenshot must decode at the window resolution");
    const auto spriteCenter =
        runtime.getMainCamera()->worldToScreenPoint({80.0f, 70.0f}, image->w, image->h);
    Uint8 r = 0, g = 0, b = 0;
    require(SDL_ReadSurfacePixel(image.get(), static_cast<int>(spriteCenter.x()),
                                 static_cast<int>(spriteCenter.y()), &r, &g, &b, nullptr) &&
                r == 0 && g == 0 && b == 0,
            "Screenshot must contain the rendered sprite");
    require(SDL_ReadSurfacePixel(image.get(), 200, 200, &r, &g, &b, nullptr) && r == 255 &&
                g == 255 && b == 255,
            "Screenshot must contain the window background");
    require(runtime.simulateAndRenderFrame(dt) && !std::filesystem::exists(path),
            "A screenshot request must be consumed after one frame");
}

void animatorCallbackCanStopFrameTransitions() {
    AnimationClip clip({AnimationFrame(nullptr, 0.125f), AnimationFrame(nullptr, 0.125f)}, true);
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<Animator>();
    auto* animator = object->getComponent<Animator>();
    int ends = 0;
    animator->addOnClipEndCallback([&] {
        ++ends;
        animator->setPlaybackSpeed(0.0f);
    });
    require(animator->play(&clip), "The looping clip must start");
    runtime.simulateFrame(0.375);
    require(ends == 1 && animator->getCurrentFrameIndex() == 0,
            "Setting speed to zero at clip end must stop this step at the loop boundary");
    runtime.simulateFrame(0.125);
    require(ends == 1 && animator->getCurrentFrameIndex() == 0,
            "An update at zero speed must leave the frame unchanged");
    animator->setPlaybackSpeed(1.0f);
    runtime.simulateFrame(0.03125);
    require(ends == 1 && animator->getCurrentFrameIndex() == 1,
            "Restoring speed must process the time left over from the interrupted step");
}

void animatorClonePreservesPartialFrameTime() {
    AnimationClip clip({AnimationFrame(nullptr, 0.125f), AnimationFrame(nullptr, 0.125f)}, true);
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<Animator>();
    auto* animator = object->getComponent<Animator>();
    require(animator->play(&clip), "The looping clip must start");
    runtime.simulateFrame(0.1875);
    auto* copy = runtime.createGameObject();
    copy->addComponent(animator->clone());
    auto* cloned = copy->getComponent<Animator>();
    require(animator->getCurrentFrameIndex() == 1 && cloned->getCurrentFrameIndex() == 1,
            "The clone must start on the same partially elapsed frame");
    runtime.simulateFrame(0.0625);
    require(animator->getCurrentFrameIndex() == 0 && cloned->getCurrentFrameIndex() == 0,
            "The original and cloned animator must cross the same frame boundary together");
}

void headlessLoopDrainsQuit() {
    platformator::Runtime runtime(physicsOnly());
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    require(SDL_PushEvent(&event), "The headless runtime must accept a quit event");
    int serviceCalls = 0;
    runtime.run_with_owner_service([&] { return ++serviceCalls == 1; });
    require(serviceCalls == 1, "The headless loop must stop on SDL quit");
    bool rejected = false;
    try {
        runtime.runWithOwnerService({});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "The owner service requires a callback");
}

void componentIntegersRejectInvalidJson() {
    using Json = nlohmann::json;
    platformator::Runtime runtime(physicsOnly());
    platformator_detail::ActiveReferenceResolver resolver(runtime);
    const auto rejects = [&](Json record, const char* field, std::string_view diagnostic) {
        for (const auto& value : {Json(0.5), Json(1e100), Json(std::uint64_t{1} << 32)}) {
            record[field] = value;
            std::string reason;
            try {
                (void)platformator_detail::deserializeComponent(record, resolver);
            } catch (const std::exception& error) {
                reason = error.what();
            }
            require(reason.find(diagnostic) != std::string::npos,
                    "Invalid component integer must be rejected at its field");
        }
    };
    const Json camera{{"id", 1}, {"type", CAMERA}, {"width", 640}, {"height", 480}};
    const Json collider{{"id", 1}, {"type", COLLIDER}, {"width", 2}, {"height", 2}};
    Audio audio;
    audio.setId(1);
    rejects(camera, "id", "camera.id");
    rejects(camera, "type", "component.type");
    rejects(collider, "colliderType", "colliderType");
    rejects(Json(audio), "loopCount", "audio.loopCount");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        require(partition(1) == 4 && partition(4) == 4 && partition(40) == 4,
                "Elapsed-time partitioning must preserve fixed steps");
        platformator_detail::SimulationClock clock(dt, 8);
        require(clock.advance(20.5 * dt, false, false) == 8 && clock.droppedSteps() == 12 &&
                    std::abs(clock.remainder() - 0.5 * dt) < 1e-12,
                "Catch-up cap drops whole surplus steps and retains the fraction");
        require(clock.advance(100, true, false) == 0 && clock.remainder() == 0,
                "Pause discards elapsed wall time");
        require(clock.advance(100, true, true) == 1 && clock.remainder() == 0,
                "Manual advance performs one fixed step");
        require(clock.advance(0, false, false) == 0, "Unpause cannot replay paused wall time");
        {
            platformator_detail::SimulationClock hugeClock(dt, 4);
            require(hugeClock.advance(1e30, false, false) == 4 && hugeClock.droppedSteps() > 0 &&
                        std::isfinite(hugeClock.remainder()),
                    "Huge elapsed time must saturate cleanly without float-to-uint64 UB");
            bool nonFiniteRejected = false;
            try {
                (void)hugeClock.advance(std::numeric_limits<double>::infinity(), false, false);
            } catch (const std::invalid_argument&) {
                nonFiniteRejected = true;
            }
            require(nonFiniteRejected, "Non-finite elapsed time must be rejected");
        }
#if PLATFORMATOR_ENABLE_DEBUG_DRAW
        renderedPausePaths();
#if PLATFORMATOR_ENABLE_WORK_PROBES
        debugOverlayKeepsSegmentsSeparate();
#endif
#else
        renderedCullingWithoutDebugDraw();
#endif
        captureNextRenderedFrame();
        animatorCallbackCanStopFrameTransitions();
        animatorClonePreservesPartialFrameTime();
        headlessLoopDrainsQuit();
        componentIntegersRejectInvalidJson();

        std::string trace;
        {
            platformator::Runtime runtime;
            runtime.createGameObject()
                ->addComponent<ScriptComponent>()
                ->getComponent<ScriptComponent>()
                ->addBehavior(new Trace(trace));
            runtime.simulateFrameWithCustomCallback(0.02, [&](double actual) {
                require(actual == 0.02, "Explicit host dt passes through unchanged");
                bool rejected = false;
                try {
                    runtime.simulateFrame(dt);
                } catch (const std::logic_error&) {
                    rejected = true;
                }
                require(rejected && trace == "S", "Step hooks cannot reenter simulation");
                trace += 'H';
            });
            require(trace == "SHFUL",
                    "Custom hook follows starts and precedes fixed/update/late once");
            for (double invalid : {0., -dt, std::numeric_limits<double>::infinity(),
                                   std::numeric_limits<double>::quiet_NaN()}) {
                bool rejected = false;
                try {
                    runtime.simulateFrame(invalid);
                } catch (const std::invalid_argument&) {
                    rejected = true;
                }
                require(rejected && trace == "SHFUL", "Invalid dt rejects before any callback");
            }
            runtime.simulateFrame(dt);
            require(trace == "SHFULFUL", "Explicit steps do not use the interactive accumulator");
            require(runtime.simulateAndRenderFrame(dt), "Plain rendered stepping must run");
            require(
                runtime.simulateAndRenderFrameWithCustomCallback(dt, [&](double) { trace += 'H'; }),
                "Custom rendered stepping must run");
            require(trace == "SHFULFULFULHFUL",
                    "Both rendered paths preserve the same simulation phase order");

            auto* victim = runtime.createGameObject();
            const auto victimId = victim->getId();
            bool failed = false;
            try {
                runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                    victim->destroy();
                    throw std::runtime_error("step hook failure");
                });
            } catch (const std::runtime_error&) {
                failed = true;
            }
            require(failed && runtime.getObjectById(victimId) == nullptr,
                    "Hook failure propagates after pending retirement is committed");
            require(trace == "SHFULFULFULHFUL",
                    "Step hook failure must skip remaining callbacks for that aborted step");
            runtime.simulateFrame(dt);
            const auto beforeQuit = trace;

            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            require(SDL_PushEvent(&quit), "Quit fixture must enter the event queue");
            require(!runtime.simulateAndRenderFrame(dt) && trace == beforeQuit,
                    "Quit must stop stepping/rendered work");
            require(!runtime.simulateAndRenderFrameWithCustomCallback(
                        dt, [&](double) { trace += 'X'; }),
                    "A stopped window cannot run custom rendered work");
        }

        {
            platformator::Runtime stepRuntime(physicsOnly());
            require(!stepRuntime.requestScreenshot("physics-only.png"),
                    "Screenshots require a renderer");
            std::string interactiveOrder;
            auto* hostObj = stepRuntime.createGameObject();
            hostObj->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
                new Trace(interactiveOrder));
            int hostSteps = 0;
            std::uint64_t lastStepNo = 0;
            platformator_detail::RuntimeAccess::runWithOwnerService(
                stepRuntime, [&](SDLWindow&) { return hostSteps < 1; },
                [&](std::uint64_t stepNo) {
                    ++hostSteps;
                    lastStepNo = stepNo;
                    interactiveOrder += "|post";
                });
            require(
                hostSteps >= 1 && lastStepNo >= 1 &&
                    interactiveOrder.find("FUL|post") != std::string::npos,
                "Simulation step must commit before host afterSimulationStep in interactive loop");

            // Out-of-range ComponentType bounds checks.
            require(hostObj->getComponent(COMPONENT_TYPE_COUNT) == nullptr,
                    "getComponent(COMPONENT_TYPE_COUNT) must return nullptr safely");
            hostObj->removeComponent(COMPONENT_TYPE_COUNT);

            // Camera constructor dimension clamping and non-finite rejection.
            Camera clampedCam(hostObj, 0.0f, -10.0f);
            require(clampedCam.getWidth() == 1.0f && clampedCam.getHeight() == 1.0f,
                    "Camera constructor must clamp non-positive dimensions to 1.0f");
            bool nanCamRejected = false;
            try {
                Camera badCam(hostObj, std::numeric_limits<float>::quiet_NaN(), 100.0f);
                (void)badCam;
            } catch (const std::invalid_argument&) {
                nanCamRejected = true;
            }
            require(nanCamRejected, "Camera constructor must reject non-finite dimensions");

            // Animator bounds, clear-clip pause, negative timeDelta, and finished non-looping
            // replay.
            AnimationClip oneShot({AnimationFrame(nullptr, 0.05f), AnimationFrame(nullptr, 0.05f)},
                                  false);
            auto* animObj = stepRuntime.createGameObject()->addComponent<Animator>();
            auto* animator = animObj->getComponent<Animator>();
            require(animator->play(&oneShot), "Animator must start one-shot clip");
            animator->setCurrentFrameIndex(999);
            require(animator->getCurrentFrameIndex() == 1,
                    "setCurrentFrameIndex must clamp out-of-bounds index");
            stepRuntime.simulateFrame(0.1);
            require(!animator->getIsPlaying() && animator->getCurrentFrameIndex() == 1,
                    "Non-looping clip must finish on last frame");
            require(animator->play(&oneShot) && animator->getIsPlaying() &&
                        animator->getCurrentFrameIndex() == 0,
                    "play(sameClip) on a finished non-looping clip must restart from frame 0");
            animator->setCurrentClip(nullptr);
            require(!animator->getIsPlaying(), "setCurrentClip(nullptr) must stop playback");

            // Deserializing empty clip / playing=false into a playing Animator must clear clip &
            // pause.
            Animator populatedAnimator;
            populatedAnimator.play(&oneShot);
            require(
                populatedAnimator.getCurrentClip() == &oneShot && populatedAnimator.getIsPlaying(),
                "Precondition: animator must start playing with a clip");
            const nlohmann::json emptyAnimJson{{"id", 10},
                                               {"type", ANIMATOR},
                                               {"animationClipFilePath", ""},
                                               {"currentFrameIndex", 0},
                                               {"playbackSpeed", 1.0f},
                                               {"playing", false}};
            platformator_detail::ActiveReferenceResolver resolver(stepRuntime);
            deserialize(emptyAnimJson, populatedAnimator, resolver);
            require(
                populatedAnimator.getCurrentClip() == nullptr && !populatedAnimator.getIsPlaying(),
                "Deserializing empty clip into playing Animator must clear clip and pause");
        }
        std::cout << "[PASS] simulation step and clock contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
