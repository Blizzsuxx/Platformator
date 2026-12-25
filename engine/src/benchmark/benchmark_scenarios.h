#pragma once

#include <SDL3/SDL_rect.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <json.hpp>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "benchmark/broadphaseworkload.h"
#include "core/constants.h"
#include "platformator/rigidbody.h"
#include "platformator/runtimeoptions.h"

class GameObject;

namespace platformator {
class Runtime;
}

namespace platformator_benchmark {
constexpr const char* DEFAULT_SCENE_PATH = "assets/scenes/default.scene";
constexpr int DEFAULT_CONTAINER_BOX_COUNT = 400;
constexpr int DEFAULT_CONTAINER_CIRCLE_COUNT = 400;
constexpr int DEFAULT_BROAD_PHASE_ELEMENT_COUNT = 128;
constexpr int DEFAULT_NARROW_PHASE_ELEMENT_COUNT = 8;
constexpr int DEFAULT_ADD_REMOVE_STEADY_BODY_COUNT = 1000;
constexpr int DEFAULT_ADD_REMOVE_CHURN_COUNT = 10;
constexpr int DEFAULT_IDEAL_WORLD_BODY_COUNT = 1000;
constexpr int IDEAL_WORLD_BODIES_PER_CHAMBER = 20;

enum class BenchmarkScenario {
    None,
    BroadPhase,
    BroadPhaseStress,
    BroadPhaseDynamic,
    BroadPhaseClusters,
    BroadPhaseClustersMixed,
    BroadPhaseSizes,
    BroadPhaseChurn,
    BroadPhaseDense,

    NarrowPhase,
    RigidBodyContainer,
    AddAndRemove,
    MovingAddAndRemove,
    PersistentContacts,
    IdealWorld,
    RenderCulling,
    LargePyramid,
    ManyPyramids,
    Smash,
};

enum class RenderProfile {
    AllVisible,
    HalfVisible,
    TenPercentVisible,
    NoneVisible,
    MovingCamera,
    MovingSprites,
    MovingBoth,
};

constexpr int RENDER_BENCHMARK_WIDTH = 640;
constexpr int RENDER_BENCHMARK_HEIGHT = 360;

struct Box2DScenario {
    BenchmarkScenario scenario;
    const char* name;
    size_t dynamicBodies;
    size_t staticBodies;
    SDL_FRect cameraMeters;
};

RuntimeOptions makeDefaultBenchmarkRuntimeOptions();

struct BenchmarkRunnerOptions {
    RuntimeOptions runtimeOptions = makeDefaultBenchmarkRuntimeOptions();
    BenchmarkScenario scenario = BenchmarkScenario::None;
    int warmupFrameCount = 120;
    int measureFrameCount = 600;
    double timeDelta = FRAME_TIME;
    int boxCount = DEFAULT_CONTAINER_BOX_COUNT;
    int circleCount = DEFAULT_CONTAINER_CIRCLE_COUNT;
    int broadPhaseElementCount = DEFAULT_BROAD_PHASE_ELEMENT_COUNT;
    int narrowPhaseElementCount = DEFAULT_NARROW_PHASE_ELEMENT_COUNT;
    int addRemoveSteadyCount = DEFAULT_ADD_REMOVE_STEADY_BODY_COUNT;
    int addRemoveAddCount = DEFAULT_ADD_REMOVE_CHURN_COUNT;
    int addRemoveRemoveCount = DEFAULT_ADD_REMOVE_CHURN_COUNT;
    bool renderFrames = false;
    bool uncappedRendering = false;
    std::string csvOutputPath;
    size_t workers = std::max(1u, std::thread::hardware_concurrency());
    int repetitions = 1, runIndex = 0;
    bool validateInvariants = false;
    int contactPairCount = 100, scriptedEndpoints = 2;
    int idealWorldBodyCount = DEFAULT_IDEAL_WORLD_BODY_COUNT;
    int spriteCount = 1000;
    RenderProfile renderProfile = RenderProfile::AllVisible;
};

struct RigidBodyContainerScenarioSettings {
    int boxCount = DEFAULT_CONTAINER_BOX_COUNT;
    int circleCount = DEFAULT_CONTAINER_CIRCLE_COUNT;
    float boxWidth = 28.0f;
    float boxHeight = 28.0f;
    float circleRadius = 14.0f;
    float wallThickness = 64.0f;
    float spawnMargin = 10.0f;
    float cellPadding = 10.0f;
    float minimumInteriorWidth = 1600.0f;
    float minimumInteriorHeight = 900.0f;
    float cameraMargin = 160.0f;
    float friction = 1.0f;
    float restitution = 0.00f;
};

struct RigidBodyContainerLayout {
    size_t columnCount = 1;
    float cellSize = 0.0f;
    float interiorWidth = 0.0f;
    float interiorHeight = 0.0f;
    float left = 0.0f;
    float top = 0.0f;
};

struct BroadPhaseStressScenarioSettings {
    int bodyCount = DEFAULT_BROAD_PHASE_ELEMENT_COUNT;
    float boxWidth = 48.0f;
    float boxHeight = 48.0f;
    float spawnStepX = 6.0f;
    float spawnStepY = 6.0f;
    float phaseOffset = 320.0f;
    float cameraMargin = 200.0f;
};

struct BroadPhaseStressScenarioLayout {
    size_t totalBodyCount = 0;
    size_t columnCount = 1;
    float width = 0.0f;
    float height = 0.0f;
    float left = 0.0f;
    float top = 0.0f;
};

struct AddRemoveScenarioSettings {
    int steadyBodyCount = DEFAULT_ADD_REMOVE_STEADY_BODY_COUNT;
    int addCountPerFrame = DEFAULT_ADD_REMOVE_CHURN_COUNT;
    int removeCountPerFrame = DEFAULT_ADD_REMOVE_CHURN_COUNT;
    int steadyBoxCount = DEFAULT_ADD_REMOVE_STEADY_BODY_COUNT / 2;
    int steadyCircleCount = DEFAULT_ADD_REMOVE_STEADY_BODY_COUNT / 2;
    float boxWidth = 28.0f;
    float boxHeight = 28.0f;
    float circleRadius = 14.0f;
    float spawnMargin = 24.0f;
    float cellPadding = 20.0f;
    float minimumWidth = 1800.0f;
    float minimumHeight = 1000.0f;
    float cameraMargin = 160.0f;
    float friction = 0.0f;
    float restitution = 0.0f;
    BodyType bodyType = STATIC;
    bool isTrigger = false;
    bool movingBodies = false;
};

struct AddRemoveScenarioLayout {
    size_t columnCount = 1;
    float cellSize = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float left = 0.0f;
    float top = 0.0f;
};

struct NarrowPhaseScenarioLayout {
    int elementCount = 1;
    float columnWidth = 26.0f;
    float rowHeight = 26.0f;
    float bandThickness = 18.0f;
    float cameraMargin = 120.0f;
    float lineWidth = 0.0f;
    float lineHeight = 0.0f;
    std::vector<float> columnPositions;
    std::vector<float> rowPositions;
    std::vector<float> horizontalBandPositions;
    std::vector<float> verticalBandPositions;
};

struct NarrowPhaseScenarioState {
    NarrowPhaseScenarioLayout layout;
    std::vector<GameObject*> horizontalBands;
    std::vector<GameObject*> verticalBands;
    float bandBound = 140.0f;
};

struct BroadPhaseStressScenarioState {
    BroadPhaseStressScenarioSettings settings;
    BroadPhaseStressScenarioLayout layout;
    std::vector<GameObject*> movingBodies;
    size_t phaseIndex = 0;
};

struct AddRemoveManagedBody {
    GameObject* object = nullptr;
    size_t slotIndex = 0;
};

struct AddRemoveScenarioState {
    AddRemoveScenarioSettings settings;
    AddRemoveScenarioLayout layout;
    std::vector<bool> slotUsesBox;
    std::deque<AddRemoveManagedBody> activeBodies;
    std::vector<size_t> freeSlotIndices;
    size_t spawnedBoxCount = 0;
    size_t spawnedCircleCount = 0;
};

struct RenderScenarioState {
    GameObject* movingCamera = nullptr;
    std::vector<std::pair<GameObject*, Eigen::Vector2f>> movingSprites;
    uint64_t frame = 0;
};

struct DynamicBroadPhaseState {
    broad_workload::Layout layout;
    std::vector<GameObject*> objects;
    size_t step = 0;
};

struct ResolvedScenario {
    DynamicBroadPhaseState dynamicBroadPhase;
    BroadPhaseStressScenarioState broadPhaseStress;
    AddRemoveScenarioState addRemove;
    NarrowPhaseScenarioState narrowPhase;
    RigidBodyContainerScenarioSettings rigidBodySettings;
    RigidBodyContainerLayout rigidBodyLayout;
    RenderScenarioState render;
    size_t expectedPopulation = 0;
};

BenchmarkScenario parseScenario(const std::string& value);
RenderProfile parseRenderProfile(const std::string& value);
const char* scenarioName(BenchmarkScenario scenario);
const Box2DScenario* findBox2DScenario(BenchmarkScenario scenario);
bool isAddRemoveScenario(BenchmarkScenario scenario);
inline constexpr double box2dTimeDelta = 1.0 / 60.0;

ResolvedScenario resolveScenario(const BenchmarkRunnerOptions& options);
nlohmann::json resolvedParameters(const BenchmarkRunnerOptions& options,
                                  const ResolvedScenario& scenario);
void buildScenario(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                   ResolvedScenario& scenario);
void configureScenarioCamera(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                             ResolvedScenario& scenario);
void advanceRenderScenario(RenderScenarioState& state);
void applyAddRemoveScenarioChurn(platformator::Runtime& runtime, AddRemoveScenarioState& state,
                                 bool attachSprites);
void advanceDynamicBroadPhase(platformator::Runtime& runtime, const BenchmarkRunnerOptions& options,
                              DynamicBroadPhaseState& state);
void applyBroadPhaseStressScenarioMotion(BroadPhaseStressScenarioState& state);
void applyNarrowPhaseScenarioMotion(NarrowPhaseScenarioState& state);
}  // namespace platformator_benchmark
