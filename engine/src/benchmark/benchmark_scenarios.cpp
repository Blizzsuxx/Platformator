#include "benchmark/benchmark_scenarios.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>

#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "platformator/boxcollider.h"
#include "platformator/camera.h"
#include "platformator/circlecollider.h"
#include "platformator/runtime.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

namespace platformator_benchmark {
RuntimeOptions makeDefaultBenchmarkRuntimeOptions() {
    RuntimeOptions runtimeOptions{DEFAULT_SCENE_PATH, {}, {false, false, false, false, false}};
    runtimeOptions.windowSettings.headless = true;
    return runtimeOptions;
}

constexpr std::array box2dScenarios{
    Box2DScenario{
        BenchmarkScenario::LargePyramid, "large_pyramid", 5050, 1, {-110, -110, 220, 120}},
    Box2DScenario{
        BenchmarkScenario::ManyPyramids, "many_pyramids", 22000, 20, {-120, -230, 240, 240}},
    Box2DScenario{BenchmarkScenario::Smash, "smash", 9601, 0, {-30, -25, 120, 50}},
};
// Reflect Box2D's upward-positive Y axis and match its -10 m/s² gravity.
constexpr float box2dUnitsPerMeter = GRAVITY_VECTOR_Y / 10.0f;

const Box2DScenario* findBox2DScenario(BenchmarkScenario scenario) {
    const auto found =
        std::find_if(box2dScenarios.begin(), box2dScenarios.end(),
                     [scenario](const auto& item) { return item.scenario == scenario; });
    return found == box2dScenarios.end() ? nullptr : &*found;
}

namespace {
struct RenderProfileSettings {
    const char* name;
    int visiblePercent = 50;
    bool moveCamera = false;
    bool moveSprites = false;
};

constexpr std::array renderProfiles{
    RenderProfileSettings{"all_visible", 100},
    RenderProfileSettings{"half_visible", 50},
    RenderProfileSettings{"ten_percent_visible", 10},
    RenderProfileSettings{"none_visible", 0},
    RenderProfileSettings{"moving_camera", 50, true, false},
    RenderProfileSettings{"moving_sprites", 50, false, true},
    RenderProfileSettings{"moving_both", 50, true, true},
};
constexpr float renderSpriteSize = 8.0f;
constexpr const char* renderTexturePath = "assets/textures/black_square.png";
constexpr uint64_t cameraMotionPeriod = 120;
constexpr uint64_t spriteMotionPeriod = 90;
constexpr float renderMotionAmplitude = 160.0f;

const RenderProfileSettings& renderProfileSettings(RenderProfile profile) {
    return renderProfiles.at(static_cast<size_t>(profile));
}

size_t renderVisibleCount(const BenchmarkRunnerOptions& options) {
    return static_cast<uint64_t>(options.spriteCount) *
           renderProfileSettings(options.renderProfile).visiblePercent / 100;
}

float renderMotionOffset(uint64_t frame, uint64_t period) {
    // Start at zero, rise to the amplitude, then reverse without wrapping the position.
    const auto phase = (4 * (frame % period) + period) % (4 * period);
    return renderMotionAmplitude * (1.0f - std::abs(static_cast<float>(phase) / period - 2.0f));
}

void buildRenderScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                         RenderScenarioState& state) {
    const auto& profile = renderProfileSettings(options.renderProfile);
    const auto count = static_cast<size_t>(options.spriteCount);
    const size_t columns = std::min(count, static_cast<size_t>(std::ceil(std::sqrt(count * 2.0))));
    const size_t rows = (count + columns - 1) / columns;
    const auto visibleCount = renderVisibleCount(options);
    auto texture = runtime.loadTexture(renderTexturePath);
    if (profile.moveSprites) {
        state.movingSprites.reserve(count);
    }

    for (size_t i = 0; i < count; ++i) {
        const size_t column = i % columns;
        float x;
        if (profile.moveCamera || profile.moveSprites) {
            // The field extends past both camera edges. Even a single sprite crosses an edge.
            x = columns == 1 ? 0.0f
                             : -128.0f + (RENDER_BENCHMARK_WIDTH + 256.0f) * column / (columns - 1);
        } else {
            x = 16.0f + (RENDER_BENCHMARK_WIDTH - 32.0f) * (column + 0.5f) / columns;
            if (i >= visibleCount) {
                x += RENDER_BENCHMARK_WIDTH;
            }
        }
        const float y = 16.0f + (RENDER_BENCHMARK_HEIGHT - 32.0f) * (i / columns + 0.5f) / rows;
        const Eigen::Vector2f position{x, y};
        auto* object = runtime.createGameObject()->setLocalPosition(position);
        object->addComponent<Sprite>(texture, renderSpriteSize, renderSpriteSize);
        if (profile.moveSprites) {
            state.movingSprites.emplace_back(object, position);
        }
    }
}
}  // namespace

RenderProfile parseRenderProfile(const std::string& value) {
    const auto profile = std::find_if(renderProfiles.begin(), renderProfiles.end(),
                                      [&](const auto& settings) { return value == settings.name; });
    if (profile == renderProfiles.end()) {
        throw std::runtime_error("Unknown render benchmark profile: " + value);
    }
    return static_cast<RenderProfile>(profile - renderProfiles.begin());
}

void advanceRenderScenario(RenderScenarioState& state) {
    ++state.frame;
    if (state.movingCamera) {
        state.movingCamera->setLocalPosition(
            {renderMotionOffset(state.frame, cameraMotionPeriod), 0.0f});
    }
    if (!state.movingSprites.empty()) {
        // Different periods and directions keep relative motion in the combined workload.
        const Eigen::Vector2f offset{-renderMotionOffset(state.frame, spriteMotionPeriod), 0.0f};
        for (const auto& [object, position] : state.movingSprites) {
            object->setLocalPosition(position + offset);
        }
    }
}

bool isAddRemoveScenario(const BenchmarkScenario scenario) {
    return scenario == BenchmarkScenario::AddAndRemove ||
           scenario == BenchmarkScenario::MovingAddAndRemove;
}

namespace {
constexpr std::array<std::pair<BenchmarkScenario, const char*>, 18> kScenarioNames{{
    {BenchmarkScenario::BroadPhase, "broad_phase"},
    {BenchmarkScenario::BroadPhaseStress, "broad_phase_stress"},
    {BenchmarkScenario::BroadPhaseDynamic, broad_workload::lanes.data()},
    {BenchmarkScenario::BroadPhaseClusters, broad_workload::clusters.data()},
    {BenchmarkScenario::BroadPhaseClustersMixed, broad_workload::clustersMixed.data()},
    {BenchmarkScenario::BroadPhaseSizes, broad_workload::sizes.data()},
    {BenchmarkScenario::BroadPhaseChurn, broad_workload::churn.data()},
    {BenchmarkScenario::BroadPhaseDense, broad_workload::dense.data()},

    {BenchmarkScenario::NarrowPhase, "narrow_phase"},
    {BenchmarkScenario::RigidBodyContainer, "rigid_body_container"},
    {BenchmarkScenario::AddAndRemove, "add_and_remove"},
    {BenchmarkScenario::MovingAddAndRemove, "moving_add_and_remove"},
    {BenchmarkScenario::PersistentContacts, "persistent_contacts"},
    {BenchmarkScenario::IdealWorld, "ideal_world"},
    {BenchmarkScenario::RenderCulling, "render_culling"},
    {BenchmarkScenario::LargePyramid, "large_pyramid"},
    {BenchmarkScenario::ManyPyramids, "many_pyramids"},
    {BenchmarkScenario::Smash, "smash"},
}};

struct BenchmarkBodySpec {
    std::string name;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float radius = 0.0f;
    BodyType bodyType = STATIC;
    bool gravity = false;
    Eigen::Vector2f velocity = Eigen::Vector2f::Zero();
    bool isTrigger = false;
    float friction = 0.0f;
    float restitution = 0.0f;
    float angularVelocity = 0.0f;
    bool attachSprite = false;
};

std::string formatIndexedName(const std::string& prefix, const size_t index) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%s %02zu", prefix.c_str(), index);
    return buffer;
}

GameObject* createBenchmarkBody(platformator::Runtime& runtime, const BenchmarkBodySpec& spec) {
    GameObject* object = runtime.createGameObject()->setName(spec.name)->addComponent<Rigidbody>(
        spec.bodyType, spec.gravity);
    // Attachment can flush an idle runtime. Publish the intended pose and velocity
    // before the collider computes its first bounds, with or without a sprite.
    object->setPosition({spec.x, spec.y});
    object->getComponent<Rigidbody>()
        ->setVelocity(spec.velocity)
        ->setAngularVelocity(spec.angularVelocity)
        ->setFriction(spec.friction)
        ->setRestitution(spec.restitution);
    if (spec.radius > 0.0f) {
        object->addComponent<CircleCollider>(spec.radius);
    } else {
        object->addComponent<BoxCollider>(spec.width, spec.height);
    }

    if (spec.attachSprite) {
        const char* texturePath = spec.radius > 0.0f ? "assets/textures/red_circle.png"
                                                     : "assets/textures/black_square.png";
        const float spriteW = spec.radius > 0.0f ? spec.radius * 2.0f : spec.width;
        const float spriteH = spec.radius > 0.0f ? spec.radius * 2.0f : spec.height;
        object->addComponent<Sprite>(texturePath, spriteW, spriteH);
    }
    object->getComponent<Collider>()->setIsTrigger(spec.isTrigger);
    return object;
}

RigidBodyContainerScenarioSettings makeRigidBodyContainerScenarioSettings(
    const BenchmarkRunnerOptions& options) {
    RigidBodyContainerScenarioSettings settings;
    settings.boxCount = options.boxCount;
    settings.circleCount = options.circleCount;
    return settings;
}

BroadPhaseStressScenarioSettings makeBroadPhaseStressScenarioSettings(
    const BenchmarkRunnerOptions& options) {
    BroadPhaseStressScenarioSettings settings;
    settings.bodyCount = options.broadPhaseElementCount;
    return settings;
}

AddRemoveScenarioSettings makeAddRemoveScenarioSettings(const BenchmarkRunnerOptions& options) {
    AddRemoveScenarioSettings settings;
    settings.steadyBodyCount = options.addRemoveSteadyCount;
    settings.addCountPerFrame = options.addRemoveAddCount;
    settings.removeCountPerFrame = options.addRemoveRemoveCount;

    if (options.scenario == BenchmarkScenario::MovingAddAndRemove) {
        settings.bodyType = KINEMATIC;
        settings.isTrigger = true;
        settings.movingBodies = true;
        settings.cameraMargin = 320.0f;
    }

    const int compositionTotal = options.boxCount + options.circleCount;
    if (compositionTotal <= 0) {
        settings.steadyBoxCount = settings.steadyBodyCount / 2;
    } else {
        const int64_t scaledBoxCount =
            static_cast<int64_t>(settings.steadyBodyCount) * static_cast<int64_t>(options.boxCount);
        settings.steadyBoxCount = static_cast<int>(scaledBoxCount / compositionTotal);
    }

    settings.steadyBoxCount = std::clamp(settings.steadyBoxCount, 0, settings.steadyBodyCount);
    settings.steadyCircleCount = settings.steadyBodyCount - settings.steadyBoxCount;
    return settings;
}

struct GridLayoutMetrics {
    size_t columnCount = 1;
    float cellSize = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float left = 0.0f;
    float top = 0.0f;
};

GridLayoutMetrics computeGridLayout(size_t itemCount, float maxBodyExtent, float cellPadding,
                                    float spawnMargin, float minimumWidth, float minimumHeight,
                                    bool scaleColumnsByAspect) {
    const float cellSize = maxBodyExtent + cellPadding;
    const float usableWidth = std::max(minimumWidth - 2.0f * spawnMargin, cellSize);
    size_t columnCount = std::max<size_t>(1, static_cast<size_t>(usableWidth / cellSize));
    if (scaleColumnsByAspect) {
        const double aspectRatio =
            static_cast<double>(minimumWidth) / static_cast<double>(minimumHeight);
        const size_t scaledColumns = std::max<size_t>(
            1, static_cast<size_t>(
                   std::ceil(std::sqrt(static_cast<double>(itemCount) * aspectRatio))));
        columnCount = std::max(columnCount, scaledColumns);
    }
    const size_t rowCount = std::max<size_t>(1, (itemCount + columnCount - 1) / columnCount);
    const float width =
        std::max(minimumWidth, static_cast<float>(columnCount) * cellSize + 2.0f * spawnMargin);
    const float height =
        std::max(minimumHeight, static_cast<float>(rowCount) * cellSize + 2.0f * spawnMargin);
    return {columnCount, cellSize, width, height, -0.5f * width, -0.5f * height};
}

Eigen::Vector2f gridCellCenter(float left, float top, float spawnMargin, float cellSize,
                               size_t columnCount, size_t index) {
    const float x =
        left + spawnMargin + (static_cast<float>(index % columnCount) + 0.5f) * cellSize;
    const float y = top + spawnMargin + (static_cast<float>(index / columnCount) + 0.5f) * cellSize;
    return {x, y};
}

RigidBodyContainerLayout calculateRigidBodyContainerLayout(
    const RigidBodyContainerScenarioSettings& settings) {
    const auto m = computeGridLayout(
        static_cast<size_t>(settings.boxCount + settings.circleCount),
        std::max({settings.boxWidth, settings.boxHeight, settings.circleRadius * 2.0f}),
        settings.cellPadding, settings.spawnMargin, settings.minimumInteriorWidth,
        settings.minimumInteriorHeight, true);
    return {m.columnCount, m.cellSize, m.width, m.height, m.left, m.top};
}

AddRemoveScenarioLayout calculateAddRemoveScenarioLayout(
    const AddRemoveScenarioSettings& settings) {
    const auto m = computeGridLayout(
        static_cast<size_t>(settings.steadyBodyCount),
        std::max({settings.boxWidth, settings.boxHeight, settings.circleRadius * 2.0f}),
        settings.cellPadding, settings.spawnMargin, settings.minimumWidth, settings.minimumHeight,
        false);
    return {m.columnCount, m.cellSize, m.width, m.height, m.left, m.top};
}

BroadPhaseStressScenarioLayout calculateBroadPhaseStressScenarioLayout(
    const BroadPhaseStressScenarioSettings& settings) {
    const size_t totalBodyCount = static_cast<size_t>(std::max(1, settings.bodyCount));
    const size_t columnCount = std::max<size_t>(
        1, static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(totalBodyCount)))));
    const size_t rowCount = std::max<size_t>(1, (totalBodyCount + columnCount - 1) / columnCount);

    const float width =
        settings.boxWidth +
        static_cast<float>(std::max<size_t>(0, columnCount - 1)) * settings.spawnStepX;
    const float height =
        settings.boxHeight +
        static_cast<float>(std::max<size_t>(0, rowCount - 1)) * settings.spawnStepY;

    return {totalBodyCount, columnCount, width, height, -0.5f * width, -0.5f * height};
}

Eigen::Vector2f calculateRigidBodyContainerSpawnPosition(
    const RigidBodyContainerLayout& layout, const RigidBodyContainerScenarioSettings& settings,
    const size_t spawnIndex) {
    const Eigen::Vector2f base = gridCellCenter(layout.left, layout.top, settings.spawnMargin,
                                                layout.cellSize, layout.columnCount, spawnIndex);
    const float xJitter = static_cast<float>(static_cast<int>(spawnIndex % 3) - 1) * 2.0f;
    const float yJitter = static_cast<float>(static_cast<int>(spawnIndex % 4) - 1) * 1.5f;
    return {base.x() + xJitter, base.y() + yJitter};
}

Eigen::Vector2f calculateBroadPhaseStressSpawnPosition(
    const BroadPhaseStressScenarioLayout& layout, const BroadPhaseStressScenarioSettings& settings,
    const size_t spawnIndex) {
    const size_t columnIndex = spawnIndex % layout.columnCount;
    const size_t rowIndex = spawnIndex / layout.columnCount;
    const float x = layout.left + 0.5f * settings.boxWidth +
                    static_cast<float>(columnIndex) * settings.spawnStepX;
    const float y =
        layout.top + 0.5f * settings.boxHeight + static_cast<float>(rowIndex) * settings.spawnStepY;
    return Eigen::Vector2f(x, y);
}

std::vector<bool> buildAddRemoveSlotShapeMap(const AddRemoveScenarioSettings& settings) {
    std::vector<bool> slotUsesBox(static_cast<size_t>(settings.steadyBodyCount), false);
    size_t assignedBoxCount = 0;

    for (size_t slotIndex = 0; slotIndex < slotUsesBox.size(); ++slotIndex) {
        const size_t expectedBoxCount =
            (static_cast<size_t>(slotIndex + 1) * static_cast<size_t>(settings.steadyBoxCount)) /
            static_cast<size_t>(std::max(1, settings.steadyBodyCount));
        const bool useBox = assignedBoxCount < expectedBoxCount;
        slotUsesBox[slotIndex] = useBox;
        if (useBox) {
            assignedBoxCount++;
        }
    }

    return slotUsesBox;
}

const char* bodyTypeName(const BodyType bodyType) {
    switch (bodyType) {
        case DYNAMIC:
            return "dynamic";
        case STATIC:
            return "static";
        case KINEMATIC:
            return "kinematic";
    }

    return "unknown";
}

Eigen::Vector2f calculateAddRemoveInitialVelocity(const size_t spawnIndex) {
    constexpr std::array<float, 8> horizontalVelocityPattern = {-72.0f, 60.0f, -48.0f, 84.0f,
                                                                -64.0f, 52.0f, -88.0f, 68.0f};
    constexpr std::array<float, 6> verticalVelocityPattern = {34.0f,  -28.0f, 22.0f,
                                                              -40.0f, 30.0f,  -18.0f};

    return Eigen::Vector2f(horizontalVelocityPattern[spawnIndex % horizontalVelocityPattern.size()],
                           verticalVelocityPattern[spawnIndex % verticalVelocityPattern.size()]);
}

Eigen::Vector2f calculateRigidBodyContainerInitialVelocity(const size_t spawnIndex) {
    constexpr std::array<float, 8> horizontalVelocityPattern = {-48.0f, 36.0f, -28.0f, 44.0f,
                                                                -40.0f, 24.0f, -32.0f, 52.0f};
    constexpr std::array<float, 6> verticalVelocityPattern = {0.0f, -18.0f, -12.0f,
                                                              8.0f, -6.0f,  14.0f};
    return Eigen::Vector2f(horizontalVelocityPattern[spawnIndex % horizontalVelocityPattern.size()],
                           verticalVelocityPattern[spawnIndex % verticalVelocityPattern.size()]);
}

Eigen::Vector2f calculateBroadPhaseStressPhaseCenter(
    const BroadPhaseStressScenarioSettings& settings, const size_t phaseIndex) {
    const float sx = (phaseIndex & 1u) ? settings.phaseOffset : -settings.phaseOffset;
    const float sy = (phaseIndex & 2u) ? settings.phaseOffset : -settings.phaseOffset;
    return {sx, sy};
}

float calculateRigidBodyContainerAngularVelocity(const size_t spawnIndex) {
    constexpr std::array<float, 8> angularVelocityPattern = {-1.4f, 0.9f, -0.7f, 1.1f,
                                                             -1.2f, 0.8f, -0.6f, 1.3f};
    return angularVelocityPattern[spawnIndex % angularVelocityPattern.size()];
}

void createEnclosureWalls(platformator::Runtime& runtime, float cx, float cy, float interiorWidth,
                          float interiorHeight, float wallThickness, float floorExtraOffset,
                          float friction, float restitution, bool attachSprites,
                          const std::string& floorName, const std::string& ceilingName,
                          const std::string& leftName, const std::string& rightName) {
    const float halfWidth = interiorWidth * 0.5f;
    const float halfHeight = interiorHeight * 0.5f;
    const float horizontalWallWidth = interiorWidth + 2.0f * wallThickness;
    const float verticalWallHeight = interiorHeight + 2.0f * wallThickness;
    const auto addWall = [&](const std::string& name, float x, float y, float w, float h) {
        createBenchmarkBody(runtime, {.name = name,
                                      .x = x,
                                      .y = y,
                                      .width = w,
                                      .height = h,
                                      .friction = friction,
                                      .restitution = restitution,
                                      .attachSprite = attachSprites});
    };
    addWall(floorName, cx, cy + halfHeight + wallThickness * 0.5f + floorExtraOffset,
            horizontalWallWidth, wallThickness);
    addWall(ceilingName, cx, cy - halfHeight - wallThickness * 0.5f, horizontalWallWidth,
            wallThickness);
    addWall(leftName, cx - halfWidth - wallThickness * 0.5f, cy, wallThickness, verticalWallHeight);
    addWall(rightName, cx + halfWidth + wallThickness * 0.5f, cy, wallThickness,
            verticalWallHeight);
}

GameObject* createBroadPhaseBody(platformator::Runtime& runtime,
                                 const BenchmarkRunnerOptions& options,
                                 const broad_workload::Body& body) {
    return createBenchmarkBody(runtime, {.x = body.x,
                                         .y = body.y,
                                         .width = body.width,
                                         .height = body.height,
                                         .radius = body.circle ? body.width / 2 : 0,
                                         .bodyType = DYNAMIC,
                                         .velocity = {float(body.dx / options.timeDelta),
                                                      float(body.dy / options.timeDelta)},
                                         .attachSprite = options.renderFrames});
}

void buildBroadPhaseScenario(platformator::Runtime& runtime,
                             const BenchmarkRunnerOptions& options) {
    const int laneCount = std::max(1, options.broadPhaseElementCount);
    constexpr float laneStepY = 80.0f;
    constexpr float laneSize = 48.0f;
    constexpr std::array<float, 16> startXPattern = {
        -1400.0f, 1470.0f, -1540.0f, 1610.0f, -1680.0f, 1750.0f, -1820.0f, 1890.0f,
        -1960.0f, 2030.0f, -2100.0f, 2170.0f, -2240.0f, 2310.0f, -2380.0f, 2450.0f};
    constexpr std::array<float, 16> velocityXPattern = {
        420.0f,  -500.0f,  580.0f,  -660.0f,  740.0f,  -820.0f,  900.0f,  -980.0f,
        1060.0f, -1140.0f, 1220.0f, -1300.0f, 1380.0f, -1460.0f, 1540.0f, -1620.0f};
    const float laneStartY = -0.5f * static_cast<float>(laneCount - 1) * laneStepY;

    std::fprintf(stdout, "[Benchmark][Scenario] lane_count=%d\n", laneCount);

    for (int laneIndex = 0; laneIndex < laneCount; ++laneIndex) {
        const size_t patternIndex = static_cast<size_t>(laneIndex) % startXPattern.size();
        createBenchmarkBody(
            runtime, {.name = formatIndexedName("Lane Mover", static_cast<size_t>(laneIndex)),
                      .x = startXPattern[patternIndex],
                      .y = laneStartY + static_cast<float>(laneIndex) * laneStepY,
                      .width = laneSize,
                      .height = laneSize,
                      .bodyType = KINEMATIC,
                      .velocity = {velocityXPattern[patternIndex], 0.0f},
                      .attachSprite = options.renderFrames});
    }
}

void buildBroadPhaseStressScenario(platformator::Runtime& runtime,
                                   const BenchmarkRunnerOptions& options,
                                   BroadPhaseStressScenarioState& state) {
    state.movingBodies.clear();
    state.movingBodies.reserve(state.layout.totalBodyCount);
    state.phaseIndex = 0;

    std::fprintf(stdout,
                 "[Benchmark][Scenario] body_count=%d cluster_width=%.1f cluster_height=%.1f "
                 "phase_offset=%.1f\n",
                 state.settings.bodyCount, state.layout.width, state.layout.height,
                 state.settings.phaseOffset);

    const Eigen::Vector2f phaseCenter =
        calculateBroadPhaseStressPhaseCenter(state.settings, state.phaseIndex);

    for (size_t spawnIndex = 0; spawnIndex < state.layout.totalBodyCount; ++spawnIndex) {
        const Eigen::Vector2f position =
            phaseCenter +
            calculateBroadPhaseStressSpawnPosition(state.layout, state.settings, spawnIndex);

        GameObject* object = createBenchmarkBody(
            runtime, {.name = formatIndexedName("Dense Broad Mover", spawnIndex),
                      .x = position.x(),
                      .y = position.y(),
                      .width = state.settings.boxWidth,
                      .height = state.settings.boxHeight,
                      .isTrigger = true,
                      .attachSprite = options.renderFrames});
        if (BoxCollider* collider = object->getComponent<BoxCollider>()) {
            collider->setCollisionMask(0);
        }

        state.movingBodies.push_back(object);
    }
}

std::vector<float> generateCenteredAxisPositions(const int count, const float extent) {
    const int clampedCount = std::max(1, count);
    if (clampedCount == 1) {
        return {0.0f};
    }
    std::vector<float> positions;
    positions.reserve(static_cast<size_t>(clampedCount));
    const float step = (2.0f * extent) / static_cast<float>(clampedCount - 1);
    for (int index = 0; index < clampedCount; ++index) {
        positions.push_back(-extent + static_cast<float>(index) * step);
    }
    return positions;
}

NarrowPhaseScenarioLayout calculateNarrowPhaseScenarioLayout(
    const BenchmarkRunnerOptions& options) {
    NarrowPhaseScenarioLayout layout;
    layout.elementCount = std::max(1, options.narrowPhaseElementCount);

    // Use the exact same physics geometry for headless and rendered runs so --render
    // never alters collision topology.
    layout.columnPositions = generateCenteredAxisPositions(layout.elementCount, 125.0f);
    layout.rowPositions = generateCenteredAxisPositions(layout.elementCount, 125.0f);
    layout.horizontalBandPositions = generateCenteredAxisPositions(layout.elementCount, 140.0f);
    layout.verticalBandPositions = generateCenteredAxisPositions(layout.elementCount, 140.0f);
    layout.lineWidth = 360.0f;
    layout.lineHeight = 360.0f;
    return layout;
}

void buildNarrowPhaseScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                              NarrowPhaseScenarioState& state) {
    constexpr std::array<float, 8> bandSpeedPattern = {20.0f, -20.0f, 24.0f, -24.0f,
                                                       20.0f, -20.0f, 24.0f, -24.0f};
    const auto& layout = state.layout;
    state.horizontalBands.clear();
    state.verticalBands.clear();
    state.horizontalBands.reserve(layout.horizontalBandPositions.size());
    state.verticalBands.reserve(layout.verticalBandPositions.size());
    state.bandBound = 140.0f;

    std::fprintf(
        stdout,
        "[Benchmark][Scenario] narrow_element_count=%d layout_width=%.1f layout_height=%.1f\n",
        layout.elementCount, layout.lineWidth, layout.lineHeight);

    for (size_t index = 0; index < layout.columnPositions.size(); ++index) {
        createBenchmarkBody(runtime, {.name = formatIndexedName("Trigger Column", index),
                                      .x = layout.columnPositions[index],
                                      .width = layout.columnWidth,
                                      .height = layout.lineHeight,
                                      .isTrigger = true,
                                      .attachSprite = options.renderFrames});
    }

    for (size_t index = 0; index < layout.rowPositions.size(); ++index) {
        createBenchmarkBody(runtime, {.name = formatIndexedName("Trigger Row", index),
                                      .y = layout.rowPositions[index],
                                      .width = layout.lineWidth,
                                      .height = layout.rowHeight,
                                      .isTrigger = true,
                                      .attachSprite = options.renderFrames});
    }

    for (size_t index = 0; index < layout.horizontalBandPositions.size(); ++index) {
        const float speed = bandSpeedPattern[index % bandSpeedPattern.size()];
        state.horizontalBands.push_back(
            createBenchmarkBody(runtime, {.name = formatIndexedName("Horizontal Band", index),
                                          .y = layout.horizontalBandPositions[index],
                                          .width = layout.lineWidth,
                                          .height = layout.bandThickness,
                                          .bodyType = KINEMATIC,
                                          .velocity = {0.0f, speed},
                                          .isTrigger = true,
                                          .attachSprite = options.renderFrames}));
    }

    for (size_t index = 0; index < layout.verticalBandPositions.size(); ++index) {
        const float speed = bandSpeedPattern[index % bandSpeedPattern.size()];
        state.verticalBands.push_back(
            createBenchmarkBody(runtime, {.name = formatIndexedName("Vertical Band", index),
                                          .x = layout.verticalBandPositions[index],
                                          .width = layout.bandThickness,
                                          .height = layout.lineHeight,
                                          .bodyType = KINEMATIC,
                                          .velocity = {speed, 0.0f},
                                          .isTrigger = true,
                                          .attachSprite = options.renderFrames}));
    }
}

void buildRigidBodyContainerScenario(platformator::Runtime& runtime,
                                     const BenchmarkRunnerOptions& options,
                                     const RigidBodyContainerScenarioSettings& settings,
                                     const RigidBodyContainerLayout& layout) {
    const bool attachSprites = options.renderFrames;

    // Add a small floor margin (20.0f) to prevent initial overlaps with spawned bodies.
    createEnclosureWalls(runtime, 0.0f, 0.0f, layout.interiorWidth, layout.interiorHeight,
                         settings.wallThickness, 20.0f, settings.friction, settings.restitution,
                         attachSprites, "Container Floor", "Container Ceiling",
                         "Container Left Wall", "Container Right Wall");
    std::fprintf(stdout,
                 "[Benchmark][Scenario] box_count=%d circle_count=%d container_width=%.1f "
                 "container_height=%.1f\n",
                 settings.boxCount, settings.circleCount, layout.interiorWidth,
                 layout.interiorHeight);

    int spawnedBoxCount = 0;
    int spawnedCircleCount = 0;
    size_t spawnIndex = 0;
    while (spawnedBoxCount < settings.boxCount || spawnedCircleCount < settings.circleCount) {
        const bool shouldSpawnBox =
            spawnedBoxCount < settings.boxCount &&
            (spawnedCircleCount >= settings.circleCount || spawnIndex % 2 == 0);
        const Eigen::Vector2f position =
            calculateRigidBodyContainerSpawnPosition(layout, settings, spawnIndex);
        BenchmarkBodySpec spec{
            .x = position.x(),
            .y = position.y(),
            .bodyType = DYNAMIC,
            .gravity = true,
            .velocity = calculateRigidBodyContainerInitialVelocity(spawnIndex),
            .friction = settings.friction,
            .restitution = settings.restitution,
            .angularVelocity = calculateRigidBodyContainerAngularVelocity(spawnIndex),
            .attachSprite = attachSprites,
        };
        if (shouldSpawnBox) {
            spec.name = formatIndexedName("Container Box", static_cast<size_t>(spawnedBoxCount++));
            spec.width = settings.boxWidth;
            spec.height = settings.boxHeight;
        } else {
            spec.name =
                formatIndexedName("Container Circle", static_cast<size_t>(spawnedCircleCount++));
            spec.radius = settings.circleRadius;
        }
        createBenchmarkBody(runtime, spec);
        spawnIndex++;
    }
}

AddRemoveManagedBody spawnAddRemoveManagedBody(platformator::Runtime& runtime,
                                               AddRemoveScenarioState& state,
                                               const size_t slotIndex, const bool attachSprites) {
    const AddRemoveScenarioSettings& settings = state.settings;
    const Eigen::Vector2f position =
        gridCellCenter(state.layout.left, state.layout.top, settings.spawnMargin,
                       state.layout.cellSize, state.layout.columnCount, slotIndex);
    const size_t spawnIndex = state.spawnedBoxCount + state.spawnedCircleCount;
    BenchmarkBodySpec spec{
        .x = position.x(),
        .y = position.y(),
        .bodyType = settings.bodyType,
        .velocity = settings.movingBodies ? calculateAddRemoveInitialVelocity(spawnIndex)
                                          : Eigen::Vector2f::Zero(),
        .isTrigger = settings.isTrigger,
        .friction = settings.friction,
        .restitution = settings.restitution,
        .attachSprite = attachSprites,
    };
    if (state.slotUsesBox[slotIndex]) {
        spec.name = formatIndexedName("Churn Box", state.spawnedBoxCount++);
        spec.width = settings.boxWidth;
        spec.height = settings.boxHeight;
    } else {
        spec.name = formatIndexedName("Churn Circle", state.spawnedCircleCount++);
        spec.radius = settings.circleRadius;
    }
    return {createBenchmarkBody(runtime, spec), slotIndex};
}

void buildAddRemoveScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                            AddRemoveScenarioState& state) {
    state.slotUsesBox = buildAddRemoveSlotShapeMap(state.settings);
    state.activeBodies.clear();
    state.freeSlotIndices.clear();
    state.spawnedBoxCount = 0;
    state.spawnedCircleCount = 0;

    const bool attachSprites = options.renderFrames;
    std::fprintf(
        stdout,
        "[Benchmark][Scenario] steady_count=%d add_count=%d remove_count=%d steady_box_count=%d "
        "steady_circle_count=%d grid_width=%.1f grid_height=%.1f body_type=%s trigger=%s "
        "moving=%s\n",
        state.settings.steadyBodyCount, state.settings.addCountPerFrame,
        state.settings.removeCountPerFrame, state.settings.steadyBoxCount,
        state.settings.steadyCircleCount, state.layout.width, state.layout.height,
        bodyTypeName(state.settings.bodyType), state.settings.isTrigger ? "true" : "false",
        state.settings.movingBodies ? "true" : "false");

    for (size_t slotIndex = 0; slotIndex < static_cast<size_t>(state.settings.steadyBodyCount);
         ++slotIndex) {
        state.activeBodies.push_back(
            spawnAddRemoveManagedBody(runtime, state, slotIndex, attachSprites));
    }
}

class ContactObserver : public Behavior {
   public:
    std::string getTypeName() const override {
        return "BenchmarkContactObserver";
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json::object();
    }

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}

    void onCollisionEnter(const Collision*, Collider*, double) override {}

    void onCollisionExit(Collider*, double) override {}
};

void buildPersistentContacts(platformator::Runtime& runtime,
                             const BenchmarkRunnerOptions& options) {
    for (int i = 0; i < options.contactPairCount; ++i) {
        for (int endpoint = 0; endpoint < 2; ++endpoint) {
            auto* object =
                runtime.createGameObject()
                    ->setName("Contact " + std::to_string(i) + "/" + std::to_string(endpoint))
                    ->setPosition({float(i % 32) * 80 + endpoint, float(i / 32) * 80})
                    ->addComponent<BoxCollider>(4, 4);
            object->getComponent<BoxCollider>()->setIsTrigger(true);
            if (options.renderFrames) {
                const char* texturePath = endpoint == 0 ? "assets/textures/black_square.png"
                                                        : "assets/textures/red_circle.png";
                object->addComponent<Sprite>(texturePath, 4.0f, 4.0f);
            }
            if (endpoint < options.scriptedEndpoints) {
                object->addComponent<ScriptComponent>()
                    ->getComponent<ScriptComponent>()
                    ->addBehavior(new ContactObserver);
            }
        }
    }
}

size_t idealWorldChamberCount(const int totalBodyCount) {
    const size_t clamped = static_cast<size_t>(std::max(1, totalBodyCount));
    return (clamped + static_cast<size_t>(IDEAL_WORLD_BODIES_PER_CHAMBER) - 1) /
           static_cast<size_t>(IDEAL_WORLD_BODIES_PER_CHAMBER);
}

void buildIdealWorldScenario(platformator::Runtime& runtime,
                             const BenchmarkRunnerOptions& options) {
    const size_t totalBodies = static_cast<size_t>(std::max(1, options.idealWorldBodyCount));
    const size_t chamberCount = idealWorldChamberCount(options.idealWorldBodyCount);
    const size_t chamberCols = std::max<size_t>(
        1, static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(chamberCount)))));
    const size_t chamberRows = std::max<size_t>(1, (chamberCount + chamberCols - 1) / chamberCols);

    constexpr float chamberInterior = 300.0f;
    constexpr float wallThickness = 24.0f;
    constexpr float chamberPitch =
        600.0f;  // 3 * GRID_CELL_SIZE keeps neighboring chambers in disjoint grid cells
    constexpr float boxSize = 24.0f;
    constexpr float circleRadius = 12.0f;
    constexpr float bodyStep = 46.0f;
    constexpr float friction = 0.8f;
    constexpr float restitution = 0.15f;
    const bool attachSprites = options.renderFrames;

    const float worldOriginX = -0.5f * static_cast<float>(chamberCols - 1) * chamberPitch;
    const float worldOriginY = -0.5f * static_cast<float>(chamberRows - 1) * chamberPitch;

    std::fprintf(stdout,
                 "[Benchmark][Scenario] ideal_world dynamic_bodies=%zu chambers=%zu "
                 "static_walls=%zu pitch=%.1f\n",
                 totalBodies, chamberCount, chamberCount * 4, chamberPitch);

    size_t spawned = 0;
    for (size_t chamberIndex = 0; chamberIndex < chamberCount; ++chamberIndex) {
        const size_t cCol = chamberIndex % chamberCols;
        const size_t cRow = chamberIndex / chamberCols;
        const float cx = worldOriginX + static_cast<float>(cCol) * chamberPitch;
        const float cy = worldOriginY + static_cast<float>(cRow) * chamberPitch;
        createEnclosureWalls(runtime, cx, cy, chamberInterior, chamberInterior, wallThickness, 0.0f,
                             friction, restitution, attachSprites,
                             formatIndexedName("Chamber Floor", chamberIndex),
                             formatIndexedName("Chamber Ceiling", chamberIndex),
                             formatIndexedName("Chamber Left", chamberIndex),
                             formatIndexedName("Chamber Right", chamberIndex));

        for (size_t localIndex = 0;
             localIndex < static_cast<size_t>(IDEAL_WORLD_BODIES_PER_CHAMBER) &&
             spawned < totalBodies;
             ++localIndex, ++spawned) {
            const float jitterX = static_cast<float>(static_cast<int>(spawned % 3) - 1) * 1.5f;
            const float jitterY = static_cast<float>(static_cast<int>(spawned % 4) - 1) * 1.0f;
            BenchmarkBodySpec spec{
                .x = cx + (static_cast<float>(localIndex % 5) - 2.0f) * bodyStep + jitterX,
                .y = cy + (static_cast<float>(localIndex / 5) - 1.5f) * bodyStep + jitterY,
                .bodyType = DYNAMIC,
                .gravity = true,
                .velocity = calculateRigidBodyContainerInitialVelocity(spawned),
                .friction = friction,
                .restitution = restitution,
                .angularVelocity = calculateRigidBodyContainerAngularVelocity(spawned),
                .attachSprite = attachSprites,
            };
            if (spawned % 2 == 0) {
                spec.name = formatIndexedName("Ideal Box", spawned);
                spec.width = boxSize;
                spec.height = boxSize;
            } else {
                spec.name = formatIndexedName("Ideal Circle", spawned);
                spec.radius = circleRadius;
            }
            createBenchmarkBody(runtime, spec);
        }
    }
}

// Layouts adapted from Box2D v3.2.0 shared/benchmarks.c (Erin Catto, MIT).
void buildBox2DScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options) {
    const bool smash = options.scenario == BenchmarkScenario::Smash;
    if (!smash) {
        platformator_detail::RuntimeAccess::physicsManager()->disableSleepingForBenchmark();
    }

    const auto addBox = [&](float x, float y, float width, float height, BodyType type,
                            float density = 1.0f) {
        auto* body = createBenchmarkBody(runtime, {.x = x * box2dUnitsPerMeter,
                                                   .y = -y * box2dUnitsPerMeter,
                                                   .width = width * box2dUnitsPerMeter,
                                                   .height = height * box2dUnitsPerMeter,
                                                   .bodyType = type,
                                                   .gravity = !smash && type == DYNAMIC,
                                                   .friction = 0.6f,
                                                   .attachSprite = options.renderFrames})
                         ->getComponent<Rigidbody>();
        if (type == DYNAMIC) {
            body->setMass(width * height * density);
        }
        return body;
    };
    const auto addPyramid = [&](int base, float left, float floor) {
        for (int row = 0; row < base; ++row) {
            for (int column = 0; column < base - row; ++column) {
                addBox(left + 0.5f * (row + 1) + column, floor + row + 0.5f, 1.0f, 1.0f, DYNAMIC);
            }
        }
    };

    if (options.scenario == BenchmarkScenario::LargePyramid) {
        addBox(0.0f, -1.0f, 200.0f, 2.0f, STATIC);
        addPyramid(100, -50.0f, 0.0f);
    } else if (options.scenario == BenchmarkScenario::ManyPyramids) {
        constexpr int rows = 20;
        constexpr int columns = 20;
        constexpr float pitch = 11.0f;
        constexpr float floorWidth = columns * pitch;
        constexpr float floorThickness = 0.1f;
        for (int row = 0; row < rows; ++row) {
            addBox(0.0f, pitch * row - floorThickness / 2, floorWidth, floorThickness, STATIC);
        }
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                addPyramid(10, -floorWidth / 2 + pitch * column + 0.5f, pitch * row);
            }
        }
    } else {
        constexpr float blockSize = 0.4f;
        constexpr int columns = 120;
        constexpr int rows = 80;
        addBox(-20.0f, 0.0f, 8.0f, 8.0f, DYNAMIC, 8.0f)
            ->setVelocity({40.0f * box2dUnitsPerMeter, 0.0f});
        std::vector<Rigidbody*> blocks;
        blocks.reserve(columns * rows);
        for (int column = 0; column < columns; ++column) {
            for (int row = 0; row < rows; ++row) {
                blocks.push_back(addBox(30.0f + column * blockSize, (row - rows / 2.0f) * blockSize,
                                        blockSize, blockSize, DYNAMIC));
            }
        }
        // Publishing queued transforms wakes their bodies. Put the pile to sleep after publication.
        platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
        for (auto* block : blocks) {
            block->setIsSleeping(true);
        }
    }
}
}  // namespace

BenchmarkScenario parseScenario(const std::string& value) {
    for (const auto& [scenario, name] : kScenarioNames) {
        if (value == name) {
            return scenario;
        }
    }
    throw std::runtime_error("Unknown benchmark scenario: " + value);
}

const char* scenarioName(const BenchmarkScenario scenario) {
    for (const auto& [entry, name] : kScenarioNames) {
        if (entry == scenario) {
            return name;
        }
    }
    return "scene";
}

void advanceDynamicBroadPhase(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                              DynamicBroadPhaseState& state) {
    const auto& layout = state.layout;
    const size_t step = state.step++;
    if (step && step % layout.halfPeriod == 0) {
        for (size_t i = 0; i < layout.count; ++i) {
            const auto b = layout.body(i, step);
            state.objects[i]->getComponent<Rigidbody>()->setVelocity(
                {float(b.dx / options.timeDelta), float(b.dy / options.timeDelta)});
        }
    }
    for (size_t j = 0; j < layout.replacements; ++j) {
        const size_t i = layout.replacement(step, j);
        runtime.destroyGameObject(state.objects[i]);
        state.objects[i] = createBroadPhaseBody(runtime, options, layout.body(i, step));
        // Alternate opacity on consecutive sweeps so replacement is visible in demos.
        if (options.renderFrames && ((step * layout.replacements + j) / layout.count) % 2 == 0) {
            state.objects[i]->getComponent<Sprite>()->setColor(255, 255, 255, 100);
        }
    }
}

void applyBroadPhaseStressScenarioMotion(BroadPhaseStressScenarioState& state) {
    state.phaseIndex = (state.phaseIndex + 1) % 4;
    const Eigen::Vector2f phaseCenter =
        calculateBroadPhaseStressPhaseCenter(state.settings, state.phaseIndex);

    for (size_t spawnIndex = 0; spawnIndex < state.movingBodies.size(); ++spawnIndex) {
        state.movingBodies[spawnIndex]->setPosition(
            phaseCenter +
            calculateBroadPhaseStressSpawnPosition(state.layout, state.settings, spawnIndex));
    }
}

void applyNarrowPhaseScenarioMotion(NarrowPhaseScenarioState& state) {
    const auto bounceBands = [bound = state.bandBound](const std::vector<GameObject*>& bands,
                                                       int axis) {
        for (GameObject* band : bands) {
            if (auto* body = band ? band->getComponent<Rigidbody>() : nullptr) {
                const float coord = band->getPosition()[axis];
                Eigen::Vector2f velocity = body->getVelocity();
                if ((coord >= bound && velocity[axis] > 0.0f) ||
                    (coord <= -bound && velocity[axis] < 0.0f)) {
                    velocity[axis] = -velocity[axis];
                    body->setVelocity(velocity);
                }
            }
        }
    };
    bounceBands(state.horizontalBands, 1);
    bounceBands(state.verticalBands, 0);
}

void applyAddRemoveScenarioChurn(platformator::Runtime& runtime, AddRemoveScenarioState& state,
                                 const bool attachSprites) {
    const size_t removeCount = std::min(static_cast<size_t>(state.settings.removeCountPerFrame),
                                        state.activeBodies.size());
    for (size_t index = 0; index < removeCount; ++index) {
        const AddRemoveManagedBody removedBody = state.activeBodies.front();
        state.activeBodies.pop_front();
        runtime.destroyGameObject(removedBody.object);
        state.freeSlotIndices.push_back(removedBody.slotIndex);
    }

    const size_t addCount = std::min(static_cast<size_t>(state.settings.addCountPerFrame),
                                     state.freeSlotIndices.size());
    for (size_t index = 0; index < addCount; ++index) {
        const size_t slotIndex = state.freeSlotIndices.back();
        state.freeSlotIndices.pop_back();
        state.activeBodies.push_back(
            spawnAddRemoveManagedBody(runtime, state, slotIndex, attachSprites));
    }
}

void buildScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                   ResolvedScenario& scenario) {
    switch (options.scenario) {
        case BenchmarkScenario::BroadPhaseDynamic:
        case BenchmarkScenario::BroadPhaseClusters:
        case BenchmarkScenario::BroadPhaseClustersMixed:
        case BenchmarkScenario::BroadPhaseSizes:
        case BenchmarkScenario::BroadPhaseChurn:
        case BenchmarkScenario::BroadPhaseDense: {
            auto& state = scenario.dynamicBroadPhase;
            state.objects.reserve(state.layout.count);
            for (size_t i = 0; i < state.layout.count; ++i) {
                state.objects.push_back(
                    createBroadPhaseBody(runtime, options, state.layout.body(i, 0)));
            }
            return;
        }
        case BenchmarkScenario::BroadPhase:
            buildBroadPhaseScenario(runtime, options);
            return;
        case BenchmarkScenario::BroadPhaseStress:
            buildBroadPhaseStressScenario(runtime, options, scenario.broadPhaseStress);
            return;
        case BenchmarkScenario::NarrowPhase:
            buildNarrowPhaseScenario(runtime, options, scenario.narrowPhase);
            return;
        case BenchmarkScenario::RigidBodyContainer:
            buildRigidBodyContainerScenario(runtime, options, scenario.rigidBodySettings,
                                            scenario.rigidBodyLayout);
            return;
        case BenchmarkScenario::AddAndRemove:
        case BenchmarkScenario::MovingAddAndRemove:
            buildAddRemoveScenario(runtime, options, scenario.addRemove);
            return;
        case BenchmarkScenario::PersistentContacts:
            buildPersistentContacts(runtime, options);
            return;
        case BenchmarkScenario::IdealWorld:
            buildIdealWorldScenario(runtime, options);
            return;
        case BenchmarkScenario::RenderCulling:
            buildRenderScenario(runtime, options, scenario.render);
            return;
        case BenchmarkScenario::LargePyramid:
        case BenchmarkScenario::ManyPyramids:
        case BenchmarkScenario::Smash:
            buildBox2DScenario(runtime, options);
            return;
        case BenchmarkScenario::None:
            return;
    }
}

SDL_FRect fitCameraRectToWindowAspect(const SDL_FRect& cameraRect,
                                      const WindowSettings& windowSettings) {
    const float renderWidth = static_cast<float>(std::max(1, windowSettings.width));
    const float renderHeight = static_cast<float>(std::max(1, windowSettings.height));
    const float targetAspectRatio = renderWidth / renderHeight;

    if (cameraRect.w <= 0.0f || cameraRect.h <= 0.0f || targetAspectRatio <= 0.0f) {
        return cameraRect;
    }

    SDL_FRect adjustedRect = cameraRect;
    const float cameraAspectRatio = cameraRect.w / cameraRect.h;

    if (cameraAspectRatio < targetAspectRatio) {
        const float adjustedWidth = cameraRect.h * targetAspectRatio;
        adjustedRect.x -= 0.5f * (adjustedWidth - cameraRect.w);
        adjustedRect.w = adjustedWidth;
    } else if (cameraAspectRatio > targetAspectRatio) {
        const float adjustedHeight = cameraRect.w / targetAspectRatio;
        adjustedRect.y -= 0.5f * (adjustedHeight - cameraRect.h);
        adjustedRect.h = adjustedHeight;
    }

    return adjustedRect;
}

void configureScenarioCamera(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                             ResolvedScenario& scenario) {
    if (options.renderFrames == false) {
        return;
    }

    runtime.createMainCameraIfNoMainCameraExists();
    Camera* mainCamera = runtime.getMainCamera();
    if (mainCamera == nullptr) {
        return;
    }

    const auto applyRect = [&](const SDL_FRect& rect) {
        mainCamera->setCamera(
            fitCameraRectToWindowAspect(rect, options.runtimeOptions.windowSettings));
    };
    const auto applyCentered = [&](float width, float height) {
        applyRect(SDL_FRect{-0.5f * width, -0.5f * height, width, height});
    };

    switch (options.scenario) {
        case BenchmarkScenario::BroadPhaseDynamic:
        case BenchmarkScenario::BroadPhaseClusters:
        case BenchmarkScenario::BroadPhaseClustersMixed:
        case BenchmarkScenario::BroadPhaseSizes:
        case BenchmarkScenario::BroadPhaseChurn:
        case BenchmarkScenario::BroadPhaseDense:
            applyCentered(scenario.dynamicBroadPhase.layout.width + 64,
                          scenario.dynamicBroadPhase.layout.height + 64);
            return;
        case BenchmarkScenario::BroadPhase: {
            const float laneCount = static_cast<float>(std::max(1, options.broadPhaseElementCount));
            applyCentered(5200.0f, std::max(600.0f, laneCount * 80.0f + 320.0f));
            return;
        }
        case BenchmarkScenario::BroadPhaseStress: {
            const float pad = 2.0f * (scenario.broadPhaseStress.settings.phaseOffset +
                                      scenario.broadPhaseStress.settings.cameraMargin);
            applyCentered(scenario.broadPhaseStress.layout.width + pad,
                          scenario.broadPhaseStress.layout.height + pad);
            return;
        }
        case BenchmarkScenario::NarrowPhase: {
            const auto& layout = scenario.narrowPhase.layout;
            const float pad = 2.0f * layout.cameraMargin;
            applyCentered(layout.lineWidth + pad, layout.lineHeight + pad);
            return;
        }
        case BenchmarkScenario::RigidBodyContainer: {
            const auto& settings = scenario.rigidBodySettings;
            const auto& layout = scenario.rigidBodyLayout;
            const float pad = 2.0f * (settings.wallThickness + settings.cameraMargin);
            applyCentered(layout.interiorWidth + pad, layout.interiorHeight + pad);
            return;
        }
        case BenchmarkScenario::AddAndRemove:
        case BenchmarkScenario::MovingAddAndRemove: {
            const float pad = 2.0f * scenario.addRemove.settings.cameraMargin;
            applyCentered(scenario.addRemove.layout.width + pad,
                          scenario.addRemove.layout.height + pad);
            return;
        }
        case BenchmarkScenario::PersistentContacts: {
            const int count = std::max(1, options.contactPairCount);
            const int cols = std::min(32, count);
            const int rows = (count + 31) / 32;
            const float maxX = static_cast<float>(cols - 1) * 80.0f + 5.0f;
            const float maxY = static_cast<float>(rows - 1) * 80.0f + 4.0f;
            const float pad = 40.0f;
            applyRect(SDL_FRect{-pad, -pad, std::max(120.0f, maxX + 2.0f * pad),
                                std::max(120.0f, maxY + 2.0f * pad)});
            return;
        }
        case BenchmarkScenario::IdealWorld: {
            const size_t chamberCount = idealWorldChamberCount(options.idealWorldBodyCount);
            const size_t cols = std::max<size_t>(
                1, static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(chamberCount)))));
            const size_t rows = std::max<size_t>(1, (chamberCount + cols - 1) / cols);
            applyCentered(static_cast<float>(cols) * 600.0f + 400.0f,
                          static_cast<float>(rows) * 600.0f + 400.0f);
            return;
        }
        case BenchmarkScenario::RenderCulling:
            mainCamera->setCamera({0.0f, 0.0f, RENDER_BENCHMARK_WIDTH, RENDER_BENCHMARK_HEIGHT});
            if (renderProfileSettings(options.renderProfile).moveCamera) {
                scenario.render.movingCamera = mainCamera->getGameObject();
            }
            return;
        case BenchmarkScenario::LargePyramid:
        case BenchmarkScenario::ManyPyramids:
        case BenchmarkScenario::Smash: {
            const auto rect = findBox2DScenario(options.scenario)->cameraMeters;
            applyRect(SDL_FRect{rect.x * box2dUnitsPerMeter, rect.y * box2dUnitsPerMeter,
                                rect.w * box2dUnitsPerMeter, rect.h * box2dUnitsPerMeter});
            return;
        }
        case BenchmarkScenario::None:
            return;
    }
}

namespace {
size_t expectedPopulation(const BenchmarkRunnerOptions& options) {
    const size_t camera = options.renderFrames ? 1 : 0;
    switch (options.scenario) {
        case BenchmarkScenario::BroadPhaseDynamic:
        case BenchmarkScenario::BroadPhaseClusters:
        case BenchmarkScenario::BroadPhaseClustersMixed:
        case BenchmarkScenario::BroadPhaseSizes:
        case BenchmarkScenario::BroadPhaseChurn:
        case BenchmarkScenario::BroadPhaseDense:
        case BenchmarkScenario::BroadPhase:
        case BenchmarkScenario::BroadPhaseStress:
            return options.broadPhaseElementCount + camera;
        case BenchmarkScenario::NarrowPhase:
            return size_t(options.narrowPhaseElementCount) * 4 + camera;
        case BenchmarkScenario::RigidBodyContainer:
            return size_t(options.boxCount) + options.circleCount + 4 + camera;
        case BenchmarkScenario::AddAndRemove:
        case BenchmarkScenario::MovingAddAndRemove:
            return options.addRemoveSteadyCount + camera;
        case BenchmarkScenario::PersistentContacts:
            return size_t(options.contactPairCount) * 2 + camera;
        case BenchmarkScenario::IdealWorld:
            return size_t(options.idealWorldBodyCount) +
                   idealWorldChamberCount(options.idealWorldBodyCount) * 4 + camera;
        case BenchmarkScenario::RenderCulling:
            return size_t(options.spriteCount) + camera;
        case BenchmarkScenario::LargePyramid:
        case BenchmarkScenario::ManyPyramids:
        case BenchmarkScenario::Smash: {
            const auto& scene = *findBox2DScenario(options.scenario);
            return scene.dynamicBodies + scene.staticBodies + camera;
        }
        case BenchmarkScenario::None:
            return 0;
    }
    throw std::logic_error("Unknown benchmark scenario");
}
}  // namespace

ResolvedScenario resolveScenario(const BenchmarkRunnerOptions& options) {
    ResolvedScenario scenario;
    scenario.expectedPopulation = expectedPopulation(options);
    switch (options.scenario) {
        case BenchmarkScenario::BroadPhaseDynamic:
        case BenchmarkScenario::BroadPhaseClusters:
        case BenchmarkScenario::BroadPhaseClustersMixed:
        case BenchmarkScenario::BroadPhaseSizes:
        case BenchmarkScenario::BroadPhaseChurn:
        case BenchmarkScenario::BroadPhaseDense:
            scenario.dynamicBroadPhase.layout = broad_workload::Layout(
                scenarioName(options.scenario), options.broadPhaseElementCount);
            break;
        case BenchmarkScenario::BroadPhaseStress:
            scenario.broadPhaseStress.settings = makeBroadPhaseStressScenarioSettings(options);
            scenario.broadPhaseStress.layout =
                calculateBroadPhaseStressScenarioLayout(scenario.broadPhaseStress.settings);
            break;
        case BenchmarkScenario::NarrowPhase:
            scenario.narrowPhase.layout = calculateNarrowPhaseScenarioLayout(options);
            break;
        case BenchmarkScenario::RigidBodyContainer:
            scenario.rigidBodySettings = makeRigidBodyContainerScenarioSettings(options);
            scenario.rigidBodyLayout =
                calculateRigidBodyContainerLayout(scenario.rigidBodySettings);
            break;
        case BenchmarkScenario::AddAndRemove:
        case BenchmarkScenario::MovingAddAndRemove:
            scenario.addRemove.settings = makeAddRemoveScenarioSettings(options);
            scenario.addRemove.layout =
                calculateAddRemoveScenarioLayout(scenario.addRemove.settings);
            break;
        default:
            break;
    }
    return scenario;
}

nlohmann::json resolvedParameters(const BenchmarkRunnerOptions& options,
                                  const ResolvedScenario& scenario) {
    if (options.scenario == BenchmarkScenario::RenderCulling) {
        const auto& profile = renderProfileSettings(options.renderProfile);
        const bool stationary = !profile.moveCamera && !profile.moveSprites;
        return {{"profile", profile.name},
                {"sprite_count", options.spriteCount},
                {"stationary_visible_count",
                 stationary ? nlohmann::json(renderVisibleCount(options)) : nullptr},
                {"camera_period_steps", profile.moveCamera ? cameraMotionPeriod : 0},
                {"sprite_period_steps", profile.moveSprites ? spriteMotionPeriod : 0},
                {"motion_amplitude", renderMotionAmplitude},
                {"sprite_size", renderSpriteSize},
                {"texture", renderTexturePath},
                {"layout_version", 1}};
    }

    nlohmann::json result = {{"gravity", {GRAVITY_VECTOR_X, GRAVITY_VECTOR_Y}},
                             {"solver_substeps", COLLISION_SOLVER_SUBSTEPS}};
    if (const auto& layout = scenario.dynamicBroadPhase.layout; layout.count) {
        result.update({{"body_count", layout.count},
                       {"body_type", "dynamic"},
                       {"gravity", {0, 0}},
                       {"layout_size", {layout.width, layout.height}},
                       {"columns", layout.columns},
                       {"half_period_steps", layout.halfPeriod},
                       {"replacements_per_step", layout.replacements}});
    } else if (options.scenario == BenchmarkScenario::BroadPhase) {
        result.update({{"body_count", options.broadPhaseElementCount},
                       {"lane_width", 48},
                       {"lane_height", 48},
                       {"lane_spacing", 80}});
    } else if (options.scenario == BenchmarkScenario::BroadPhaseStress) {
        const auto& settings = scenario.broadPhaseStress.settings;
        const auto& layout = scenario.broadPhaseStress.layout;
        result.update({{"body_count", settings.bodyCount},
                       {"box_width", settings.boxWidth},
                       {"box_height", settings.boxHeight},
                       {"spawn_step", {settings.spawnStepX, settings.spawnStepY}},
                       {"phase_offset", settings.phaseOffset},
                       {"layout_size", {layout.width, layout.height}},
                       {"columns", layout.columnCount},
                       {"collision_mask", 0}});
    } else if (options.scenario == BenchmarkScenario::NarrowPhase) {
        const auto& layout = scenario.narrowPhase.layout;
        result.update({{"element_count", layout.elementCount},
                       {"collider_count", 4 * layout.elementCount},
                       {"column_positions", layout.columnPositions},
                       {"row_positions", layout.rowPositions},
                       {"horizontal_band_positions", layout.horizontalBandPositions},
                       {"vertical_band_positions", layout.verticalBandPositions},
                       {"layout_size", {layout.lineWidth, layout.lineHeight}},
                       {"column_width", layout.columnWidth},
                       {"row_height", layout.rowHeight},
                       {"band_thickness", layout.bandThickness},
                       {"triggers", true}});
    } else if (options.scenario == BenchmarkScenario::RigidBodyContainer) {
        const auto& settings = scenario.rigidBodySettings;
        const auto& layout = scenario.rigidBodyLayout;
        result.update({{"box_count", settings.boxCount},
                       {"circle_count", settings.circleCount},
                       {"box_size", {settings.boxWidth, settings.boxHeight}},
                       {"circle_radius", settings.circleRadius},
                       {"wall_thickness", settings.wallThickness},
                       {"layout_size", {layout.interiorWidth, layout.interiorHeight}},
                       {"friction", settings.friction},
                       {"restitution", settings.restitution}});
    } else if (isAddRemoveScenario(options.scenario)) {
        const auto& settings = scenario.addRemove.settings;
        const auto& layout = scenario.addRemove.layout;
        result.update(
            {{"steady_count", settings.steadyBodyCount},
             {"box_count", settings.steadyBoxCount},
             {"circle_count", settings.steadyCircleCount},
             {"add_count", settings.addCountPerFrame},
             {"remove_count", settings.removeCountPerFrame},
             {"effective_churn", std::min(settings.steadyBodyCount, settings.removeCountPerFrame)},
             {"box_size", {settings.boxWidth, settings.boxHeight}},
             {"circle_radius", settings.circleRadius},
             {"layout_size", {layout.width, layout.height}},
             {"moving", settings.movingBodies},
             {"body_type", bodyTypeName(settings.bodyType)}});
    } else if (options.scenario == BenchmarkScenario::PersistentContacts) {
        result.update({{"contact_pair_count", options.contactPairCount},
                       {"scripted_endpoints", options.scriptedEndpoints},
                       {"box_size", {4, 4}},
                       {"pair_spacing", 80},
                       {"triggers", true}});
    } else if (options.scenario == BenchmarkScenario::IdealWorld) {
        const size_t chambers = idealWorldChamberCount(options.idealWorldBodyCount);
        result.update({{"dynamic_body_count", options.idealWorldBodyCount},
                       {"bodies_per_chamber", IDEAL_WORLD_BODIES_PER_CHAMBER},
                       {"chamber_count", chambers},
                       {"static_wall_count", chambers * 4},
                       {"chamber_interior", 300.0f},
                       {"chamber_pitch", 600.0f},
                       {"friction", 0.8f},
                       {"restitution", 0.15f}});
    } else if (const auto* scene = findBox2DScenario(options.scenario)) {
        const bool smash = options.scenario == BenchmarkScenario::Smash;
        result.update({{"box2d_release", "v3.2.0"},
                       {"units_per_meter", box2dUnitsPerMeter},
                       {"dynamic_body_count", scene->dynamicBodies},
                       {"static_body_count", scene->staticBodies},
                       {"gravity", {0.0f, smash ? 0.0f : GRAVITY_VECTOR_Y}},
                       {"sleeping_enabled", smash},
                       {"friction", 0.6f},
                       {"restitution", 0.0f}});
    }
    return result;
}

}  // namespace platformator_benchmark
