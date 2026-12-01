#include "benchmark/benchmark_runner.h"

#include "platformator/camera.h"
#include "platformator/runtime.h"
#include "platformator/sprite.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using platformator_benchmark::parseBenchmarkRunnerOptions;
using platformator_benchmark::renderCullingMetadata;

class ScopedEnvSelector
{
  public:
    explicit ScopedEnvSelector(const char *value)
    {
        if (const char *previous = std::getenv("PLATFORMATOR_RENDER_CULLING_MODE"))
        {
            hadPrevious_ = true;
            previous_ = previous;
        }
        if (value == nullptr)
        {
            if (!test_support::clearEnvironment("PLATFORMATOR_RENDER_CULLING_MODE"))
                throw std::runtime_error("Could not unset PLATFORMATOR_RENDER_CULLING_MODE");
        }
        else if (!test_support::setEnvironment("PLATFORMATOR_RENDER_CULLING_MODE", value))
        {
            throw std::runtime_error("Could not set PLATFORMATOR_RENDER_CULLING_MODE");
        }
    }

    ~ScopedEnvSelector()
    {
        if (hadPrevious_)
            test_support::setEnvironment("PLATFORMATOR_RENDER_CULLING_MODE", previous_.c_str());
        else
            test_support::clearEnvironment("PLATFORMATOR_RENDER_CULLING_MODE");
    }

  private:
    bool hadPrevious_ = false;
    std::string previous_;
};

void checkRenderProfiles()
{
    using namespace platformator_benchmark;
    const struct
    {
        const char *name;
        int visible;
        bool movingCamera;
        bool movingSprites;
    } profiles[] = {{"all_visible", 20, false, false}, {"half_visible", 10, false, false},
                    {"ten_percent_visible", 2, false, false}, {"none_visible", 0, false, false},
                    {"moving_camera", -1, true, false}, {"moving_sprites", -1, false, true},
                    {"moving_both", -1, true, true}};

    for (const auto &profile : profiles)
    {
        std::array arguments{"benchmark", "--scenario", "render_culling", "--render-profile", profile.name,
                             "--sprite-count", "20"};
        std::array<char *, arguments.size()> argv;
        std::transform(arguments.begin(), arguments.end(), argv.begin(), [](const char *arg) {
            return const_cast<char *>(arg);
        });
        const auto options = parseBenchmarkRunnerOptions(static_cast<int>(argv.size()), argv.data());
        test_support::require(options.renderFrames && options.runtimeOptions.windowSettings.hidden,
                              "Render workloads must automatically enable a hidden renderer");
        platformator::Runtime runtime(options.runtimeOptions);
        auto scenario = resolveScenario(options);
        buildScenario(runtime, options, scenario);
        configureScenarioCamera(runtime, options, scenario);
        const auto parameters = resolvedParameters(options, scenario);
        test_support::require(scenario.expectedPopulation == 21 && parameters.at("profile") == profile.name &&
                                  (scenario.render.movingCamera != nullptr) == profile.movingCamera &&
                                  scenario.render.movingSprites.size() == (profile.movingSprites ? 20u : 0u),
                              "Render workload resolution must match the requested population and motion");

        std::vector<GameObject *> sprites;
        for (auto *object : runtime.getAllGameObjects())
            if (object->getComponent<Sprite>())
                sprites.push_back(object);
        test_support::require(sprites.size() == 20, "Render fixture must use the requested number of textured sprites");
        std::array<bool, 20> previouslyVisible{};
        bool entered = false, exited = false;
        for (int frame = 0; frame <= (profile.visible < 0 ? 360 : 0); ++frame)
        {
            if (frame != 0)
                runtime.simulateFrameWithCustomCallback(1.0 / 120.0, [&](double) { advanceRenderScenario(scenario.render); });
            const auto view = runtime.getMainCamera()->getCamera();
            int visible = 0;
            for (size_t i = 0; i < sprites.size(); ++i)
            {
                const auto *sprite = sprites[i]->getComponent<Sprite>();
                const auto p = sprites[i]->getPosition();
                const float halfWidth = sprite->getWidth() / 2.0f;
                const float halfHeight = sprite->getHeight() / 2.0f;
                const bool inView = p.x() + halfWidth > view.x && p.x() - halfWidth < view.x + view.w &&
                                    p.y() + halfHeight > view.y && p.y() - halfHeight < view.y + view.h;
                visible += inView;
                entered |= frame > 0 && inView && !previouslyVisible[i];
                exited |= frame > 0 && !inView && previouslyVisible[i];
                previouslyVisible[i] = inView;
            }
            if (profile.visible >= 0)
                test_support::require(visible == profile.visible, "Stationary render workload has incorrect visibility");
        }
        if (profile.visible < 0)
            test_support::require(entered && exited, "Moving render workloads must cross the viewport in both directions");
    }
}

void checkNarrowPhaseParityAndBoundedMotion()
{
    using namespace platformator_benchmark;
    std::array headlessArgs{"benchmark", "--scenario", "narrow_phase", "--narrow-count", "4"};
    std::array renderArgs{"benchmark", "--scenario", "narrow_phase", "--narrow-count", "4", "--render"};
    auto toArgv = [](auto &args) {
        std::vector<char *> out;
        out.reserve(args.size());
        for (const char *arg : args)
            out.push_back(const_cast<char *>(arg));
        return out;
    };
    auto headlessArgv = toArgv(headlessArgs);
    auto renderArgv = toArgv(renderArgs);
    const auto headlessOpts = parseBenchmarkRunnerOptions(static_cast<int>(headlessArgv.size()), headlessArgv.data());
    const auto renderOpts = parseBenchmarkRunnerOptions(static_cast<int>(renderArgv.size()), renderArgv.data());
    const auto headlessScenario = resolveScenario(headlessOpts);
    const auto renderScenario = resolveScenario(renderOpts);
    test_support::require(
        headlessScenario.narrowPhase.layout.lineWidth == renderScenario.narrowPhase.layout.lineWidth &&
            headlessScenario.narrowPhase.layout.lineHeight == renderScenario.narrowPhase.layout.lineHeight &&
            headlessScenario.narrowPhase.layout.columnPositions == renderScenario.narrowPhase.layout.columnPositions &&
            headlessScenario.narrowPhase.layout.rowPositions == renderScenario.narrowPhase.layout.rowPositions,
        "NarrowPhase physics geometry must match between headless and --render runs");

    platformator::Runtime runtime(headlessOpts.runtimeOptions);
    auto scenario = resolveScenario(headlessOpts);
    buildScenario(runtime, headlessOpts, scenario);
    for (int frame = 0; frame < 1200; ++frame)
    {
        runtime.simulateFrameWithCustomCallback(headlessOpts.timeDelta,
                                                [&](double) { applyNarrowPhaseScenarioMotion(scenario.narrowPhase); });
    }
    for (GameObject *band : scenario.narrowPhase.horizontalBands)
    {
        test_support::require(std::abs(band->getPosition().y()) <= scenario.narrowPhase.bandBound + 5.0f,
                              "NarrowPhase horizontal bands must stay bounded inside the arena over long runs");
    }
    for (GameObject *band : scenario.narrowPhase.verticalBands)
    {
        test_support::require(std::abs(band->getPosition().x()) <= scenario.narrowPhase.bandBound + 5.0f,
                              "NarrowPhase vertical bands must stay bounded inside the arena over long runs");
    }
}
} // namespace

int main()
{
    try
    {
        {
            ScopedEnvSelector unset(nullptr);
            checkRenderProfiles();
            checkNarrowPhaseParityAndBoundedMotion();
            std::array<char *, 1> defaultArguments{const_cast<char *>("platformator_benchmark_runner")};
            const auto defaults = parseBenchmarkRunnerOptions(static_cast<int>(defaultArguments.size()),
                                                               defaultArguments.data());
            test_support::require(defaults.runtimeOptions.windowSettings.enableRenderCulling,
                                  "Benchmark runner culling must default to enabled");
            const auto defaultMetadata = renderCullingMetadata(defaults);
            test_support::require(defaultMetadata.at("requested_selector") == "cached-linear" &&
                                      defaultMetadata.at("resolved_startup_strategy") == "headless-no-rendering" &&
                                      defaultMetadata.at("requested_mode") == "cached-linear" &&
                                      defaultMetadata.at("headless") == true &&
                                      defaultMetadata.at("disabled") == false &&
                                      defaultMetadata.at("effective_policy") == "headless-no-rendering" &&
                                      defaultMetadata.at("effective_enabled") == false &&
                                      defaultMetadata.at("observed_frame_fallbacks") == 0,
                                  "Headless benchmark metadata must report resolved policy separately");

            std::array<char *, 2> renderArguments{const_cast<char *>("platformator_benchmark_runner"),
                                                  const_cast<char *>("--render")};
            const auto rendered = parseBenchmarkRunnerOptions(static_cast<int>(renderArguments.size()),
                                                               renderArguments.data());
            const auto renderedMetadata = renderCullingMetadata(rendered);
            test_support::require(renderedMetadata.at("requested_selector") == "cached-linear" &&
                                      renderedMetadata.at("resolved_startup_strategy") == "cached-linear" &&
                                      renderedMetadata.at("headless") == false &&
                                      renderedMetadata.at("disabled") == false &&
                                      renderedMetadata.at("effective_policy") == "cached-linear" &&
                                      renderedMetadata.at("effective_enabled") == true,
                                  "Rendered default benchmark metadata must resolve cached-linear");

            std::array<char *, 4> disabledArguments{const_cast<char *>("platformator_benchmark_runner"),
                                                    const_cast<char *>("--no-render-culling"),
                                                    const_cast<char *>("--no-render-culling"),
                                                    const_cast<char *>("--render")};
            const auto disabled = parseBenchmarkRunnerOptions(static_cast<int>(disabledArguments.size()),
                                                               disabledArguments.data());
            test_support::require(!disabled.runtimeOptions.windowSettings.enableRenderCulling,
                                  "Repeated benchmark opt-out must remain idempotently disabled");
            const auto disabledMetadata = renderCullingMetadata(disabled);
            test_support::require(disabledMetadata.at("requested_selector") == "cached-linear" &&
                                      disabledMetadata.at("resolved_startup_strategy") == "submit-all" &&
                                      disabledMetadata.at("requested_mode") == "disabled" &&
                                      disabledMetadata.at("requested_enabled") == false &&
                                      disabledMetadata.at("disabled") == true &&
                                      disabledMetadata.at("headless") == false &&
                                      disabledMetadata.at("effective_policy") == "submit-all" &&
                                      disabledMetadata.at("effective_enabled") == false,
                                  "Rendered disabled mode metadata must preserve selector while reporting opt-out");
        }

        {
            ScopedEnvSelector cached("cached-linear");
            std::array<char *, 2> renderArguments{const_cast<char *>("platformator_benchmark_runner"),
                                                  const_cast<char *>("--render")};
            const auto rendered = parseBenchmarkRunnerOptions(static_cast<int>(renderArguments.size()),
                                                               renderArguments.data());
            const auto cachedMetadata = renderCullingMetadata(rendered);
            test_support::require(cachedMetadata.at("requested_selector") == "cached-linear" &&
                                      cachedMetadata.at("resolved_startup_strategy") == "cached-linear" &&
                                      cachedMetadata.at("effective_policy") == "cached-linear" &&
                                      cachedMetadata.at("effective_enabled") == true,
                                  "Explicit cached-linear selector must appear in benchmark policy metadata");
        }

        for (const char *badSelector : {"indexed", "current-linear", "bogus-strategy"})
        {
            ScopedEnvSelector invalid(badSelector);
            std::array<char *, 2> disabledArgs{const_cast<char *>("platformator_benchmark_runner"),
                                               const_cast<char *>("--no-render-culling")};
            const auto disabled = parseBenchmarkRunnerOptions(static_cast<int>(disabledArgs.size()),
                                                               disabledArgs.data());
            bool rejected = false;
            std::string message;
            try
            {
                (void)renderCullingMetadata(disabled);
            }
            catch (const std::invalid_argument &error)
            {
                rejected = true;
                message = error.what();
            }
            test_support::require(rejected && message.find("cached-linear") != std::string::npos,
                                  "Retired or unknown selector must fail policy resolution with actionable guidance even when disabled");
        }
        std::cout << "[PASS] benchmark render culling CLI and policy metadata\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "[FAIL] benchmark render culling CLI: " << error.what() << '\n';
        return 1;
    }
}
