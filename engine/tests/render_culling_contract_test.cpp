#include <platformator/camera.h>
#include <platformator/runtime.h>
#include <platformator/runtimeoptions.h>
#include <platformator/sprite.h>

#include <iostream>
#include <stdexcept>
#include <utility>

#include "runtime_work_probe.h"
#include "core/runtimeaccess.h"
#include "rendering/sdlwindow.h"
#include "test_support.h"

namespace
{
RuntimeOptions makeOptions(bool headless)
{
    RuntimeOptions options;
    options.windowSettings.width = 320;
    options.windowSettings.height = 240;
    options.windowSettings.headless = headless;
    return options;
}

void checkInactiveModesDoNotCreateState()
{
    test_support::headlessEnvironment();
    for (const bool headless : {false, true})
    {
        platformator_test::work = {};
        const auto options = makeOptions(headless);

        platformator::Runtime runtime(options);
        const auto *window = platformator_detail::RuntimeAccess::window();
        test_support::require(window != nullptr, "Runtime missing SDLWindow");
        test_support::require(window->isRenderCullingEnabled() == !headless,
                              "Window render culling state must match !headless");

        const size_t expectedCreations = headless ? 0 : 1;
        test_support::require(platformator_test::work.renderCullingStateCreations == expectedCreations,
                              "State creation must be limited to renderer-backed runtimes");

        if (!headless)
        {
            runtime.createMainCameraIfNoMainCameraExists();
            auto *object = runtime.createGameObject()->setPosition({700.0f, 500.0f});
            auto *sprite = object->addComponent<Sprite>(static_cast<TextureWrapper *>(nullptr), SDL_FLIP_NONE, 32.0f, 24.0f)
                               ->getComponent<Sprite>();
            test_support::require(sprite != nullptr, "Could not create a public Sprite consumer");
            runtime.simulateAndRenderFrame(test_support::dt);
            test_support::require(platformator_test::work.renderCullingOwnedRecords == 1 &&
                                      platformator_test::work.renderCullingOwnedBytes > 0,
                                  "Cached-linear mode must retain common culling state for live sprites");
        }
        else
        {
            test_support::require(runtime.getRenderer() == nullptr,
                                  "Headless mode unexpectedly created an SDL renderer");
            runtime.createMainCameraIfNoMainCameraExists();
            auto *object = runtime.createGameObject();
            object->addComponent<Sprite>(static_cast<TextureWrapper *>(nullptr), SDL_FLIP_NONE, 32.0f, 24.0f);
            runtime.simulateAndRenderFrame(test_support::dt);
            test_support::require(platformator_test::work.renderCullingStateCreations == 0 &&
                                      platformator_test::work.renderCullingDirtyEnqueues == 0 &&
                                      platformator_test::work.renderCullingOwnedBytes == 0 &&
                                      platformator_test::work.spriteOrderOwnedRecords == 0 &&
                                      platformator_test::work.spriteOrderOwnedBytes == 0,
                                  "Headless mode must not retain or publish culling or ordering state");
        }
    }
}

void countPresent(SDL_Renderer *, int, int, void *context)
{
    ++*static_cast<size_t *>(context);
}

void checkNoCameraAndDirectCameraContracts()
{
    test_support::headlessEnvironment();
    {
        platformator_test::work = {};
        platformator::Runtime runtime(makeOptions(false));
        size_t presents = 0;
        platformator_test::RenderObservation observation;
        observation.readbackContext = &presents;
        observation.beforePresent = &countPresent;
        {
            platformator_test::ScopedRenderObservation scope(observation);
            test_support::require(runtime.simulateAndRenderFrame(test_support::dt),
                                  "A no-camera frame failed to clear and present");
        }
        test_support::require(presents == 1 && platformator_test::work.renderSubmittedSprites == 0,
                              "A no-camera frame must clear/present without sprite submissions");
    }

    {
        platformator_test::work = {};
        platformator::Runtime runtime(makeOptions(false));
        runtime.createMainCameraIfNoMainCameraExists();
        auto *object = runtime.createGameObject()->setPosition({-800.0f, 30.0f});
        auto *sprite = object->addComponent<Sprite>(static_cast<TextureWrapper *>(nullptr), SDL_FLIP_NONE, 20.0f, 20.0f)
                           ->getComponent<Sprite>();
        test_support::require(sprite != nullptr, "Could not create a direct Camera render fixture");
        platformator_test::work = {};
        runtime.getMainCamera()->render(sprite, runtime.getRenderer(), 320, 240);
        test_support::require(platformator_test::work.renderSubmittedSprites == 1,
                              "The public four-argument Camera::render must preserve submit-all behavior");
    }
}

void run()
{
    checkInactiveModesDoNotCreateState();
    checkNoCameraAndDirectCameraContracts();
}
} // namespace

int main()
{
#if !PLATFORMATOR_ENABLE_WORK_PROBES
    std::cout << "[SKIP] render_culling_contract_test requires "
                 "PLATFORMATOR_ENABLE_WORK_PROBES=ON for culling state and submission observation\n";
    return 77;
#else
    try
    {
        run();
        std::cout << "[PASS] render_culling_contract_test\n";
        return 0;
    }
    catch (const std::exception &exception)
    {
        std::cerr << "[FAIL] render_culling_contract_test: " << exception.what() << '\n';
        return 1;
    }
#endif
}
