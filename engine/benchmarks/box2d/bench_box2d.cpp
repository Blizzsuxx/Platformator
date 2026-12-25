#ifdef BOX2D_BENCHMARK_V3
#include "box2d_v3_world.h"
#include "../../src/benchmark/broadphaseworkload.h"
#else
#include <box2d/box2d.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

// 10 Platformator world units = 1.0 meter so Box2D's internal meter-scale
// tolerances (b2_linearSlop, sleep/restitution thresholds) operate in their
// intended regime while simulating the exact same physical system.
constexpr float UNIT_SCALE = 0.1f;
constexpr float GRAVITY_Y = 98.1f * UNIT_SCALE; // 9.81 m/s^2

constexpr std::array<float, 16> BROAD_START_X = {
    -1400.0f, 1470.0f, -1540.0f, 1610.0f, -1680.0f, 1750.0f, -1820.0f, 1890.0f,
    -1960.0f, 2030.0f, -2100.0f, 2170.0f, -2240.0f, 2310.0f, -2380.0f, 2450.0f,
};
constexpr std::array<float, 16> BROAD_VEL_X = {
    420.0f,  -500.0f,  580.0f,  -660.0f,  740.0f,  -820.0f,  900.0f,  -980.0f,
    1060.0f, -1140.0f, 1220.0f, -1300.0f, 1380.0f, -1460.0f, 1540.0f, -1620.0f,
};
constexpr std::array<float, 8> RBC_VX = {-48.0f, 36.0f, -28.0f, 44.0f, -40.0f, 24.0f, -32.0f, 52.0f};
constexpr std::array<float, 6> RBC_VY = {0.0f, -18.0f, -12.0f, 8.0f, -6.0f, 14.0f};
constexpr std::array<float, 8> RBC_OMEGA = {-1.4f, 0.9f, -0.7f, 1.1f, -1.2f, 0.8f, -0.6f, 1.3f};

struct Options
{
    std::string scenario = "rigid_body_container";
    int count = 500;
    int warmupFrames = 120;
    int measureFrames = 600;
    int physicsFps = 120;
    int workers = 1;
    int subSteps = 4; // Box2D v3 only
    int velocityIterations = 10; // Box2D v2 only
    int positionIterations = 3;  // Box2D v2 only
    bool enableSleep = true;
    bool rawSamples = false;
    bool validate = false;
};

Options parseOptions(int argc, char **argv)
{
    Options opts;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto nextValue = [&](const char *flag) -> std::string {
            if (i + 1 >= argc)
            {
                throw std::runtime_error(std::string("Missing value for ") + flag);
            }
            return argv[++i];
        };

        if (arg == "--scenario")
            opts.scenario = nextValue("--scenario");
        else if (arg == "--count")
            opts.count = std::stoi(nextValue("--count"));
        else if (arg == "--warmup-frames")
            opts.warmupFrames = std::stoi(nextValue("--warmup-frames"));
        else if (arg == "--measure-frames")
            opts.measureFrames = std::stoi(nextValue("--measure-frames"));
        else if (arg == "--physics-fps")
            opts.physicsFps = std::stoi(nextValue("--physics-fps"));
        else if (arg == "--workers")
            opts.workers = std::max(1, std::stoi(nextValue("--workers")));
        else if (arg == "--substeps")
            opts.subSteps = std::max(1, std::stoi(nextValue("--substeps")));
        else if (arg == "--velocity-iterations")
            opts.velocityIterations = std::max(1, std::stoi(nextValue("--velocity-iterations")));
        else if (arg == "--position-iterations")
            opts.positionIterations = std::max(1, std::stoi(nextValue("--position-iterations")));
#ifdef BOX2D_BENCHMARK_V3
        else if (arg == "--validate-invariants")
            opts.validate = true;
#endif
        else if (arg == "--raw-samples")
            opts.rawSamples = true;
        else if (arg == "--can-sleep")
        {
            const std::string v = nextValue("--can-sleep");
            opts.enableSleep = (v == "true" || v == "1");
        }
        else
        {
            throw std::runtime_error("Unknown argument: " + arg);
        }
    }
    if (opts.count <= 0 || opts.warmupFrames < 0 || opts.measureFrames <= 0 || opts.physicsFps <= 0 ||
        opts.warmupFrames > std::numeric_limits<int>::max() - opts.measureFrames)
        throw std::invalid_argument("Invalid population, step count or frequency");
    return opts;
}

struct Profile
{
    double pairsMs = 0.0;
    double refitMs = 0.0;
};

void printSummaryJson(const char *engineLabel, const Options &opts, const std::vector<int64_t> &samplesNs,
                      int dynamicBodies, int staticBodies, double avgAwake, double avgContacts, const Profile &profile)
{
    std::vector<int64_t> sorted = samplesNs;
    std::sort(sorted.begin(), sorted.end());
    long double sumNs = 0;
    for (int64_t ns : samplesNs)
        sumNs += static_cast<long double>(ns);
    const double meanMs = static_cast<double>(sumNs / samplesNs.size()) / 1e6;
    const double medianMs = static_cast<double>(sorted[sorted.size() / 2]) / 1e6;
    const size_t p95Idx = std::min(
        sorted.size() - 1,
        static_cast<size_t>(std::max(0.0, std::ceil(0.95 * static_cast<double>(sorted.size())) - 1.0)));
    const double p95Ms = static_cast<double>(sorted[p95Idx]) / 1e6;

    std::printf(
        "{\"schema_version\":7,\"engine\":\"%s\",\"scenario\":\"%s\",\"count\":%d,\"workers\":%d,"
        "\"warmup_frames\":%d,\"measure_frames\":%d,\"physics_fps\":%d,\"unit_scale\":%.2f,"
        "\"dynamic_bodies\":%d,\"static_bodies\":%d,"
        "\"mean_ms\":%.4f,\"median_ms\":%.4f,\"p95_ms\":%.4f,"
        "\"avg_awake_bodies\":%.1f,\"avg_contacts\":%.1f",
        engineLabel, opts.scenario.c_str(), opts.count, opts.workers, opts.warmupFrames, opts.measureFrames,
        opts.physicsFps, UNIT_SCALE, dynamicBodies, staticBodies, meanMs, medianMs, p95Ms, avgAwake, avgContacts);
#ifdef BOX2D_BENCHMARK_V3
    std::printf(",\"avg_pairs_ms\":%.9f,\"avg_refit_ms\":%.9f,\"substeps\":%d,"
                "\"avx2_available\":%s,\"validated_each_step\":%s",
                profile.pairsMs / opts.measureFrames, profile.refitMs / opts.measureFrames,
                opts.subSteps, b2IsAVX2Available() ? "true" : "false", opts.validate ? "true" : "false");
    if (broad_workload::matches(opts.scenario))
    {
        const broad_workload::Layout layout(opts.scenario, opts.count);
        std::printf(",\"replacements_per_step\":%zu,\"half_period_steps\":%zu,"
                    "\"timed_scope\":\"input edits + b2World_Step\"",
                    layout.replacements, layout.halfPeriod);
    }
#else
    (void)profile;
#endif
    if (opts.rawSamples)
    {
        std::printf(",\"samples_ns\":[");
        for (size_t i = 0; i < samplesNs.size(); ++i)
            std::printf("%s%lld", i == 0 ? "" : ",", static_cast<long long>(samplesNs[i]));
        std::putchar(']');
    }
    std::puts("}");
}

struct Geometry
{
    float halfWidth = 0.0f;
    float halfHeight = 0.0f;
    float radius = 0.0f;
};

Geometry boxGeometry(float width, float height)
{
    return {0.5f * width * UNIT_SCALE, 0.5f * height * UNIT_SCALE};
}

Geometry circleGeometry(float radius)
{
    return {.radius = radius * UNIT_SCALE};
}

struct Surface
{
    float friction = 0.0f;
    float restitution = 0.0f;
};

struct Body
{
    b2BodyType type;
    b2Vec2 position;
    Geometry shape;
    b2Vec2 velocity{0.0f, 0.0f};
    float angularVelocity = 0.0f;
    Surface surface{};
    bool enableSleep = true;
};

struct Counters
{
    int awake;
    int contacts;
};

#ifdef BOX2D_BENCHMARK_V3
constexpr char engineLabel[] = "box2d_3.2.0";
constexpr bool singleThreaded = false;

class World
{
  public:
    World(float gravity, const Options &opts) : world(worldDef(gravity, opts)) {}

    b2BodyId add(const Body &body)
    {
        b2BodyDef bodyDef = b2DefaultBodyDef();
        bodyDef.type = body.type;
        bodyDef.position = body.position;
        bodyDef.linearVelocity = body.velocity;
        bodyDef.angularVelocity = body.angularVelocity;
        bodyDef.enableSleep = body.enableSleep;
        if (body.type == b2_dynamicBody)
            bodyDef.sleepThreshold = 5.0f * UNIT_SCALE; // Match Platformator's linear sleep threshold.
        const b2BodyId id = b2CreateBody(world.id, &bodyDef);

        b2ShapeDef shapeDef = b2DefaultShapeDef();
        if (body.type != b2_kinematicBody)
        {
            shapeDef.material.friction = body.surface.friction;
            shapeDef.material.restitution = body.surface.restitution;
        }
        if (body.type == b2_staticBody)
            shapeDef.invokeContactCreation = false;

        if (body.shape.radius > 0.0f)
        {
            const b2Circle circle{{0.0f, 0.0f}, body.shape.radius};
            b2CreateCircleShape(id, &shapeDef, &circle);
        }
        else
        {
            const b2Polygon box = b2MakeBox(body.shape.halfWidth, body.shape.halfHeight);
            b2CreatePolygonShape(id, &shapeDef, &box);
        }
        return id;
    }

    void recordProfile(Profile &result) const
    {
        const b2Profile profile = b2World_GetProfile(world.id);
        result.pairsMs += profile.pairs;
        result.refitMs += profile.refit;
    }

    void step(float dt, const Options &opts) { b2World_Step(world.id, dt, opts.subSteps); }

    Counters counters(bool checkSeparation) const
    {
        const b2Counters counts = b2World_GetCounters(world.id);
        if (checkSeparation)
        {
            // The contact pool includes non-touching pairs. Only constraints in the
            // graph imply actual contact here (all bodies awake, no joints).
            for (int count : counts.colorCounts)
                if (count != 0)
                    throw std::runtime_error("Unexpected touching pair in broad-phase workload");
        }
        return {b2World_GetAwakeBodyCount(world.id), counts.contactCount};
    }

  private:
    static b2WorldDef worldDef(float gravity, const Options &opts)
    {
        if (opts.workers > B2_MAX_WORKERS)
            throw std::runtime_error("Requested workers exceed Box2D's supported maximum");

        b2WorldDef def = b2DefaultWorldDef();
        def.gravity = {0.0f, gravity};
        def.enableSleep = opts.enableSleep;
        def.enableContinuous = false; // Match the discrete step used by Platformator and Godot.
        def.workerCount = opts.workers;
        return def;
    }

    box2d_bench::WorldV3 world;
};
#else
constexpr char engineLabel[] = "box2d_2.4.2";
constexpr bool singleThreaded = true;

class World
{
  public:
    World(float gravity, const Options &opts) : world(b2Vec2{0.0f, gravity})
    {
        world.SetAllowSleeping(opts.enableSleep);
        world.SetContinuousPhysics(false); // Match the discrete step used by Platformator and Godot.
    }

    void add(const Body &body)
    {
        b2BodyDef bodyDef;
        bodyDef.type = body.type;
        bodyDef.position = body.position;
        bodyDef.linearVelocity = body.velocity;
        bodyDef.angularVelocity = body.angularVelocity;
        bodyDef.allowSleep = body.enableSleep;
        b2Body *id = world.CreateBody(&bodyDef);

        b2FixtureDef fixture;
        if (body.type != b2_kinematicBody)
        {
            fixture.friction = body.surface.friction;
            fixture.restitution = body.surface.restitution;
        }
        if (body.type == b2_dynamicBody)
            fixture.density = 1.0f;

        if (body.shape.radius > 0.0f)
        {
            b2CircleShape circle;
            circle.m_radius = body.shape.radius;
            fixture.shape = &circle;
            id->CreateFixture(&fixture);
        }
        else
        {
            b2PolygonShape box;
            box.SetAsBox(body.shape.halfWidth, body.shape.halfHeight);
            fixture.shape = &box;
            id->CreateFixture(&fixture);
        }
        if (body.type != b2_staticBody)
            movingBodies.push_back(id);
    }

    void step(float dt, const Options &opts) { world.Step(dt, opts.velocityIterations, opts.positionIterations); }

    Counters counters(bool) const
    {
        const auto awake = std::count_if(movingBodies.begin(), movingBodies.end(),
                                         [](const b2Body *body) { return body->IsAwake(); });
        return {static_cast<int>(awake), world.GetContactCount()};
    }

  private:
    b2World world;
    std::vector<b2Body *> movingBodies;
};
#endif

struct Population
{
    int dynamicBodies;
    int staticBodies;
};

b2Vec2 scaled(b2Vec2 position)
{
    return {position.x * UNIT_SCALE, position.y * UNIT_SCALE};
}

void addWall(World &world, b2Vec2 center, b2Vec2 size, Surface surface)
{
    world.add({.type = b2_staticBody, .position = scaled(center), .shape = boxGeometry(size.x, size.y),
               .surface = surface});
}

void addDynamicShape(World &world, b2Vec2 center, b2Vec2 velocity, float angularVelocity, Geometry shape,
                     Surface surface, bool enableSleep)
{
    world.add({.type = b2_dynamicBody, .position = scaled(center), .shape = shape, .velocity = scaled(velocity),
               .angularVelocity = angularVelocity, .surface = surface, .enableSleep = enableSleep});
}

Population buildBroadPhase(World &world, const Options &opts)
{
    constexpr float laneStepY = 80.0f;
    constexpr float laneSize = 48.0f;
    const float laneStartY = -0.5f * static_cast<float>(opts.count - 1) * laneStepY;
    const Geometry shape = boxGeometry(laneSize, laneSize);

    for (int i = 0; i < opts.count; ++i)
    {
        const size_t pattern = static_cast<size_t>(i) % BROAD_START_X.size();
        world.add({.type = b2_kinematicBody,
                   .position = scaled({BROAD_START_X[pattern], laneStartY + static_cast<float>(i) * laneStepY}),
                   .shape = shape,
                   .velocity = scaled({BROAD_VEL_X[pattern], 0.0f}),
                   .enableSleep = false});
    }
    return {std::max(0, opts.count), 0};
}

Population buildRigidBodyContainer(World &world, const Options &opts)
{
    constexpr float boxSize = 28.0f;
    constexpr float circleRadius = 14.0f;
    constexpr float wallThickness = 64.0f;
    constexpr float spawnMargin = 10.0f;
    constexpr float cellPadding = 10.0f;
    constexpr float minW = 1600.0f;
    constexpr float minH = 900.0f;
    constexpr Surface surface{1.0f, 0.0f};

    const int boxCount = opts.count / 2;
    const int circleCount = opts.count - boxCount;
    const float cellSize = boxSize + cellPadding;
    const float usableW = std::max(minW - 2.0f * spawnMargin, cellSize);
    const size_t minCols = std::max<size_t>(1, static_cast<size_t>(usableW / cellSize));
    const double aspectRatio = static_cast<double>(minW) / static_cast<double>(minH);
    const size_t scaledCols = std::max<size_t>(
        1, static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(opts.count) * aspectRatio))));
    const size_t cols = std::max(minCols, scaledCols);
    const size_t rows = std::max<size_t>(1, (static_cast<size_t>(opts.count) + cols - 1) / cols);
    const float interiorW = std::max(minW, static_cast<float>(cols) * cellSize + 2.0f * spawnMargin);
    const float interiorH = std::max(minH, static_cast<float>(rows) * cellSize + 2.0f * spawnMargin);
    const float left = -0.5f * interiorW;
    const float top = -0.5f * interiorH;
    const float halfW = 0.5f * interiorW;
    const float halfH = 0.5f * interiorH;

    const float horizW = interiorW + 2.0f * wallThickness;
    const float vertH = interiorH + 2.0f * wallThickness;

    addWall(world, {0.0f, halfH + 0.5f * wallThickness + 20.0f}, {horizW, wallThickness}, surface);
    addWall(world, {0.0f, -halfH - 0.5f * wallThickness}, {horizW, wallThickness}, surface);
    addWall(world, {-halfW - 0.5f * wallThickness, 0.0f}, {wallThickness, vertH}, surface);
    addWall(world, {halfW + 0.5f * wallThickness, 0.0f}, {wallThickness, vertH}, surface);

    int sb = 0, sc = 0;
    size_t idx = 0;
    while (sb < boxCount || sc < circleCount)
    {
        const bool isBox = sb < boxCount && (sc >= circleCount || idx % 2 == 0);
        const size_t col = idx % cols;
        const size_t row = idx / cols;
        const float x = left + spawnMargin + (static_cast<float>(col) + 0.5f) * cellSize +
                        static_cast<float>(static_cast<int>(idx % 3) - 1) * 2.0f;
        const float y = top + spawnMargin + (static_cast<float>(row) + 0.5f) * cellSize +
                        static_cast<float>(static_cast<int>(idx % 4) - 1) * 1.5f;
        const float vx = RBC_VX[idx % RBC_VX.size()];
        const float vy = RBC_VY[idx % RBC_VY.size()];
        const float omega = RBC_OMEGA[idx % RBC_OMEGA.size()];

        const Geometry shape = isBox ? boxGeometry(boxSize, boxSize) : circleGeometry(circleRadius);
        addDynamicShape(world, {x, y}, {vx, vy}, omega, shape, surface, opts.enableSleep);
        if (isBox)
            sb++;
        else
            sc++;
        idx++;
    }
    return {sb + sc, 4};
}

Population buildIdealWorld(World &world, const Options &opts)
{
    constexpr size_t bodiesPerChamber = 20;
    constexpr float chamberInterior = 300.0f;
    constexpr float wallThickness = 24.0f;
    constexpr float chamberPitch = 600.0f;
    constexpr float boxSize = 24.0f;
    constexpr float circleRadius = 12.0f;
    constexpr float bodyStep = 46.0f;
    constexpr Surface surface{0.8f, 0.15f};

    const size_t total = static_cast<size_t>(std::max(1, opts.count));
    const size_t chamberCount = (total + bodiesPerChamber - 1) / bodiesPerChamber;
    const size_t chamberCols = std::max<size_t>(1, static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(chamberCount)))));
    const size_t chamberRows = std::max<size_t>(1, (chamberCount + chamberCols - 1) / chamberCols);
    const float originX = -0.5f * static_cast<float>(chamberCols - 1) * chamberPitch;
    const float originY = -0.5f * static_cast<float>(chamberRows - 1) * chamberPitch;
    const float halfInterior = 0.5f * chamberInterior;
    const float fullSpan = chamberInterior + 2.0f * wallThickness;

    size_t spawned = 0;
    for (size_t c = 0; c < chamberCount; ++c)
    {
        const float cx = originX + static_cast<float>(c % chamberCols) * chamberPitch;
        const float cy = originY + static_cast<float>(c / chamberCols) * chamberPitch;

        addWall(world, {cx, cy + halfInterior + 0.5f * wallThickness}, {fullSpan, wallThickness}, surface);
        addWall(world, {cx, cy - halfInterior - 0.5f * wallThickness}, {fullSpan, wallThickness}, surface);
        addWall(world, {cx - halfInterior - 0.5f * wallThickness, cy}, {wallThickness, fullSpan}, surface);
        addWall(world, {cx + halfInterior + 0.5f * wallThickness, cy}, {wallThickness, fullSpan}, surface);

        for (size_t local = 0; local < bodiesPerChamber && spawned < total; ++local, ++spawned)
        {
            const size_t bCol = local % 5;
            const size_t bRow = local / 5;
            const float jx = static_cast<float>(static_cast<int>(spawned % 3) - 1) * 1.5f;
            const float jy = static_cast<float>(static_cast<int>(spawned % 4) - 1) * 1.0f;
            const float bx = cx + (static_cast<float>(bCol) - 2.0f) * bodyStep + jx;
            const float by = cy + (static_cast<float>(bRow) - 1.5f) * bodyStep + jy;
            const float vx = RBC_VX[spawned % RBC_VX.size()];
            const float vy = RBC_VY[spawned % RBC_VY.size()];
            const float omega = RBC_OMEGA[spawned % RBC_OMEGA.size()];
            const bool isBox = (spawned % 2 == 0);

            const Geometry shape = isBox ? boxGeometry(boxSize, boxSize) : circleGeometry(circleRadius);
            addDynamicShape(world, {bx, by}, {vx, vy}, omega, shape, surface, opts.enableSleep);
        }
    }
    return {static_cast<int>(spawned), static_cast<int>(4 * chamberCount)};
}

#ifdef BOX2D_BENCHMARK_V3
struct DynamicBroadPhase
{
    broad_workload::Layout layout;
    std::vector<b2BodyId> bodies;

    b2BodyId spawn(World &world, size_t i, size_t step, float dt) const
    {
        const auto b = layout.body(i, step);
        const Geometry shape = b.circle ? circleGeometry(b.width / 2) : boxGeometry(b.width, b.height);
        return world.add({.type = b2_dynamicBody, .position = scaled({b.x, b.y}), .shape = shape,
                          .velocity = scaled({b.dx / dt, b.dy / dt}), .enableSleep = false});
    }

    void advance(World &world, size_t step, float dt)
    {
        if (step && step % layout.halfPeriod == 0)
            for (size_t i = 0; i < bodies.size(); ++i)
            {
                const auto b = layout.body(i, step);
                b2Body_SetLinearVelocity(bodies[i], scaled({b.dx / dt, b.dy / dt}));
            }
        for (size_t j = 0; j < layout.replacements; ++j)
        {
            const size_t i = layout.replacement(step, j);
            b2DestroyBody(bodies[i]);
            bodies[i] = spawn(world, i, step, dt);
        }
    }

    void validate(size_t step) const
    {
        for (size_t i = 0; i < bodies.size(); ++i)
        {
            const auto expected = layout.body(i, step);
            const auto actual = b2Body_GetPosition(bodies[i]);
            if (!b2Body_IsAwake(bodies[i]) || std::abs(actual.x - expected.x * UNIT_SCALE) > 0.01f ||
                std::abs(actual.y - expected.y * UNIT_SCALE) > 0.01f)
                throw std::runtime_error("Unexpected Box2D trajectory at slot " + std::to_string(i));
        }
    }
};
#endif

Population buildScene(World &world, const Options &opts)
{
    if (opts.scenario == "broad_phase")
        return buildBroadPhase(world, opts);
    if (opts.scenario == "rigid_body_container")
        return buildRigidBodyContainer(world, opts);
    if (opts.scenario == "ideal_world")
        return buildIdealWorld(world, opts);
    throw std::runtime_error("Unknown scenario: " + opts.scenario);
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        Options opts = parseOptions(argc, argv);
        if constexpr (singleThreaded)
            opts.workers = 1;

        const float dt = 1.0f / static_cast<float>(opts.physicsFps);
#ifdef BOX2D_BENCHMARK_V3
        const bool dynamicBroad = broad_workload::matches(opts.scenario);
#else
        constexpr bool dynamicBroad = false;
#endif
        World world(dynamicBroad || opts.scenario == "broad_phase" ? 0.0f : GRAVITY_Y, opts);
        const Population population = dynamicBroad ? Population{opts.count, 0} : buildScene(world, opts);
        Profile profile;
#ifdef BOX2D_BENCHMARK_V3
        DynamicBroadPhase broad;
        if (dynamicBroad)
        {
            broad.layout = broad_workload::Layout(opts.scenario, opts.count);
            broad.bodies.reserve(opts.count);
            for (int i = 0; i < opts.count; ++i)
                broad.bodies.push_back(broad.spawn(world, i, 0, dt));
        }
#endif
        std::vector<int64_t> samplesNs;
        samplesNs.reserve(static_cast<size_t>(opts.measureFrames));

        double awakeSum = 0.0;
        double contactSum = 0.0;
        const int totalSteps = opts.warmupFrames + opts.measureFrames;
        for (int step = 0; step < totalSteps; ++step)
        {
            const auto start = std::chrono::steady_clock::now();
#ifdef BOX2D_BENCHMARK_V3
            if (dynamicBroad)
                broad.advance(world, step, dt);
#endif
            world.step(dt, opts);
            const auto end = std::chrono::steady_clock::now();

#ifdef BOX2D_BENCHMARK_V3
            if (opts.validate && dynamicBroad)
                broad.validate(step + 1);
#endif
            if (step >= opts.warmupFrames)
            {
                samplesNs.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
#ifdef BOX2D_BENCHMARK_V3
                world.recordProfile(profile);
#endif
                const Counters counters = world.counters(dynamicBroad);
                if (dynamicBroad && counters.awake != opts.count)
                    throw std::runtime_error("Broad-phase population changed");
                awakeSum += counters.awake;
                contactSum += counters.contacts;
            }
        }

        printSummaryJson(engineLabel, opts, samplesNs, population.dynamicBodies, population.staticBodies,
                         awakeSum / opts.measureFrames, contactSum / opts.measureFrames, profile);
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
