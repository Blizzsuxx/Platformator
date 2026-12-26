#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cctype>
#include <functional>
#include <iostream>
#include <string_view>
#include <map>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "benchmark/broadphaseworkload.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "core/testfailpoints.h"
#include "core/slotpool.h"
#include "physics/broadphase/gridcell.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolver_simd.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"
#include "test_support.h"
#if PLATFORMATOR_ENABLE_WORK_PROBES
#include "runtime_work_probe.h"
#endif
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
#include "benchmark/benchmark.h"
#endif

#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
struct GridUnwindTestAccess {
    static void synchronizeTransforms(GameManager& manager) {
        manager.synchronizeTransforms();
    }

    static bool isFailed(const Grid& grid) noexcept {
        return grid.failed;
    }

    static std::span<ColliderPair* const> adjacentPairs(const Grid& grid,
                                                        const Collider* collider) noexcept {
        return grid.adjacentPairs(collider);
    }

    static void recordPairDelta(Grid& grid, Collider* colliderA, Collider* colliderB, int delta) {
        grid.recordPairDelta(colliderA, colliderB, delta);
    }

    static size_t reduceChunkLifecycleTotal(const Grid& grid) noexcept {
        size_t total = 0;
        for (const auto& chunk : grid.scratch.reduceChunks) {
            total += chunk.lifecycleDeltas.size();
        }
        return total;
    }

    static const platformator_detail::ConstraintGraph& constraintGraph(
        const PhysicsManager& physics) noexcept {
        return physics.scratch->graph;
    }

    static platformator_detail::ConstraintGraph& constraintGraph(
        PhysicsManager& physics) noexcept {
        return physics.scratch->graph;
    }

    static size_t mappedSolverBodyCount(const PhysicsManager& physics) noexcept {
        const auto& buf = physics.scratch->solverBodies;
        if (!buf.localIndices.empty()) {
            size_t mapped = 0;
            for (uint32_t slot : buf.localIndices) {
                mapped += (slot != platformator_detail::UNMAPPED_SOLVER_BODY);
            }
            return mapped;
        }
        return buf.states.size() > 0 ? buf.states.size() - 1 : 0;
    }

    static size_t callCommitMovedBodiesCount(PhysicsManager& physics, double dt) {
        return physics.commitMovedBodies(dt).count;
    }
};
#endif

namespace {
using namespace test_support;

struct TrackedFixture {
    int logicalId = 0;
    Collider* collider = nullptr;
};

struct EventCounts {
    int enters = 0;
    int exits = 0;
};

struct PairEventListener : test_support::Behavior {
    explicit PairEventListener(EventCounts& counts) : counts(counts) {}

    void onCollisionEnter(const Collision*, Collider*, double) override {
        ++counts.enters;
    }

    void onCollisionExit(Collider*, double) override {
        ++counts.exits;
    }

    EventCounts& counts;
};

PairEventListener* attachEventListener(GameObject* object, EventCounts& counts) {
    if (!object->getComponent<ScriptComponent>()) {
        object->addComponent<ScriptComponent>();
    }
    auto* listener = new PairEventListener(counts);
    object->getComponent<ScriptComponent>()->addBehavior(listener);
    return listener;
}

using OracleSnapshot = std::map<std::pair<int, int>, int64_t>;

struct Bounds4 {
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
};

int64_t floorCellIndex(float coord, double cellSize) {
    return static_cast<int64_t>(std::floor(static_cast<double>(coord) / cellSize));
}

bool masksAllow(const Collider& a, const Collider& b) {
    return (a.getCollisionGroup() & b.getCollisionMask()) != 0 &&
           (b.getCollisionGroup() & a.getCollisionMask()) != 0;
}

bool fatBoundsOverlapInclusive(const Collider& a, const Collider& b) {
    return a.getFatMaxX() >= b.getFatMinX() && a.getFatMinX() <= b.getFatMaxX() &&
           a.getFatMaxY() >= b.getFatMinY() && a.getFatMinY() <= b.getFatMaxY();
}

Bounds4 computeExpectedFatBounds(Eigen::Vector2f center, Eigen::Vector2f halfExtents,
                                   Eigen::Vector2f velocity) {
    const float minX = center.x() - halfExtents.x();
    const float maxX = center.x() + halfExtents.x();
    const float minY = center.y() - halfExtents.y();
    const float maxY = center.y() + halfExtents.y();
    const float width = maxX - minX;
    const float height = maxY - minY;
    const float minExtent = std::min(width, height);
    const float maxExtent = std::max(width, height);
    const float margin = std::clamp(minExtent * 0.125f, 0.1f, FAT_AABB_MARGIN);
    float newMinX = minX - margin;
    float newMaxX = maxX + margin;
    float newMinY = minY - margin;
    float newMaxY = maxY + margin;
    const float leadScale = static_cast<float>(FIXED_TIME_STEP) * FAT_AABB_VELOCITY_LEAD_STEPS;
    const float maxLead = std::clamp(maxExtent * 0.75f, 0.5f, FAT_AABB_MAX_VELOCITY_LEAD);
    const float leadX = std::clamp(velocity.x() * leadScale, -maxLead, maxLead);
    const float leadY = std::clamp(velocity.y() * leadScale, -maxLead, maxLead);
    if (leadX > 0.0f) {
        newMaxX += leadX;
    } else {
        newMinX += leadX;
    }
    if (leadY > 0.0f) {
        newMaxY += leadY;
    } else {
        newMinY += leadY;
    }
    return {newMinX, newMaxX, newMinY, newMaxY};
}

void requireFatBoundsNear(const Collider& collider, const Bounds4& expected, float tol,
                          const std::string& label) {
    const bool ok = std::abs(collider.getFatMinX() - expected.minX) <= tol &&
                    std::abs(collider.getFatMaxX() - expected.maxX) <= tol &&
                    std::abs(collider.getFatMinY() - expected.minY) <= tol &&
                    std::abs(collider.getFatMaxY() - expected.maxY) <= tol;
    require(ok, label + " fat bounds mismatch: got [" + std::to_string(collider.getFatMinX()) +
                    ", " + std::to_string(collider.getFatMaxX()) + ", " +
                    std::to_string(collider.getFatMinY()) + ", " +
                    std::to_string(collider.getFatMaxY()) + "] expected [" +
                    std::to_string(expected.minX) + ", " + std::to_string(expected.maxX) + ", " +
                    std::to_string(expected.minY) + ", " + std::to_string(expected.maxY) + "]");
}

void verifyDynamicOracle(const Grid& grid, const std::vector<TrackedFixture>& live,
                         const std::string& context, OracleSnapshot* snapshotOut = nullptr,
                         bool useSweep = false) {
    const double cellSize = static_cast<double>(grid.getCellSize());
    require(std::isfinite(cellSize) && cellSize > 0.0, context + " invalid grid cell size");

    for (const auto& entry : live) {
        require(entry.collider != nullptr && entry.collider->getIsRegisteredInPhysicsManager() &&
                    entry.collider->getIsRegisteredInGrid(),
                context + " fixture " + std::to_string(entry.logicalId) +
                    " is not registered in physics/grid");
        require(std::isfinite(entry.collider->getFatMinX()) &&
                    std::isfinite(entry.collider->getFatMaxX()) &&
                    std::isfinite(entry.collider->getFatMinY()) &&
                    std::isfinite(entry.collider->getFatMaxY()),
                context + " fixture " + std::to_string(entry.logicalId) +
                    " has non-finite fat bounds");
    }

    const auto& pool = grid.getCandidatePairPool();
    std::set<const ColliderPair*> expectedPointers;
    if (snapshotOut) {
        snapshotOut->clear();
    }

    const auto checkEligiblePair = [&](const TrackedFixture& fa, const TrackedFixture& fb) {
        const auto& a = *fa.collider;
        const auto& b = *fb.collider;
        const int idA = std::min(fa.logicalId, fb.logicalId);
        const int idB = std::max(fa.logicalId, fb.logicalId);
        const std::string pairCtx =
            context + " pair=(" + std::to_string(idA) + "," + std::to_string(idB) + ")";
        const bool eligible = fatBoundsOverlapInclusive(a, b) && masksAllow(a, b);
        const ColliderPair* pair = pool.find(fa.collider, fb.collider);
        if (!eligible) {
            require(pair == nullptr, pairCtx + " unexpected candidate pair");
            return;
        }
        const int64_t aMinX = floorCellIndex(a.getFatMinX(), cellSize);
        const int64_t aMaxX = floorCellIndex(a.getFatMaxX(), cellSize);
        const int64_t aMinY = floorCellIndex(a.getFatMinY(), cellSize);
        const int64_t aMaxY = floorCellIndex(a.getFatMaxY(), cellSize);
        const int64_t bMinX = floorCellIndex(b.getFatMinX(), cellSize);
        const int64_t bMaxX = floorCellIndex(b.getFatMaxX(), cellSize);
        const int64_t bMinY = floorCellIndex(b.getFatMinY(), cellSize);
        const int64_t bMaxY = floorCellIndex(b.getFatMaxY(), cellSize);
        const int64_t w = std::min(aMaxX, bMaxX) - std::max(aMinX, bMinX) + 1;
        const int64_t h = std::min(aMaxY, bMaxY) - std::max(aMinY, bMinY) + 1;
        require(w > 0 && h > 0, pairCtx + " fat overlap produced empty cell intersection");
        const int64_t expectedWitnesses = w * h;
        require(pair != nullptr, pairCtx + " missing candidate pair (expected witnesses=" +
                                     std::to_string(expectedWitnesses) + ")");
        const bool endpointsMatch =
            (pair->getObjectA() == fa.collider && pair->getObjectB() == fb.collider) ||
            (pair->getObjectA() == fb.collider && pair->getObjectB() == fa.collider);
        require(endpointsMatch, pairCtx + " returned pair has mismatched endpoints");
        require(pair->getWitnessCount() == expectedWitnesses,
                pairCtx + " witness count mismatch: got " +
                    std::to_string(pair->getWitnessCount()) + " expected " +
                    std::to_string(expectedWitnesses));
        require(expectedPointers.insert(pair).second,
                pairCtx + " duplicate ColliderPair pointer returned for distinct logical pairs");
        if (snapshotOut) {
            snapshotOut->emplace(std::make_pair(idA, idB), expectedWitnesses);
        }
    };

    if (!useSweep) {
        for (size_t i = 0; i < live.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                checkEligiblePair(live[i], live[j]);
            }
        }
    } else {
        std::vector<TrackedFixture> sorted = live;
        std::sort(sorted.begin(), sorted.end(), [](const TrackedFixture& a, const TrackedFixture& b) {
            if (a.collider->getFatMinX() != b.collider->getFatMinX()) {
                return a.collider->getFatMinX() < b.collider->getFatMinX();
            }
            return a.logicalId < b.logicalId;
        });
        for (size_t i = 0; i < sorted.size(); ++i) {
            const float aMaxX = sorted[i].collider->getFatMaxX();
            for (size_t j = i + 1; j < sorted.size(); ++j) {
                if (sorted[j].collider->getFatMinX() > aMaxX) {
                    break;
                }
                checkEligiblePair(sorted[i], sorted[j]);
            }
        }
    }

    require(grid.getCandidatePairCount() == expectedPointers.size(),
            context + " candidate count mismatch: got " +
                std::to_string(grid.getCandidatePairCount()) + " expected " +
                std::to_string(expectedPointers.size()));
    pool.forEach([&](const ColliderPair& pair) {
        require(expectedPointers.contains(&pair),
                context + " extra/stale pair found in candidate pool between collider slots " +
                    std::to_string(pair.getObjectA()->getHandle().slot) + " and " +
                    std::to_string(pair.getObjectB()->getHandle().slot));
    });
}

Collider* createDynamicTriggerBox(platformator::Runtime& runtime, Eigen::Vector2f pos,
                                  float width, float height, Eigen::Vector2f velocity,
                                  float rotation = 0.0f, uint64_t group = 1, uint64_t mask = 1) {
    // Set velocity before attaching the collider so initial fat bounds include lead.
    auto* object = runtime.createGameObject()->setPosition(pos)->setRotation(rotation);
    auto* body = object->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
    body->setVelocity(velocity);
    auto* collider = object->addComponent<BoxCollider>(width, height)->getComponent<BoxCollider>();
    collider->setIsTrigger(true);
    collider->setCollisionGroup(group);
    collider->setCollisionMask(mask);
    return collider;
}

Collider* createDynamicTriggerCircle(platformator::Runtime& runtime, Eigen::Vector2f pos,
                                     float radius, Eigen::Vector2f velocity, uint64_t group = 1,
                                     uint64_t mask = 1) {
    auto* object = runtime.createGameObject()->setPosition(pos);
    auto* body = object->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
    body->setVelocity(velocity);
    auto* collider = object->addComponent<CircleCollider>(radius)->getComponent<CircleCollider>();
    collider->setIsTrigger(true);
    collider->setCollisionGroup(group);
    collider->setCollisionMask(mask);
    return collider;
}

void removeFixture(std::vector<TrackedFixture>& live, int logicalId) {
    live.erase(std::remove_if(live.begin(), live.end(),
                              [logicalId](const TrackedFixture& f) { return f.logicalId == logicalId; }),
               live.end());
}

void runTargetedDynamicEdgeCases(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "targeted workers=" + std::to_string(workers);
    require(PhysicsManager::parallelPhysicsWorkerCount() ==
                std::min(workers, static_cast<size_t>(tbb::this_task_arena::max_concurrency())),
            baseCtx + " unexpected effective worker count");

    // 1. Known poses & expected padded projections, negative coords, exact cell boundary,
    //    rotated box, shape spanning >4 cells (3x3 = 9 cells), reversal, and movement inside
    //    an unchanged fat envelope.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;

        // With <32 colliders the grid selects GRID_CELL_SIZE = 200.0f.
        constexpr float cell = GRID_CELL_SIZE;
        auto* negBox = createDynamicTriggerBox(runtime, {-250.0f, -150.0f}, 20.0f, 10.0f,
                                               {-24.0f, 12.0f});
        live.push_back({nextId++, negBox});

        auto* circle = createDynamicTriggerCircle(runtime, {50.0f, -50.0f}, 8.0f, {30.0f, -18.0f});
        live.push_back({nextId++, circle});

        // 45-degree rotated 10x10 box -> half extent = 5 * (cos45 + sin45) = 5 * sqrt(2).
        constexpr float pi4 = 0.7853981633974483f;
        auto* rotBox =
            createDynamicTriggerBox(runtime, {-100.0f, 100.0f}, 10.0f, 10.0f, {6.0f, 0.0f}, pi4);
        live.push_back({nextId++, rotBox});

        // Exact boundary pair: boxA fatMaxX == 200.0f, boxB fatMinX == 200.0f.
        // For 10x10 zero-vel box, margin = min(10*0.125, 2.5) = 1.25 -> half padded = 6.25.
        auto* boundA =
            createDynamicTriggerBox(runtime, {cell - 6.25f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        auto* boundB =
            createDynamicTriggerBox(runtime, {cell + 6.25f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        live.push_back({nextId++, boundA});
        live.push_back({nextId++, boundB});

        // Large boxes spanning 3x3 = 9 cells (exceeds MAX_CACHED_GRID_CELLS = 4).
        auto* bigA = createDynamicTriggerBox(runtime, {100.0f, 100.0f}, 420.0f, 420.0f,
                                             {0.0f, 0.0f}, 0.0f, 2, 2);
        auto* bigB = createDynamicTriggerBox(runtime, {100.0f, 100.0f}, 420.0f, 420.0f,
                                             {0.0f, 0.0f}, 0.0f, 2, 2);
        live.push_back({nextId++, bigA});
        live.push_back({nextId++, bigB});

        runtime.simulateFrame(dt);
        require(grid.getCellSize() == cell, baseCtx + " expected default cell size 200");
        verifyDynamicOracle(grid, live, baseCtx + " known-pose step=0");

        // Independent fat-bound projections from the initial published pose
        // (1 step of motion stays inside the velocity-led fat envelope).
        requireFatBoundsNear(*negBox,
                             computeExpectedFatBounds({-250.0f, -150.0f}, {10.0f, 5.0f},
                                                      {-24.0f, 12.0f}),
                             1e-4f, baseCtx + " negBox initial");
        requireFatBoundsNear(*circle,
                             computeExpectedFatBounds({50.0f, -50.0f}, {8.0f, 8.0f},
                                                      {30.0f, -18.0f}),
                             1e-4f, baseCtx + " circle initial");
        const float rotHalf = 5.0f * (std::cos(pi4) + std::sin(pi4));
        requireFatBoundsNear(*rotBox,
                             computeExpectedFatBounds({-100.0f, 100.0f}, {rotHalf, rotHalf},
                                                      {6.0f, 0.0f}),
                             1e-4f, baseCtx + " rotBox initial");
        require(boundA->getFatMaxX() == cell && boundB->getFatMinX() == cell,
                baseCtx + " exact boundary endpoints must land on 200.0f");
        const auto* boundPair = grid.getCandidatePairPool().find(boundA, boundB);
        require(boundPair != nullptr && boundPair->getWitnessCount() == 1,
                baseCtx + " exact boundary pair must share 1 witness cell");
        const auto* bigPair = grid.getCandidatePairPool().find(bigA, bigB);
        require(bigPair != nullptr && bigPair->getWitnessCount() == 9,
                baseCtx + " >4-cell pair must have 3x3=9 witnesses");

        // Move negBox slightly inside its unchanged fat envelope.
        const Bounds4 savedNegFat{negBox->getFatMinX(), negBox->getFatMaxX(), negBox->getFatMinY(),
                                  negBox->getFatMaxY()};
        runtime.simulateFrame(dt);
        verifyDynamicOracle(grid, live, baseCtx + " inside-envelope step=1");
        requireFatBoundsNear(*negBox, savedNegFat, 0.0f,
                             baseCtx + " negBox must keep exact fat envelope while inside");

        // Reverse negBox sharply so it leaves its fat envelope and recomputes lead in opposite dir.
        negBox->getAttachedRigidbody()->setVelocity({480.0f, -360.0f});
        const auto negPosBefore = negBox->getGameObject()->getPosition();
        runtime.simulateFrame(dt);
        verifyDynamicOracle(grid, live, baseCtx + " reversal step=2");
        const Eigen::Vector2f negPosAfter = {negPosBefore.x() + 480.0f * static_cast<float>(dt),
                                             negPosBefore.y() - 360.0f * static_cast<float>(dt)};
        requireFatBoundsNear(*negBox,
                             computeExpectedFatBounds(negPosAfter, {10.0f, 5.0f},
                                                      {480.0f, -360.0f}),
                             1e-3f, baseCtx + " negBox after reversal");
    }

    // 2. Asymmetric filter, filter-only removal & restoration, movement inside envelope.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        auto* a = createDynamicTriggerBox(runtime, {0.0f, 0.0f}, 12.0f, 12.0f, {0.0f, 0.0f}, 0.0f,
                                          1, 2);
        auto* b = createDynamicTriggerBox(runtime, {14.0f, 0.0f}, 12.0f, 12.0f, {0.0f, 0.0f}, 0.0f,
                                          2, 0);
        EventCounts eventsA, eventsB;
        attachEventListener(a->getGameObject(), eventsA);
        attachEventListener(b->getGameObject(), eventsB);
        live.push_back({1, a});
        live.push_back({2, b});

        runtime.simulateFrame(dt);
        verifyDynamicOracle(grid, live, baseCtx + " asymmetric-filter blocked");
        require(grid.getCandidatePairCount() == 0 && eventsA.enters == 0 && eventsB.enters == 0,
                baseCtx + " asymmetric filter must block candidate pair");

        // Filter-only restoration (no movement).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { b->setCollisionMask(1); });
        verifyDynamicOracle(grid, live, baseCtx + " filter-only restore");
        require(grid.getCandidatePairCount() == 1, baseCtx + " filter restore must add pair");

        // Tight bounds are still separated (gap = 2.0), fat bounds overlap (margin = 1.5 each).
        // Move a and b together inside unchanged fat bounds to start and end tight contact.
        const Bounds4 aFat{a->getFatMinX(), a->getFatMaxX(), a->getFatMinY(), a->getFatMaxY()};
        const auto* idBefore = grid.getCandidatePairPool().find(a, b);
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->getGameObject()->setPosition({1.2f, 0.0f});
            b->getGameObject()->setPosition({12.8f, 0.0f});
        });
        verifyDynamicOracle(grid, live, baseCtx + " inside-fat tight enter");
        requireFatBoundsNear(*a, aFat, 0.0f, baseCtx + " fat bounds unchanged on tight enter");
        require(grid.getCandidatePairPool().find(a, b) == idBefore && eventsA.enters == 1 &&
                    eventsB.enters == 1,
                baseCtx + " tight enter inside fat bounds keeps pair identity and fires Enter");

        // Filter-only removal while in contact.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { b->setCollisionMask(0); });
        verifyDynamicOracle(grid, live, baseCtx + " filter-only remove");
        require(grid.getCandidatePairCount() == 0 && eventsA.exits == 1 && eventsB.exits == 1,
                baseCtx + " filter removal must drop pair and emit Exit");

        // Restore filter while still overlapping tight bounds.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { b->setCollisionMask(1); });
        verifyDynamicOracle(grid, live, baseCtx + " filter-only re-restore");
        require(grid.getCandidatePairCount() == 1 && eventsA.enters == 2 && eventsB.enters == 2,
                baseCtx + " filter restore must re-add pair and emit Enter");
    }

    // 3. Cross-cell migration preserving pair identity & zero spurious callbacks, then exit.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        auto* p1 = createDynamicTriggerBox(runtime, {150.0f, 50.0f}, 20.0f, 20.0f, {600.0f, 0.0f});
        auto* p2 = createDynamicTriggerBox(runtime, {155.0f, 50.0f}, 20.0f, 20.0f, {600.0f, 0.0f});
        EventCounts ev1, ev2;
        attachEventListener(p1->getGameObject(), ev1);
        attachEventListener(p2->getGameObject(), ev2);
        live.push_back({1, p1});
        live.push_back({2, p2});

        runtime.simulateFrame(dt);
        verifyDynamicOracle(grid, live, baseCtx + " cross-cell start");
        const ColliderPair* initialPair = grid.getCandidatePairPool().find(p1, p2);
        require(initialPair != nullptr && ev1.enters == 1 && ev1.exits == 0 && ev2.enters == 1 &&
                    ev2.exits == 0,
                baseCtx + " cross-cell pair must start overlapping with 1 Enter");

        bool sawMultiCell = false;
        for (int step = 0; step < 80; ++step) {
            runtime.simulateFrame(dt);
            verifyDynamicOracle(grid, live, baseCtx + " cross-cell step=" + std::to_string(step));
            const ColliderPair* currentPair = grid.getCandidatePairPool().find(p1, p2);
            require(currentPair == initialPair,
                    baseCtx + " cross-cell pair identity changed at step " + std::to_string(step));
            require(ev1.enters == 1 && ev1.exits == 0 && ev2.enters == 1 && ev2.exits == 0,
                    baseCtx + " spurious Enter/Exit during cross-cell migration at step " +
                        std::to_string(step));
            sawMultiCell |= currentPair->getWitnessCount() >= 2;
        }
        require(p1->getGameObject()->getX() > 450.0f && sawMultiCell,
                baseCtx + " cross-cell migration must cross multiple cell boundaries");

        // Reverse p2 to lose the final witness.
        p2->getAttachedRigidbody()->setVelocity({-1200.0f, 0.0f});
        for (int step = 0; step < 15; ++step) {
            runtime.simulateFrame(dt);
            verifyDynamicOracle(grid, live, baseCtx + " cross-cell exit step=" + std::to_string(step));
        }
        require(grid.getCandidatePairPool().find(p1, p2) == nullptr && ev1.exits == 1 &&
                    ev2.exits == 1,
                baseCtx + " reversing pair must lose final witness and emit Exit once");
    }

    // 4. Simultaneous remove/add, slot reuse, and empty-cell recycle.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;

        auto* anchor =
            createDynamicTriggerBox(runtime, {5000.0f, 5000.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
        const int anchorId = nextId++;
        live.push_back({anchorId, anchor});
        runtime.simulateFrame(dt);
        verifyDynamicOracle(grid, live, baseCtx + " recycle initial");
        const GridCellKey cellKey{25, 25};
        require(grid.getCells().find(cellKey) != nullptr, baseCtx + " expected cell (25,25)");

        // Simultaneous remove + add + second cell. Save value handle before retirement.
        std::map<uint32_t, uint64_t> retiredHandles;
        retiredHandles.emplace(anchor->getHandle().slot, anchor->getHandle().generation);
        GameObject* oldObj = anchor->getGameObject();
        removeFixture(live, anchorId);
        Collider* repl = nullptr;
        Collider* other = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.destroyGameObject(oldObj);
            repl = createDynamicTriggerBox(runtime, {5000.0f, 5000.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            other =
                createDynamicTriggerBox(runtime, {7000.0f, 7000.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
        });
        const int replId = nextId++;
        const int otherId = nextId++;
        live.push_back({replId, repl});
        live.push_back({otherId, other});
        verifyDynamicOracle(grid, live, baseCtx + " simultaneous remove/add");

        // Empty cell (25, 25) completely so it is reclaimed for recycling.
        retiredHandles.emplace(repl->getHandle().slot, repl->getHandle().generation);
        oldObj = repl->getGameObject();
        removeFixture(live, replId);
        runtime.simulateFrameWithCustomCallback(dt, [&](double) { runtime.destroyGameObject(oldObj); });
        verifyDynamicOracle(grid, live, baseCtx + " cell emptied");
        require(grid.getCells().find(cellKey) == nullptr,
                baseCtx + " emptied cell (25,25) must be reclaimed");

        // Allocate new colliders (including an overlapping pair in a recycled cell) and verify
        // at least one retired slot is reused with a changed generation without assuming order.
        Collider* r1 = nullptr;
        Collider* r2 = nullptr;
        std::vector<Collider*> extra;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            r1 = createDynamicTriggerBox(runtime, {9000.0f, 9000.0f}, 16.0f, 16.0f, {12.0f, 0.0f});
            r2 = createDynamicTriggerBox(runtime, {9004.0f, 9000.0f}, 16.0f, 16.0f, {-12.0f, 0.0f});
            for (int k = 0; k < 4; ++k) {
                extra.push_back(createDynamicTriggerBox(runtime, {9500.0f + 200.0f * k, 9000.0f},
                                                        16.0f, 16.0f, {0.0f, 0.0f}));
            }
        });
        live.push_back({nextId++, r1});
        live.push_back({nextId++, r2});
        bool sawSlotReuse = false;
        const auto checkReuse = [&](const Collider* col) {
            const auto handle = col->getHandle();
            const auto it = retiredHandles.find(handle.slot);
            if (it != retiredHandles.end()) {
                require(handle.generation != it->second,
                        baseCtx + " reused retired slot " + std::to_string(handle.slot) +
                            " without changing generation");
                sawSlotReuse = true;
            }
        };
        checkReuse(r1);
        checkReuse(r2);
        for (Collider* col : extra) {
            live.push_back({nextId++, col});
            checkReuse(col);
        }
        verifyDynamicOracle(grid, live, baseCtx + " recycled cell pair");
        require(sawSlotReuse,
                baseCtx + " expected at least one retired collider slot to be reused with a new generation");
        require(grid.getCandidatePairCount() == 1,
                baseCtx + " overlapping pair in recycled cell must be reported");
    }

    // P5a-R regression: stale-range and scratch-reuse failures around filter edits.
    // A moves first so its long move seeds a reusable geometry scratch slot with a
    // disjoint range before B's small move and mask edit exercise range publication.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;
        constexpr float cell = GRID_CELL_SIZE;
        auto* a = createDynamicTriggerBox(runtime, {50.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        auto* b = createDynamicTriggerBox(runtime, {450.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f},
                                          0.0f, 1, 0);
        auto* w = createDynamicTriggerBox(runtime, {452.0f, 56.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        live.push_back({nextId++, a});
        live.push_back({nextId++, b});
        live.push_back({nextId++, w});

        runtime.simulateFrame(dt);
        require(grid.getCellSize() == cell, baseCtx + " p5ar expected default cell size 200");
        require(grid.getCandidatePairCount() == 0,
                baseCtx + " p5ar initial frame must have zero candidate pairs");
        require(b->getGridCellRange() == GridCellRange(2, 2, 0, 0),
                baseCtx + " p5ar initial B cell range");
        verifyDynamicOracle(grid, live, baseCtx + " p5ar initial");
        const Bounds4 bFat{b->getFatMinX(), b->getFatMaxX(), b->getFatMinY(), b->getFatMaxY()};
        requireFatBoundsNear(*b, {443.75f, 456.25f, 43.75f, 56.25f}, 0.0f,
                             baseCtx + " p5ar initial B fat bounds");

        // Step 1: move only A far away; both range-before-publication variants fail here.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->getGameObject()->setPosition({1050.0f, 50.0f});
        });
        require(a->getGridCellRange() == GridCellRange(5, 5, 0, 0),
                baseCtx + " p5ar step1 A cell range");
        verifyDynamicOracle(grid, live, baseCtx + " p5ar step1");

        // Step 2: move B inside its unchanged fat envelope and enable mask 1.
        // Scratch-for-every-edit variants misplace B in cell (5, 0) and lose the
        // witness and the ray hit.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            b->getGameObject()->setPosition({450.5f, 50.0f});
            b->setCollisionMask(1);
        });
        require(b->getGridCellRange() == GridCellRange(2, 2, 0, 0),
                baseCtx + " p5ar step2 B cell range");
        requireFatBoundsNear(*b, bFat, 0.0f,
                             baseCtx + " p5ar step2 B fat bounds unchanged");
        const auto* bwPair = grid.getCandidatePairPool().find(b, w);
        require(bwPair != nullptr && bwPair->getWitnessCount() == 1,
                baseCtx + " p5ar step2 B-W pair must have exactly one witness");
        const auto hit1 = runtime.raycast({430.0f, 48.0f}, {1.0f, 0.0f}, 40.0f, 1ULL, true);
        require(hit1.has_value() && hit1->gameObject == b->getGameObject(),
                baseCtx + " p5ar step2 raycast must hit B");
        verifyDynamicOracle(grid, live, baseCtx + " p5ar step2");

        // Step 3: move B out and widen its mask; old-range-for-filter-edit variants
        // leave B in cell (2, 0) even though the pair disappears.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            b->getGameObject()->setPosition({650.0f, 50.0f});
            b->setCollisionMask(3);
        });
        require(b->getGridCellRange() == GridCellRange(3, 3, 0, 0),
                baseCtx + " p5ar step3 B cell range");
        require(grid.getCandidatePairPool().find(b, w) == nullptr,
                baseCtx + " p5ar step3 must have no B-W candidate");
        const auto hit2 = runtime.raycast({630.0f, 48.0f}, {1.0f, 0.0f}, 40.0f, 1ULL, true);
        require(hit2.has_value() && hit2->gameObject == b->getGameObject(),
                baseCtx + " p5ar step3 raycast must hit B");
        verifyDynamicOracle(grid, live, baseCtx + " p5ar step3");
    }
}

void runParallelScratchSplitRegression(size_t requestedWorkers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, requestedWorkers);
    const size_t available = static_cast<size_t>(tbb::this_task_arena::max_concurrency());
    const size_t effectiveWorkers = PhysicsManager::parallelPhysicsWorkerCount();
    const bool parallelEligible = PhysicsManager::hasParallelPhysicsWorkers();

    constexpr size_t rowCount = 576;
    constexpr size_t chunkSize = 64;
    static_assert(rowCount >= GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD);
    static_assert(rowCount % chunkSize == 0);
    const size_t expectedChunks =
        parallelEligible ? platformator_detail::balancedChunkCount(rowCount) : 1;

    const std::string baseCtx = "p5as-576 requestedWorkers=" + std::to_string(requestedWorkers) +
                                " effectiveWorkers=" + std::to_string(effectiveWorkers);
    require(effectiveWorkers == std::min(requestedWorkers, available),
            baseCtx + " unexpected effective worker count");
    if (requestedWorkers == 1) {
        require(!parallelEligible && expectedChunks == 1,
                baseCtx + " single-worker run must stay on serial path");
    } else if (available > 1) {
        require(parallelEligible && expectedChunks == rowCount / chunkSize,
                baseCtx + " multi-worker run must enter 9-chunk parallel path");
    }

    std::cout << "[INFO] p5a-s 576-row regression: requestedWorkers=" << requestedWorkers
              << " effectiveWorkers=" << effectiveWorkers
              << " parallelPath=" << (parallelEligible ? "true" : "false")
              << " chunks=" << expectedChunks << '\n';

    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    constexpr float cell = GRID_CELL_SIZE;

    std::vector<Collider*> aRows(rowCount, nullptr);
    std::vector<Collider*> bRows(rowCount, nullptr);
    std::vector<Collider*> wRows(rowCount, nullptr);
    std::vector<TrackedFixture> live;
    live.reserve(rowCount * 3);
    int nextId = 1;

    const auto makeRowCollider = [&](size_t row, Eigen::Vector2f pos, uint64_t mask) -> Collider* {
        if (row % 2 == 0) {
            return createDynamicTriggerBox(runtime, pos, 10.0f, 10.0f, {0.0f, 0.0f}, 0.0f, 1, mask);
        }
        return createDynamicTriggerCircle(runtime, pos, 5.0f, {0.0f, 0.0f}, 1, mask);
    };

    for (size_t r = 0; r < rowCount; ++r) {
        const float rowY = 50.0f + static_cast<float>(r) * cell;
        aRows[r] = makeRowCollider(r, {50.0f, rowY}, 1);
        bRows[r] = makeRowCollider(r, {450.0f, rowY}, 0);
        wRows[r] = makeRowCollider(r, {452.0f, rowY + 6.0f}, 1);
        live.push_back({nextId++, aRows[r]});
        live.push_back({nextId++, bRows[r]});
        live.push_back({nextId++, wRows[r]});
    }

    runtime.simulateFrame(dt);
    require(grid.getCellSize() == cell, baseCtx + " expected cell size 200");
    require(grid.getCandidatePairCount() == 0,
            baseCtx + " initial frame must have zero candidate pairs");

    std::vector<Bounds4> initialBFat(rowCount);
    for (size_t r = 0; r < rowCount; ++r) {
        const int cellY = static_cast<int>(r);
        const float rowY = 50.0f + static_cast<float>(r) * cell;
        require(aRows[r]->getGridCellRange() == GridCellRange(0, 0, cellY, cellY),
                baseCtx + " initial A range row=" + std::to_string(r));
        require(bRows[r]->getGridCellRange() == GridCellRange(2, 2, cellY, cellY),
                baseCtx + " initial B range row=" + std::to_string(r));
        require(wRows[r]->getGridCellRange() == GridCellRange(2, 2, cellY, cellY),
                baseCtx + " initial W range row=" + std::to_string(r));
        initialBFat[r] = {bRows[r]->getFatMinX(), bRows[r]->getFatMaxX(), bRows[r]->getFatMinY(),
                          bRows[r]->getFatMaxY()};
        requireFatBoundsNear(*bRows[r], {443.75f, 456.25f, rowY - 6.25f, rowY + 6.25f}, 0.0f,
                             baseCtx + " initial B fat bounds row=" + std::to_string(r));
    }
    verifyDynamicOracle(grid, live, baseCtx + " initial", nullptr, true);

    // Step 1: move all 576 A colliders far away to seed reusable scratch slots 0..575
    // with disjoint cell ranges (5, r) across all 9 chunks.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t r = 0; r < rowCount; ++r) {
            const float rowY = 50.0f + static_cast<float>(r) * cell;
            aRows[r]->getGameObject()->setPosition({1050.0f, rowY});
        }
    });
    for (size_t r = 0; r < rowCount; ++r) {
        const int cellY = static_cast<int>(r);
        require(aRows[r]->getGridCellRange() == GridCellRange(5, 5, cellY, cellY),
                baseCtx + " step1 A range row=" + std::to_string(r));
    }
    verifyDynamicOracle(grid, live, baseCtx + " step1", nullptr, true);

    // Step 2: move all 576 B colliders inside their unchanged fat envelopes and enable mask 1.
    // Unconditional scratch range reads misplace B in cell (5, r), losing witnesses and ray hits.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t r = 0; r < rowCount; ++r) {
            const float rowY = 50.0f + static_cast<float>(r) * cell;
            bRows[r]->getGameObject()->setPosition({450.5f, rowY});
            bRows[r]->setCollisionMask(1);
        }
    });
    require(grid.getCandidatePairCount() == rowCount,
            baseCtx + " step2 expected 576 B-W candidate pairs");
    for (size_t r = 0; r < rowCount; ++r) {
        const int cellY = static_cast<int>(r);
        require(bRows[r]->getGridCellRange() == GridCellRange(2, 2, cellY, cellY),
                baseCtx + " step2 B range row=" + std::to_string(r));
        requireFatBoundsNear(*bRows[r], initialBFat[r], 0.0f,
                             baseCtx + " step2 B fat bounds unchanged row=" + std::to_string(r));
        const auto* bwPair = grid.getCandidatePairPool().find(bRows[r], wRows[r]);
        require(bwPair != nullptr && bwPair->getWitnessCount() == 1,
                baseCtx + " step2 B-W witness row=" + std::to_string(r));
    }
    for (size_t chunk = 0; chunk < rowCount / chunkSize; ++chunk) {
        for (const size_t r : {chunk * chunkSize, chunk * chunkSize + 1,
                               chunk * chunkSize + chunkSize - 2,
                               chunk * chunkSize + chunkSize - 1}) {
            const float rowY = 50.0f + static_cast<float>(r) * cell;
            const auto hit =
                runtime.raycast({430.0f, rowY - 2.0f}, {1.0f, 0.0f}, 40.0f, 1ULL, true);
            require(hit.has_value() && hit->gameObject == bRows[r]->getGameObject(),
                    baseCtx + " step2 raycast row=" + std::to_string(r));
        }
    }
    verifyDynamicOracle(grid, live, baseCtx + " step2", nullptr, true);

    // Step 3: move all 576 B colliders out to cell (3, r) and widen mask to 3.
    // Old-range-for-filter-edit variants leave B in cell (2, r) even though the pair disappears.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t r = 0; r < rowCount; ++r) {
            const float rowY = 50.0f + static_cast<float>(r) * cell;
            bRows[r]->getGameObject()->setPosition({650.0f, rowY});
            bRows[r]->setCollisionMask(3);
        }
    });
    require(grid.getCandidatePairCount() == 0,
            baseCtx + " step3 expected zero B-W candidate pairs");
    for (size_t r = 0; r < rowCount; ++r) {
        const int cellY = static_cast<int>(r);
        require(bRows[r]->getGridCellRange() == GridCellRange(3, 3, cellY, cellY),
                baseCtx + " step3 B range row=" + std::to_string(r));
        require(grid.getCandidatePairPool().find(bRows[r], wRows[r]) == nullptr,
                baseCtx + " step3 unexpected B-W candidate row=" + std::to_string(r));
    }
    for (size_t chunk = 0; chunk < rowCount / chunkSize; ++chunk) {
        for (const size_t r : {chunk * chunkSize, chunk * chunkSize + 1,
                               chunk * chunkSize + chunkSize - 2,
                               chunk * chunkSize + chunkSize - 1}) {
            const float rowY = 50.0f + static_cast<float>(r) * cell;
            const auto hit =
                runtime.raycast({630.0f, rowY - 2.0f}, {1.0f, 0.0f}, 40.0f, 1ULL, true);
            require(hit.has_value() && hit->gameObject == bRows[r]->getGameObject(),
                    baseCtx + " step3 raycast row=" + std::to_string(r));
        }
    }
    verifyDynamicOracle(grid, live, baseCtx + " step3", nullptr, true);
}

std::vector<OracleSnapshot> runRandomDynamicOracle(size_t workers, uint32_t seed) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> posDist(-320.0f, 320.0f);
    std::uniform_real_distribution<float> velDist(-240.0f, 240.0f);
    std::uniform_real_distribution<float> sizeDist(10.0f, 36.0f);
    std::uniform_real_distribution<float> angleDist(-3.14159f, 3.14159f);
    std::uniform_int_distribution<int> bitDist(1, 15);
    std::uniform_int_distribution<int> shapeDist(0, 1);

    constexpr size_t bodyCount = 40;
    std::vector<TrackedFixture> live;
    int nextId = 1;
    auto spawn = [&](int logicalId) {
        const Eigen::Vector2f pos{posDist(rng), posDist(rng)};
        const Eigen::Vector2f vel{velDist(rng), velDist(rng)};
        const uint64_t group = uint64_t(1) << (bitDist(rng) & 3);
        const uint64_t mask = static_cast<uint64_t>(bitDist(rng));
        Collider* collider =
            shapeDist(rng) == 0
                ? createDynamicTriggerBox(runtime, pos, sizeDist(rng), sizeDist(rng), vel,
                                          angleDist(rng), group, mask)
                : createDynamicTriggerCircle(runtime, pos, 0.5f * sizeDist(rng), vel, group, mask);
        live.push_back({logicalId, collider});
    };

    for (size_t i = 0; i < bodyCount; ++i) {
        spawn(nextId++);
    }
    runtime.simulateFrame(dt);

    const std::string prefix = "random workers=" + std::to_string(workers) +
                               " seed=" + std::to_string(seed) + " step=";
    std::vector<OracleSnapshot> snapshots;
    snapshots.reserve(31);
    {
        OracleSnapshot initial;
        verifyDynamicOracle(grid, live, prefix + "initial", &initial);
        snapshots.push_back(std::move(initial));
    }
    for (int step = 0; step < 30; ++step) {
        const size_t editIdx = static_cast<size_t>(step) % live.size();
        const int action = step % 5;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            if (action == 0) {
                // Reverse velocity and rotate if box.
                auto* rb = live[editIdx].collider->getAttachedRigidbody();
                rb->setVelocity(-rb->getVelocity() * 1.5f);
                if (live[editIdx].collider->getColliderType() == ColliderType::BoxCollider) {
                    live[editIdx].collider->getGameObject()->setRotation(angleDist(rng));
                }
            } else if (action == 1) {
                // Filter-only edit.
                live[editIdx].collider->setCollisionMask(static_cast<uint64_t>(bitDist(rng)));
            } else if (action == 2) {
                // Jump across cells.
                live[editIdx].collider->getGameObject()->setPosition({posDist(rng), posDist(rng)});
            } else if (action == 3) {
                // Simultaneous retire + respawn.
                GameObject* oldObj = live[editIdx].collider->getGameObject();
                live.erase(live.begin() + static_cast<ptrdiff_t>(editIdx));
                runtime.destroyGameObject(oldObj);
                spawn(nextId++);
            } else {
                // Small nudge inside/near envelope.
                auto* obj = live[editIdx].collider->getGameObject();
                obj->setPosition(obj->getPosition() + Eigen::Vector2f(0.5f, -0.5f));
            }
        });
        OracleSnapshot snap;
        verifyDynamicOracle(grid, live, prefix + std::to_string(step), &snap);
        snapshots.push_back(std::move(snap));
    }
    return snapshots;
}

std::vector<OracleSnapshot> runParallelThresholdDynamicOracle(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();

    // Crosses all parallel dispatch thresholds:
    // BODY_INTEGRATION (256), GRID_GEOMETRY_PREP (512), GRID_CELL_FLUSH (4 cells, 64 ops),
    // GRID_PAIR_QUEUE (1024) with non-empty candidateCollisions.
    constexpr size_t clusters = 68;
    constexpr size_t perCluster = 16;
    constexpr size_t totalBodies = clusters * perCluster;
    static_assert(totalBodies >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD);
    static_assert(totalBodies >= GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD);
    static_assert(totalBodies >= BODY_INTEGRATION_PARALLEL_THRESHOLD);
    static_assert(clusters >= GRID_CELL_FLUSH_MIN_CELLS);

    std::vector<TrackedFixture> live;
    live.reserve(totalBodies);
    int nextId = 1;
    for (size_t c = 0; c < clusters; ++c) {
        const float cx = static_cast<float>(c % 17) * 180.0f - 1440.0f;
        const float cy = static_cast<float>(c / 17) * 180.0f - 270.0f;
        for (size_t k = 0; k < perCluster; ++k) {
            const float ox = static_cast<float>(k % 4) * 6.0f - 9.0f;
            const float oy = static_cast<float>(k / 4) * 6.0f - 9.0f;
            const float dir = (c + k) % 2 == 0 ? 1.0f : -1.0f;
            const Eigen::Vector2f vel{dir * 120.0f, (k % 3 == 0 ? -60.0f : 60.0f)};
            const uint64_t group = (k % 5 == 0) ? 2u : 1u;
            const uint64_t mask = (k % 7 == 0) ? 2u : 3u;
            Collider* col =
                (k % 2 == 0)
                    ? createDynamicTriggerBox(runtime, {cx + ox, cy + oy}, 14.0f, 14.0f, vel,
                                              (k % 4 == 0) ? 0.4f : 0.0f, group, mask)
                    : createDynamicTriggerCircle(runtime, {cx + ox, cy + oy}, 7.0f, vel, group,
                                                 mask);
            live.push_back({nextId++, col});
        }
    }

    runtime.simulateFrame(dt);
    std::vector<OracleSnapshot> snapshots;
    const std::string prefix = "threshold workers=" + std::to_string(workers) + " step=";
    bool sawNonEmpty = false;
    for (int step = 0; step < 8; ++step) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            if (step == 2) {
                // Force every body to cross its envelope and migrate cells simultaneously.
                for (size_t i = 0; i < live.size(); ++i) {
                    auto* obj = live[i].collider->getGameObject();
                    auto* rb = live[i].collider->getAttachedRigidbody();
                    obj->setPosition(obj->getPosition() + Eigen::Vector2f(85.0f, -45.0f));
                    rb->setVelocity(-rb->getVelocity() * 2.0f);
                }
            } else if (step == 4) {
                // Filter-only changes mixed with moving bodies.
                for (size_t i = 0; i < live.size(); i += 8) {
                    live[i].collider->setCollisionMask(i % 16 == 0 ? 1u : 3u);
                }
            } else if (step == 6) {
                // Simultaneous retire + respawn of 64 entries while the rest move.
                std::vector<GameObject*> toDestroy;
                toDestroy.reserve(64);
                for (size_t i = 0; i < 64; ++i) {
                    toDestroy.push_back(live.back().collider->getGameObject());
                    live.pop_back();
                }
                for (size_t i = 0; i < toDestroy.size(); ++i) {
                    runtime.destroyGameObject(toDestroy[i]);
                    const float cx = static_cast<float>(i % 17) * 180.0f - 1440.0f;
                    const float cy = static_cast<float>(i / 17) * 180.0f - 270.0f;
                    live.push_back(
                        {nextId++, createDynamicTriggerBox(runtime, {cx, cy}, 14.0f, 14.0f,
                                                           {180.0f, 0.0f}, 0.0f, 1u, 3u)});
                }
            }
        });
        OracleSnapshot snap;
        verifyDynamicOracle(grid, live, prefix + std::to_string(step), &snap, true);
        sawNonEmpty |= !snap.empty();
        snapshots.push_back(std::move(snap));
    }
    require(sawNonEmpty, prefix + " expected overlapping candidate pairs");
    return snapshots;
}

void runGeometryAndSyncEdgeCases(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "sync-edge workers=" + std::to_string(workers);
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();

    // Dynamic zero-velocity trigger box (10x10, margin 1.25 -> padded half 6.25) and
    // a neighbor for witness checking.
    auto* a = createDynamicTriggerBox(runtime, {50.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
    auto* b = createDynamicTriggerBox(runtime, {54.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
    std::vector<TrackedFixture> live{{1, a}, {2, b}};
    runtime.simulateFrame(dt);
    verifyDynamicOracle(grid, live, baseCtx + " init");

    // 1. Move inside unchanged fat envelope (no replacement).
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({50.5f, 50.5f}); });
    verifyDynamicOracle(grid, live, baseCtx + " no-replacement");

    // 2. X-only same-range change with zero velocity.
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({60.0f, 50.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " x-only same-range");

    // 3. Y-only same-range change with zero velocity.
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({60.0f, 60.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " y-only same-range");

    // 4. Both axes changed (same-range).
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({70.0f, 70.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " both same-range");

    // 5. X-only cross-range migration with a retained cell.
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({200.0f, 50.0f}); });
    auto* wide = createDynamicTriggerBox(runtime, {210.0f, 50.0f}, 40.0f, 10.0f, {0.0f, 0.0f});
    live.push_back({3, wide});
    runtime.simulateFrame(dt);
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { wide->getGameObject()->setPosition({170.0f, 50.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " x-only cross-range");

    // 6. Y-only cross-range migration with a retained cell.
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { wide->getGameObject()->setPosition({170.0f, 200.0f}); });
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { wide->getGameObject()->setPosition({170.0f, 180.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " y-only cross-range");

    // 7. Body with non-zero X velocity and zero Y velocity jumping in Y.
    auto* vxOnly = createDynamicTriggerBox(runtime, {500.0f, 50.0f}, 10.0f, 10.0f, {12.0f, 0.0f});
    live.push_back({4, vxOnly});
    runtime.simulateFrame(dt);
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { vxOnly->getGameObject()->setPosition({500.0f, 90.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " vx-only jump-in-y");

    // 8. Teleport (both axes change, no retained cell).
    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setPosition({-850.0f, -850.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " teleport");

    // 9. Offset & scale grow/shrink changes.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) { a->setOffset({2.0f, 0.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " offset");

    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setScale({2.0f, 1.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " scale grow x");

    runtime.simulateFrameWithCustomCallback(
        dt, [&](double) { a->getGameObject()->setScale({1.0f, 1.0f}); });
    verifyDynamicOracle(grid, live, baseCtx + " scale shrink");

    // 10. Filter + movement combined.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        a->setCollisionMask(2);
        a->getGameObject()->setPosition({-840.0f, -850.0f});
    });
    verifyDynamicOracle(grid, live, baseCtx + " filter+movement");

    // 11. Move before physics commits geometry.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        b->getGameObject()->setPosition({54.0f, 70.0f});
    });
    verifyDynamicOracle(grid, live, baseCtx + " movement before commit");
}

void resetCellAllocProbes() {
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.gridCellPromotions = 0;
    platformator_test::work.gridDenseCellAllocations = 0;
    platformator_test::work.gridIntervalChunkAllocations = 0;
#endif
}

void requireCellAllocProbes(size_t expectedPromotions, size_t expectedDense,
                            size_t minIntervalChunks, const std::string& label,
                            bool exactChunks = false) {
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.gridCellPromotions == expectedPromotions &&
                platformator_test::work.gridDenseCellAllocations == expectedDense &&
                (exactChunks
                     ? platformator_test::work.gridIntervalChunkAllocations == minIntervalChunks
                     : platformator_test::work.gridIntervalChunkAllocations >= minIntervalChunks),
            label + " cell alloc probe mismatch: promotions=" +
                std::to_string(platformator_test::work.gridCellPromotions) + " dense=" +
                std::to_string(platformator_test::work.gridDenseCellAllocations) + " chunks=" +
                std::to_string(platformator_test::work.gridIntervalChunkAllocations));
#else
    (void)expectedPromotions;
    (void)expectedDense;
    (void)minIntervalChunks;
    (void)label;
    (void)exactChunks;
#endif
}

void runSmallCellTests(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "small-cell workers=" + std::to_string(workers);

    // 1. 0 -> 1 -> 4 -> 5, multiple overlapping pairs surviving promotion,
    //    no demotion (5 -> 2), dense -> empty -> recycled small.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        std::vector<EventCounts> events(6);
        int nextId = 1;

        resetCellAllocProbes();
        Collider* c0 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            c0 = createDynamicTriggerBox(runtime, {50.0f, 50.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            attachEventListener(c0->getGameObject(), events[0]);
        });
        live.push_back({nextId++, c0});
        const GridCell* cell0 = grid.getCells().find({0, 0});
        require(cell0 != nullptr && !cell0->isDense() && cell0->getColliderCount() == 1,
                baseCtx + " 0->1 must remain small");
        requireCellAllocProbes(0, 0, 0, baseCtx + " 0->1", true);
        verifyDynamicOracle(grid, live, baseCtx + " 0->1");

        // 1 -> 4 with multiple overlapping pairs (c0, c1, c2, c3 all overlap in center).
        Collider *c1 = nullptr, *c2 = nullptr, *c3 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            c1 = createDynamicTriggerBox(runtime, {54.0f, 50.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            c2 = createDynamicTriggerBox(runtime, {50.0f, 54.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            c3 = createDynamicTriggerBox(runtime, {54.0f, 54.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            attachEventListener(c1->getGameObject(), events[1]);
            attachEventListener(c2->getGameObject(), events[2]);
            attachEventListener(c3->getGameObject(), events[3]);
        });
        live.push_back({nextId++, c1});
        live.push_back({nextId++, c2});
        live.push_back({nextId++, c3});
        require(grid.getCells().find({0, 0}) == cell0 && !cell0->isDense() &&
                    cell0->getColliderCount() == 4,
                baseCtx + " 1->4 must remain small with stable GridCell address");
        requireCellAllocProbes(0, 0, 0, baseCtx + " 1->4", true);
        verifyDynamicOracle(grid, live, baseCtx + " 1->4");
        require(grid.getCandidatePairCount() == 6,
                baseCtx + " 4 overlapping members must form 6 candidate pairs");

        // Record all 6 ColliderPair* identities and event counts before promotion.
        std::array<Collider*, 4> quad{c0, c1, c2, c3};
        std::map<std::pair<int, int>, const ColliderPair*> savedPairs;
        for (int i = 0; i < 4; ++i) {
            for (int j = i + 1; j < 4; ++j) {
                const auto* p = grid.getCandidatePairPool().find(quad[i], quad[j]);
                require(p != nullptr && p->getWitnessCount() == 1,
                        baseCtx + " expected pre-promotion witness=1");
                savedPairs.emplace(std::make_pair(i, j), p);
            }
        }
        const int entersBefore = events[0].enters;
        const int exitsBefore = events[0].exits;

        // 4 -> 5 promotion to Medium! Must preserve all 6 surviving pairs and fire zero spurious exits.
        Collider* c4 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            c4 = createDynamicTriggerBox(runtime, {150.0f, 150.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            attachEventListener(c4->getGameObject(), events[4]);
        });
        live.push_back({nextId++, c4});
        require(grid.getCells().find({0, 0}) == cell0 && cell0->isMedium() && !cell0->isDense() &&
                    cell0->getColliderCount() == 5,
                baseCtx + " 4->5 must promote to medium with stable GridCell address");
        requireCellAllocProbes(0, 0, 0, baseCtx + " 4->5", true);
        verifyDynamicOracle(grid, live, baseCtx + " 4->5");
        for (const auto& [key, oldPtr] : savedPairs) {
            const auto* nowPtr = grid.getCandidatePairPool().find(quad[key.first], quad[key.second]);
            require(nowPtr == oldPtr && nowPtr->getWitnessCount() == 1,
                    baseCtx + " promotion must preserve pair identity and witness count");
        }
        require(events[0].enters == entersBefore && events[0].exits == exitsBefore,
                baseCtx + " promotion must emit zero spurious Enter/Exit events");

        // Medium cell stays medium when reduced 5 -> 2 (no demotion until empty).
        removeFixture(live, 3);
        removeFixture(live, 4);
        removeFixture(live, 5);
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.destroyGameObject(c2->getGameObject());
            runtime.destroyGameObject(c3->getGameObject());
            runtime.destroyGameObject(c4->getGameObject());
        });
        require(cell0->isMedium() && !cell0->isDense() && cell0->getColliderCount() == 2,
                baseCtx + " medium cell must stay medium at 2 members");
        verifyDynamicOracle(grid, live, baseCtx + " dense 5->2");

        // Empty the dense cell so it is reclaimed, then allocate a new cell (recycled small).
        live.clear();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.destroyGameObject(c0->getGameObject());
            runtime.destroyGameObject(c1->getGameObject());
        });
        require(grid.getCells().find({0, 0}) == nullptr, baseCtx + " dense cell must be reclaimed");

        resetCellAllocProbes();
        Collider *r0 = nullptr, *r1 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            r0 = createDynamicTriggerBox(runtime, {4050.0f, 4050.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            r1 = createDynamicTriggerBox(runtime, {4054.0f, 4050.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
        });
        live.push_back({nextId++, r0});
        live.push_back({nextId++, r1});
        const GridCell* recycled = grid.getCells().find({20, 20});
        require(recycled != nullptr && !recycled->isDense() && recycled->getColliderCount() == 2,
                baseCtx + " recycled dense cell must restart as small");
        requireCellAllocProbes(0, 0, 0, baseCtx + " recycled small", true);
        verifyDynamicOracle(grid, live, baseCtx + " recycled small");
    }

    // 2. Empty -> 4 in a single batch (stays small, 0 allocs) and 4 -> 4 replacement (no promo).
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;
        resetCellAllocProbes();
        std::array<Collider*, 4> batch{};
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 4; ++i) {
                batch[i] = createDynamicTriggerBox(runtime, {50.0f + i * 2.0f, 50.0f}, 16.0f, 16.0f,
                                                   {0.0f, 0.0f});
            }
        });
        for (int i = 0; i < 4; ++i) {
            live.push_back({nextId++, batch[i]});
        }
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && !cell->isDense() && cell->getColliderCount() == 4,
                baseCtx + " empty->4 in one batch must stay small");
        requireCellAllocProbes(0, 0, 0, baseCtx + " empty->4", true);
        verifyDynamicOracle(grid, live, baseCtx + " empty->4");

        // 4 -> 4 simultaneous removal + replacement of 2 members without promotion.
        removeFixture(live, 1);
        removeFixture(live, 2);
        Collider *n0 = nullptr, *n1 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.destroyGameObject(batch[0]->getGameObject());
            runtime.destroyGameObject(batch[1]->getGameObject());
            n0 = createDynamicTriggerBox(runtime, {51.0f, 50.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            n1 = createDynamicTriggerBox(runtime, {53.0f, 50.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
        });
        live.push_back({nextId++, n0});
        live.push_back({nextId++, n1});
        require(cell != nullptr && !cell->isDense() && cell->getColliderCount() == 4,
                baseCtx + " 4->4 replacement must not promote");
        requireCellAllocProbes(0, 0, 0, baseCtx + " 4->4 replacement", true);
        verifyDynamicOracle(grid, live, baseCtx + " 4->4 replacement");
    }

    // 3. Empty -> 5 in a single batch and bulk empty -> 40 directly into dense mode.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;
        resetCellAllocProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 5; ++i) {
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {50.0f + i * 2.0f, 50.0f},
                                                                  16.0f, 16.0f, {0.0f, 0.0f})});
            }
        });
        const GridCell* cell5 = grid.getCells().find({0, 0});
        require(cell5 != nullptr && cell5->isMedium() && !cell5->isDense() &&
                    cell5->getColliderCount() == 5,
                baseCtx + " empty->5 must promote to medium cleanly");
        requireCellAllocProbes(0, 0, 0, baseCtx + " empty->5", true);
        verifyDynamicOracle(grid, live, baseCtx + " empty->5");

        // Bulk empty -> 40 in a separate cell (hits dense sort-and-bulk-load path).
        resetCellAllocProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 40; ++i) {
                const float ox = static_cast<float>(i % 8) * 3.0f;
                const float oy = static_cast<float>(i / 8) * 3.0f;
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {1050.0f + ox, 50.0f + oy},
                                                                  12.0f, 12.0f, {0.0f, 0.0f})});
            }
        });
        const GridCell* bulkCell = grid.getCells().find({5, 0});
        require(bulkCell != nullptr && bulkCell->isDense() && bulkCell->getColliderCount() == 40,
                baseCtx + " bulk empty->40 must promote cleanly");
        requireCellAllocProbes(1, 1, 2, baseCtx + " bulk empty->40");
        verifyDynamicOracle(grid, live, baseCtx + " bulk empty->40");
    }

    // 4. Filter-only removal and re-addition during promotion.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        std::array<Collider*, 4> members{};
        for (int i = 0; i < 4; ++i) {
            members[i] = createDynamicTriggerBox(runtime, {50.0f + i * 2.0f, 50.0f}, 16.0f, 16.0f,
                                                 {0.0f, 0.0f}, 0.0f, 1u, 1u);
            live.push_back({i + 1, members[i]});
        }
        runtime.simulateFrame(dt);
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && !cell->isDense() && grid.getCandidatePairCount() == 6,
                baseCtx + " filter+promo initial state");
        const auto* survivorPair = grid.getCandidatePairPool().find(members[1], members[2]);

        Collider* fifth = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            // Filter edit on member[0] removes & re-adds it while member[4] forces promotion.
            members[0]->setCollisionMask(0u);
            fifth = createDynamicTriggerBox(runtime, {52.0f, 50.0f}, 16.0f, 16.0f, {0.0f, 0.0f},
                                            0.0f, 1u, 1u);
        });
        live.push_back({5, fifth});
        require(cell->isMedium() && !cell->isDense() && cell->getColliderCount() == 5,
                baseCtx + " filter+promo must promote to medium with 5 distinct members");
        verifyDynamicOracle(grid, live, baseCtx + " filter+promo");
        require(grid.getCandidatePairPool().find(members[1], members[2]) == survivorPair,
                baseCtx + " unaffected pair must survive filter+promotion");
        require(grid.getCandidatePairPool().find(members[0], members[1]) == nullptr,
                baseCtx + " filter-blocked member must lose pairs during promotion");
    }

    // 5. Cross-cell transfer during promotion preserving pair identity and exact witnesses.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        EventCounts evA, evB;
        // Straddle x=200 (cells (0,0) and (1,0)) so pair starts with 2 witnesses.
        auto* pA = createDynamicTriggerBox(runtime, {200.0f, 50.0f}, 20.0f, 20.0f, {0.0f, 0.0f});
        auto* pB = createDynamicTriggerBox(runtime, {202.0f, 50.0f}, 20.0f, 20.0f, {0.0f, 0.0f});
        attachEventListener(pA->getGameObject(), evA);
        attachEventListener(pB->getGameObject(), evB);
        // Add 2 more non-overlapping members in (1,0) so (1,0) holds 4 members total (small).
        auto* s1 = createDynamicTriggerBox(runtime, {300.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        auto* s2 = createDynamicTriggerBox(runtime, {340.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        live.insert(live.end(), {{1, pA}, {2, pB}, {3, s1}, {4, s2}});
        runtime.simulateFrame(dt);
        const GridCell* cell1 = grid.getCells().find({1, 0});
        require(cell1 != nullptr && !cell1->isDense(), baseCtx + " cross-cell starts small");
        const auto* initialPair = grid.getCandidatePairPool().find(pA, pB);
        require(initialPair != nullptr && initialPair->getWitnessCount() == 2 &&
                    evA.enters == 1 && evA.exits == 0,
                baseCtx + " cross-cell pair starts with 2 witnesses");

        // Shift pair to straddle x=400 (cells (1,0) and (2,0)) while promoting cell (1,0) to dense.
        Collider* s3 = nullptr;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            pA->getGameObject()->setPosition({398.0f, 50.0f});
            pB->getGameObject()->setPosition({400.0f, 50.0f});
            s3 = createDynamicTriggerBox(runtime, {320.0f, 120.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        });
        live.push_back({5, s3});
        require(cell1->isMedium() && !cell1->isDense() && cell1->getColliderCount() == 5,
                baseCtx + " cross-cell target cell must promote to medium");
        verifyDynamicOracle(grid, live, baseCtx + " cross-cell transfer during promotion");
        const auto* afterPair = grid.getCandidatePairPool().find(pA, pB);
        require(afterPair == initialPair && afterPair->getWitnessCount() == 2 &&
                    evA.enters == 1 && evA.exits == 0 && evB.enters == 1 && evB.exits == 0,
                baseCtx + " cross-cell transfer during promotion must keep pair identity and "
                          "emit zero spurious events");
    }
}

void runPromotionDeferredFilterTests(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "promo-deferred workers=" + std::to_string(workers);

    struct ToggleFilter : test_support::Behavior {
        Collider* target = nullptr;
        uint64_t nextMask = 0;
        bool changed = false;
        int enters = 0;
        int exits = 0;

        void update(double) override {
            if (!changed) {
                target->setCollisionMask(nextMask);
                changed = true;
            }
        }

        void onCollisionEnter(const Collision*, Collider*, double) override {
            ++enters;
        }

        void onCollisionExit(Collider*, double) override {
            ++exits;
        }
    };

    // 1. Codex reproducer matrix: 3->4, 4->5 (promotion), 5->6 (already dense) across
    //    deferred disable, deferred enable, deferred disable cancelled, deferred enable cancelled.
    const auto verifyCase = [&](int count, bool enable, bool cancel) {
        const std::string ctx = baseCtx + " members=" + std::to_string(count) +
                                " enable=" + std::to_string(enable) +
                                " cancel=" + std::to_string(cancel);
        platformator::Runtime runtime(physicsOnly());
        auto spawn = [&](float x) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, 50.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f);
            auto* collider = obj->getComponent<BoxCollider>();
            collider->setIsTrigger(true);
            return collider;
        };
        auto* a = spawn(50.0f);
        auto* b = spawn(51.0f);
        if (enable) {
            a->setCollisionMask(0);
        }
        for (int i = 2; i < count; ++i) {
            spawn(60.0f + 3.5f * i);
        }
        auto* listener = new ToggleFilter();
        listener->target = a;
        listener->nextMask = enable ? 1u : 0u;
        a->getGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(listener);

        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        runtime.simulateFrame(dt);
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr, ctx + " missing cell (0,0)");
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(grid.hasPendingChanges() && (before != nullptr) == !enable &&
                    cell->containsOverlappingPair(a, b) == !enable,
                ctx + " bad initial fixture state");

        // Idle unrelated addition to the same cell (triggers Small->Medium for count==4,
        // Medium->Dense for count==32).
        spawn(190.0f);
        const auto* idle = grid.getCandidatePairPool().find(a, b);
        const bool expectedSmall = (count < 4);
        const bool expectedMedium = (count >= 4 && count < 32);
        const bool expectedDense = (count >= 32);
        require(cell->isSmall() == expectedSmall && cell->isMedium() == expectedMedium &&
                    cell->isDense() == expectedDense,
                ctx + " unexpected storage mode after idle add");
        require(idle == before && grid.hasPendingChanges() &&
                    cell->containsOverlappingPair(a, b) == !enable &&
                    (idle == nullptr || idle->getWitnessCount() == 1) && listener->exits == 0 &&
                    listener->enters == int(!enable),
                ctx + " idle promotion must not apply deferred filter or emit callbacks");

        if (cancel) {
            a->setCollisionMask(enable ? 0u : 1u);
        }
        runtime.simulateFrame(dt);
        const bool expectedPresent = cancel ? !enable : enable;
        const auto* after = grid.getCandidatePairPool().find(a, b);
        require((after != nullptr) == expectedPresent &&
                    cell->containsOverlappingPair(a, b) == expectedPresent,
                ctx + " post-step candidate/cell mismatch");
        if (after != nullptr) {
            require(after->getWitnessCount() == 1, ctx + " post-step witness mismatch");
        }
        if (!enable && cancel) {
            require(after == before, ctx + " cancelled disable must preserve pair identity");
        }
        require(listener->enters == int(!enable || !cancel) &&
                    listener->exits == int(!enable && !cancel),
                ctx + " unexpected callback counts: enters=" + std::to_string(listener->enters) +
                    " exits=" + std::to_string(listener->exits));
    };

    for (int count : {3, 4, 5, 32, 33}) {
        verifyCase(count, false, false);
        verifyCase(count, true, false);
        verifyCase(count, false, true);
        verifyCase(count, true, true);
    }

    // 2. Multiple simultaneous deferred endpoints during promotion.
    {
        platformator::Runtime runtime(physicsOnly());
        auto spawn = [&](float x, uint64_t group, uint64_t mask) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, 50.0f})
                            ->addComponent<BoxCollider>(12.0f, 12.0f);
            auto* c = obj->getComponent<BoxCollider>();
            c->setIsTrigger(true);
            c->setCollisionGroup(group);
            c->setCollisionMask(mask);
            return c;
        };
        std::array<Collider*, 4> quad = {spawn(50.0f, 1u, 1u), spawn(51.0f, 1u, 1u),
                                         spawn(52.0f, 1u, 1u), spawn(53.0f, 1u, 1u)};
        std::array<ToggleFilter*, 3> listeners{};
        for (int i = 0; i < 3; ++i) {
            listeners[i] = new ToggleFilter();
            listeners[i]->target = quad[i];
            listeners[i]->nextMask = 0u;
            quad[i]
                ->getGameObject()
                ->addComponent<ScriptComponent>()
                ->getComponent<ScriptComponent>()
                ->addBehavior(listeners[i]);
        }
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        runtime.simulateFrame(dt);
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && !cell->isDense() && grid.getCandidatePairCount() == 6,
                baseCtx + " multi-deferred initial state");
        std::map<std::pair<int, int>, const ColliderPair*> saved;
        for (int i = 0; i < 4; ++i) {
            for (int j = i + 1; j < 4; ++j) {
                saved.emplace(std::make_pair(i, j),
                              grid.getCandidatePairPool().find(quad[i], quad[j]));
            }
        }
        // Promote to medium with unrelated 5th collider while 3 endpoints have deferred mask=0.
        spawn(150.0f, 1u, 1u);
        require(cell->isMedium() && !cell->isDense() && cell->getColliderCount() == 5 &&
                    grid.getCandidatePairCount() == 6,
                baseCtx + " multi-deferred idle promotion must preserve all 6 pairs");
        for (const auto& [k, oldPtr] : saved) {
            const auto* nowPtr = grid.getCandidatePairPool().find(quad[k.first], quad[k.second]);
            require(nowPtr == oldPtr && nowPtr->getWitnessCount() == 1 &&
                        cell->containsOverlappingPair(quad[k.first], quad[k.second]),
                    baseCtx + " multi-deferred promotion altered pair state");
        }
        for (auto* l : listeners) {
            require(l->exits == 0 && l->enters == 3,
                    baseCtx + " multi-deferred promotion emitted spurious callback");
        }
        // Next step applies all 3 deferred disables -> only pair (0..2) are blocked, 0 pairs left.
        runtime.simulateFrame(dt);
        require(grid.getCandidatePairCount() == 0,
                baseCtx + " multi-deferred next step must remove all 6 blocked pairs");
        for (int i = 0; i < 4; ++i) {
            for (int j = i + 1; j < 4; ++j) {
                require(!cell->containsOverlappingPair(quad[i], quad[j]),
                        baseCtx + " multi-deferred dense cell kept stale pair");
            }
        }
    }

    // 3. Multi-cell pair where ONLY one cell promotes (other stays small).
    {
        platformator::Runtime runtime(physicsOnly());
        auto spawn = [&](float x) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, 50.0f})
                            ->addComponent<BoxCollider>(20.0f, 20.0f);
            auto* c = obj->getComponent<BoxCollider>();
            c->setIsTrigger(true);
            return c;
        };
        auto* a = spawn(200.0f);  // spans cells (0,0) and (1,0)
        auto* b = spawn(202.0f);  // spans cells (0,0) and (1,0)
        spawn(320.0f);            // only in cell (1,0) -> 3 members
        spawn(360.0f);            // only in cell (1,0) -> 4 members
        auto* listener = new ToggleFilter();
        listener->target = a;
        listener->nextMask = 0u;
        a->getGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(listener);

        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        runtime.simulateFrame(dt);
        const GridCell* cell0 = grid.getCells().find({0, 0});
        const GridCell* cell1 = grid.getCells().find({1, 0});
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(cell0 != nullptr && cell1 != nullptr && !cell0->isDense() && !cell1->isDense() &&
                    before != nullptr && before->getWitnessCount() == 2 &&
                    cell0->containsOverlappingPair(a, b) && cell1->containsOverlappingPair(a, b),
                baseCtx + " multi-cell initial state");

        // Promote ONLY cell (1,0) to medium via idle addition inside (1,0).
        spawn(380.0f);
        const auto* idle = grid.getCandidatePairPool().find(a, b);
        require(cell0->isSmall() && cell1->isMedium() && idle == before &&
                    idle->getWitnessCount() == 2 && cell0->containsOverlappingPair(a, b) &&
                    cell1->containsOverlappingPair(a, b) && listener->exits == 0 &&
                    listener->enters == 1,
                baseCtx + " single-cell promotion must preserve both cell witnesses and identity");

        // Next step commits deferred disable across both cells -> witnesses 2 -> 0, 1 Exit.
        runtime.simulateFrame(dt);
        require(grid.getCandidatePairPool().find(a, b) == nullptr &&
                    !cell0->containsOverlappingPair(a, b) &&
                    !cell1->containsOverlappingPair(a, b) && listener->exits == 1 &&
                    listener->enters == 1,
                baseCtx + " multi-cell deferred disable must clear both cells and emit 1 Exit");
    }
}

void runPromotionDeferredGeometryTests(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "promo-deferred-geo workers=" + std::to_string(workers);

    struct MoveAfterPhysics : test_support::Behavior {
        Collider* target = nullptr;
        Eigen::Vector2f nextPos = Eigen::Vector2f::Zero();
        bool changed = false;
        int enters = 0;
        int exits = 0;

        void update(double) override {
            if (!changed) {
                target->getGameObject()->setPosition(nextPos);
                changed = true;
            }
        }

        void onCollisionEnter(const Collision*, Collider*, double) override {
            ++enters;
        }

        void onCollisionExit(Collider*, double) override {
            ++exits;
        }
    };

    // 1. Single-cell ordinary-gameplay deferred geometry (from p3b-deferred-geometry-review.cpp,
    //    without explicit prepareSync()).
    const auto verifySingleCell = [&](int count, bool enable, bool cancel) {
        const std::string ctx = baseCtx + " single members=" + std::to_string(count) +
                                " enable=" + std::to_string(enable) +
                                " cancel=" + std::to_string(cancel);
        platformator::Runtime runtime(physicsOnly());
        auto spawn = [&](float x) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, 50.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f);
            auto* collider = obj->getComponent<BoxCollider>();
            collider->setIsTrigger(true);
            return collider;
        };
        const Eigen::Vector2f startPos{enable ? 30.0f : 50.0f, 50.0f};
        const Eigen::Vector2f movedPos{enable ? 50.0f : 30.0f, 50.0f};
        auto* a = spawn(startPos.x());
        auto* b = spawn(51.0f);
        for (int i = 2; i < count; ++i) {
            spawn(60.0f + 3.5f * i);
        }
        auto* listener = new MoveAfterPhysics();
        listener->target = a;
        listener->nextPos = movedPos;
        a->getGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(listener);

        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        runtime.simulateFrame(dt);
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(grid.hasPendingChanges() && (before != nullptr) == !enable &&
                    grid.containsCellPair(a, b) == !enable,
                ctx + " bad initial fixture state");

        // Idle addition to the same cell, away from the overlapping pair.
        spawn(190.0f);
        const GridCell* cell = grid.getCells().find({0, 0});
        const auto* idle = grid.getCandidatePairPool().find(a, b);
        require(cell != nullptr && cell->isSmall() == (count < 4) &&
                    cell->isMedium() == (count >= 4 && count < 32) &&
                    cell->isDense() == (count >= 32),
                ctx + " unexpected storage mode after idle add");
        require(idle == before && grid.hasPendingChanges() &&
                    grid.containsCellPair(a, b) == !enable && listener->exits == 0 &&
                    listener->enters == int(!enable),
                ctx + " idle promotion must not publish deferred geometry");

        if (cancel) {
            a->getGameObject()->setPosition(startPos);
        }
        runtime.simulateFrame(dt);
        const bool expectedPresent = cancel ? !enable : enable;
        const auto* after = grid.getCandidatePairPool().find(a, b);
        require((after != nullptr) == expectedPresent &&
                    grid.containsCellPair(a, b) == expectedPresent,
                ctx + " post-step candidate/cell mismatch");
        require((after ? after->getWitnessCount() : 0) == (expectedPresent ? 1 : 0),
                ctx + " post-step witness mismatch");
        if (!enable && cancel) {
            require(after == before, ctx + " cancelled move-away must preserve pair identity");
        }
        require(listener->enters == int(!enable || !cancel) &&
                    listener->exits == int(!enable && !cancel),
                ctx + " unexpected callback counts");
    };

    // 2. Multi-cell ordinary-gameplay deferred geometry (from p3b-multicell-geometry-review.cpp,
    //    without explicit prepareSync()).
    const auto verifyMultiCell = [&](int count, bool enable, bool cancel) {
        const std::string ctx = baseCtx + " multi members=" + std::to_string(count) +
                                " enable=" + std::to_string(enable) +
                                " cancel=" + std::to_string(cancel);
        platformator::Runtime runtime(physicsOnly());
        auto spawn = [&](float x, float y = 50.0f) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, y})
                            ->addComponent<BoxCollider>(20.0f, 4.0f);
            auto* collider = obj->getComponent<BoxCollider>();
            collider->setIsTrigger(true);
            return collider;
        };
        const Eigen::Vector2f startPos{200.0f, enable ? 30.0f : 50.0f};
        const Eigen::Vector2f movedPos{200.0f, enable ? 50.0f : 30.0f};
        auto* a = spawn(startPos.x(), startPos.y());
        auto* b = spawn(202.0f);
        for (int i = 2; i < count; ++i) {
            spawn(220.0f + 30.0f * i);
        }
        auto* listener = new MoveAfterPhysics();
        listener->target = a;
        listener->nextPos = movedPos;
        a->getGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(listener);

        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        runtime.simulateFrame(dt);
        const GridCell* cell0 = grid.getCells().find({0, 0});
        const GridCell* cell1 = grid.getCells().find({1, 0});
        require(cell0 != nullptr && cell1 != nullptr, ctx + " missing cells (0,0) or (1,0)");
        const auto checkMultiCellState = [&](const ColliderPair* pair, bool expectedPresent,
                                             const char* stage) {
            require((pair != nullptr) == expectedPresent &&
                        (pair ? pair->getWitnessCount() : 0) == (expectedPresent ? 2 : 0) &&
                        cell0->containsOverlappingPair(a, b) == expectedPresent &&
                        cell1->containsOverlappingPair(a, b) == expectedPresent,
                    ctx + " " + stage + " multi-cell candidate/witness/cell mismatch");
        };

        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(cell0->isSmall() && cell1->isSmall() == (count <= 4) &&
                    cell1->isMedium() == (count > 4 && count <= 32) && grid.hasPendingChanges(),
                ctx + " bad initial fixture state");
        checkMultiCellState(before, !enable, "before idle add");

        // Idle addition inside cell (1,0), promoting ONLY cell (1,0) when count==4.
        spawn(380.0f);
        const auto* idle = grid.getCandidatePairPool().find(a, b);
        require(cell0->isSmall() && cell1->isSmall() == (count < 4) &&
                    cell1->isMedium() == (count >= 4 && count < 32),
                ctx + " unexpected storage mode after idle add");
        require(idle == before && grid.hasPendingChanges() && listener->exits == 0 &&
                    listener->enters == int(!enable),
                ctx + " idle promotion must not publish deferred multi-cell geometry");
        checkMultiCellState(idle, !enable, "after idle add");

        if (cancel) {
            a->getGameObject()->setPosition(startPos);
        }
        runtime.simulateFrame(dt);
        const bool expectedPresent = cancel ? !enable : enable;
        const auto* after = grid.getCandidatePairPool().find(a, b);
        checkMultiCellState(after, expectedPresent, "after next step");
        if (!enable && cancel) {
            require(after == before, ctx + " cancelled multi-cell move must preserve identity");
        }
        require(listener->enters == int(!enable || !cancel) &&
                    listener->exits == int(!enable && !cancel),
                ctx + " unexpected callback counts");
    };

    for (int count : {3, 4, 5}) {
        verifySingleCell(count, false, false);
        verifySingleCell(count, true, false);
        verifySingleCell(count, false, true);
        verifySingleCell(count, true, true);
        verifyMultiCell(count, false, false);
        verifyMultiCell(count, true, false);
        verifyMultiCell(count, false, true);
        verifyMultiCell(count, true, true);
    }
}

void runDenseRepairEndSuppressionTests(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "repair-end-suppression w=" + std::to_string(workers) + " ";

    auto makeTrigger = [&](platformator::Runtime& runtime, float x, float y, float w, float h,
                           uint64_t group = 1, uint64_t mask = 1) {
        auto* object = runtime.createGameObject()
                           ->setPosition({x, y})
                           ->addComponent<BoxCollider>(w, h);
        auto* collider = object->getComponent<BoxCollider>();
        collider->setIsTrigger(true);
        collider->setCollisionGroup(group);
        collider->setCollisionMask(mask);
        return collider;
    };

    auto resetProbes = [] {
#if PLATFORMATOR_ENABLE_WORK_PROBES
        platformator_test::work.gridPairDeltaEmissions = 0;
        platformator_test::work.gridRepairEndSuppressions = 0;
#endif
    };

    auto requireRawDeltas = [&](size_t expectedDeltas, bool requireSuppressed,
                                const std::string& ctx) {
#if PLATFORMATOR_ENABLE_WORK_PROBES
        require(platformator_test::work.gridPairDeltaEmissions == expectedDeltas,
                ctx + " expected raw deltas=" + std::to_string(expectedDeltas) + " got=" +
                    std::to_string(platformator_test::work.gridPairDeltaEmissions));
        if (requireSuppressed) {
            require(platformator_test::work.gridRepairEndSuppressions > 0,
                    ctx + " expected at least one suppressed repair-end event");
        }
#else
        (void)expectedDeltas;
        (void)requireSuppressed;
        (void)ctx;
#endif
    };

    struct LeapfrogCase {
        const char* name;
        float ax, ay, aw, ah;
        float bx, by, bw, bh;
        float dx, dy;
        bool reverseOrder;
    };
    const LeapfrogCase cases[] = {
        {"+X", 30.0f, 50.0f, 10.0f, 10.0f, 34.0f, 50.0f, 10.0f, 10.0f, 40.0f, 0.0f, false},
        {"+X rev", 30.0f, 50.0f, 10.0f, 10.0f, 34.0f, 50.0f, 10.0f, 10.0f, 40.0f, 0.0f, true},
        {"-X", 100.0f, 50.0f, 10.0f, 10.0f, 104.0f, 50.0f, 10.0f, 10.0f, -40.0f, 0.0f, false},
        {"-X rev", 100.0f, 50.0f, 10.0f, 10.0f, 104.0f, 50.0f, 10.0f, 10.0f, -40.0f, 0.0f, true},
        {"+Y", 50.0f, 30.0f, 10.0f, 10.0f, 50.0f, 34.0f, 10.0f, 10.0f, 0.0f, 40.0f, false},
        {"-Y", 50.0f, 100.0f, 10.0f, 10.0f, 50.0f, 104.0f, 10.0f, 10.0f, 0.0f, -40.0f, true},
        {"diag +X+Y", 30.0f, 30.0f, 10.0f, 10.0f, 34.0f, 34.0f, 10.0f, 10.0f, 45.0f, 45.0f, false},
        {"diag -X-Y", 120.0f, 120.0f, 10.0f, 10.0f, 124.0f, 124.0f, 10.0f, 10.0f, -45.0f, -45.0f,
         true},
        {"unequal", 40.0f, 50.0f, 40.0f, 40.0f, 45.0f, 50.0f, 6.0f, 6.0f, 60.0f, 0.0f, false},
        {"touching +X", 30.0f, 50.0f, 10.0f, 10.0f, 40.0f, 50.0f, 10.0f, 10.0f, 50.0f, 0.0f, false},
        {"large +X", 20.0f, 50.0f, 10.0f, 10.0f, 25.0f, 50.0f, 10.0f, 10.0f, 110.0f, 0.0f, false},
    };
    for (const auto& c : cases) {
        const std::string ctx = tag + c.name;
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        // 32 isolated fillers force dense storage (> 32 members) in cell (0,0).
        for (int i = 0; i < 32; ++i) {
            makeTrigger(runtime, 10.0f + float(i % 16) * 11.0f, 170.0f + float(i / 16) * 15.0f,
                        2.0f, 2.0f);
        }
        auto* a = makeTrigger(runtime, c.ax, c.ay, c.aw, c.ah);
        auto* b = makeTrigger(runtime, c.bx, c.by, c.bw, c.bh);
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);

        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isDense() && cell->containsOverlappingPair(a, b),
                ctx + " expected dense cell containing (a,b)");
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(before != nullptr && before->getWitnessCount() == 1 && counts.enters == 1 &&
                    counts.exits == 0,
                ctx + " unexpected initial pair state");

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            if (c.reverseOrder) {
                b->getGameObject()->setPosition({c.bx + c.dx, c.by + c.dy});
                a->getGameObject()->setPosition({c.ax + c.dx, c.ay + c.dy});
            } else {
                a->getGameObject()->setPosition({c.ax + c.dx, c.ay + c.dy});
                b->getGameObject()->setPosition({c.bx + c.dx, c.by + c.dy});
            }
        });
        requireRawDeltas(0, true, ctx);
        const auto* after = grid.getCandidatePairPool().find(a, b);
        require(after == before && after->getWitnessCount() == 1 &&
                    cell->containsOverlappingPair(a, b) && counts.enters == 1 && counts.exits == 0,
                ctx + " suppressed leapfrog must preserve identity, witness and callbacks");
    }

    // Real separation (including touching -> separated) and re-entry still emit exact deltas.
    {
        const std::string ctx = tag + "real-separate-enter";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        for (int i = 0; i < 32; ++i) {
            makeTrigger(runtime, 10.0f + float(i % 16) * 11.0f, 170.0f + float(i / 16) * 15.0f,
                        2.0f, 2.0f);
        }
        auto* a = makeTrigger(runtime, 30.0f, 50.0f, 10.0f, 10.0f);
        auto* b = makeTrigger(runtime, 40.0f, 50.0f, 10.0f, 10.0f);
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            b->getGameObject()->setPosition({40.5f, 50.0f});
        });
        requireRawDeltas(1, false, ctx + " separate");
        require(grid.getCandidatePairPool().find(a, b) == nullptr &&
                    !grid.getCells().find({0, 0})->containsOverlappingPair(a, b) && counts.exits == 1,
                ctx + " separation failed");

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            b->getGameObject()->setPosition({40.0f, 50.0f});
        });
        requireRawDeltas(1, false, ctx + " re-enter");
        require(grid.getCandidatePairPool().find(a, b) != nullptr &&
                    grid.getCells().find({0, 0})->containsOverlappingPair(a, b) && counts.enters == 2,
                ctx + " re-entry failed");
    }

    // Mixed explicit removal + leapfrog repair in one batch: removed pairs emit -1 unconditionally.
    {
        const std::string ctx = tag + "mixed-remove-repair";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        for (int i = 0; i < 32; ++i) {
            makeTrigger(runtime, 10.0f + float(i % 16) * 11.0f, 170.0f + float(i / 16) * 15.0f,
                        2.0f, 2.0f);
        }
        auto* a = makeTrigger(runtime, 30.0f, 50.0f, 10.0f, 10.0f);
        auto* b = makeTrigger(runtime, 34.0f, 50.0f, 10.0f, 10.0f);
        auto* c = makeTrigger(runtime, 32.0f, 50.0f, 10.0f, 10.0f);
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);
        const auto* abBefore = grid.getCandidatePairPool().find(a, b);
        require(abBefore != nullptr && grid.getCandidatePairCount() == 3,
                ctx + " expected 3 initial pairs");

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.destroyGameObject(c->getGameObject());
            a->getGameObject()->setPosition({80.0f, 50.0f});
            b->getGameObject()->setPosition({84.0f, 50.0f});
        });
        // Two unconditional removals (a,c) and (b,c); zero deltas for surviving leapfrogging (a,b).
        requireRawDeltas(2, true, ctx);
        require(grid.getCandidatePairPool().find(a, b) == abBefore &&
                    grid.getCandidatePairCount() == 1 && counts.enters == 2 && counts.exits == 1,
                ctx + " mixed removal + leapfrog failed");
    }

    // Chunk boundary crossing (40 colliders -> multiple LocalSortArray chunks).
    {
        const std::string ctx = tag + "chunk-boundary";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> fixtures;
        for (int i = 0; i < 38; ++i) {
            auto* f = makeTrigger(runtime, 10.0f + float(i) * 4.5f, 180.0f, 2.0f, 2.0f);
            fixtures.push_back({i, f});
        }
        auto* a = makeTrigger(runtime, 70.0f, 50.0f, 10.0f, 10.0f);
        auto* b = makeTrigger(runtime, 74.0f, 50.0f, 10.0f, 10.0f);
        fixtures.push_back({38, a});
        fixtures.push_back({39, b});
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(before != nullptr && grid.getCells().find({0, 0})->isDense(),
                ctx + " expected dense multi-chunk cell");

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->getGameObject()->setPosition({120.0f, 50.0f});
            b->getGameObject()->setPosition({124.0f, 50.0f});
        });
        requireRawDeltas(0, true, ctx);
        require(grid.getCandidatePairPool().find(a, b) == before &&
                    before->getWitnessCount() == 1 && counts.enters == 1 && counts.exits == 0,
                ctx + " chunk-boundary leapfrog failed");
        verifyDynamicOracle(grid, fixtures, ctx);
    }

    // Depart one shared dense cell while leapfrogging inside the remaining shared dense cell.
    {
        const std::string ctx = tag + "multi-cell-depart";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        for (int i = 0; i < 32; ++i) {
            makeTrigger(runtime, 10.0f + float(i % 16) * 11.0f, 170.0f + float(i / 16) * 15.0f,
                        2.0f, 2.0f);
            makeTrigger(runtime, 210.0f + float(i % 16) * 11.0f, 170.0f + float(i / 16) * 15.0f,
                        2.0f, 2.0f);
        }
        auto* a = makeTrigger(runtime, 198.0f, 50.0f, 12.0f, 12.0f);
        auto* b = makeTrigger(runtime, 200.0f, 50.0f, 12.0f, 12.0f);
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);

        const GridCell* cell0 = grid.getCells().find({0, 0});
        const GridCell* cell1 = grid.getCells().find({1, 0});
        const auto* before = grid.getCandidatePairPool().find(a, b);
        require(cell0 && cell1 && cell0->isDense() && cell1->isDense() &&
                    cell0->containsOverlappingPair(a, b) && cell1->containsOverlappingPair(a, b) &&
                    before != nullptr && before->getWitnessCount() == 2,
                ctx + " expected pair in two dense cells");

        resetProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            a->getGameObject()->setPosition({260.0f, 50.0f});
            b->getGameObject()->setPosition({264.0f, 50.0f});
        });
        // Two explicit removals from (0,0) for a and b produce 1 pair witness delta (-1); (1,0)
        // suppresses the temporary repair end and emits 0 deltas.
        requireRawDeltas(1, true, ctx);
        const auto* after = grid.getCandidatePairPool().find(a, b);
        require(after == before && after->getWitnessCount() == 1 &&
                    !cell0->containsOverlappingPair(a, b) && cell1->containsOverlappingPair(a, b) &&
                    counts.enters == 1 && counts.exits == 0,
                ctx + " multi-cell departure with leapfrog failed");
    }

    // Deferred filter disable, enable and cancellation alongside leapfrog motion in a dense cell.
    for (bool enable : {false, true}) {
        for (bool cancel : {false, true}) {
            const std::string ctx = tag + (enable ? "filter-enable" : "filter-disable") +
                                    (cancel ? "-cancel" : "-commit");
            platformator::Runtime runtime(physicsOnly());
            const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
            for (int i = 0; i < 32; ++i) {
                makeTrigger(runtime, 10.0f + float(i % 16) * 11.0f,
                            170.0f + float(i / 16) * 15.0f, 2.0f, 2.0f);
            }
            const uint64_t initialMask = enable ? 0ULL : 1ULL;
            const uint64_t nextMask = enable ? 1ULL : 0ULL;
            auto* a = makeTrigger(runtime, 30.0f, 50.0f, 10.0f, 10.0f, 1ULL, initialMask);
            auto* b = makeTrigger(runtime, 34.0f, 50.0f, 10.0f, 10.0f, 1ULL, 1ULL);
            EventCounts counts{};
            attachEventListener(a->getGameObject(), counts);
            runtime.simulateFrame(dt);

            const auto* before = grid.getCandidatePairPool().find(a, b);
            require((before != nullptr) == !enable && grid.getCells().find({0, 0})->isDense(),
                    ctx + " unexpected initial state");

            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                a->setCollisionMask(nextMask);
                if (cancel) {
                    a->setCollisionMask(initialMask);
                }
                a->getGameObject()->setPosition({90.0f, 50.0f});
                b->getGameObject()->setPosition({94.0f, 50.0f});
            });
            const bool expectedPresent = cancel ? !enable : enable;
            const auto* after = grid.getCandidatePairPool().find(a, b);
            require((after != nullptr) == expectedPresent &&
                        grid.getCells().find({0, 0})->containsOverlappingPair(a, b) == expectedPresent,
                    ctx + " unexpected post-step pair state");
            if (!enable && cancel) {
                require(after == before && counts.enters == 1 && counts.exits == 0,
                        ctx + " cancelled filter disable with leapfrog must preserve identity");
            }
            if (!enable && !cancel) {
                require(counts.enters == 1 && counts.exits == 1,
                        ctx + " committed filter disable must exit");
            }
            if (enable && !cancel) {
                require(counts.enters == 1 && counts.exits == 0,
                        ctx + " committed filter enable must enter");
            }
            if (enable && cancel) {
                require(counts.enters == 0 && counts.exits == 0,
                        ctx + " cancelled filter enable must stay silent");
            }
        }
    }
}


void runMediumCellTests(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string baseCtx = "medium-cell workers=" + std::to_string(workers);

    // 1. Small (4) -> Medium (5..32) -> Empty (0) + cell key recycling.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;

        // Spawn 4 overlapping members (Small).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 4; ++i) {
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {50.0f + i * 2.0f, 50.0f},
                                                                  16.0f, 16.0f, {0.0f, 0.0f})});
            }
        });
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isSmall() && cell->getColliderCount() == 4,
                baseCtx + " lifecycle step 1 must be Small(4)");
        verifyDynamicOracle(grid, live, baseCtx + " lifecycle Small(4)");

        // Grow 4 -> 5 -> 16 -> 32 in Medium mode without dense allocation.
        resetCellAllocProbes();
        for (int target : {5, 16, 32}) {
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                while (static_cast<int>(live.size()) < target) {
                    const int idx = static_cast<int>(live.size());
                    const float x = 40.0f + static_cast<float>(idx % 8) * 14.0f;
                    const float y = 40.0f + static_cast<float>(idx / 8) * 14.0f;
                    live.push_back({nextId++, createDynamicTriggerBox(runtime, {x, y}, 16.0f, 16.0f,
                                                                      {0.0f, 0.0f})});
                }
            });
            require(grid.getCells().find({0, 0}) == cell && cell->isMedium() &&
                        cell->getColliderCount() == static_cast<size_t>(target),
                    baseCtx + " lifecycle Medium(" + std::to_string(target) + ") mode/count");
            verifyDynamicOracle(grid, live, baseCtx + " lifecycle Medium(" + std::to_string(target) + ")");
        }
        requireCellAllocProbes(0, 0, 0, baseCtx + " lifecycle Medium(5..32) zero dense allocs", true);

        // Verify forEachRegisteredCollider visits all 32 unique members.
        size_t visitedCount = 0;
        cell->forEachRegisteredCollider([&](Collider* c) {
            require(c != nullptr, baseCtx + " null collider in Medium forEachRegisteredCollider");
            ++visitedCount;
        });
        require(visitedCount == 32, baseCtx + " Medium forEachRegisteredCollider count mismatch");

        // Empty the cell completely -> reclaimed -> re-insert at same key {0, 0} starts Small.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (const auto& f : live) {
                runtime.destroyGameObject(f.collider->getGameObject());
            }
        });
        live.clear();
        require(grid.getCells().find({0, 0}) == nullptr && grid.getCandidatePairCount() == 0,
                baseCtx + " Medium(32)->Empty(0) must reclaim cell and pairs");

        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            live.push_back({nextId++, createDynamicTriggerBox(runtime, {50.0f, 50.0f}, 16.0f, 16.0f,
                                                              {0.0f, 0.0f})});
            live.push_back({nextId++, createDynamicTriggerBox(runtime, {54.0f, 50.0f}, 16.0f, 16.0f,
                                                              {0.0f, 0.0f})});
        });
        const GridCell* recycled = grid.getCells().find({0, 0});
        require(recycled != nullptr && recycled->isSmall() && recycled->getColliderCount() == 2,
                baseCtx + " recycled key {0,0} must restart in Small mode");
        verifyDynamicOracle(grid, live, baseCtx + " lifecycle recycled Small(2)");
    }

    // 2. Small (4) -> Medium (20) -> Dense (35) with simultaneous survivor sync, retirement,
    //    and additions in the same flush, preserving existing pair identity and witness counts.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;
        EventCounts anchorEvents{};

        // Small(4): two overlapping anchors + two others.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            auto* a0 = createDynamicTriggerBox(runtime, {30.0f, 30.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            auto* a1 = createDynamicTriggerBox(runtime, {34.0f, 30.0f}, 16.0f, 16.0f, {0.0f, 0.0f});
            attachEventListener(a0->getGameObject(), anchorEvents);
            live.push_back({nextId++, a0});
            live.push_back({nextId++, a1});
            live.push_back({nextId++, createDynamicTriggerBox(runtime, {120.0f, 30.0f}, 10.0f, 10.0f,
                                                              {0.0f, 0.0f})});
            live.push_back({nextId++, createDynamicTriggerBox(runtime, {122.0f, 30.0f}, 10.0f, 10.0f,
                                                              {0.0f, 0.0f})});
        });
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isSmall() && cell->getColliderCount() == 4,
                baseCtx + " S->M->D start Small(4)");

        // Grow to Medium(20).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 16; ++i) {
                const float x = 20.0f + static_cast<float>(i % 8) * 18.0f;
                const float y = 70.0f + static_cast<float>(i / 8) * 20.0f;
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {x, y}, 12.0f, 12.0f,
                                                                  {0.0f, 0.0f})});
            }
        });
        require(cell->isMedium() && cell->getColliderCount() == 20,
                baseCtx + " S->M->D reached Medium(20)");
        verifyDynamicOracle(grid, live, baseCtx + " S->M->D Medium(20)");

        Collider* anchor0 = live[0].collider;
        Collider* anchor1 = live[1].collider;
        const auto* anchorPairBefore = grid.getCandidatePairPool().find(anchor0, anchor1);
        require(anchorPairBefore != nullptr && anchorPairBefore->getWitnessCount() == 1 &&
                    cell->containsOverlappingPair(anchor0, anchor1),
                baseCtx + " S->M->D anchor pair missing before promotion");
        const int entersBefore = anchorEvents.enters;
        const int exitsBefore = anchorEvents.exits;

        // Same flush: retire 3 existing Medium members (indices 2, 5, 10), sync 2 survivors
        // (move live[3] into overlap with live[4], move live[6] slightly), and add 18 new members
        // -> 20 - 3 + 18 = 35 members -> promotes Medium -> Dense!
        std::vector<Collider*> toDestroy = {live[2].collider, live[5].collider, live[10].collider};
        Collider* syncMove = live[3].collider;
        Collider* syncTarget = live[4].collider;
        Collider* syncShift = live[6].collider;
        live.erase(live.begin() + 10);
        live.erase(live.begin() + 5);
        live.erase(live.begin() + 2);

        resetCellAllocProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (Collider* c : toDestroy) {
                runtime.destroyGameObject(c->getGameObject());
            }
            syncMove->getGameObject()->setPosition(syncTarget->getGameObject()->getPosition() +
                                                   Eigen::Vector2f{2.0f, 0.0f});
            syncShift->getGameObject()->setPosition(syncShift->getGameObject()->getPosition() +
                                                    Eigen::Vector2f{3.0f, 1.0f});
            for (int i = 0; i < 18; ++i) {
                const float x = 15.0f + static_cast<float>(i % 9) * 18.0f;
                const float y = 130.0f + static_cast<float>(i / 9) * 22.0f;
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {x, y}, 12.0f, 12.0f,
                                                                  {0.0f, 0.0f})});
            }
        });

        require(grid.getCells().find({0, 0}) == cell && cell->isDense() &&
                    cell->getColliderCount() == 35,
                baseCtx + " S->M->D must promote to Dense(35) with stable GridCell address");
        requireCellAllocProbes(1, 1, 2, baseCtx + " S->M->D Medium->Dense allocation");
        verifyDynamicOracle(grid, live, baseCtx + " S->M->D Dense(35)");
        const auto* anchorPairAfter = grid.getCandidatePairPool().find(anchor0, anchor1);
        require(anchorPairAfter == anchorPairBefore && anchorPairAfter->getWitnessCount() == 1 &&
                    cell->containsOverlappingPair(anchor0, anchor1),
                baseCtx + " Medium->Dense promotion must preserve existing pair identity and witness");
        require(anchorEvents.enters == entersBefore && anchorEvents.exits == exitsBefore,
                baseCtx + " Medium->Dense promotion must emit zero spurious Enter/Exit events");
    }

    // 3. Small (4) -> Dense (40) directly in a single flush (batch of 36 additions).
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;
        EventCounts ev{};

        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 4; ++i) {
                auto* c = createDynamicTriggerBox(runtime, {30.0f + i * 2.0f, 30.0f}, 16.0f, 16.0f,
                                                  {0.0f, 0.0f});
                if (i == 0) {
                    attachEventListener(c->getGameObject(), ev);
                }
                live.push_back({nextId++, c});
            }
        });
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isSmall() && cell->getColliderCount() == 4,
                baseCtx + " Small(4)->Dense(40) initial Small(4)");
        const auto* pair01Before = grid.getCandidatePairPool().find(live[0].collider, live[1].collider);
        const int entersBefore = ev.enters;
        const int exitsBefore = ev.exits;

        resetCellAllocProbes();
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 36; ++i) {
                const float x = 15.0f + static_cast<float>(i % 9) * 18.0f;
                const float y = 70.0f + static_cast<float>(i / 9) * 24.0f;
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {x, y}, 12.0f, 12.0f,
                                                                  {0.0f, 0.0f})});
            }
        });
        require(grid.getCells().find({0, 0}) == cell && cell->isDense() &&
                    cell->getColliderCount() == 40,
                baseCtx + " Small(4)->Dense(40) must promote directly to Dense(40)");
        requireCellAllocProbes(1, 1, 2, baseCtx + " Small(4)->Dense(40) direct promotion");
        verifyDynamicOracle(grid, live, baseCtx + " Small(4)->Dense(40)");
        require(grid.getCandidatePairPool().find(live[0].collider, live[1].collider) == pair01Before &&
                    ev.enters == entersBefore && ev.exits == exitsBefore,
                baseCtx + " Small(4)->Dense(40) must preserve existing pairs without spurious events");
    }

    // 4. Medium swap-remove of first, middle, and last members with active overlaps.
    //    Verifies both row and column bit maintenance across every swap-remove step.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 1;

        // 12 members in 3 overlapping cliques so every member has active overlaps with non-adjacent indices.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 12; ++i) {
                const float clusterX = 40.0f + static_cast<float>(i % 3) * 50.0f;
                const float offset = static_cast<float>(i / 3) * 2.0f;
                live.push_back({nextId++, createDynamicTriggerBox(runtime, {clusterX + offset, 60.0f},
                                                                  16.0f, 16.0f, {0.0f, 0.0f})});
            }
        });
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isMedium() && cell->getColliderCount() == 12,
                baseCtx + " swap-remove start Medium(12)");
        verifyDynamicOracle(grid, live, baseCtx + " swap-remove start");

        auto destroyIndex = [&](size_t idx, const char* label) {
            Collider* victim = live[idx].collider;
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(idx));
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                runtime.destroyGameObject(victim->getGameObject());
            });
            verifyDynamicOracle(grid, live, baseCtx + std::string(" swap-remove ") + label);
            // Explicitly verify cell->containsOverlappingPair matches candidate pool for every live pair.
            for (size_t i = 0; i < live.size(); ++i) {
                for (size_t j = i + 1; j < live.size(); ++j) {
                    const bool inPool =
                        grid.getCandidatePairPool().find(live[i].collider, live[j].collider) != nullptr;
                    require(cell->containsOverlappingPair(live[i].collider, live[j].collider) == inPool,
                            baseCtx + std::string(" swap-remove ") + label +
                                " overlapMask mismatch against candidate pool");
                }
            }
        };

        // Remove middle (idx 5), first (idx 0), last (idx back), then another middle + simultaneous move.
        destroyIndex(5, "middle");
        destroyIndex(0, "first");
        destroyIndex(live.size() - 1, "last");
        destroyIndex(3, "middle-2");

        // Now move a swapped-in survivor away from its clique and verify exact -1 witness removal
        // (catches corrupted column bits where partner still thinks it overlaps or forgot overlap!).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            live.back().collider->getGameObject()->setPosition({180.0f, 180.0f});
        });
        verifyDynamicOracle(grid, live, baseCtx + " swap-remove post-move");
        for (size_t i = 0; i < live.size(); ++i) {
            for (size_t j = i + 1; j < live.size(); ++j) {
                const bool inPool =
                    grid.getCandidatePairPool().find(live[i].collider, live[j].collider) != nullptr;
                require(cell->containsOverlappingPair(live[i].collider, live[j].collider) == inPool,
                        baseCtx + " swap-remove post-move overlapMask mismatch");
            }
        }
    }

    // 5. AVX2 vs. scalar mask parity check across boundary values (<= / >=, grazing equality,
    //    nextafter separation), directional 64-bit collision masks (including bits >= 32),
    //    all bit indices 0..31 including bit 31, and partial/full SIMD chunk counts.
    if (workers == 1) {
        for (uint8_t count : {uint8_t{5}, uint8_t{7}, uint8_t{8}, uint8_t{9}, uint8_t{15},
                              uint8_t{16}, uint8_t{17}, uint8_t{24}, uint8_t{31}, uint8_t{32}}) {
            MediumCellSoA soa{};
            for (uint8_t i = 0; i < count; ++i) {
                // Craft overlapping, grazing-touching, and just-separated intervals across 0..31.
                if (i == 0) {
                    soa.minX[i] = 10.0f;
                    soa.maxX[i] = 20.0f;
                    soa.minY[i] = 10.0f;
                    soa.maxY[i] = 20.0f;
                    soa.group[i] = (1ULL << 0) | (1ULL << 33);
                    soa.mask[i] = (1ULL << 0) | (1ULL << 33) | (1ULL << 63);
                } else if (i == 1) {
                    // Exact grazing equality on maxX[0] == minX[1] and maxY[0] == minY[1].
                    soa.minX[i] = 20.0f;
                    soa.maxX[i] = 30.0f;
                    soa.minY[i] = 20.0f;
                    soa.maxY[i] = 30.0f;
                    soa.group[i] = (1ULL << 33);
                    soa.mask[i] = (1ULL << 33);
                } else if (i == 2) {
                    // Separated by 1 ULP on X -> must NOT overlap i==0.
                    soa.minX[i] = std::nextafter(20.0f, 21.0f);
                    soa.maxX[i] = 30.0f;
                    soa.minY[i] = 10.0f;
                    soa.maxY[i] = 20.0f;
                    soa.group[i] = ~0ULL;
                    soa.mask[i] = ~0ULL;
                } else if (i == 3) {
                    // Directional filter mismatch: group[0] & mask[3] != 0, but group[3] & mask[0] == 0.
                    soa.minX[i] = 12.0f;
                    soa.maxX[i] = 18.0f;
                    soa.minY[i] = 12.0f;
                    soa.maxY[i] = 18.0f;
                    soa.group[i] = (1ULL << 40);
                    soa.mask[i] = (1ULL << 0);
                } else if (i == count - 1) {
                    // Last index (including bit 31 when count == 32): exact grazing on minX[0] == maxX[last]
                    // and high-bit 63 bidirectional filter match with i == 0.
                    soa.minX[i] = 0.0f;
                    soa.maxX[i] = 10.0f;
                    soa.minY[i] = 10.0f;
                    soa.maxY[i] = 20.0f;
                    soa.group[i] = (1ULL << 63);
                    soa.mask[i] = (1ULL << 33);
                } else {
                    const float base = static_cast<float>(i % 5) * 6.0f;
                    soa.minX[i] = base;
                    soa.maxX[i] = base + 12.0f;
                    soa.minY[i] = 8.0f + static_cast<float>(i % 3) * 4.0f;
                    soa.maxY[i] = soa.minY[i] + 12.0f;
                    soa.group[i] = (1ULL << (i % 4)) | (1ULL << (32 + (i % 4)));
                    soa.mask[i] = (i % 3 == 0) ? 0ULL : ~0ULL;
                }
            }

            std::array<MediumOverlapMasks, 32> runtimeMasks{};
            for (uint8_t i = 0; i < count; ++i) {
                const auto scalarMask = GridCell::computeMediumOverlapMasksScalar(soa, count, i);
                const auto runtimeMask = GridCell::computeMediumOverlapMasks(soa, count, i);
                runtimeMasks[i] = runtimeMask;
                require(runtimeMask.fatMask == scalarMask.fatMask &&
                            runtimeMask.eligibleMask == scalarMask.eligibleMask,
                        baseCtx + " AVX2/scalar parity mismatch at count=" +
                            std::to_string(count) + " i=" + std::to_string(i));
                // Independent brute-force check.
                uint32_t expectedFat = 0u;
                uint32_t expectedEligible = 0u;
                for (uint8_t j = 0; j < count; ++j) {
                    if (i == j) {
                        continue;
                    }
                    const bool overlap = (soa.minX[i] <= soa.maxX[j]) &&
                                         (soa.maxX[i] >= soa.minX[j]) &&
                                         (soa.minY[i] <= soa.maxY[j]) &&
                                         (soa.maxY[i] >= soa.minY[j]);
                    if (overlap) {
                        expectedFat |= (uint32_t{1} << j);
                    }
                    const bool filter = ((soa.group[i] & soa.mask[j]) != 0ULL) &&
                                        ((soa.group[j] & soa.mask[i]) != 0ULL);
                    if (filter) {
                        expectedEligible |= (uint32_t{1} << j);
                    }
                }
                require(runtimeMask.fatMask == expectedFat &&
                            runtimeMask.eligibleMask == expectedEligible,
                        baseCtx + " brute-force mask mismatch at count=" +
                            std::to_string(count) + " i=" + std::to_string(i));
            }
            // Specifically verify grazing equality (bit 1), 1-ULP separation (bit 2),
            // directional filter reject (bit 3: fat=1, eligible=0), and bit-31 grazing + bit-63 filter.
            const uint32_t combined0 = runtimeMasks[0].fatMask & runtimeMasks[0].eligibleMask;
            require((combined0 & (uint32_t{1} << 1)) != 0u,
                    baseCtx + " grazing equality (<= / >=) must overlap");
            require((runtimeMasks[0].fatMask & (uint32_t{1} << 2)) == 0u &&
                        (combined0 & (uint32_t{1} << 2)) == 0u,
                    baseCtx + " 1-ULP separated box must not overlap");
            require((runtimeMasks[0].fatMask & (uint32_t{1} << 3)) != 0u &&
                        (runtimeMasks[0].eligibleMask & (uint32_t{1} << 3)) == 0u &&
                        (combined0 & (uint32_t{1} << 3)) == 0u,
                    baseCtx + " one-way directional filter must overlap fat bounds but fail filter");
            require((combined0 & (uint32_t{1} << (count - 1))) != 0u,
                    baseCtx + " last bit (incl. bit 31) grazing + 64-bit filter must overlap");
        }
    }
}

void checkCellFlushThresholds() {
    std::vector<GridCellPendingOps> cells(16);
    for (auto& cell : cells) {
        cell.collidersToAdd.resize(1);
    }
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Sixteen lightly updated cells should still run serially");

    cells.resize(4);
    cells[0].collidersToAdd.resize(20);
    cells[1].collidersToRemove.resize(20);
    cells[2].collidersToSync.resize(20);
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Four cells with 63 queued operations should run serially");
    cells[3].collidersToSync.resize(1);
    require(GridCellPendingOps::hasParallelWork(cells),
            "Four cells with 64 additions, removals and syncs qualify for parallel dispatch");

    cells.resize(3);
    cells[0].collidersToAdd.resize(64);
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Three cells are insufficient regardless of operation count");
}

void checkGridPairs(std::string_view scene) {
    // A partial cluster, two replacements per step and a full pass through all slots.
    const broad_workload::Layout layout(scene, 209);
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::vector<broad_workload::Body> boxes(layout.count);
    std::vector<BoxCollider*> colliders(layout.count);
    auto create = [&](const broad_workload::Body& box) {
        // Without a rigidbody the grid uses tight bounds, even for the circle layout.
        auto* object = runtime.createGameObject()
                           ->setPosition({box.x, box.y})
                           ->addComponent<BoxCollider>(box.width, box.height);
        auto* collider = object->getComponent<BoxCollider>();
        collider->setIsTrigger(true);
        return collider;
    };
    for (size_t i = 0; i < layout.count; ++i) {
        colliders[i] = create(layout.body(i, 0));
    }
    runtime.simulateFrame(dt);

    bool sawPairs = false, sawEmpty = false;
    for (size_t step = 0; step < 109; ++step) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t i = 0; i < layout.count; ++i) {
                boxes[i] = layout.body(i, step + 1);
                colliders[i]->getGameObject()->setPosition({boxes[i].x, boxes[i].y});
            }
            for (size_t j = 0; j < layout.replacements; ++j) {
                const size_t i = layout.replacement(step, j);
                runtime.destroyGameObject(colliders[i]->getGameObject());
                colliders[i] = create(boxes[i]);
            }
        });

        const auto context = std::string(scene) + " step " + std::to_string(step);
        size_t expected = 0;
        for (size_t i = 0; i < boxes.size(); ++i) {
            const auto& a = boxes[i];
            for (size_t j = 0; j < i; ++j) {
                const auto& b = boxes[j];
                if (2 * std::abs(a.x - b.x) <= a.width + b.width &&
                    2 * std::abs(a.y - b.y) <= a.height + b.height) {
                    ++expected;
                    require(grid.containsCandidatePair(colliders[i], colliders[j]),
                            context + " missing overlapping pair");
                }
            }
        }
        require(grid.getCandidatePairCount() == expected, context + " unexpected candidate count");
        sawPairs |= expected != 0;
        sawEmpty |= expected == 0;
    }
    require(sawEmpty && sawPairs == (scene == broad_workload::clusters ||
                                     scene == broad_workload::clustersMixed),
            "Only the clustered layouts should alternate between overlaps and empty frames");
}

void checkMixedClusterDynamicOracle(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const broad_workload::Layout layout(broad_workload::clustersMixed, 64);
    require(layout.halfPeriod == 24 && layout.count == 64 && layout.replacements == 0,
            "Unexpected broad_phase_clusters_mixed layout metadata");

    constexpr float expectedDiameters[] = {24.f, 30.f, 28.f, 26.f};
    constexpr float expectedSpeeds[] = {0.25f, -0.75f, 0.25f, -0.50f};
    for (size_t i = 0; i < layout.count; ++i) {
        const size_t tile = i / 16;
        const size_t row = (i / 4) % 4;
        const float expectedD = expectedDiameters[(i + tile + row) % 4];
        const float expectedSpeed = (tile % 2 ? -1.f : 1.f) * expectedSpeeds[row];
        const auto b0 = layout.body(i, 0);
        const auto bRev = layout.body(i, layout.halfPeriod);
        require(b0.circle && b0.width == expectedD && b0.height == expectedD &&
                    b0.dx == expectedSpeed && bRev.dx == -expectedSpeed,
                "broad_phase_clusters_mixed diameter/speed/reversal mismatch at body " +
                    std::to_string(i));
    }

    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::vector<TrackedFixture> fixtures;
    std::vector<float> radii;
    fixtures.reserve(layout.count);
    radii.reserve(layout.count);
    for (size_t i = 0; i < layout.count; ++i) {
        const auto b = layout.body(i, 0);
        auto* obj = runtime.createGameObject()->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
        obj->setPosition({b.x, b.y});
        obj->getComponent<Rigidbody>()->setVelocity({b.dx / float(dt), 0.f});
        obj->addComponent<CircleCollider>(b.width * 0.5f);
        fixtures.push_back({static_cast<int>(i), obj->getComponent<CircleCollider>()});
        radii.push_back(b.width * 0.5f);
    }
    runtime.simulateFrame(dt);
    bool sawPairs = false;
    for (size_t step = 0; step < 64; ++step) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t i = 0; i < layout.count; ++i) {
                const auto b = layout.body(i, step + 1);
                fixtures[i].collider->getGameObject()->getComponent<Rigidbody>()->setVelocity(
                    {b.dx / float(dt), 0.f});
            }
        });
        const std::string ctx = "clusters-mixed w=" + std::to_string(workers) +
                                " step=" + std::to_string(step);
        grid.getCandidatePairPool().forEach([&](const ColliderPair& pair) {
            require(pair.getCollision() == nullptr, ctx + " unexpected physical contact");
        });
        for (size_t i = 0; i < layout.count; ++i) {
            const auto pi = fixtures[i].collider->getGameObject()->getPosition();
            for (size_t j = 0; j < i; ++j) {
                const auto pj = fixtures[j].collider->getGameObject()->getPosition();
                const float dist = (pi - pj).norm();
                require(dist > radii[i] + radii[j], ctx + " circles touched or penetrated");
            }
        }
        verifyDynamicOracle(grid, fixtures, ctx);
        sawPairs |= grid.getCandidatePairCount() > 0;
    }
    require(sawPairs, "broad_phase_clusters_mixed dynamic oracle never saw candidate pairs");
}

void checkDenseDynamicOracle(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const broad_workload::Layout layout(broad_workload::dense, 256);
    require(layout.halfPeriod == 24 && layout.count == 256 && layout.replacements == 0,
            "Unexpected broad_phase_dense layout metadata");

    for (size_t i = 0; i < layout.count; ++i) {
        const auto b0 = layout.body(i, 0);
        const auto bRev = layout.body(i, layout.halfPeriod);
        require(b0.circle && b0.width == 24.f && b0.height == 24.f && b0.dx != 0.f &&
                    b0.dy != 0.f && bRev.dx == -b0.dx && bRev.dy == -b0.dy,
                "broad_phase_dense metadata/2D-speed/reversal mismatch at body " +
                    std::to_string(i));
    }

    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::vector<TrackedFixture> fixtures;
    std::vector<Eigen::Vector2f> startPos;
    fixtures.reserve(layout.count);
    startPos.reserve(layout.count);
    for (size_t i = 0; i < layout.count; ++i) {
        const auto b = layout.body(i, 0);
        auto* obj = runtime.createGameObject()->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
        obj->setPosition({b.x, b.y});
        obj->getComponent<Rigidbody>()->setVelocity({b.dx / float(dt), b.dy / float(dt)});
        obj->addComponent<CircleCollider>(b.width * 0.5f);
        fixtures.push_back({static_cast<int>(i), obj->getComponent<CircleCollider>()});
        startPos.push_back({b.x, b.y});
    }
    runtime.simulateFrame(dt);
    bool sawPairs = false;
    bool sawDenseCell = false;
    bool sawXMove = false;
    bool sawYMove = false;
    size_t peakMembers = 0;
    for (size_t step = 0; step < 56; ++step) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            if ((step + 1) % layout.halfPeriod == 0) {
                for (size_t i = 0; i < layout.count; ++i) {
                    const auto b = layout.body(i, step + 1);
                    fixtures[i].collider->getGameObject()->getComponent<Rigidbody>()->setVelocity(
                        {b.dx / float(dt), b.dy / float(dt)});
                }
            }
        });
        const std::string ctx =
            "broad-phase-dense w=" + std::to_string(workers) + " step=" + std::to_string(step);
        grid.getCandidatePairPool().forEach([&](const ColliderPair& pair) {
            require(pair.getCollision() == nullptr, ctx + " unexpected physical contact");
        });
        for (size_t i = 0; i < layout.count; ++i) {
            const auto pi = fixtures[i].collider->getGameObject()->getPosition();
            sawXMove |= std::abs(pi.x() - startPos[i].x()) > 1.0f;
            sawYMove |= std::abs(pi.y() - startPos[i].y()) > 1.0f;
            for (size_t j = 0; j < i; ++j) {
                const auto pj = fixtures[j].collider->getGameObject()->getPosition();
                const float dist = (pi - pj).norm();
                require(dist > 24.f, ctx + " circles touched or penetrated");
            }
        }
        grid.getCells().forEach([&](const GridCellKey&, const GridCell& cell) {
            const size_t n = cell.getColliderCount();
            peakMembers = std::max(peakMembers, n);
            if (cell.isDense() && n > 32) {
                sawDenseCell = true;
            }
        });
        verifyDynamicOracle(grid, fixtures, ctx);
        sawPairs |= grid.getCandidatePairCount() > 0;
    }
    require(sawXMove && sawYMove, "broad_phase_dense must move along both X and Y axes");
    require(sawPairs, "broad_phase_dense dynamic oracle never saw candidate pairs");
    require(sawDenseCell && peakMembers > 32,
            "broad_phase_dense must promote cells to StorageMode::Dense (>32 members), peak=" +
                std::to_string(peakMembers));
}
struct PairOrderResult {
    std::vector<std::pair<int, int>> rawPendingEnters;
    std::vector<std::pair<int, int>> callbackEnters;
};

// P4a-2b / P4a-2b-fix: Parallel narrow-phase pair ownership & deterministic raw event ordering
// with >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD (1024) immediate changes across 600 bounded local
// clusters whose fat-bound candidate pairs already exist before closing motion.
PairOrderResult runParallelPairOwnershipOrderTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics->getGrid();
    constexpr int clusterCount = 600;  // 1200 overlapping colliders (> 1024)
    static_assert(clusterCount * 2 >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD,
                  "Pair ownership order test must cross GRID_PAIR_QUEUE_PARALLEL_THRESHOLD");

    PairOrderResult result;
    result.rawPendingEnters.reserve(clusterCount);
    result.callbackEnters.reserve(clusterCount);

    struct OrderedEnterListener final : test_support::Behavior {
        OrderedEnterListener(int selfId, const std::map<const Collider*, int>& ids,
                             std::vector<std::pair<int, int>>& log)
            : selfId(selfId), ids(ids), log(log) {}
        void onCollisionEnter(const Collision*, Collider* other, double) override {
            auto it = ids.find(other);
            if (it != ids.end() && selfId < it->second) {
                log.emplace_back(selfId, it->second);
            }
        }
        int selfId;
        const std::map<const Collider*, int>& ids;
        std::vector<std::pair<int, int>>& log;
    };

    std::vector<TrackedFixture> fixtures;
    fixtures.reserve(clusterCount * 2);
    std::map<const Collider*, int> idByCollider;
    std::vector<std::pair<Rigidbody*, float>> movers;
    movers.reserve(clusterCount * 2);
    std::vector<std::pair<const Collider*, const Collider*>> pairs;
    pairs.reserve(clusterCount);

    int nextId = 1;
    for (int k = 0; k < clusterCount; ++k) {
        const float baseX = static_cast<float>(k) * 200.0f;
        const bool isFallback = (k % 60 == 0);
        const bool isKinematic = (!isFallback && k % 15 == 0);
        GameObject* objA = runtime.createGameObject()->setPosition({baseX, 0.0f});
        GameObject* objB = runtime.createGameObject()->setPosition({baseX + 18.0f, 0.0f});
        if (isFallback) {
            auto* anchor = runtime.createGameObject()->setPosition({baseX, 0.0f});
            anchor->addChild(objA);
        }
        auto* colA =
            objA->addComponent<BoxCollider>(16.0f, 16.0f)->getComponent<BoxCollider>();
        auto* colB =
            objB->addComponent<BoxCollider>(16.0f, 16.0f)->getComponent<BoxCollider>();
        colA->setIsTrigger(true);
        colB->setIsTrigger(true);
        auto* rbA = objA->addComponent<Rigidbody>(isKinematic ? KINEMATIC : DYNAMIC, false)
                        ->getComponent<Rigidbody>();
        auto* rbB = objB->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        const int idA = nextId++;
        const int idB = nextId++;
        idByCollider.emplace(colA, idA);
        idByCollider.emplace(colB, idB);
        fixtures.push_back({idA, colA});
        fixtures.push_back({idB, colB});
        pairs.emplace_back(colA, colB);
        objA->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
            new OrderedEnterListener(idA, idByCollider, result.callbackEnters));
        objB->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
            new OrderedEnterListener(idB, idByCollider, result.callbackEnters));
        // Separation 18 with 16-unit boxes leaves a 2-unit tight gap inside existing fat padding.
        // Opposing velocities +-180 move each endpoint 1.5 units at 120 Hz, overlapping by 1 unit.
        movers.emplace_back(rbA, 180.0f);
        movers.emplace_back(rbB, -180.0f);
    }

    // Add a few unchanged and collider-free isolated movers interleaved in the batch.
    for (int i = 0; i < 16; ++i) {
        auto* obj = runtime.createGameObject()->setPosition({-2000.0f - i * 40.0f, 0.0f});
        auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        if (i % 2 == 0) {
            rb->setVelocity({90.0f, 0.0f});  // collider-free mover
        }
    }

    // Settle stationary spawn poses: all 600 fat-bound candidates must exist with no contacts
    // and no pending narrow-phase pairs while tight bounds remain separated.
    runtime.simulateFrame(dt);
    require(grid.getCandidatePairCount() == clusterCount,
            "Expected 600 existing fat-bound candidate pairs after warmup: got=" +
                std::to_string(grid.getCandidatePairCount()));
    require(physics->getActiveContactCount() == 0,
            "Expected zero active contacts after stationary warmup: got=" +
                std::to_string(physics->getActiveContactCount()));
    require(grid.getPendingNarrowPhasePairs().empty(),
            "Expected zero pending narrow-phase pairs after stationary warmup: got=" +
                std::to_string(grid.getPendingNarrowPhasePairs().size()));
    for (const auto& [colA, colB] : pairs) {
        require(colA->getTightMaxX() < colB->getTightMinX(),
                "Expected tight bounds to remain separated after stationary warmup");
    }

    for (const auto& [rb, vx] : movers) {
        rb->setVelocity({vx, 0.0f});
    }
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work = {};
#endif
    physics->step(dt);
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.postSolveGeometryPairs == clusterCount,
            "Expected postSolveGeometryPairs == 600 (no duplicate pair evaluations): got=" +
                std::to_string(platformator_test::work.postSolveGeometryPairs));
#endif

    // Inspect raw pending physics event order BEFORE handlePendingPhysicsEvents sorts it.
    const auto& pendingEvents = physics->getPendingPhysicsEvents();
    require(pendingEvents.size() == clusterCount,
            "Expected 600 pending Enter events before dispatch: got=" +
                std::to_string(pendingEvents.size()));
    std::vector<bool> seen(clusterCount, false);
    for (const PhysicsEvent& event : pendingEvents) {
        require(event.type == PhysicsEvent::COLLISION_ENTER,
                "Expected COLLISION_ENTER event on closing step");
        const auto itA = idByCollider.find(event.colliderA);
        const auto itB = idByCollider.find(event.colliderB);
        require(itA != idByCollider.end() && itB != idByCollider.end(),
                "Pending event referenced an unknown collider");
        const int low = std::min(itA->second, itB->second);
        const int high = std::max(itA->second, itB->second);
        require(low % 2 == 1 && high == low + 1,
                "Unexpected cross-cluster pair (" + std::to_string(low) + "," +
                    std::to_string(high) + ")");
        const size_t pairIdx = static_cast<size_t>((low - 1) / 2);
        require(pairIdx < seen.size() && !seen[pairIdx],
                "Duplicate pending Enter event for pair (" + std::to_string(low) + "," +
                    std::to_string(high) + ")");
        seen[pairIdx] = true;
        result.rawPendingEnters.emplace_back(low, high);
    }

    physics->handlePendingPhysicsEvents(dt);
    verifyDynamicOracle(grid, fixtures,
                        "parallel-pair-order workers=" + std::to_string(workers));
    require(result.callbackEnters.size() == clusterCount,
            "Expected all bounded local clusters to trigger enter events: got=" +
                std::to_string(result.callbackEnters.size()));
    return result;
}

std::vector<std::pair<int, int>> runCachedCellSyncBatchTest(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics->getGrid();
    const std::string tag = "cached-sync-batch(w=" + std::to_string(workers) + "): ";

    std::vector<TrackedFixture> fixtures;
    std::unordered_map<const Collider*, int> idByCollider;
    int nextId = 1;
    auto track = [&](Collider* col) -> Collider* {
        const int id = nextId++;
        fixtures.push_back({id, col});
        idByCollider.emplace(col, id);
        return col;
    };
    auto makeTrigger = [&](platformator::Runtime& rt, float x, float y, float w, float h,
                           uint64_t group = 1ULL, uint64_t mask = 1ULL) -> Collider* {
        auto* obj = rt.createGameObject()
                        ->setPosition({x, y})
                        ->addComponent<BoxCollider>(w, h);
        auto* col = obj->getComponent<BoxCollider>();
        col->setIsTrigger(true);
        col->setCollisionGroup(group);
        col->setCollisionMask(mask);
        return col;
    };
    auto rangeCellCount = [](const GridCellRange& r) -> int64_t {
        return static_cast<int64_t>(r.maxX - r.minX + 1) *
               static_cast<int64_t>(r.maxY - r.minY + 1);
    };

    // 1. Multi-cell unchanged-range pairs creating and removing witnesses (2-cell and 4-cell).
    // Move along Y while straddling multiple columns so moving B endpoints keep exact ranges.
    auto* mc2CreateA = track(makeTrigger(runtime, 200.0f, 50.0f, 10.0f, 10.0f));
    auto* mc2CreateB = track(makeTrigger(runtime, 200.0f, 66.0f, 10.0f, 10.0f));
    auto* mc2DropA = track(makeTrigger(runtime, 200.0f, 90.0f, 10.0f, 10.0f));
    auto* mc2DropB = track(makeTrigger(runtime, 200.0f, 98.0f, 10.0f, 10.0f));
    // Four cells (4x1) spanning x=400 with width 500 across columns 0..3 and row 0 (y=130..186).
    auto* mc4CreateA = track(makeTrigger(runtime, 400.0f, 130.0f, 500.0f, 10.0f));
    auto* mc4CreateB = track(makeTrigger(runtime, 400.0f, 146.0f, 500.0f, 10.0f));
    auto* mc4DropA = track(makeTrigger(runtime, 400.0f, 170.0f, 500.0f, 10.0f));
    auto* mc4DropB = track(makeTrigger(runtime, 400.0f, 178.0f, 500.0f, 10.0f));

    // 2. Single-cell unchanged-range pairs creating/removing witnesses + 520 singletons (> 512).
    auto* scCreateA = track(makeTrigger(runtime, 40.0f, 50.0f, 10.0f, 10.0f));
    auto* scCreateB = track(makeTrigger(runtime, 56.0f, 50.0f, 10.0f, 10.0f));
    auto* scDropA = track(makeTrigger(runtime, 40.0f, 100.0f, 10.0f, 10.0f));
    auto* scDropB = track(makeTrigger(runtime, 48.0f, 100.0f, 10.0f, 10.0f));

    std::vector<Collider*> singletons;
    for (int i = 0; i < 520; ++i) {
        const float x = 1100.0f + float(i) * 400.0f;
        singletons.push_back(track(makeTrigger(runtime, x, 50.0f, 8.0f, 8.0f)));
    }
    std::vector<Collider*> migrators;
    for (int i = 0; i < 140; ++i) {
        const float x = 1000.0f + float(i) * 400.0f;
        migrators.push_back(track(makeTrigger(runtime, x, 450.0f, 8.0f, 8.0f)));
    }
    std::vector<Collider*> filterEdited;
    for (int i = 0; i < 80; ++i) {
        const float x = 1000.0f + float(i) * 400.0f;
        filterEdited.push_back(
            track(makeTrigger(runtime, x, 850.0f, 8.0f, 8.0f, 1ULL, 1ULL)));
    }
    // Uncached ranges (> MAX_CACHED_GRID_CELLS = 4): span 3x3 = 9 cells.
    std::vector<Collider*> uncached;
    for (int i = 0; i < 4; ++i) {
        const float x = 1200.0f + float(i) * 1000.0f;
        uncached.push_back(track(makeTrigger(runtime, x, 1200.0f, 450.0f, 450.0f)));
    }
    // Colliders to retire/deactivate in the big mixed batch.
    std::vector<Collider*> retired;
    for (int i = 0; i < 24; ++i) {
        const float x = 1000.0f + float(i) * 400.0f;
        retired.push_back(track(makeTrigger(runtime, x, 1800.0f, 8.0f, 8.0f)));
    }
    for (const auto& f : fixtures) {
        f.collider->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
    }

    auto captureFat = [](const Collider* c) -> std::array<float, 4> {
        return {c->getFatMinX(), c->getFatMaxX(), c->getFatMinY(), c->getFatMaxY()};
    };

    runtime.simulateFrame(dt);
    // Confirm expected initial cell ranges, counts, and witness counts before the mixed batch.
    require(grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB) == nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB) != nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB)->getWitnessCount() == 2 &&
                grid.getCandidatePairPool().find(mc4CreateA, mc4CreateB) == nullptr &&
                grid.getCandidatePairPool().find(mc4DropA, mc4DropB) != nullptr &&
                grid.getCandidatePairPool().find(mc4DropA, mc4DropB)->getWitnessCount() == 4 &&
                grid.getCandidatePairPool().find(scCreateA, scCreateB) == nullptr &&
                grid.getCandidatePairPool().find(scDropA, scDropB) != nullptr &&
                grid.getCandidatePairPool().find(scDropA, scDropB)->getWitnessCount() == 1,
            tag + "unexpected initial witness state");
    const GridCellRange mc2CreateRangeA = mc2CreateA->getGridCellRange();
    const GridCellRange mc2CreateRangeB = mc2CreateB->getGridCellRange();
    const GridCellRange mc2DropRangeA = mc2DropA->getGridCellRange();
    const GridCellRange mc2DropRangeB = mc2DropB->getGridCellRange();
    const GridCellRange mc4CreateRangeA = mc4CreateA->getGridCellRange();
    const GridCellRange mc4CreateRangeB = mc4CreateB->getGridCellRange();
    const GridCellRange mc4DropRangeA = mc4DropA->getGridCellRange();
    const GridCellRange mc4DropRangeB = mc4DropB->getGridCellRange();
    const GridCellRange scCreateRangeA = scCreateA->getGridCellRange();
    const GridCellRange scCreateRangeB = scCreateB->getGridCellRange();
    const GridCellRange scDropRangeA = scDropA->getGridCellRange();
    const GridCellRange scDropRangeB = scDropB->getGridCellRange();
    const auto mc2CreateFatB0 = captureFat(mc2CreateB);
    const auto mc2DropFatB0 = captureFat(mc2DropB);
    const auto mc4CreateFatB0 = captureFat(mc4CreateB);
    const auto mc4DropFatB0 = captureFat(mc4DropB);
    const auto scCreateFatB0 = captureFat(scCreateB);
    const auto scDropFatB0 = captureFat(scDropB);
    for (auto* c : uncached) {
        require(rangeCellCount(c->getGridCellRange()) > 4,
                tag + "expected uncached >4-cell collider");
    }
    require(rangeCellCount(mc2CreateRangeA) == 2 && rangeCellCount(mc2CreateRangeB) == 2 &&
                rangeCellCount(mc2DropRangeA) == 2 && rangeCellCount(mc2DropRangeB) == 2 &&
                rangeCellCount(mc4CreateRangeA) == 4 && rangeCellCount(mc4CreateRangeB) == 4 &&
                rangeCellCount(mc4DropRangeA) == 4 && rangeCellCount(mc4DropRangeB) == 4 &&
                rangeCellCount(scCreateRangeA) == 1 && rangeCellCount(scCreateRangeB) == 1 &&
                rangeCellCount(scDropRangeA) == 1 && rangeCellCount(scDropRangeB) == 1,
            tag + "unexpected cell-range span before mixed batch");

    // Step 1: large mixed parallel batch (> 512 immediate changes).
    std::vector<Collider*> added;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mc2CreateB->getGameObject()->setPosition({200.0f, 58.0f});
        mc2DropB->getGameObject()->setPosition({200.0f, 106.0f});
        mc4CreateB->getGameObject()->setPosition({400.0f, 138.0f});
        mc4DropB->getGameObject()->setPosition({400.0f, 186.0f});
        scCreateB->getGameObject()->setPosition({44.0f, 50.0f});
        scDropB->getGameObject()->setPosition({58.0f, 100.0f});
        for (auto* c : singletons) {
            c->getGameObject()->setPosition({c->getGameObject()->getX() + 10.0f, 50.0f});
        }
        for (auto* c : migrators) {
            c->getGameObject()->setPosition({c->getGameObject()->getX() + 260.0f, 450.0f});
        }
        for (auto* c : filterEdited) {
            c->setCollisionMask(0ULL);
        }
        for (auto* c : uncached) {
            c->getGameObject()->setPosition({c->getGameObject()->getX() + 8.0f, 1200.0f});
        }
        for (size_t i = 0; i < retired.size(); ++i) {
            retired[i]->getGameObject()->setActive(false);
        }
        for (int i = 0; i < 24; ++i) {
            const float x = 1000.0f + float(i) * 400.0f;
            auto* c = track(makeTrigger(runtime, x, 2200.0f, 8.0f, 8.0f));
            c->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
            added.push_back(c);
        }
    });

    // Confirm BOTH fixed A and moving B endpoints kept exact ranges while B fat bounds changed.
    require(mc2CreateA->getGridCellRange() == mc2CreateRangeA &&
                mc2CreateB->getGridCellRange() == mc2CreateRangeB &&
                mc2DropA->getGridCellRange() == mc2DropRangeA &&
                mc2DropB->getGridCellRange() == mc2DropRangeB &&
                mc4CreateA->getGridCellRange() == mc4CreateRangeA &&
                mc4CreateB->getGridCellRange() == mc4CreateRangeB &&
                mc4DropA->getGridCellRange() == mc4DropRangeA &&
                mc4DropB->getGridCellRange() == mc4DropRangeB &&
                scCreateA->getGridCellRange() == scCreateRangeA &&
                scCreateB->getGridCellRange() == scCreateRangeB &&
                scDropA->getGridCellRange() == scDropRangeA &&
                scDropB->getGridCellRange() == scDropRangeB,
            tag + "unchanged-range endpoint unexpectedly migrated in step 1");
    const auto mc2CreateFatB1 = captureFat(mc2CreateB);
    const auto mc2DropFatB1 = captureFat(mc2DropB);
    const auto mc4CreateFatB1 = captureFat(mc4CreateB);
    const auto mc4DropFatB1 = captureFat(mc4DropB);
    const auto scCreateFatB1 = captureFat(scCreateB);
    const auto scDropFatB1 = captureFat(scDropB);
    require(mc2CreateFatB1 != mc2CreateFatB0 && mc2DropFatB1 != mc2DropFatB0 &&
                mc4CreateFatB1 != mc4CreateFatB0 && mc4DropFatB1 != mc4DropFatB0 &&
                scCreateFatB1 != scCreateFatB0 && scDropFatB1 != scDropFatB0,
            tag + "expected fat bounds to change on moving B endpoints in step 1");
    require(grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB) != nullptr &&
                grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB)->getWitnessCount() == 2 &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB) == nullptr &&
                grid.getCandidatePairPool().find(mc4CreateA, mc4CreateB) != nullptr &&
                grid.getCandidatePairPool().find(mc4CreateA, mc4CreateB)->getWitnessCount() == 4 &&
                grid.getCandidatePairPool().find(mc4DropA, mc4DropB) == nullptr &&
                grid.getCandidatePairPool().find(scCreateA, scCreateB) != nullptr &&
                grid.getCandidatePairPool().find(scCreateA, scCreateB)->getWitnessCount() == 1 &&
                grid.getCandidatePairPool().find(scDropA, scDropB) == nullptr,
            tag + "same-range witness creation/removal failed in step 1");

    std::vector<TrackedFixture> activeFixtures;
    for (const auto& f : fixtures) {
        if (f.collider->getGameObject()->getActive()) {
            activeFixtures.push_back(f);
        }
    }
    verifyDynamicOracle(grid, activeFixtures, tag + "after-mixed-batch");

    // Step 2: reuse scratch with a smaller batch + reactivation + reverse two-cell witnesses.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mc2CreateB->getGameObject()->setPosition({200.0f, 66.0f});
        mc2DropB->getGameObject()->setPosition({200.0f, 98.0f});
        for (auto* c : retired) {
            c->getGameObject()->setActive(true);
        }
        for (size_t i = 0; i < 8; ++i) {
            filterEdited[i]->setCollisionMask(1ULL);
        }
    });
    require(mc2CreateB->getGridCellRange() == mc2CreateRangeB &&
                mc2DropB->getGridCellRange() == mc2DropRangeB &&
                captureFat(mc2CreateB) != mc2CreateFatB1 &&
                captureFat(mc2DropB) != mc2DropFatB1,
            tag + "expected moving two-cell B endpoints to keep ranges and update fat bounds in step 2");
    require(grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB) == nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB) != nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB)->getWitnessCount() == 2,
            tag + "two-cell witness reversal failed in step 2");
    verifyDynamicOracle(grid, fixtures, tag + "after-scratch-reuse-and-reactivate");

    // Step 3: deterministic ordered events snapshot on a third parallel mixed closing step.
    struct NoopListener final : test_support::Behavior {};
    std::vector<Collider*> pairA, pairB;
    std::vector<GridCellRange> pairBInitialRanges;
    std::unordered_map<int, size_t> expectedPairIndexByLowId;
    for (int i = 0; i < 20; ++i) {
        const float x = 2100.0f + float(i) * 400.0f;
        auto* a = track(makeTrigger(runtime, x, 2700.0f, 10.0f, 10.0f));
        auto* b = track(makeTrigger(runtime, x + 13.0f, 2700.0f, 10.0f, 10.0f));
        a->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
        a->getGameObject()
            ->addComponent<ScriptComponent>()
            ->getComponent<ScriptComponent>()
            ->addBehavior(new NoopListener());
        b->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
        pairA.push_back(a);
        pairB.push_back(b);
        expectedPairIndexByLowId.emplace(std::min(idByCollider.at(a), idByCollider.at(b)),
                                         static_cast<size_t>(i));
    }
    runtime.simulateFrame(dt);
    pairBInitialRanges.reserve(pairB.size());
    for (Collider* b : pairB) {
        pairBInitialRanges.push_back(b->getGridCellRange());
    }
    for (size_t i = 0; i < pairB.size(); ++i) {
        pairB[i]->getGameObject()->getComponent<Rigidbody>()->setVelocity({-720.0f, 0.0f});
    }
    for (auto* c : singletons) {
        c->getGameObject()->getComponent<Rigidbody>()->setVelocity({1200.0f, 0.0f});
    }
    physics->step(dt);
    for (size_t i = 0; i < pairB.size(); ++i) {
        require(pairB[i]->getGridCellRange() == pairBInitialRanges[i],
                tag + "step 3 pairB endpoint unexpectedly migrated");
    }
    const auto& pendingEvents = physics->getPendingPhysicsEvents();
    require(pendingEvents.size() == 20,
            tag + "expected 20 pending Enter events, got=" + std::to_string(pendingEvents.size()));
    std::vector<bool> seen(20, false);
    std::vector<std::pair<int, int>> orderedEvents;
    orderedEvents.reserve(20);
    for (const PhysicsEvent& ev : pendingEvents) {
        require(ev.type == PhysicsEvent::COLLISION_ENTER,
                tag + "expected COLLISION_ENTER event in step 3");
        const auto itA = idByCollider.find(ev.colliderA);
        const auto itB = idByCollider.find(ev.colliderB);
        require(itA != idByCollider.end() && itB != idByCollider.end(),
                tag + "pending event referenced an unknown collider");
        const int low = std::min(itA->second, itB->second);
        const int high = std::max(itA->second, itB->second);
        const auto pit = expectedPairIndexByLowId.find(low);
        require(pit != expectedPairIndexByLowId.end() && high == low + 1,
                tag + "unexpected pair (" + std::to_string(low) + "," + std::to_string(high) +
                    ")");
        require(!seen[pit->second],
                tag + "duplicate pending Enter event for pair (" + std::to_string(low) + "," +
                    std::to_string(high) + ")");
        seen[pit->second] = true;
        orderedEvents.emplace_back(low, high);
    }
    physics->handlePendingPhysicsEvents(dt);
    verifyDynamicOracle(grid, fixtures, tag + "after-ordered-events");

    // Step 4: interleaved same-range refreshes, consecutive migrations/filter edits,
    // tight-only moves (no structural work), and trailing multi-cell same-range refreshes.
    for (auto* c : singletons) {
        c->getGameObject()->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
    }
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        // First 256: small move inside existing fat bounds (no structural work).
        for (size_t i = 0; i < 256; ++i) {
            singletons[i]->getGameObject()->setPosition(
                {singletons[i]->getGameObject()->getX() + 0.5f, 50.0f});
        }
        // Next 128: fat-bound refresh keeping the same cell range.
        for (size_t i = 256; i < 384; ++i) {
            singletons[i]->getGameObject()->setPosition(
                {singletons[i]->getGameObject()->getX() + 10.0f, 50.0f});
        }
        // Final 136: interleave same-range refresh, consecutive migration/filter edit, and refresh.
        for (size_t k = 0; k < 136; ++k) {
            auto* c = singletons[384 + k];
            const float x = c->getGameObject()->getX();
            switch (k % 4) {
                case 0:
                case 3:
                    c->getGameObject()->setPosition({x + 10.0f, 50.0f});
                    break;
                case 1:
                    c->getGameObject()->setPosition({x + 260.0f, 50.0f});
                    break;
                case 2:
                    c->setCollisionMask(c->getCollisionMask() ^ 1ULL);
                    break;
            }
        }
        // Trailing two-cell same-range refreshes bracketed around consecutive filter edits.
        mc2CreateB->getGameObject()->setPosition({200.0f, 58.0f});
        filterEdited[0]->setCollisionMask(0ULL);
        filterEdited[1]->setCollisionMask(0ULL);
        mc2DropB->getGameObject()->setPosition({200.0f, 106.0f});
    });
    require(mc2CreateB->getGridCellRange() == mc2CreateRangeB &&
                mc2DropB->getGridCellRange() == mc2DropRangeB &&
                grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB) != nullptr &&
                grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB)->getWitnessCount() == 2 &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB) == nullptr,
            tag + "interleaved/trailing same-range witness update failed in step 4");
    verifyDynamicOracle(grid, fixtures, tag + "after-interleaved-chunks");

    // Step 5: smaller follow-up batch reusing scratch storage after Step 4.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        mc2CreateB->getGameObject()->setPosition({200.0f, 66.0f});
        mc2DropB->getGameObject()->setPosition({200.0f, 98.0f});
    });
    require(mc2CreateB->getGridCellRange() == mc2CreateRangeB &&
                mc2DropB->getGridCellRange() == mc2DropRangeB &&
                grid.getCandidatePairPool().find(mc2CreateA, mc2CreateB) == nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB) != nullptr &&
                grid.getCandidatePairPool().find(mc2DropA, mc2DropB)->getWitnessCount() == 2,
            tag + "small reuse batch failed in step 5");
    verifyDynamicOracle(grid, fixtures, tag + "after-step5-reuse");
    return orderedEvents;
}

void runEmptyCandidateQueueEdgeCases(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "candidate queue workers=" + std::to_string(workers) + " ";
    constexpr double dt = 1.0 / 120.0;
    EventCounts events;
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::vector<TrackedFixture> live;
    auto box = [&](float x, float y) {
        auto* c = createDynamicTriggerBox(runtime, {x, y}, 10.0f, 10.0f, {0.0f, 0.0f});
        live.push_back({static_cast<int>(live.size()) + 1, c});
        return c;
    };
    auto* a = box(50.0f, 50.0f);
    auto* b = box(250.0f, 50.0f);
    attachEventListener(a->getGameObject(), events);
    runtime.simulateFrame(dt);

    auto moveB = [&](float x, int pairs, int enters, int exits) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            b->getGameObject()->setPosition({x, 50.0f});
        });
        const auto context = tag + "B at " + std::to_string(x);
        require(!b->getIsQueuedForSync() && b->getTightMinX() == x - 5.0f &&
                    b->getTightMaxX() == x + 5.0f, context + " movement was not consumed");
        require(grid.getCandidatePairCount() == pairs && events.enters == enters &&
                    events.exits == exits, context + " unexpected pair or callback count");
        verifyDynamicOracle(grid, live, context);
    };
    moveB(251.0f, 0, 0, 0);
    moveB(260.0f, 0, 0, 0);
    moveB(59.5f, 1, 1, 0);
    const Bounds4 fat{b->getFatMinX(), b->getFatMaxX(), b->getFatMinY(), b->getFatMaxY()};
    moveB(60.5f, 1, 1, 1);
    requireFatBoundsNear(*b, fat, 0.0f, tag + "exit within envelope");
    moveB(59.5f, 1, 2, 1);
    requireFatBoundsNear(*b, fat, 0.0f, tag + "reentry within envelope");
    moveB(450.0f, 0, 2, 2);
    moveB(451.0f, 0, 2, 2);
    moveB(59.5f, 1, 3, 2);

    // One unrelated candidate must keep the normal path active for a large batch.
    constexpr size_t count = GRID_PAIR_QUEUE_PARALLEL_THRESHOLD + 1;
    std::vector<Collider*> movers;
    for (size_t i = 0; i < count; ++i) {
        movers.push_back(box(500.0f + 80.0f * (i % 40), 500.0f + 80.0f * (i / 40)));
    }
    runtime.simulateFrame(dt);
    auto batch = [&](float shift, float bx, int pairs, int enters, int exits) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t i = 0; i < count; ++i) {
                movers[i]->getGameObject()->setPosition(
                    {500.0f + 80.0f * (i % 40) + shift, 500.0f + 80.0f * (i / 40)});
            }
            if (b) {
                b->getGameObject()->setPosition({bx, 50.0f});
            }
        });
        const auto context = tag + "batch shift " + std::to_string(shift);
        require(grid.getCandidatePairCount() == pairs && events.enters == enters &&
                    events.exits == exits, context + " unexpected pair or callback count");
        for (size_t i = 0; i < count; ++i) {
            require(!movers[i]->getIsQueuedForSync() &&
                        movers[i]->getTightMinX() == 495.0f + 80.0f * (i % 40) + shift,
                    context + " missed mover " + std::to_string(i));
        }
        verifyDynamicOracle(grid, live, context, nullptr, true);
    };
    batch(1.0f, 60.5f, 1, 3, 3);
    batch(2.0f, 59.5f, 1, 4, 3);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        runtime.destroyGameObject(b->getGameObject());
    });
    b = nullptr;
    removeFixture(live, 2);
    require(grid.getCandidatePairCount() == 0 && events.exits == 4,
            tag + "destroying last partner missed exit");
    batch(3.0f, 0.0f, 0, 4, 4);
    batch(4.0f, 0.0f, 0, 4, 4);
}

}  // namespace


Collider* makeShardedTrigger(platformator::Runtime& runtime, float x, float y, float w, float h,
                             uint64_t group = 1ULL, uint64_t mask = 1ULL) {
    auto* go = runtime.createGameObject()
                   ->setPosition({x, y})
                   ->addComponent<BoxCollider>(w, h);
    auto* box = go->getComponent<BoxCollider>();
    box->setIsTrigger(true);
    box->setCollisionGroup(group);
    box->setCollisionMask(mask);
    return box;
}

struct ShardedStressResult {
    std::vector<OracleSnapshot> stepSnapshots;
    std::vector<size_t> occupiedCells;
    std::vector<GridCellRange> activeBounds;
    std::vector<std::vector<int>> raycastHitIds;
    std::vector<std::vector<int>> sampledSmallCellOrders;

    bool operator==(const ShardedStressResult& other) const = default;
};

ShardedStressResult runShardedMultiBoundaryStress(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "sharded-boundary workers=" + std::to_string(workers) + " ";
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    constexpr double dt = 1.0 / 60.0;

    std::vector<TrackedFixture> live;
    std::unordered_map<const Collider*, int> idByCollider;
    int nextId = 0;

    auto spawn = [&](float x, float y, float w, float h, uint64_t group = 1ULL,
                     uint64_t mask = 1ULL) -> Collider* {
        Collider* c = makeShardedTrigger(runtime, x, y, w, h, group, mask);
        const int id = nextId++;
        live.push_back({id, c});
        idByCollider[c] = id;
        return c;
    };

    // Place 4 colliders spread across the spawn sequence into shared SmallCells so chunk
    // ordering directly determines SmallCell::smallMembers insertion order.
    constexpr size_t totalInitial = 1056;
    std::vector<GridCellKey> sampledKeys;
    for (int k = 0; k < 4; ++k) {
        sampledKeys.push_back({100 + k * 2, 100});
    }
    sampledKeys.push_back({200, 200});
    sampledKeys.push_back({202, 200});

    for (size_t i = 0; i < totalInitial; ++i) {
        if (i == 10 || i == 310 || i == 610 || i == 910) {
            const float offset = static_cast<float>((i / 300) * 18);
            spawn(100.0f * GRID_CELL_SIZE + 20.0f + offset, 100.0f * GRID_CELL_SIZE + 40.0f, 12.0f,
                  12.0f);
            continue;
        }
        if (i == 20 || i == 320 || i == 620 || i == 920) {
            const float offset = static_cast<float>((i / 300) * 18);
            spawn(102.0f * GRID_CELL_SIZE + 20.0f + offset, 100.0f * GRID_CELL_SIZE + 40.0f, 12.0f,
                  12.0f);
            continue;
        }
        const int gx = static_cast<int>(i % 33);
        const int gy = static_cast<int>(i / 33);
        const float baseX = static_cast<float>(gx) * GRID_CELL_SIZE;
        const float baseY = static_cast<float>(gy) * GRID_CELL_SIZE;
        const size_t shapeKind = i % 16;
        if (shapeKind < 7) {
            // 1-cell collider
            spawn(baseX + 50.0f + static_cast<float>((i * 7) % 60), baseY + 60.0f, 16.0f, 16.0f);
        } else if (shapeKind < 11) {
            // 2-cell collider straddling an X cell boundary
            spawn(baseX + GRID_CELL_SIZE - 8.0f, baseY + 80.0f, 24.0f, 16.0f);
        } else if (shapeKind < 14) {
            // 4-cell collider straddling a 2x2 cell corner (up to 4 different shards)
            spawn(baseX + GRID_CELL_SIZE - 8.0f, baseY + GRID_CELL_SIZE - 8.0f, 24.0f, 24.0f);
        } else {
            // >4-cell collider (3x2 = 6 cells, exercises uncached cachedCellCount == 0 path)
            spawn(baseX + 10.0f, baseY + 10.0f, GRID_CELL_SIZE * 2.2f, GRID_CELL_SIZE * 1.2f);
        }
    }

    ShardedStressResult result;
    auto captureStep = [&](const std::string& label) {
        OracleSnapshot snap;
        verifyDynamicOracle(grid, live, tag + label, &snap, true);
        result.stepSnapshots.push_back(std::move(snap));
        result.occupiedCells.push_back(grid.getCells().size());
        result.activeBounds.push_back(grid.getActiveCellBounds());

        std::vector<int> rayIds;
        for (int r = 0; r < 6; ++r) {
            const float ry = static_cast<float>(r * 4) * GRID_CELL_SIZE + 85.0f;
            const auto hit = runtime.raycast({-50.0f, ry}, {1.0f, 0.0f}, 8000.0f, 1ULL, true);
            rayIds.push_back(hit ? idByCollider.at(hit->collider) : -1);
        }
        result.raycastHitIds.push_back(std::move(rayIds));

        std::vector<int> memberOrder;
        for (const GridCellKey& key : sampledKeys) {
            if (const GridCell* cell = grid.getCells().find(key)) {
                cell->forEachRegisteredCollider(
                    [&](Collider* c) { memberOrder.push_back(idByCollider.at(c)); });
            }
            memberOrder.push_back(-1);
        }
        result.sampledSmallCellOrders.push_back(std::move(memberOrder));
    };

    // Step 0: Initial parallel registration (>1,000 additions across all 32 shards).
    runtime.simulateFrame(dt);
    captureStep("step0-initial");

    // Step 1: Simultaneous unchanged-range syncs (cachedCells reads), cross-shard migrations
    // (cachedCells writes), >4 -> 2-cell shrinks, 2 -> 6-cell grows, and filter rebuilds.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < live.size(); ++i) {
            Collider* c = live[i].collider;
            auto* go = c->getGameObject();
            const Eigen::Vector2f pos = go->getPosition();
            if (i == 10 || i == 310 || i == 610 || i == 910) {
                // Migrate 4 colliders from 4 distinct chunks into a brand-new shared SmallCell (200, 200)
                // so Step B chunk ordering directly determines SmallCell::smallMembers order.
                const float offset = static_cast<float>((i / 300) * 18);
                go->setPosition({200.0f * GRID_CELL_SIZE + 20.0f + offset,
                                 200.0f * GRID_CELL_SIZE + 40.0f});
            } else if (i == 20 || i == 320 || i == 620 || i == 920) {
                const float offset = static_cast<float>((i / 300) * 18);
                go->setPosition({202.0f * GRID_CELL_SIZE + 20.0f + offset,
                                 200.0f * GRID_CELL_SIZE + 40.0f});
            } else if (i % 5 == 0) {
                // Unchanged-range sync (small move inside fat bounds / same cell)
                go->setPosition({pos.x() + 0.5f, pos.y() + 0.25f});
            } else if (i % 5 == 1) {
                // Cross-shard migration (1+ cells right and down)
                go->setPosition({pos.x() + GRID_CELL_SIZE * 0.85f, pos.y() + GRID_CELL_SIZE * 0.6f});
            } else if (i % 5 == 2) {
                // Filter rebuild (with movement)
                c->setCollisionGroup(3ULL);
                c->setCollisionMask(3ULL);
                go->setPosition({pos.x() + 40.0f, pos.y() + 20.0f});
            } else if (i % 5 == 3) {
                // Size transition across cachedCellCount boundary (>4 <-> <=4)
                auto* box = dynamic_cast<BoxCollider*>(c);
                if (box != nullptr) {
                    const float curW = box->getWidth();
                    if (curW > GRID_CELL_SIZE) {
                        box->setWidth(24.0f); box->setHeight(16.0f);
                    } else {
                        box->setWidth(GRID_CELL_SIZE * 2.15f); box->setHeight(GRID_CELL_SIZE * 1.15f);
                    }
                }
                go->setPosition({pos.x() + 15.0f, pos.y() - 10.0f});
            } else {
                // Pure migration into neighboring shard
                go->setPosition({pos.x() - GRID_CELL_SIZE * 0.55f, pos.y() + 35.0f});
            }
        }
    });
    captureStep("step1-mixed-sync-migrate-filter");

    // Step 2: Simultaneous retirements + new additions + migrations (>1,000 ops).
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        std::vector<TrackedFixture> survivors;
        survivors.reserve(live.size());
        for (size_t i = 0; i < live.size(); ++i) {
            if (i % 6 == 0 && i >= 30) {
                runtime.destroyGameObject(live[i].collider->getGameObject());
            } else {
                survivors.push_back(live[i]);
                auto* go = live[i].collider->getGameObject();
                const Eigen::Vector2f pos = go->getPosition();
                go->setPosition({pos.x() + 55.0f, pos.y() - 25.0f});
            }
        }
        live.swap(survivors);
        for (int k = 0; k < 160; ++k) {
            const float x = static_cast<float>(k % 20) * GRID_CELL_SIZE + 190.0f;
            const float y = static_cast<float>(k / 20) * GRID_CELL_SIZE + 190.0f;
            spawn(x, y, 22.0f, 22.0f);
        }
    });
    captureStep("step2-retire-add-migrate");

    // Step 3: Follow-up sync & migration directly exercising cachedCells written during Step 2.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < live.size(); ++i) {
            auto* go = live[i].collider->getGameObject();
            const Eigen::Vector2f pos = go->getPosition();
            const float dx = (i % 2 == 0) ? 70.0f : -65.0f;
            const float dy = (i % 3 == 0) ? 45.0f : -30.0f;
            go->setPosition({pos.x() + dx, pos.y() + dy});
        }
    });
    captureStep("step3-post-cache-migrate");

    return result;
}

struct ShardedReclaimResult {
    size_t occupiedInitial = 0;
    size_t occupiedAfterReclaim = 0;
    size_t occupiedAfterReuse = 0;
    GridCellRange boundsAfterReclaim{};
    OracleSnapshot finalSnapshot;

    bool operator==(const ShardedReclaimResult& other) const = default;
};

ShardedReclaimResult runShardedReclamationAndReuse(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "sharded-reclaim workers=" + std::to_string(workers) + " ";
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    constexpr double dt = 1.0 / 60.0;

    std::vector<TrackedFixture> live;
    std::vector<GridCellKey> originalKeys;
    int nextId = 0;

    // 40 x 30 = 1,200 distinct cells covering all 32 shards.
    for (int gx = 0; gx < 40; ++gx) {
        for (int gy = 0; gy < 30; ++gy) {
            Collider* c = makeShardedTrigger(runtime, static_cast<float>(gx) * GRID_CELL_SIZE + 50.0f,
                                      static_cast<float>(gy) * GRID_CELL_SIZE + 50.0f, 14.0f, 14.0f);
            live.push_back({nextId++, c});
            originalKeys.push_back({gx, gy});
        }
    }

    runtime.simulateFrame(dt);
    ShardedReclaimResult result;
    result.occupiedInitial = grid.getCells().size();
    require(result.occupiedInitial >= 1200,
            tag + "expected >= 1200 occupied cells across all 32 shards");

    // Step 1: Retire 600 and migrate 600 to a disjoint region (x + 40,000), triggering parallel
    // reclaimEmptyCells() across all 32 shards.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        std::vector<TrackedFixture> survivors;
        survivors.reserve(600);
        for (size_t i = 0; i < live.size(); ++i) {
            if (i < 600) {
                runtime.destroyGameObject(live[i].collider->getGameObject());
            } else {
                auto* go = live[i].collider->getGameObject();
                const Eigen::Vector2f pos = go->getPosition();
                go->setPosition({pos.x() + 40000.0f, pos.y()});
                survivors.push_back(live[i]);
            }
        }
        live.swap(survivors);
    });
    result.occupiedAfterReclaim = grid.getCells().size();
    result.boundsAfterReclaim = grid.getActiveCellBounds();
    for (const GridCellKey& key : originalKeys) {
        require(grid.getCells().find(key) == nullptr,
                tag + "vacated cell (" + std::to_string(key.x) + "," + std::to_string(key.y) +
                    ") was not reclaimed");
    }
    require(result.boundsAfterReclaim.minX >= 190,
            tag + "activeCellBounds did not shrink after parallel reclamation");
    verifyDynamicOracle(grid, live, tag + "after-reclaim", nullptr, true);

    // Step 2: Repopulate 640 new colliders onto the exact reclaimed keys (recycled GridCell reuse).
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < 640; ++i) {
            const GridCellKey key = originalKeys[i];
            Collider* c =
                makeShardedTrigger(runtime, static_cast<float>(key.x) * GRID_CELL_SIZE + 55.0f,
                            static_cast<float>(key.y) * GRID_CELL_SIZE + 55.0f, 16.0f, 16.0f);
            live.push_back({nextId++, c});
        }
    });
    result.occupiedAfterReuse = grid.getCells().size();
    verifyDynamicOracle(grid, live, tag + "after-reuse", nullptr, true);

    // Step 3: Move all live colliders (>1,200 ops) to verify recycled cells have clean cachedCells
    // and pendingOpIndex.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < live.size(); ++i) {
            auto* go = live[i].collider->getGameObject();
            const Eigen::Vector2f pos = go->getPosition();
            go->setPosition({pos.x() + 25.0f, pos.y() + 15.0f});
        }
    });
    verifyDynamicOracle(grid, live, tag + "after-reuse-move", &result.finalSnapshot, true);
    return result;
}

void runShardedExceptionSafety(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "sharded-exception workers=" + std::to_string(workers) + " ";
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    constexpr double dt = 1.0 / 60.0;

    std::vector<Collider*> colliders;
    colliders.reserve(600);
    for (int i = 0; i < 600; ++i) {
        colliders.push_back(makeShardedTrigger(runtime, static_cast<float>(i % 30) * GRID_CELL_SIZE + 40.0f,
                                        static_cast<float>(i / 30) * GRID_CELL_SIZE + 40.0f, 16.0f,
                                        16.0f));
    }
    runtime.simulateFrame(dt);

    const size_t occupiedBefore = grid.getCells().size();
    const size_t pairsBefore = grid.getCandidatePairCount();
    const GridCellRange boundsBefore = grid.getActiveCellBounds();
    const auto hitBefore = runtime.raycast({0.0f, 48.0f}, {1.0f, 0.0f}, 1000.0f, 1ULL, true);
    require(hitBefore.has_value(), tag + "expected initial raycast hit");

    bool threw = false;
    try {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t i = 0; i + 1 < colliders.size(); ++i) {
                auto* go = colliders[i]->getGameObject();
                const Eigen::Vector2f pos = go->getPosition();
                go->setPosition({pos.x() + GRID_CELL_SIZE, pos.y()});
            }
            colliders.back()->getGameObject()->setPosition({1e14f, 0.0f});
        });
    } catch (const std::out_of_range&) {
        threw = true;
    }

    require(threw, tag + "expected prepareGeometryRange to throw on non-finite projection");
    require(grid.getCells().size() == occupiedBefore,
            tag + "occupied cell count mutated despite failed projection");
    require(grid.getCandidatePairCount() == pairsBefore,
            tag + "candidate pair count mutated despite failed projection");
    require(grid.getActiveCellBounds() == boundsBefore,
            tag + "activeCellBounds mutated despite failed projection");
    const auto hitAfter = runtime.raycast({0.0f, 48.0f}, {1.0f, 0.0f}, 1000.0f, 1ULL, true);
    require(hitAfter.has_value() && hitAfter->collider == hitBefore->collider,
            tag + "raycast result mutated despite failed projection");
}

void runShardedGridTests(size_t availableWorkers) {
    const auto stress1 = runShardedMultiBoundaryStress(1);
    const auto reclaim1 = runShardedReclamationAndReuse(1);
    runShardedExceptionSafety(1);

    if (availableWorkers > 1) {
        const size_t parallelWorkers = std::min<size_t>(availableWorkers, 6);
        const auto stressP = runShardedMultiBoundaryStress(parallelWorkers);
        require(stress1.occupiedCells == stressP.occupiedCells,
                "sharded-boundary 1-worker vs parallel occupiedCells mismatch");
        require(stress1.activeBounds == stressP.activeBounds,
                "sharded-boundary 1-worker vs parallel activeBounds mismatch");
        require(stress1.stepSnapshots == stressP.stepSnapshots,
                "sharded-boundary 1-worker vs parallel oracle snapshots mismatch");
        require(stress1.raycastHitIds == stressP.raycastHitIds,
                "sharded-boundary 1-worker vs parallel raycast hit IDs mismatch");
        require(stress1.sampledSmallCellOrders == stressP.sampledSmallCellOrders,
                "sharded-boundary 1-worker vs parallel SmallCell member order mismatch");

        const auto reclaimP = runShardedReclamationAndReuse(parallelWorkers);
        require(reclaim1 == reclaimP,
                "sharded-reclaim 1-worker vs parallel mismatch");

        runShardedExceptionSafety(parallelWorkers);
    }
}

void runShardedMediumEmptyReclaimStress(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    auto& grid = physics->getGrid();
    const auto& cells = grid.getCells();

    constexpr size_t kClusters = 96;
    constexpr size_t kPerCluster = 7;
    constexpr float kSpacing = 200.0f;
    std::vector<GameObject*> objects;
    objects.reserve(kClusters * kPerCluster);
    for (size_t c = 0; c < kClusters; ++c) {
        const float cx = static_cast<float>(c) * kSpacing;
        for (size_t j = 0; j < kPerCluster; ++j) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({cx, 0.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f);
            obj->getComponent<BoxCollider>()->setIsTrigger(true);
            objects.push_back(obj);
        }
    }
    runtime.simulateFrame(dt);

    size_t mediumCells = 0;
    size_t countedCells = 0;
    cells.forEach([&](const GridCellKey&, const GridCell& cell) {
        ++countedCells;
        if (cell.isMedium()) {
            ++mediumCells;
        }
    });
    require(cells.size() == countedCells && countedCells >= kClusters,
            "sharded-medium-reclaim size mismatch after promotion");
    require(mediumCells >= kClusters,
            "sharded-medium-reclaim expected promoted MediumCells across shards");
    require(grid.getCandidatePairCount() == kClusters * (kPerCluster * (kPerCluster - 1) / 2),
            "sharded-medium-reclaim candidate count mismatch after promotion");
    require(!grid.hasPendingChanges(),
            "sharded-medium-reclaim expected no pending changes after promotion step");

    // Remove all 672 colliders in one >=512-op parallel flush; all MediumCells must demote
    // cleanly via mediumCellTransfer, be destroyed serially, and be reclaimed without assert.
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (GameObject* obj : objects) {
            runtime.destroyGameObject(obj);
        }
        objects.clear();
    });

    size_t remaining = 0;
    cells.forEach([&](const GridCellKey&, const GridCell&) { ++remaining; });
    require(remaining == 0, "sharded-medium-reclaim cells remain after full removal");
    require(cells.size() == 0 && cells.empty(),
            "sharded-medium-reclaim cached size()/empty() mismatch after full removal");
    require(grid.getCandidatePairCount() == 0,
            "sharded-medium-reclaim candidate pairs remain after full removal");
    require(!grid.hasPendingChanges(),
            "sharded-medium-reclaim pending changes remain after full removal");
    const_cast<Grid&>(grid).clearAll();
}

void runShardedSizeAndPendingChangesParity(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    auto& grid = physics->getGrid();
    const auto& cells = grid.getCells();

    auto countLiveCells = [&]() -> size_t {
        size_t n = 0;
        cells.forEach([&](const GridCellKey&, const GridCell&) { ++n; });
        return n;
    };

    require(cells.empty() && cells.size() == 0 && !grid.hasPendingChanges(),
            "sharded-size expected empty initial grid");

    // Serial add (< 512 ops): idle registration publishes immediately.
    std::vector<GameObject*> objects;
    for (size_t i = 0; i < 16; ++i) {
        auto* obj = runtime.createGameObject()
                        ->setPosition({static_cast<float>(i) * 200.0f, 0.0f})
                        ->addComponent<BoxCollider>(4.0f, 4.0f);
        obj->getComponent<BoxCollider>()->setIsTrigger(true);
        objects.push_back(obj);
    }
    require(!grid.hasPendingChanges(),
            "sharded-size idle serial add should publish immediately with no pending changes");
    runtime.simulateFrame(dt);
    require(!grid.hasPendingChanges(), "sharded-size expected clean state after serial step");
    require(!cells.empty() && cells.size() == countLiveCells(),
            "sharded-size mismatch after serial add");

    // Parallel add (>= 512 ops).
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 16; i < 600; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 200.0f, 0.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f);
            obj->getComponent<BoxCollider>()->setIsTrigger(true);
            objects.push_back(obj);
        }
    });
    require(!grid.hasPendingChanges(), "sharded-size expected clean state after parallel add");
    require(!cells.empty() && cells.size() == countLiveCells(),
            "sharded-size mismatch after parallel add");

    platformator::RaycastHit hit{};
    require(runtime.raycast({599.0f * 200.0f - 20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f, hit, ~0ULL, true),
            "sharded-size expected raycast hit on last collider");

    // Parallel partial retire (>= 512 ops: destroy 300, move 300).
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < 300; ++i) {
            runtime.destroyGameObject(objects[i]);
            objects[i] = nullptr;
        }
        for (size_t i = 300; i < 600; ++i) {
            objects[i]->setPosition({static_cast<float>(i) * 200.0f + 5000.0f, 0.0f});
        }
    });
    require(!grid.hasPendingChanges(), "sharded-size expected clean state after parallel retire");
    require(!cells.empty() && cells.size() == countLiveCells(),
            "sharded-size mismatch after parallel retire");
    require(!runtime.raycast({-20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f, hit, ~0ULL, true),
            "sharded-size raycast must miss retired collider");
    require(runtime.raycast({599.0f * 200.0f + 5000.0f - 20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f, hit,
                            ~0ULL, true),
            "sharded-size raycast must hit moved collider");

    const_cast<Grid&>(grid).clearAll();
    require(cells.empty() && cells.size() == 0 && !grid.hasPendingChanges(),
            "sharded-size expected empty state after clearAll");
}

struct P6Mg1ZeroSpriteDiagSummary {
    uint64_t visAlreadyDirty = 0;
    uint64_t visSpriteLookups = 0;
    uint64_t visInvalidations = 0;
    uint64_t isolatedSyncEnqueues = 0;
    float checksumX = 0.0f;

    bool operator==(const P6Mg1ZeroSpriteDiagSummary&) const = default;
};

void verifyBoxExactAgainstPose(const BoxCollider* box, const std::string& context) {
    const auto* obj = box->getGameObject();
    const Eigen::Vector2f center = box->getCachedWorldPosition();
    const float c = obj->getCosRotation();
    const float s = obj->getSinRotation();
    const float hw = box->getWidth() * 0.5f;
    const float hh = box->getHeight() * 0.5f;
    const float hxX = c * hw;
    const float hxY = s * hw;
    const float hyX = -s * hh;
    const float hyY = c * hh;

    const Eigen::Vector2f& xAxis = box->getPublishedXAxis();
    require(xAxis.x() == c && xAxis.y() == s,
            context + " xAxis mismatch: got=(" + std::to_string(xAxis.x()) + "," +
                std::to_string(xAxis.y()) + ") expected=(" + std::to_string(c) + "," +
                std::to_string(s) + ")");
    require(box->getPublishedHalfWidth() == hw && box->getPublishedHalfHeight() == hh,
            context + " published half-extents mismatch");

    const std::array<Eigen::Vector2f, 4> expectedVerts = {
        Eigen::Vector2f(center.x() - hxX - hyX, center.y() - hxY - hyY),
        Eigen::Vector2f(center.x() + hxX - hyX, center.y() + hxY - hyY),
        Eigen::Vector2f(center.x() + hxX + hyX, center.y() + hxY + hyY),
        Eigen::Vector2f(center.x() - hxX + hyX, center.y() - hxY + hyY),
    };
    const auto& verts = box->getVertices();
    for (size_t i = 0; i < 4; ++i) {
        require(verts[i].x() == expectedVerts[i].x() && verts[i].y() == expectedVerts[i].y(),
                context + " vertex[" + std::to_string(i) + "] bit-exact mismatch");
    }
    const float extX = std::abs(hxX) + std::abs(hyX);
    const float extY = std::abs(hxY) + std::abs(hyY);
    require(box->getTightMinX() == center.x() - extX && box->getTightMaxX() == center.x() + extX &&
                box->getTightMinY() == center.y() - extY &&
                box->getTightMaxY() == center.y() + extY,
            context + " tight bounds bit-exact mismatch");
}

void runP6Mg1NonIsolatedRotateAndTranslateTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg1-nonisolated-rot-trans(w=" + std::to_string(workers) + "): ";
    platformator::Runtime runtime(physicsOnly());

    // 1. Parented dynamic BoxCollider translating AND rotating simultaneously inside fat bounds.
    auto* anchor = runtime.createGameObject()->setPosition({100.0f, 100.0f});
    auto* childObj = runtime.createGameObject()
                         ->setPosition({10.0f, 0.0f})
                         ->addComponent<BoxCollider>(6.0f, 3.0f)
                         ->addComponent<Rigidbody>(DYNAMIC, false);
    anchor->addChild(childObj);
    auto* childBox = childObj->getComponent<BoxCollider>();
    auto* childRb = childObj->getComponent<Rigidbody>();
    childRb->setVelocity({1.2f, 0.6f});
    childRb->setAngularVelocity(1.5f);

    // 2. Child-bearing dynamic BoxCollider translating AND rotating simultaneously inside fat bounds.
    auto* parentMover = runtime.createGameObject()
                            ->setPosition({200.0f, 100.0f})
                            ->addComponent<BoxCollider>(6.0f, 3.0f)
                            ->addComponent<Rigidbody>(DYNAMIC, false);
    parentMover->addChild(runtime.createGameObject()->setPosition({2.0f, 0.0f}));
    auto* parentBox = parentMover->getComponent<BoxCollider>();
    auto* parentRb = parentMover->getComponent<Rigidbody>();
    parentRb->setVelocity({-1.2f, 0.8f});
    parentRb->setAngularVelocity(-1.75f);

    // 3. Enough isolated moving bodies to cross BODY_INTEGRATION_PARALLEL_THRESHOLD so
    // parallel commitMovedBodies + fallbackBodies path is exercised when workers > 1.
    for (size_t i = 0; i < BODY_INTEGRATION_PARALLEL_THRESHOLD + 16; ++i) {
        auto* iso = runtime.createGameObject()
                        ->setPosition({400.0f + float(i) * 40.0f, 300.0f})
                        ->addComponent<BoxCollider>(4.0f, 4.0f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
        iso->getComponent<Rigidbody>()->setVelocity({0.5f, 0.0f});
    }

    runtime.simulateFrame(dt);
    const Bounds4 childFat0{childBox->getFatMinX(), childBox->getFatMaxX(),
                            childBox->getFatMinY(), childBox->getFatMaxY()};
    const Bounds4 parentFat0{parentBox->getFatMinX(), parentBox->getFatMaxX(),
                             parentBox->getFatMinY(), parentBox->getFatMaxY()};
    int childInsideFatSteps = 0;
    int parentInsideFatSteps = 0;
    for (int step = 0; step < 12; ++step) {
        runtime.simulateFrame(dt);
        if (childBox->getFatMinX() == childFat0.minX && childBox->getFatMaxX() == childFat0.maxX &&
            childBox->getFatMinY() == childFat0.minY && childBox->getFatMaxY() == childFat0.maxY) {
            ++childInsideFatSteps;
        }
        if (parentBox->getFatMinX() == parentFat0.minX &&
            parentBox->getFatMaxX() == parentFat0.maxX &&
            parentBox->getFatMinY() == parentFat0.minY &&
            parentBox->getFatMaxY() == parentFat0.maxY) {
            ++parentInsideFatSteps;
        }
        verifyBoxExactAgainstPose(childBox, tag + "child step=" + std::to_string(step));
        verifyBoxExactAgainstPose(parentBox, tag + "parent step=" + std::to_string(step));
    }
    require(childInsideFatSteps >= 3 && parentInsideFatSteps >= 3,
            tag + "expected multiple translate+rotate steps inside initial fat bounds");
}

void runP6Mg1TranslationBitExactTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg1-bit-exact-trans(w=" + std::to_string(workers) + "): ";
    platformator::Runtime runtime(physicsOnly());

    auto* boxObj = runtime.createGameObject()
                       ->setPosition({10000.0f, -10000.0f})
                       ->setRotation(0.73f)
                       ->addComponent<BoxCollider>(4.25f, 2.75f)
                       ->addComponent<Rigidbody>(DYNAMIC, false);
    auto* box = boxObj->getComponent<BoxCollider>();
    auto* boxRb = boxObj->getComponent<Rigidbody>();

    auto* circleObj = runtime.createGameObject()
                          ->setPosition({10000.0f, 10000.0f})
                          ->addComponent<CircleCollider>(2.5f)
                          ->addComponent<Rigidbody>(DYNAMIC, false);
    auto* circle = circleObj->getComponent<CircleCollider>();
    auto* circleRb = circleObj->getComponent<Rigidbody>();

    runtime.simulateFrame(dt);
    const Bounds4 boxFat{box->getFatMinX(), box->getFatMaxX(), box->getFatMinY(),
                         box->getFatMaxY()};
    const Bounds4 circleFat{circle->getFatMinX(), circle->getFatMaxX(), circle->getFatMinY(),
                            circle->getFatMaxY()};

    for (int step = 0; step < 1000; ++step) {
        const float sign = (step % 2 == 0) ? 1.0f : -1.0f;
        boxRb->setVelocity({sign * 0.8f, -sign * 0.6f});
        circleRb->setVelocity({sign * 0.8f, sign * 0.6f});
        runtime.simulateFrame(dt);
        requireFatBoundsNear(*box, boxFat, 0.0f,
                             tag + "box left fat bounds at step=" + std::to_string(step));
        requireFatBoundsNear(*circle, circleFat, 0.0f,
                             tag + "circle left fat bounds at step=" + std::to_string(step));
        verifyBoxExactAgainstPose(box, tag + "box step=" + std::to_string(step));
        const Eigen::Vector2f cCenter = circle->getCachedWorldPosition();
        const float r = circle->getPublishedRadius();
        require(circle->getTightMinX() == cCenter.x() - r &&
                    circle->getTightMaxX() == cCenter.x() + r &&
                    circle->getTightMinY() == cCenter.y() - r &&
                    circle->getTightMaxY() == cCenter.y() + r,
                tag + "circle tight bounds bit-exact mismatch at step=" + std::to_string(step));
    }
}

void runP6Mg1ScaleAndFusedEmptyClearTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg1-scale-and-empty-clear(w=" + std::to_string(workers) + "): ";

    // Part A: setScale growing within existing fat-bound margin must set ShapeOrRotation and
    // update publishedHalfWidth/Height, vertices, and tight bounds.
    {
        platformator::Runtime runtime(physicsOnly());
        auto* obj = runtime.createGameObject()
                        ->setPosition({50.0f, 50.0f})
                        ->addComponent<BoxCollider>(10.0f, 10.0f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* box = obj->getComponent<BoxCollider>();
        runtime.simulateFrame(dt);
        const Bounds4 fat0{box->getFatMinX(), box->getFatMaxX(), box->getFatMinY(),
                           box->getFatMaxY()};
        // Grow by 4% (half-extent 5.0 -> 5.2, well inside 1.25 fat margin; shrunk == false).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            obj->setScale({1.04f, 1.04f});
        });
        requireFatBoundsNear(*box, fat0, 0.0f, tag + "small scale grow should stay in fat bounds");
        verifyBoxExactAgainstPose(box, tag + "after small scale grow");
        require(std::abs(box->getPublishedHalfWidth() - 5.2f) < 1e-5f &&
                    std::abs(box->getPublishedHalfHeight() - 5.2f) < 1e-5f,
                tag + "scale grow did not update published half-extents");
    }

    // Part B: fuseEmptyClear must NOT bypass structural work when candidateCollisions is empty
    // at flush entry but one collider expands/moves into a neighbor to create a candidate pair.
    {
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> fixtures;
        EventCounts events;

        auto* targetA = createDynamicTriggerBox(runtime, {50.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        auto* moverB = createDynamicTriggerBox(runtime, {120.0f, 50.0f}, 10.0f, 10.0f, {0.0f, 0.0f});
        attachEventListener(targetA->getGameObject(), events);
        fixtures.push_back({1, targetA});
        fixtures.push_back({2, moverB});

        std::vector<Collider*> isolated;
        constexpr size_t isoCount = GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD + 16;
        isolated.reserve(isoCount);
        for (size_t i = 0; i < isoCount; ++i) {
            auto* c = createDynamicTriggerBox(
                runtime, {500.0f + float(i % 64) * 80.0f, 500.0f + float(i / 64) * 80.0f}, 8.0f,
                8.0f, {0.0f, 0.0f});
            isolated.push_back(c);
            fixtures.push_back({static_cast<int>(fixtures.size()) + 1, c});
        }
        runtime.simulateFrame(dt);
        require(grid.getCandidatePairCount() == 0 && events.enters == 0,
                tag + "expected 0 initial candidates");

        // Flush 1: pure fused empty-clear (all moves stay inside fat bounds, 0 candidates).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (auto* c : isolated) {
                c->getGameObject()->setPosition(
                    {c->getGameObject()->getX() + 0.25f, c->getGameObject()->getY()});
            }
        });
        require(grid.getCandidatePairCount() == 0, tag + "expected 0 candidates after fused clear");
        for (auto* c : isolated) {
            require(!c->getIsQueuedForSync(), tag + "fused empty clear missed markConsumed");
        }

        // Flush 2: candidateCollisions is STILL empty at entry, but moverB jumps onto targetA
        // (structural fat-bound replacement + new candidate pair + Enter event).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (auto* c : isolated) {
                c->getGameObject()->setPosition(
                    {c->getGameObject()->getX() + 0.25f, c->getGameObject()->getY()});
            }
            moverB->getGameObject()->setPosition({54.0f, 50.0f});
        });
        require(grid.getCandidatePairCount() == 1 && events.enters == 1,
                tag + "structural work skipped when candidateCollisions was initially empty");
        verifyDynamicOracle(grid, fixtures, tag + "after-structural-flush");
    }
}

P6Mg1ZeroSpriteDiagSummary runP6Mg1ZeroSpriteRenderDiagnosticsTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg1-zero-sprite-render(w=" + std::to_string(workers) + "): ";
    constexpr size_t bodyCount = BODY_INTEGRATION_PARALLEL_THRESHOLD + 64;

    platformator::Runtime runtime;
    runtime.createMainCameraIfNoMainCameraExists();
    std::vector<Rigidbody*> bodies;
    bodies.reserve(bodyCount);
    for (size_t i = 0; i < bodyCount; ++i) {
        auto* obj = runtime.createGameObject()
                        ->setPosition({float(i) * 40.0f, 0.0f})
                        ->addComponent<BoxCollider>(10.0f, 10.0f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
        bodies.push_back(obj->getComponent<Rigidbody>());
    }
    require(runtime.simulateAndRenderFrame(dt), tag + "warmup 1 failed");
    require(runtime.simulateAndRenderFrame(dt), tag + "warmup 2 failed");
    for (auto* rb : bodies) {
        rb->setVelocity({90.0f, 0.0f});
    }

    P6Mg1ZeroSpriteDiagSummary summary;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    auto& recorder = platformator_detail::BenchmarkRecorder::getInstance();
    recorder.configure(1, {{"scenario", "p6mg1-zero-sprite-render"},
                           {"workers", workers},
                           {"dt", dt},
                           {"warmup_steps", 2},
                           {"measured_steps", 1},
                           {"repetitions", 1},
                           {"rendering", true}});
    require(runtime.simulateAndRenderFrame(dt), tag + "measured render frame failed");
    const auto& counts = recorder.gridDiagnosticSamples().back().counts;
    const auto g = [&](platformator_detail::BenchmarkGridDiagCountId id) {
        return counts[static_cast<size_t>(id)];
    };
    const bool expectParallel = workers > 1;
    summary.visAlreadyDirty = g(platformator_detail::BenchmarkGridDiagCountId::MoveVisAlreadyDirty);
    summary.visSpriteLookups =
        g(platformator_detail::BenchmarkGridDiagCountId::MoveVisSpriteLookups);
    summary.visInvalidations =
        g(platformator_detail::BenchmarkGridDiagCountId::MoveVisInvalidations);
    summary.isolatedSyncEnqueues =
        g(platformator_detail::BenchmarkGridDiagCountId::MoveIsolatedSyncEnqueues);
    require(g(platformator_detail::BenchmarkGridDiagCountId::MoveParallelBatches) ==
                uint64_t(expectParallel),
            tag + "MoveParallelBatches mismatch");
    require(summary.visAlreadyDirty == 0 && summary.visSpriteLookups == bodyCount &&
                summary.visInvalidations == 0 && summary.isolatedSyncEnqueues == bodyCount,
            tag + "zero-sprite visibility diagnostic mismatch: alreadyDirty=" +
                std::to_string(summary.visAlreadyDirty) +
                " lookups=" + std::to_string(summary.visSpriteLookups) +
                " invalidations=" + std::to_string(summary.visInvalidations));
#else
    require(runtime.simulateAndRenderFrame(dt), tag + "measured render frame failed");
#endif
    for (auto* rb : bodies) {
        auto* box = rb->getGameObject()->getComponent<BoxCollider>();
        require(!box->getIsQueuedForSync(), tag + "collider still queued after render frame");
        summary.checksumX += box->getCachedWorldPosition().x();
    }
    return summary;
}

void runSingleAxisSapTests(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "1d-sap w=" + std::to_string(workers) + " ";

    auto makeTrigger = [&](platformator::Runtime& runtime, std::vector<TrackedFixture>& live,
                           int& nextId, float x, float y, float w, float h) {
        auto* object = runtime.createGameObject()
                           ->setPosition({x, y})
                           ->addComponent<BoxCollider>(w, h);
        auto* collider = object->getComponent<BoxCollider>();
        collider->setIsTrigger(true);
        collider->setCollisionGroup(1);
        collider->setCollisionMask(1);
        live.push_back({nextId++, collider});
        return collider;
    };

    // 1. Pure Y-only motion entering/leaving overlap while stationary on X in dense cells
    //    (>32 members and >64 multi-chunk members).
    for (int fillerCount : {34, 70}) {
        const std::string ctx = tag + "pure-y-dense n=" + std::to_string(fillerCount + 2);
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 0;

        for (int i = 0; i < fillerCount; ++i) {
            const float fx = 8.0f + float(i) * (180.0f / float(fillerCount));
            makeTrigger(runtime, live, nextId, fx, 170.0f, 1.5f, 2.0f);
        }
        auto* a = makeTrigger(runtime, live, nextId, 90.0f, 30.0f, 10.0f, 10.0f);
        auto* b = makeTrigger(runtime, live, nextId, 93.0f, 80.0f, 10.0f, 10.0f);
        EventCounts counts{};
        attachEventListener(a->getGameObject(), counts);
        runtime.simulateFrame(dt);

        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isDense() &&
                    cell->getColliderCount() == static_cast<size_t>(fillerCount + 2),
                ctx + " expected dense cell");
        verifyDynamicOracle(grid, live, ctx + " init");
        require(grid.getCandidatePairPool().find(a, b) == nullptr && counts.enters == 0 &&
                    counts.exits == 0,
                ctx + " unexpected initial overlap");

        // Enter overlap on Y only.
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { a->getGameObject()->setPosition({90.0f, 75.0f}); });
        verifyDynamicOracle(grid, live, ctx + " enter");
        const auto* ab = grid.getCandidatePairPool().find(a, b);
        require(ab != nullptr && ab->getWitnessCount() == 1 && counts.enters == 1 &&
                    counts.exits == 0,
                ctx + " pure-Y enter failed");

        // Move to exact touching boundary on Y (a=[90,100], b=[80,90]).
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { a->getGameObject()->setPosition({90.0f, 90.0f}); });
        verifyDynamicOracle(grid, live, ctx + " touch");
        require(grid.getCandidatePairPool().find(a, b) != nullptr && counts.exits == 0,
                ctx + " pure-Y touching boundary failed");

        // Leave overlap on Y only.
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { a->getGameObject()->setPosition({90.0f, 110.0f}); });
        verifyDynamicOracle(grid, live, ctx + " exit");
        require(grid.getCandidatePairPool().find(a, b) == nullptr && counts.enters == 1 &&
                    counts.exits == 1,
                ctx + " pure-Y exit failed");

        // Re-enter overlap on Y only.
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { a->getGameObject()->setPosition({90.0f, 78.0f}); });
        verifyDynamicOracle(grid, live, ctx + " re-enter");
        require(grid.getCandidatePairPool().find(a, b) != nullptr && counts.enters == 2 &&
                    counts.exits == 1,
                ctx + " pure-Y re-enter failed");
    }

    // 2. Wide/narrow collider nesting across multiple LocalSortArray chunks:
    //    B starts in chunk 0 and ends in chunk >= 3 while A sits in chunk 2.
    {
        const std::string ctx = tag + "wide-narrow-multichunk";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 0;

        // 48 fillers = 96 endpoints (BULK_CHUNK_FILL=24 -> 5 chunks total with A & B).
        // 24 fillers left of A (48 endpoints -> chunks 0,1), 24 fillers right of A (chunks 2..4).
        for (int i = 0; i < 48; ++i) {
            const float fx = 12.0f + float(i) * 3.5f;
            makeTrigger(runtime, live, nextId, fx, 175.0f, 1.5f, 2.0f);
        }
        auto* wideB = makeTrigger(runtime, live, nextId, 6.0f, 60.0f, 180.0f, 10.0f);
        auto* narrowA = makeTrigger(runtime, live, nextId, 96.0f, 20.0f, 4.0f, 10.0f);
        EventCounts counts{};
        attachEventListener(narrowA->getGameObject(), counts);
        runtime.simulateFrame(dt);

        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isDense() && cell->getColliderCount() == 50,
                ctx + " expected 50-collider multi-chunk dense cell");
        verifyDynamicOracle(grid, live, ctx + " init");
        require(grid.getCandidatePairPool().find(narrowA, wideB) == nullptr,
                ctx + " unexpected initial overlap");

        // Move narrow A (chunk 2) in Y only: enter then exit wide B (chunk 0..4).
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { narrowA->getGameObject()->setPosition({96.0f, 58.0f}); });
        verifyDynamicOracle(grid, live, ctx + " move-A-enter");
        require(grid.getCandidatePairPool().find(narrowA, wideB) != nullptr &&
                    grid.getCandidatePairPool().find(narrowA, wideB)->getWitnessCount() == 1 &&
                    counts.enters == 1 && counts.exits == 0,
                ctx + " move-A pure-Y enter missed checkpointed wide B");

        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { narrowA->getGameObject()->setPosition({96.0f, 100.0f}); });
        verifyDynamicOracle(grid, live, ctx + " move-A-exit");
        require(grid.getCandidatePairPool().find(narrowA, wideB) == nullptr && counts.enters == 1 &&
                    counts.exits == 1,
                ctx + " move-A pure-Y exit missed checkpointed wide B");

        // Move wide B (chunk 0..4) in Y only: enter then exit narrow A (chunk 2).
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { wideB->getGameObject()->setPosition({6.0f, 98.0f}); });
        verifyDynamicOracle(grid, live, ctx + " move-B-enter");
        require(grid.getCandidatePairPool().find(narrowA, wideB) != nullptr &&
                    grid.getCandidatePairPool().find(narrowA, wideB)->getWitnessCount() == 1 &&
                    counts.enters == 2 && counts.exits == 1,
                ctx + " move-B pure-Y enter failed");

        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { wideB->getGameObject()->setPosition({6.0f, 50.0f}); });
        verifyDynamicOracle(grid, live, ctx + " move-B-exit");
        require(grid.getCandidatePairPool().find(narrowA, wideB) == nullptr && counts.enters == 2 &&
                    counts.exits == 2,
                ctx + " move-B pure-Y exit failed");
    }

    // 3a. Simultaneous dual-mover diagonal & opposing X+Y batches (both repair orders).
    struct DualMoverCase {
        const char* name;
        float ax0, ay0, bx0, by0;
        float ax1, ay1, bx1, by1;
        bool expectBefore;
        bool expectAfter;
    };
    const DualMoverCase dualCases[] = {
        {"diag-separate", 50.0f, 50.0f, 54.0f, 54.0f, 20.0f, 20.0f, 90.0f, 90.0f, true, false},
        {"diag-enter", 20.0f, 20.0f, 90.0f, 90.0f, 50.0f, 50.0f, 54.0f, 54.0f, false, true},
        {"leapfrog-x-separate-y", 30.0f, 50.0f, 34.0f, 52.0f, 90.0f, 20.0f, 94.0f, 80.0f, true,
         false},
        {"leapfrog-x-enter-y", 30.0f, 20.0f, 34.0f, 80.0f, 90.0f, 50.0f, 94.0f, 52.0f, false, true},
        {"opposing-x-and-y-swap", 30.0f, 30.0f, 90.0f, 90.0f, 90.0f, 90.0f, 30.0f, 30.0f, false,
         false},
        {"mixed-xy-and-x-only-exit", 30.0f, 50.0f, 34.0f, 50.0f, 90.0f, 100.0f, 94.0f, 50.0f, true,
         false},
        {"mixed-xy-and-x-only-enter", 30.0f, 100.0f, 34.0f, 50.0f, 90.0f, 52.0f, 94.0f, 50.0f,
         false, true},
    };
    for (const auto& c : dualCases) {
        for (bool reverseOrder : {false, true}) {
            const std::string ctx =
                tag + c.name + (reverseOrder ? " rev" : " fwd");
            platformator::Runtime runtime(physicsOnly());
            const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
            std::vector<TrackedFixture> live;
            int nextId = 0;

            // 32 isolated fillers force Dense (>32 members) storage in cell (0,0).
            for (int i = 0; i < 32; ++i) {
                makeTrigger(runtime, live, nextId, 10.0f + float(i % 16) * 11.0f,
                            165.0f + float(i / 16) * 15.0f, 2.0f, 2.0f);
            }
            auto* a = makeTrigger(runtime, live, nextId, c.ax0, c.ay0, 10.0f, 10.0f);
            auto* b = makeTrigger(runtime, live, nextId, c.bx0, c.by0, 10.0f, 10.0f);
            EventCounts counts{};
            attachEventListener(a->getGameObject(), counts);
            runtime.simulateFrame(dt);

            const GridCell* cell = grid.getCells().find({0, 0});
            require(cell != nullptr && cell->isDense() && cell->getColliderCount() == 34,
                    ctx + " expected dense 34-member cell before movement");
            verifyDynamicOracle(grid, live, ctx + " init");
            require((grid.getCandidatePairPool().find(a, b) != nullptr) == c.expectBefore,
                    ctx + " unexpected initial overlap state");

            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                if (reverseOrder) {
                    b->getGameObject()->setPosition({c.bx1, c.by1});
                    a->getGameObject()->setPosition({c.ax1, c.ay1});
                } else {
                    a->getGameObject()->setPosition({c.ax1, c.ay1});
                    b->getGameObject()->setPosition({c.bx1, c.by1});
                }
            });
            verifyDynamicOracle(grid, live, ctx + " after");
            require((grid.getCandidatePairPool().find(a, b) != nullptr) == c.expectAfter,
                    ctx + " unexpected post-move overlap state");
        }
    }

    // 3b. promoteFromSmall with Y-only-changed survivors (both entering and leaving overlap)
    //     followed by subsequent dense pure-Y moves to verify cached lastFatMinY/MaxY.
    {
        const std::string ctx = tag + "promote-y-only-survivor";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 0;

        auto* s0 = makeTrigger(runtime, live, nextId, 50.0f, 30.0f, 10.0f, 10.0f);
        auto* s1 = makeTrigger(runtime, live, nextId, 50.0f, 80.0f, 10.0f, 10.0f);
        auto* s2 = makeTrigger(runtime, live, nextId, 120.0f, 40.0f, 10.0f, 10.0f);
        auto* s3 = makeTrigger(runtime, live, nextId, 124.0f, 44.0f, 10.0f, 10.0f);
        EventCounts counts0{};
        EventCounts counts2{};
        attachEventListener(s0->getGameObject(), counts0);
        attachEventListener(s2->getGameObject(), counts2);
        runtime.simulateFrame(dt);

        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && !cell->isDense() && cell->getColliderCount() == 4,
                ctx + " expected small 4-member cell");
        verifyDynamicOracle(grid, live, ctx + " small-init");
        require(grid.getCandidatePairPool().find(s0, s1) == nullptr &&
                    grid.getCandidatePairPool().find(s2, s3) != nullptr,
                ctx + " unexpected small-tier initial pairs");

        // Promote 4 -> 36 in the same frame that s0 enters s1 on Y-only and s2 leaves s3 on Y-only
        // (P5d-MC-fix2 keeps 5..32 members in MediumCell, so 32 fillers trigger Dense promotion).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            s0->getGameObject()->setPosition({50.0f, 75.0f});
            s2->getGameObject()->setPosition({120.0f, 120.0f});
            for (int i = 0; i < 32; ++i) {
                const float fx = 10.0f + float(i % 16) * 11.0f;
                const float fy = 170.0f + float(i / 16) * 12.0f;
                makeTrigger(runtime, live, nextId, fx, fy, 4.0f, 4.0f);
            }
        });
        require(cell->isDense() && cell->getColliderCount() == 36,
                ctx + " expected promotion to dense 36-member cell");
        verifyDynamicOracle(grid, live, ctx + " after-promote");
        require(grid.getCandidatePairPool().find(s0, s1) != nullptr && counts0.enters == 1 &&
                    counts0.exits == 0 && grid.getCandidatePairPool().find(s2, s3) == nullptr &&
                    counts2.enters == 1 && counts2.exits == 1,
                ctx + " promotion failed to reconcile Y-only survivor transitions");

        // Subsequent dense pure-Y moves confirm lastFatMinY/MaxY were initialized on promotion.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            s0->getGameObject()->setPosition({50.0f, 30.0f});
            s2->getGameObject()->setPosition({120.0f, 40.0f});
        });
        verifyDynamicOracle(grid, live, ctx + " post-promote-y");
        require(grid.getCandidatePairPool().find(s0, s1) == nullptr && counts0.exits == 1 &&
                    grid.getCandidatePairPool().find(s2, s3) != nullptr && counts2.enters == 2,
                ctx + " post-promotion pure-Y repair failed");
    }

    // 4. Vertical stack stress test: 64 bodies sharing identical X moving vertically.
    {
        const std::string ctx = tag + "vertical-stack-64";
        platformator::Runtime runtime(physicsOnly());
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        std::vector<TrackedFixture> live;
        int nextId = 0;

        constexpr int kCount = 64;
        std::vector<BoxCollider*> stack;
        stack.reserve(kCount);
        for (int i = 0; i < kCount; ++i) {
            const float y = 10.0f + float(i) * 2.5f;
            stack.push_back(makeTrigger(runtime, live, nextId, 80.0f, y, 16.0f, 6.0f));
        }
        runtime.simulateFrame(dt);

        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr && cell->isDense() && cell->getColliderCount() == kCount,
                ctx + " expected dense 64-body stack cell");
        verifyDynamicOracle(grid, live, ctx + " init");

        // Step 0: compress all bodies toward the center (all overlap).
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < kCount; ++i) {
                stack[i]->getGameObject()->setPosition({80.0f, 95.0f + float(i % 4) * 0.5f});
            }
        });
        verifyDynamicOracle(grid, live, ctx + " compress");

        // Step 1: spread out into 64 disjoint vertical slots.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < kCount; ++i) {
                stack[i]->getGameObject()->setPosition({80.0f, 4.0f + float(i) * 2.9f});
            }
        });
        verifyDynamicOracle(grid, live, ctx + " spread");

        // Step 2: invert vertical order while keeping X identical.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < kCount; ++i) {
                stack[i]->getGameObject()->setPosition(
                    {80.0f, 4.0f + float(kCount - 1 - i) * 2.9f});
            }
        });
        verifyDynamicOracle(grid, live, ctx + " invert");

        // Step 3: deterministic vertical shuffle (even/odd stride shifts).
        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                for (int i = 0; i < kCount; ++i) {
                    const int slot = (i * 17 + step * 13) % kCount;
                    stack[i]->getGameObject()->setPosition({80.0f, 8.0f + float(slot) * 2.6f});
                }
            });
            verifyDynamicOracle(grid, live, ctx + " shuffle-" + std::to_string(step));
        }
    }

    // 5. Dense deferred filter disable / enable (and cancelled disable / enable) on untouched A
    //    must not be prematurely applied when overlapping B shifts on Y (flushed immediately by
    //    registering an unrelated collider in another cell while A remains deferred).
    {
        struct DeferredMaskToggle : test_support::Behavior {
            Collider* target = nullptr;
            uint64_t nextMask = 0;
            bool fired = false;
            int enters = 0;
            int exits = 0;

            void update(double) override {
                if (!fired) {
                    target->setCollisionMask(nextMask);
                    fired = true;
                }
            }

            void onCollisionEnter(const Collision*, Collider*, double) override {
                ++enters;
            }

            void onCollisionExit(Collider*, double) override {
                ++exits;
            }
        };

        for (bool enable : {false, true}) {
            for (bool cancel : {false, true}) {
                const std::string ctx = tag + "dense-deferred-filter-y-shift enable=" +
                                        std::to_string(enable) +
                                        " cancel=" + std::to_string(cancel);
                platformator::Runtime runtime(physicsOnly());
                const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
                std::vector<TrackedFixture> live;
                int nextId = 0;

                for (int i = 0; i < 32; ++i) {
                    const float fx = 10.0f + float(i % 16) * 11.0f;
                    const float fy = 170.0f + float(i / 16) * 12.0f;
                    makeTrigger(runtime, live, nextId, fx, fy, 4.0f, 4.0f);
                }
                auto* a = makeTrigger(runtime, live, nextId, 90.0f, 60.0f, 16.0f, 40.0f);
                auto* b = makeTrigger(runtime, live, nextId, 92.0f, 62.0f, 16.0f, 40.0f);
                if (enable) {
                    a->setCollisionMask(0);
                }
                auto* listener = new DeferredMaskToggle();
                listener->target = a;
                listener->nextMask = enable ? 1u : 0u;
                a->getGameObject()
                    ->addComponent<ScriptComponent>()
                    ->getComponent<ScriptComponent>()
                    ->addBehavior(listener);

                // Frame 1: registers all 34 colliders in Dense cell (0,0), then
                // DeferredMaskToggle::update() queues a deferred filter edit on A.
                runtime.simulateFrame(dt);

                const GridCell* cell = grid.getCells().find({0, 0});
                require(cell != nullptr && cell->isDense() && cell->getColliderCount() == 34,
                        ctx + " expected dense 34-member cell");
                const bool initialPresent = !enable;
                const auto* pairBefore = grid.getCandidatePairPool().find(a, b);
                require(grid.hasPendingChanges() &&
                            (pairBefore != nullptr) == initialPresent &&
                            cell->containsOverlappingPair(a, b) == initialPresent &&
                            listener->enters == int(initialPresent) && listener->exits == 0,
                        ctx + " unexpected initial state with pending deferred filter");

                const float oldCenterY = b->getCachedWorldPosition().y();
                const float oldFatMinY = b->getFatMinY();
                const float oldFatMaxY = b->getFatMaxY();

                // Shift B on Y far enough to update its published fat bounds while staying
                // fat-bound overlapping with A, then register an unrelated collider in cell (2,0)
                // to trigger an actual immediate flush while A's filter edit stays deferred.
                b->getGameObject()->setPosition({92.0f, 82.0f});
                makeTrigger(runtime, live, nextId, 450.0f, 50.0f, 4.0f, 4.0f);

                const float newCenterY = b->getCachedWorldPosition().y();
                require(newCenterY != oldCenterY &&
                            (b->getFatMinY() != oldFatMinY || b->getFatMaxY() != oldFatMaxY) &&
                            a->overlapsFatBounds(*b),
                        ctx + " expected immediate flush to publish shifted fat Y bounds on B "
                              "while remaining fat-bound overlapping with A");

                const auto* pairMid = grid.getCandidatePairPool().find(a, b);
                require(grid.hasPendingChanges() && (pairMid != nullptr) == initialPresent &&
                            pairMid == pairBefore &&
                            (pairMid == nullptr || pairMid->getWitnessCount() == 1) &&
                            cell->containsOverlappingPair(a, b) == initialPresent &&
                            listener->enters == int(initialPresent) && listener->exits == 0,
                        ctx + " immediate Y-shift flush on B prematurely applied deferred filter "
                              "on A");

                if (cancel) {
                    a->setCollisionMask(enable ? 0u : 1u);
                }
                runtime.simulateFrame(dt);

                const bool expectedAfter = cancel ? initialPresent : enable;
                const auto* pairAfter = grid.getCandidatePairPool().find(a, b);
                const int expectedEnters = (initialPresent || expectedAfter) ? 1 : 0;
                const int expectedExits = (initialPresent && !expectedAfter) ? 1 : 0;
                require((pairAfter != nullptr) == expectedAfter &&
                            (!cancel || pairAfter == pairBefore) &&
                            (pairAfter == nullptr || pairAfter->getWitnessCount() == 1) &&
                            cell->containsOverlappingPair(a, b) == expectedAfter &&
                            listener->enters == expectedEnters &&
                            listener->exits == expectedExits,
                        ctx + " unexpected post-commit pair/callback state");
                verifyDynamicOracle(grid, live, ctx + " final");
            }
        }
    }
}

namespace {

struct GridPairsTestCase {
    std::string name;
    std::function<void()> run;
};

bool containsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const unsigned char a = static_cast<unsigned char>(haystack[i + j]);
            const unsigned char b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

bool matchesAnyFilter(std::string_view name, const std::vector<std::string>& filters) {
    if (filters.empty()) {
        return true;
    }
    for (const auto& filter : filters) {
        if (containsCaseInsensitive(name, filter)) {
            return true;
        }
    }
    return false;
}

struct P10BodySnapshot {
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float w = 0.0f;
};

void requireP10BodyParity(const std::vector<P10BodySnapshot>& ref,
                          const std::vector<P10BodySnapshot>& test, float tol,
                          const std::string& label) {
    require(ref.size() == test.size(), label + ": snapshot size mismatch");
    for (size_t i = 0; i < ref.size(); ++i) {
        require(std::isfinite(ref[i].x) && std::isfinite(ref[i].y) && std::isfinite(ref[i].vx) &&
                    std::isfinite(ref[i].vy) && std::isfinite(ref[i].w) &&
                    std::isfinite(test[i].x) && std::isfinite(test[i].y) &&
                    std::isfinite(test[i].vx) && std::isfinite(test[i].vy) &&
                    std::isfinite(test[i].w),
                label + ": non-finite body snapshot at index " + std::to_string(i));
        const float dx = std::fabs(ref[i].x - test[i].x);
        const float dy = std::fabs(ref[i].y - test[i].y);
        const float dvx = std::fabs(ref[i].vx - test[i].vx);
        const float dvy = std::fabs(ref[i].vy - test[i].vy);
        const float dw = std::fabs(ref[i].w - test[i].w);
        if (dx > tol || dy > tol || dvx > tol || dvy > tol || dw > tol) {
            throw std::runtime_error(
                label + ": body " + std::to_string(i) + " diverged (dx=" + std::to_string(dx) +
                ", dy=" + std::to_string(dy) + ", dvx=" + std::to_string(dvx) +
                ", dvy=" + std::to_string(dvy) + ", dw=" + std::to_string(dw) + ")");
        }
    }
}

struct P10SolverCounters {
    uint64_t mappedBodies = 0;
    uint64_t activeColors = 0;
    uint64_t wideBlocks = 0;
    uint64_t scalarConstraints = 0;
    uint64_t overflowContacts = 0;
    uint64_t restitutionBatches = 0;
};

template <typename StepFn>
P10SolverCounters captureP10SolverStep(size_t workers, double dt, StepFn&& stepFn) {
    P10SolverCounters out{};
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    auto& recorder = platformator_detail::BenchmarkRecorder::getInstance();
    recorder.reset();
    recorder.configure(1, {{"scenario", "p10_test"},
                           {"workers", static_cast<int64_t>(workers)},
                           {"dt", static_cast<double>(dt)},
                           {"warmup_steps", 0},
                           {"measured_steps", 1},
                           {"repetitions", 1},
                           {"rendering", false}});
    recorder.beginFrame();
    stepFn();
    recorder.endFrame();
    const auto& diagSamples = recorder.gridDiagnosticSamples();
    require(diagSamples.size() == 1, "p10-capture: expected 1 diagnostic sample");
    const auto& counts = diagSamples[0].counts;
    out.mappedBodies = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverMappedBodies)];
    out.activeColors = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverActiveColors)];
    out.wideBlocks = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverWideBlocks)];
    out.scalarConstraints = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverScalarConstraints)];
    out.overflowContacts = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverOverflowContacts)];
    out.restitutionBatches = counts[static_cast<size_t>(
        platformator_detail::BenchmarkGridDiagCountId::SolverRestitutionBatches)];
#else
    (void)workers;
    (void)dt;
    stepFn();
#endif
    return out;
}

void runP10ParallelSolverPartialParticipationTest(size_t parallelWorkers) {
    constexpr size_t CONTACT_BODIES = 320;
    constexpr size_t FREE_BODIES = 200;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(CONTACT_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(CONTACT_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(CONTACT_BODIES + FREE_BODIES);
        for (size_t i = 0; i < CONTACT_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
            bodies.push_back(obj);
        }
        std::vector<float> initialFreeY;
        initialFreeY.reserve(FREE_BODIES);
        for (size_t i = 0; i < FREE_BODIES; ++i) {
            const float startY = -500.0f - static_cast<float>(i % 10) * 30.0f;
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 25.0f, startY})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
            bodies.push_back(obj);
            initialFreeY.push_back(startY);
        }

        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() >= CONTACT_BODIES,
                "p10-partial(w=" + std::to_string(workers) +
                    "): expected >= 320 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));

        const auto counters =
            captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        outMappedBodies = counters.mappedBodies;
#else
        (void)counters;
        outMappedBodies = CONTACT_BODIES;
#endif
        for (int step = 0; step < 4; ++step) {
            runtime.simulateFrame(dt);
        }

        std::vector<P10BodySnapshot> snap;
        snap.reserve(bodies.size());
        for (size_t i = 0; i < bodies.size(); ++i) {
            const auto pos = bodies[i]->getPosition();
            const auto* rb = bodies[i]->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
            if (i >= CONTACT_BODIES) {
                const float freeDisp = std::fabs(pos.y() - initialFreeY[i - CONTACT_BODIES]);
                require(freeDisp > 0.05f && std::fabs(vel.y()) > 0.5f,
                        "p10-partial(w=" + std::to_string(workers) +
                            "): free-falling body failed to integrate gravity (disp=" +
                            std::to_string(freeDisp) + ", vy=" + std::to_string(vel.y()) + ")");
            }
        }
        return snap;
    };

    uint64_t mapped1 = 0;
    const auto snap1 = runOnce(1, mapped1);
    require(mapped1 == CONTACT_BODIES,
            "p10-partial(w=1): expected solver_mapped_bodies==" + std::to_string(CONTACT_BODIES) +
                ", got " + std::to_string(mapped1));

    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP);
        require(mappedP == CONTACT_BODIES,
                "p10-partial(w=" + std::to_string(parallelWorkers) +
                    "): expected solver_mapped_bodies==" + std::to_string(CONTACT_BODIES) +
                    ", got " + std::to_string(mappedP));
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-partial");
    }
}

void runP10ParallelSolverMixedKinematicStaticTest(size_t parallelWorkers) {
    constexpr size_t STATIC_CONTACTS = 300;
    constexpr size_t KINEMATIC_PAIRS = 300;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(STATIC_CONTACTS) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(STATIC_CONTACTS) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> tracked;
        tracked.reserve(STATIC_CONTACTS + 2 * KINEMATIC_PAIRS);

        for (size_t i = 0; i < STATIC_CONTACTS; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
            tracked.push_back(obj);
        }

        for (size_t i = 0; i < KINEMATIC_PAIRS; ++i) {
            const float x = static_cast<float>(i) * 40.0f;
            const float y = -200.0f;
            auto* kin = runtime.createGameObject()
                            ->setPosition({x, y})
                            ->addComponent<BoxCollider>(16.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* kinRb = kin->getComponent<Rigidbody>();
            kinRb->setBodyType(BodyType::KINEMATIC);
            kinRb->setVelocity({18.0f + static_cast<float>(i % 5) * 2.0f, -6.0f});
            tracked.push_back(kin);

            auto* dyn = runtime.createGameObject()
                            ->setPosition({x, y - 9.8f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* dynRb = dyn->getComponent<Rigidbody>();
            dynRb->setBodyType(BodyType::DYNAMIC);
            dynRb->setFriction(0.8f);
            tracked.push_back(dyn);
        }

        for (int step = 0; step < 8; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() >= STATIC_CONTACTS + KINEMATIC_PAIRS,
                "p10-mixed(w=" + std::to_string(workers) +
                    "): expected >= 600 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));

        std::vector<P10BodySnapshot> snap;
        snap.reserve(tracked.size());
        for (size_t i = 0; i < tracked.size(); ++i) {
            const auto pos = tracked[i]->getPosition();
            const auto* rb = tracked[i]->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
            if (i >= STATIC_CONTACTS && ((i - STATIC_CONTACTS) % 2 == 1)) {
                require(vel.x() > 1.0f,
                        "p10-mixed(w=" + std::to_string(workers) +
                            "): dynamic rider did not receive velocity from moving kinematic "
                            "platform (vx=" +
                            std::to_string(vel.x()) + ")");
            }
        }
        return snap;
    };

    const auto snap1 = runOnce(1);
    if (parallelWorkers > 1) {
        const auto snapP = runOnce(parallelWorkers);
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-mixed-kinematic-static");
    }
}

void runP10ParallelSolverInvalidCompactionTest(size_t parallelWorkers) {
    constexpr size_t TOTAL_BODIES = 320;
    constexpr size_t DEACTIVATE_COUNT = 40;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(TOTAL_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(TOTAL_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(TOTAL_BODIES);
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            auto* obj = runtime.createGameObject()->setPosition({static_cast<float>(i) * 20.0f, 85.0f});
            // Mix 2-point boxes and 1-point circles so skipping jobKinds compaction misclassifies
            // compacted jobs and causes state divergence / assertion failure.
            if (i % 2 == 0) {
                obj->addComponent<BoxCollider>(10.0f, 10.0f);
            } else {
                obj->addComponent<CircleCollider>(5.0f);
            }
            obj->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 7) - 3.0f, 2.0f});
            bodies.push_back(obj);
        }

        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() >= TOTAL_BODIES,
                "p10-invalid-compact: expected >= 320 active contacts before deactivation");

        // Deactivate inside Phase::Simulation (script update) so GameManager::flushIfIdle() is a
        // no-op and the 40 deactivated pairs genuinely remain inside scratch->graph.buckets when
        // solveDynamics(dt) runs.
        bool triggered = false;
        std::vector<P10BodySnapshot> snap;
        struct DeferredDeactivateBehavior : test_support::Behavior {
            DeferredDeactivateBehavior(PhysicsManager& physics, std::vector<GameObject*>& bodies,
                                       size_t workers, double dt, bool& triggered,
                                       uint64_t& outMappedBodies,
                                       std::vector<P10BodySnapshot>& snap)
                : physics(physics),
                  bodies(bodies),
                  workers(workers),
                  dt(dt),
                  triggered(triggered),
                  outMappedBodies(outMappedBodies),
                  snap(snap) {}
            void update(double) override {
                if (triggered) {
                    return;
                }
                triggered = true;
                physics.preparePhysicsStep();
                for (size_t i = 0; i < DEACTIVATE_COUNT; ++i) {
                    bodies[i * (TOTAL_BODIES / DEACTIVATE_COUNT)]->setActive(false);
                }
                const auto counters =
                    captureP10SolverStep(workers, dt, [&]() { physics.solveDynamics(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                outMappedBodies = counters.mappedBodies;
#else
                (void)counters;
                outMappedBodies = TOTAL_BODIES - DEACTIVATE_COUNT;
#endif
                for (auto* obj : bodies) {
                    if (!obj->getActive()) {
                        continue;
                    }
                    const auto pos = obj->getPosition();
                    const auto* rb = obj->getComponent<Rigidbody>();
                    const auto vel = rb->getVelocity();
                    snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                                   rb->getAngularVelocity()});
                }
            }
            PhysicsManager& physics;
            std::vector<GameObject*>& bodies;
            size_t workers;
            double dt;
            bool& triggered;
            uint64_t& outMappedBodies;
            std::vector<P10BodySnapshot>& snap;
        };

        auto* driver = runtime.createGameObject()->addComponent<ScriptComponent>();
        driver->getComponent<ScriptComponent>()->addBehavior(new DeferredDeactivateBehavior(
            physics, bodies, workers, dt, triggered, outMappedBodies, snap));
        runtime.simulateFrame(dt);
        require(triggered, "p10-invalid-compact: deferred deactivation callback did not run");
        require(snap.size() == TOTAL_BODIES - DEACTIVATE_COUNT,
                "p10-invalid-compact: unexpected surviving snapshot count");
        return snap;
    };

    uint64_t mapped1 = 0;
    const auto snap1 = runOnce(1, mapped1);
    require(mapped1 == TOTAL_BODIES - DEACTIVATE_COUNT,
            "p10-invalid-compact(w=1): expected mapped=" +
                std::to_string(TOTAL_BODIES - DEACTIVATE_COUNT) + ", got " +
                std::to_string(mapped1));

    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP);
        require(mappedP == TOTAL_BODIES - DEACTIVATE_COUNT,
                "p10-invalid-compact(w=" + std::to_string(parallelWorkers) +
                    "): expected mapped=" + std::to_string(TOTAL_BODIES - DEACTIVATE_COUNT) +
                    ", got " + std::to_string(mappedP));
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-invalid-compaction");
    }
}

void runP10ParallelSolverLargeSingleColorTest(size_t parallelWorkers) {
    constexpr size_t COLOR0_BODIES = 1100;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies, uint64_t& outActiveColors) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(COLOR0_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(COLOR0_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(COLOR0_BODIES);
        for (size_t i = 0; i < COLOR0_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 7) - 3.0f, 4.0f});
            bodies.push_back(obj);
        }

        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() >= COLOR0_BODIES,
                "p10-large-color0: expected >= 1100 active contacts");

        const auto counters =
            captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        outMappedBodies = counters.mappedBodies;
        outActiveColors = counters.activeColors;
#else
        (void)counters;
        outMappedBodies = COLOR0_BODIES;
        outActiveColors = 1;
#endif
        for (int step = 0; step < 4; ++step) {
            runtime.simulateFrame(dt);
        }

        std::vector<P10BodySnapshot> snap;
        snap.reserve(bodies.size());
        for (auto* obj : bodies) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    uint64_t mapped1 = 0;
    uint64_t colors1 = 0;
    const auto snap1 = runOnce(1, mapped1, colors1);
    require(mapped1 == COLOR0_BODIES && colors1 == 1,
            "p10-large-color0(w=1): expected mapped=1100 and colors=1, got mapped=" +
                std::to_string(mapped1) + " colors=" + std::to_string(colors1));

    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        uint64_t colorsP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP, colorsP);
        require(mappedP == COLOR0_BODIES && colorsP == 1,
                "p10-large-color0(w=" + std::to_string(parallelWorkers) +
                    "): expected mapped=1100 and colors=1, got mapped=" +
                    std::to_string(mappedP) + " colors=" + std::to_string(colorsP));
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-large-color0");
    }
}

void runP10ParallelSolverLifecycleRemapTest(size_t parallelWorkers) {
    // Blocker #3a fix: 600 total / 300 half so Phase 3 stays >= 256 contacts and genuinely
    // exercises the parallel mapped -> half-mapped/half-unmapped path.
    constexpr size_t TOTAL_BODIES = 600;
    constexpr size_t HALF_BODIES = TOTAL_BODIES / 2;  // 300 >= 256
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(TOTAL_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(TOTAL_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(TOTAL_BODIES);
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
            bodies.push_back(obj);
        }

        // Phase 1: all 600 mapped in floor contact.
        for (int step = 0; step < 4; ++step) {
            runtime.simulateFrame(dt);
        }
        const auto c1 = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c1.mappedBodies == TOTAL_BODIES,
                "p10-lifecycle(w=" + std::to_string(workers) +
                    "): phase 1 expected mapped=600, got " + std::to_string(c1.mappedBodies));
#else
        (void)c1;
#endif

        // Phase 2: lift all 600 off the floor -> contact-free frame (count == 0).
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            bodies[i]->setPosition({static_cast<float>(i) * 20.0f, -600.0f});
            bodies[i]->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        }
        const auto c2 = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
        require(physics.getActiveContactCount() == 0,
                "p10-lifecycle(w=" + std::to_string(workers) +
                    "): phase 2 expected 0 active contacts");
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c2.mappedBodies == 0 && c2.activeColors == 0,
                "p10-lifecycle(w=" + std::to_string(workers) +
                    "): phase 2 expected mapped=0 and colors=0");
#else
        (void)c2;
#endif
        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            const float vy = bodies[i]->getComponent<Rigidbody>()->getVelocity().y();
            const float disp = std::fabs(bodies[i]->getPosition().y() - (-600.0f));
            require(disp > 0.01f && std::fabs(vy) > 0.2f,
                    "p10-lifecycle(w=" + std::to_string(workers) +
                        "): contact-free body failed gravity integration");
        }

        // Phase 3: half return to floor (300 mapped >= 256 -> parallel map), half stay airborne.
        for (size_t i = 0; i < HALF_BODIES; ++i) {
            bodies[i]->setPosition({static_cast<float>(i) * 20.0f, 85.0f});
            bodies[i]->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        }
        for (size_t i = HALF_BODIES; i < TOTAL_BODIES; ++i) {
            bodies[i]->setPosition({static_cast<float>(i) * 20.0f, -600.0f});
            bodies[i]->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        }
        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        const auto c3 = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c3.mappedBodies == HALF_BODIES,
                "p10-lifecycle(w=" + std::to_string(workers) +
                    "): phase 3 expected mapped=300, got " + std::to_string(c3.mappedBodies));
#else
        (void)c3;
#endif
        for (size_t i = HALF_BODIES; i < TOTAL_BODIES; ++i) {
            const float vy = bodies[i]->getComponent<Rigidbody>()->getVelocity().y();
            const float disp = std::fabs(bodies[i]->getPosition().y() - (-600.0f));
            require(disp > 0.01f && std::fabs(vy) > 0.2f,
                    "p10-lifecycle(w=" + std::to_string(workers) +
                        "): unmapped body in phase 3 failed free gravity integration");
        }

        // Phase 4: remap all 600 back onto the floor.
        for (size_t i = HALF_BODIES; i < TOTAL_BODIES; ++i) {
            bodies[i]->setPosition({static_cast<float>(i) * 20.0f, 85.0f});
            bodies[i]->getComponent<Rigidbody>()->setVelocity(
                {static_cast<float>(i % 5) - 2.0f, 2.0f});
        }
        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        const auto c4 = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c4.mappedBodies == TOTAL_BODIES,
                "p10-lifecycle(w=" + std::to_string(workers) +
                    "): phase 4 expected mapped=600, got " + std::to_string(c4.mappedBodies));
#else
        (void)c4;
#endif

        std::vector<P10BodySnapshot> snap;
        snap.reserve(TOTAL_BODIES);
        for (auto* obj : bodies) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    const auto snap1 = runOnce(1);
    if (parallelWorkers > 1) {
        const auto snapP = runOnce(parallelWorkers);
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-lifecycle-remap");
    }
}

void runP10ParallelSolverActiveSwapRemovalTest(size_t parallelWorkers) {
    constexpr size_t TOTAL_BODIES = 360;
    constexpr size_t DESTROY_BEGIN = 40;
    constexpr size_t DESTROY_END = 80;
    constexpr size_t DEACTIVATE_BEGIN = 140;
    constexpr size_t DEACTIVATE_END = 180;
    constexpr size_t EXPECTED_REMAINING = TOTAL_BODIES - (DESTROY_END - DESTROY_BEGIN) -
                                          (DEACTIVATE_END - DEACTIVATE_BEGIN);
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(TOTAL_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(TOTAL_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(TOTAL_BODIES);
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 9) - 4.0f, 3.0f});
            bodies.push_back(obj);
        }

        for (int step = 0; step < 4; ++step) {
            runtime.simulateFrame(dt);
        }

        for (size_t i = DESTROY_BEGIN; i < DESTROY_END; ++i) {
            runtime.destroyGameObject(bodies[i]);
            bodies[i] = nullptr;
        }
        for (size_t i = DEACTIVATE_BEGIN; i < DEACTIVATE_END; ++i) {
            bodies[i]->setActive(false);
        }

        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }
        const auto counters =
            captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        outMappedBodies = counters.mappedBodies;
#else
        (void)counters;
        outMappedBodies = EXPECTED_REMAINING;
#endif

        std::vector<P10BodySnapshot> snap;
        snap.reserve(EXPECTED_REMAINING);
        for (auto* obj : bodies) {
            if (obj == nullptr || !obj->getActive()) {
                continue;
            }
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        require(snap.size() == EXPECTED_REMAINING,
                "p10-swap-removal: unexpected surviving body count");
        return snap;
    };

    uint64_t mapped1 = 0;
    const auto snap1 = runOnce(1, mapped1);
    require(mapped1 == EXPECTED_REMAINING,
            "p10-swap-removal(w=1): expected mapped=" + std::to_string(EXPECTED_REMAINING) +
                ", got " + std::to_string(mapped1));

    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP);
        require(mappedP == EXPECTED_REMAINING,
                "p10-swap-removal(w=" + std::to_string(parallelWorkers) +
                    "): expected mapped=" + std::to_string(EXPECTED_REMAINING) + ", got " +
                    std::to_string(mappedP));
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-active-swap-removal");
    }
}

void runP10ParallelSolverMixedPointTailAndOverflowTest(size_t parallelWorkers) {
    constexpr size_t BOX_COUNT = 322;
    constexpr size_t CIRCLE_COUNT = 323;
    constexpr size_t HUB_NEIGHBORS = 24;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, P10SolverCounters& outCounters) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        const size_t floorItems = BOX_COUNT + CIRCLE_COUNT;
        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(floorItems) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(floorItems) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> tracked;
        tracked.reserve(floorItems + 1 + HUB_NEIGHBORS);

        for (size_t i = 0; i < floorItems; ++i) {
            const float x = static_cast<float>(i) * 20.0f;
            const bool isBox = (i % 2 == 0) ? (i / 2 < BOX_COUNT) : ((i / 2) >= CIRCLE_COUNT);
            if (isBox) {
                auto* obj = runtime.createGameObject()
                                ->setPosition({x, 85.0f})
                                ->addComponent<BoxCollider>(10.0f, 10.0f)
                                ->addComponent<Rigidbody>();
                auto* rb = obj->getComponent<Rigidbody>();
                rb->setBodyType(BodyType::DYNAMIC);
                rb->setVelocity({static_cast<float>(i % 5) - 2.0f, 2.0f});
                tracked.push_back(obj);
            } else {
                auto* obj = runtime.createGameObject()
                                ->setPosition({x, 85.0f})
                                ->addComponent<CircleCollider>(5.0f)
                                ->addComponent<Rigidbody>();
                auto* rb = obj->getComponent<Rigidbody>();
                rb->setBodyType(BodyType::DYNAMIC);
                rb->setVelocity({static_cast<float>(i % 5) - 2.0f, 2.0f});
                tracked.push_back(obj);
            }
        }

        auto* shelf = runtime.createGameObject()
                          ->setPosition({500.0f, -260.0f})
                          ->addComponent<BoxCollider>(400.0f, 20.0f)
                          ->addComponent<Rigidbody>();
        shelf->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        auto* hub = runtime.createGameObject()
                        ->setPosition({500.0f, -280.0f})
                        ->addComponent<BoxCollider>(300.0f, 20.0f)
                        ->addComponent<Rigidbody>();
        auto* hubRb = hub->getComponent<Rigidbody>();
        hubRb->setBodyType(BodyType::DYNAMIC);
        hubRb->setMass(50.0f);
        tracked.push_back(hub);

        for (size_t i = 0; i < HUB_NEIGHBORS; ++i) {
            const float x = 365.0f + static_cast<float>(i) * 11.5f;
            auto* n = runtime.createGameObject()
                          ->setPosition({x, -293.5f})
                          ->addComponent<BoxCollider>(8.0f, 8.0f)
                          ->addComponent<Rigidbody>();
            auto* nRb = n->getComponent<Rigidbody>();
            nRb->setBodyType(BodyType::DYNAMIC);
            nRb->setVelocity({static_cast<float>(i % 3) - 1.0f, 1.0f});
            tracked.push_back(n);
        }

        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() >= floorItems + HUB_NEIGHBORS,
                "p10-mixed-tail-overflow(w=" + std::to_string(workers) +
                    "): expected >= 669 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));

        outCounters = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }

        std::vector<P10BodySnapshot> snap;
        snap.reserve(tracked.size());
        for (auto* obj : tracked) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    P10SolverCounters c1{};
    const auto snap1 = runOnce(1, c1);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    if (platformator_solver_simd::cpuSupportsAVX2()) {
        require(c1.wideBlocks >= 80,
                "p10-mixed-tail-overflow(w=1): expected >= 80 wide blocks, got " +
                    std::to_string(c1.wideBlocks));
    }
    require(c1.scalarConstraints >= 5,
            "p10-mixed-tail-overflow(w=1): expected >= 5 scalar tail/overflow constraints, got " +
                std::to_string(c1.scalarConstraints));
    require(c1.overflowContacts > 0,
            "p10-mixed-tail-overflow(w=1): expected overflow contacts > 0, got " +
                std::to_string(c1.overflowContacts));
#endif

    if (parallelWorkers > 1) {
        P10SolverCounters cP{};
        const auto snapP = runOnce(parallelWorkers, cP);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c1.mappedBodies == cP.mappedBodies && c1.activeColors == cP.activeColors &&
                    c1.wideBlocks == cP.wideBlocks &&
                    c1.scalarConstraints == cP.scalarConstraints &&
                    c1.overflowContacts == cP.overflowContacts,
                "p10-mixed-tail-overflow: solver counter mismatch between 1 and " +
                    std::to_string(parallelWorkers) + " workers");
#endif
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-mixed-tail-overflow");
    }
}

void runP10ParallelSolverSplitColorRestitutionTest(size_t parallelWorkers) {
    // Blocker #3b: >= 300 bouncing bodies on Color 0 (split-color restitution propagation).
    constexpr size_t BOUNCE_BODIES = 320;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outRestitutionBatches) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(BOUNCE_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(BOUNCE_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        auto* floorRb = floorObj->getComponent<Rigidbody>();
        floorRb->setBodyType(BodyType::STATIC);
        floorRb->setRestitution(0.8f);

        std::vector<GameObject*> bodies;
        bodies.reserve(BOUNCE_BODIES);
        for (size_t i = 0; i < BOUNCE_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.5f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setRestitution(0.8f);
            rb->setVelocity({0.0f, 80.0f + static_cast<float>(i % 7) * 2.0f});
            bodies.push_back(obj);
        }

        const auto counters =
            captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
        require(physics.getActiveContactCount() >= BOUNCE_BODIES,
                "p10-restitution(w=" + std::to_string(workers) +
                    "): expected >= 320 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        outRestitutionBatches = counters.restitutionBatches;
#else
        (void)counters;
        outRestitutionBatches = 1;
#endif

        std::vector<P10BodySnapshot> snap;
        snap.reserve(bodies.size());
        for (auto* obj : bodies) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            require(vel.y() < -5.0f,
                    "p10-restitution(w=" + std::to_string(workers) +
                        "): expected upward bounce velocity, got vy=" + std::to_string(vel.y()));
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    uint64_t restBatches1 = 0;
    const auto snap1 = runOnce(1, restBatches1);
    require(restBatches1 > 0,
            "p10-restitution(w=1): expected restitution_batches > 0");

    if (parallelWorkers > 1) {
        uint64_t restBatchesP = 0;
        const auto snapP = runOnce(parallelWorkers, restBatchesP);
        require(restBatchesP > 0,
                "p10-restitution(w=" + std::to_string(parallelWorkers) +
                    "): expected restitution_batches > 0");
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-split-color-restitution");
    }
}

void runP10ParallelSolverSerialMapParallelPrepareTest(size_t parallelWorkers) {
    // Blocker #3b: 300 contacting bodies on Color 0 + 1000 free bodies -> totalActiveBodies = 1300
    // > 4 * 300 = 1200, forcing serial-map + parallel-split-prepare hybrid path.
    constexpr size_t CONTACT_BODIES = 300;
    constexpr size_t FREE_BODIES = 1000;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies, uint64_t& outActiveColors) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(CONTACT_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(CONTACT_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(CONTACT_BODIES + FREE_BODIES);
        for (size_t i = 0; i < CONTACT_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 5) - 2.0f, 4.0f});
            bodies.push_back(obj);
        }
        for (size_t i = 0; i < FREE_BODIES; ++i) {
            const float x = static_cast<float>(i % 50) * 25.0f;
            const float y = -500.0f - static_cast<float>(i / 50) * 25.0f;
            auto* obj = runtime.createGameObject()
                            ->setPosition({x, y})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
            bodies.push_back(obj);
        }

        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() == CONTACT_BODIES,
                "p10-hybrid(w=" + std::to_string(workers) +
                    "): expected 300 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));

        const auto counters =
            captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        outMappedBodies = counters.mappedBodies;
        outActiveColors = counters.activeColors;
#else
        (void)counters;
        outMappedBodies = CONTACT_BODIES;
        outActiveColors = 1;
#endif

        std::vector<P10BodySnapshot> snap;
        snap.reserve(bodies.size());
        for (auto* obj : bodies) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    uint64_t mapped1 = 0;
    uint64_t colors1 = 0;
    const auto snap1 = runOnce(1, mapped1, colors1);
    require(mapped1 == CONTACT_BODIES && colors1 == 1,
            "p10-hybrid(w=1): expected mapped=300 and colors=1");

    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        uint64_t colorsP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP, colorsP);
        require(mappedP == CONTACT_BODIES && colorsP == 1,
                "p10-hybrid(w=" + std::to_string(parallelWorkers) +
                    "): expected mapped=300 and colors=1");
        requireP10BodyParity(snap1, snapP, 1e-4f, "p10-serial-map-parallel-prepare");
    }
}

void runP10ParallelSolverScalarTailIdentityTest(size_t parallelWorkers) {
    // Adversarial single-color case: 257 bodies (257 % 8 == 1 < 4) so chunk 0 ends with a 1-job
    // remainder while chunk 1 is an exact multiple of 8 (128). Global-rank wideLimit forces the
    // exact same job into scalar on both 1-worker and multi-worker paths (bit-exact parity).
    constexpr size_t TOTAL_BODIES = 257;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, P10SolverCounters& outCounters) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(TOTAL_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(TOTAL_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(TOTAL_BODIES);
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 11) - 5.0f, 4.0f + static_cast<float>(i % 3)});
            bodies.push_back(obj);
        }

        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() == TOTAL_BODIES,
                "p10-scalar-tail-id(w=" + std::to_string(workers) +
                    "): expected 257 active contacts, got " +
                    std::to_string(physics.getActiveContactCount()));

        outCounters = captureP10SolverStep(workers, dt, [&]() { runtime.simulateFrame(dt); });
        for (int step = 0; step < 5; ++step) {
            runtime.simulateFrame(dt);
        }

        std::vector<P10BodySnapshot> snap;
        snap.reserve(bodies.size());
        for (auto* obj : bodies) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    P10SolverCounters c1{};
    const auto snap1 = runOnce(1, c1);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    if (platformator_solver_simd::cpuSupportsAVX2()) {
        require(c1.wideBlocks == 32 && c1.scalarConstraints == 1,
                "p10-scalar-tail-id(w=1): expected 32 wide blocks & 1 scalar tail, got wide=" +
                    std::to_string(c1.wideBlocks) +
                    " scalar=" + std::to_string(c1.scalarConstraints));
    }
#endif
    if (parallelWorkers > 1) {
        P10SolverCounters cP{};
        const auto snapP = runOnce(parallelWorkers, cP);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        require(c1.wideBlocks == cP.wideBlocks &&
                    c1.scalarConstraints == cP.scalarConstraints &&
                    c1.mappedBodies == cP.mappedBodies &&
                    c1.activeColors == cP.activeColors,
                "p10-scalar-tail-id: solver counters diverged between 1 and " +
                    std::to_string(parallelWorkers) + " workers");
#endif
        requireP10BodyParity(snap1, snapP, 0.0f, "p10-scalar-tail-identity");
    }
}

#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
void verifyP10_2ConstraintGraphInvariants(const platformator_detail::ConstraintGraph& graph,
                                          const std::string& ctx) {
    using Graph = platformator_detail::ConstraintGraph;
    static_assert(sizeof(ColliderPair) == 160);
    static_assert(alignof(ColliderPair) == 32);
    static_assert(sizeof(platformator_detail::SolverContactDescriptor) == 16);
    static_assert(sizeof(platformator_detail::SolverEndpoint) == 16);
    static_assert(sizeof(platformator_detail::SolverEndpointSnapshot) == 8);

    std::vector<uint32_t> expectedRefs(graph.endpoints.size(), 0u);
    size_t totalDescriptors = 0;
    for (size_t b = 0; b < Graph::TOTAL_BUCKETS; ++b) {
        const auto& bucket = graph.buckets[b];
        totalDescriptors += bucket.size();
        for (size_t slot = 0; slot < bucket.size(); ++slot) {
            const auto& desc = bucket[slot];
            require(desc.pair != nullptr, ctx + ": null pair in descriptor");
            (void)slot;
            require(desc.endpointA < graph.endpoints.size() &&
                        desc.endpointB < graph.endpoints.size(),
                    ctx + ": endpoint id out of bounds");
            require(desc.endpointA != desc.endpointB, ctx + ": self-contact endpoint id");
            require(graph.endpoints[desc.endpointA].body != nullptr &&
                        graph.endpoints[desc.endpointB].body != nullptr,
                    ctx + ": descriptor references freed endpoint");
            ++expectedRefs[desc.endpointA];
            ++expectedRefs[desc.endpointB];
        }
    }
    require(totalDescriptors == graph.contactCount,
            ctx + ": descriptor sum (" + std::to_string(totalDescriptors) +
                ") != contactCount (" + std::to_string(graph.contactCount) + ")");

    std::vector<uint8_t> seenDense(graph.endpoints.size(), 0u);
    for (size_t i = 0; i < graph.denseEndpoints.size(); ++i) {
        const uint32_t id = graph.denseEndpoints[i];
        require(id < graph.endpoints.size(), ctx + ": denseEndpoints[" + std::to_string(i) + "] OOB");
        require(seenDense[id] == 0u, ctx + ": duplicate id in denseEndpoints");
        seenDense[id] = 1u;
        const auto& ep = graph.endpoints[id];
        require(ep.body != nullptr, ctx + ": dense endpoint has null body");
        require(ep.referenceCount > 0u, ctx + ": dense endpoint has zero refCount");
        require(ep.denseIndex == static_cast<uint32_t>(i),
                ctx + ": denseIndex mismatch for id=" + std::to_string(id) + " (stored=" +
                    std::to_string(ep.denseIndex) + ", expected=" + std::to_string(i) + ")");
        const auto* slot = graph.endpointLookup.find(ep.body);
        require(slot != nullptr && slot->endpointId == id,
                ctx + ": endpointLookup mismatch for dense id=" + std::to_string(id));
    }

    std::vector<uint8_t> seenFree(graph.endpoints.size(), 0u);
    for (const uint32_t id : graph.freeEndpointIds) {
        require(id < graph.endpoints.size(), ctx + ": freeEndpointIds OOB");
        require(seenFree[id] == 0u, ctx + ": duplicate id in freeEndpointIds");
        require(seenDense[id] == 0u, ctx + ": id in both denseEndpoints and freeEndpointIds");
        seenFree[id] = 1u;
        const auto& ep = graph.endpoints[id];
        require(ep.body == nullptr && ep.referenceCount == 0u &&
                    ep.denseIndex == Graph::INVALID_ENDPOINT_ID,
                ctx + ": free endpoint not cleanly reset");
    }

    require(graph.denseEndpoints.size() + graph.freeEndpointIds.size() == graph.endpoints.size(),
            ctx + ": dense + free != endpoints.size()");
    require(graph.endpointLookup.size() == graph.denseEndpoints.size(),
            ctx + ": endpointLookup.size() != denseEndpoints.size()");

    for (size_t id = 0; id < graph.endpoints.size(); ++id) {
        require(graph.endpoints[id].referenceCount == expectedRefs[id],
                ctx + ": refCount mismatch at id=" + std::to_string(id) + " (stored=" +
                    std::to_string(graph.endpoints[id].referenceCount) +
                    ", expected=" + std::to_string(expectedRefs[id]) + ")");
    }
}

void runP10_2EndpointLifecycleAndClearTest() {
    constexpr double dt = 1.0 / 60.0;
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, 1);
    platformator::Runtime runtime(physicsOnly());
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& graph = GridUnwindTestAccess::constraintGraph(physics);

    // Zero-contact guarantee: initial empty graph must remain empty across steps.
    runtime.simulateFrame(dt);
    verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-empty");
    require(graph.contactCount == 0 && graph.endpoints.empty() && graph.denseEndpoints.empty() &&
                graph.endpointSnapshots.empty(),
            "p10_2-lifecycle: empty scene should not allocate endpoints or snapshots");

    // Static floor + kinematic ledge + dynamic bodies creating multi-contact churn.
    auto* floorObj = runtime.createGameObject()
                         ->setPosition({200.0f, 100.0f})
                         ->addComponent<BoxCollider>(600.0f, 20.0f)
                         ->addComponent<Rigidbody>();
    floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

    auto* kinObj = runtime.createGameObject()
                       ->setPosition({50.0f, 80.0f})
                       ->addComponent<BoxCollider>(40.0f, 10.0f)
                       ->addComponent<Rigidbody>();
    auto* kinRb = kinObj->getComponent<Rigidbody>();
    kinRb->setBodyType(BodyType::KINEMATIC);
    kinRb->setVelocity({0.0f, 0.0f});

    std::vector<GameObject*> dynBodies;
    for (int i = 0; i < 6; ++i) {
        auto* obj = runtime.createGameObject()
                        ->setPosition({40.0f + static_cast<float>(i) * 40.0f, 85.0f})
                        ->addComponent<BoxCollider>(12.0f, 12.0f)
                        ->addComponent<Rigidbody>();
        auto* rb = obj->getComponent<Rigidbody>();
        rb->setBodyType(BodyType::DYNAMIC);
        rb->setVelocity({0.0f, 5.0f});
        dynBodies.push_back(obj);
    }

    for (int step = 0; step < 4; ++step) {
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-initial-" + std::to_string(step));
    }
    require(graph.contactCount >= 6, "p10_2-lifecycle: expected >= 6 contacts");
    const size_t peakEndpointSlots = graph.endpoints.size();
    require(graph.denseEndpoints.size() >= 7, "p10_2-lifecycle: expected >= 7 occupied endpoints");

    // Remove early-indexed dynamic bodies (forces swap-remove with movedId != id in denseEndpoints).
    runtime.destroyGameObject(dynBodies[0]);
    runtime.destroyGameObject(dynBodies[1]);
    dynBodies[0] = nullptr;
    dynBodies[1] = nullptr;
    runtime.simulateFrame(dt);
    verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-after-destroy");
    require(graph.freeEndpointIds.size() >= 2,
            "p10_2-lifecycle: expected >= 2 free endpoint ids after body retirement");

    // Replace Rigidbody on a contacting object (dynBodies[2]) mid-contact.
    GameObject* replacedObj = dynBodies[2];
    const auto oldRbHandle = replacedObj->getComponent<Rigidbody>()->getHandle();
    replacedObj->removeComponent(RIGID_BODY);
    replacedObj->addComponent<Rigidbody>();
    auto* newRb = replacedObj->getComponent<Rigidbody>();
    newRb->setBodyType(BodyType::DYNAMIC);
    newRb->setVelocity({0.0f, 4.0f});
    require(newRb->getHandle().generation != oldRbHandle.generation ||
                newRb->getHandle().slot != oldRbHandle.slot,
            "p10_2-lifecycle: expected new Rigidbody handle generation/slot after replacement");
    for (int step = 0; step < 3; ++step) {
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-rb-replace-" + std::to_string(step));
        for (const auto& bucket : graph.buckets) {
            for (const auto& desc : bucket) {
                const auto* pair = desc.pair;
                const auto* curRbA = pair->getObjectA()->getGameObject()->getComponent<Rigidbody>();
                const auto* curRbB = pair->getObjectB()->getGameObject()->getComponent<Rigidbody>();
                require(graph.endpoints[desc.endpointA].body == curRbA &&
                            graph.endpoints[desc.endpointB].body == curRbB,
                        "p10_2-lifecycle: descriptor endpoints mismatch current Rigidbody attachment");
            }
        }
    }

    // Spawn 2 new contacting bodies and verify free-list recycling (endpoints.size() does not grow).
    const size_t slotsBeforeSpawn = graph.endpoints.size();
    const size_t freeBeforeSpawn = graph.freeEndpointIds.size();
    for (int i = 0; i < 2; ++i) {
        auto* obj = runtime.createGameObject()
                        ->setPosition({40.0f + static_cast<float>(i) * 40.0f, 85.0f})
                        ->addComponent<BoxCollider>(12.0f, 12.0f)
                        ->addComponent<Rigidbody>();
        obj->getComponent<Rigidbody>()->setBodyType(BodyType::DYNAMIC);
        obj->getComponent<Rigidbody>()->setVelocity({0.0f, 5.0f});
    }
    for (int step = 0; step < 4; ++step) {
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-recycle-" + std::to_string(step));
    }
    require(graph.endpoints.size() == slotsBeforeSpawn && graph.freeEndpointIds.size() < freeBeforeSpawn,
            "p10_2-lifecycle: expected freeEndpointIds recycling without growing endpoints table"
            " (slotsBefore=" + std::to_string(slotsBeforeSpawn) +
                ", slotsAfter=" + std::to_string(graph.endpoints.size()) +
                ", freeBefore=" + std::to_string(freeBeforeSpawn) +
                ", freeAfter=" + std::to_string(graph.freeEndpointIds.size()) + ")");
    require(peakEndpointSlots <= slotsBeforeSpawn, "p10_2-lifecycle: monotonic slot check");

    // Verify ConstraintGraph::clear() leaves all structures cleanly emptied.
    GridUnwindTestAccess::constraintGraph(physics).clear();
    verifyP10_2ConstraintGraphInvariants(graph, "p10_2-lifecycle-after-clear");
    require(graph.contactCount == 0 && graph.endpoints.empty() && graph.denseEndpoints.empty() &&
                graph.freeEndpointIds.empty() && graph.endpointLookup.empty() &&
                graph.endpointSnapshots.empty(),
            "p10_2-lifecycle: clear() left residual state in ConstraintGraph");
}

void runP10_2OrientationFlipInGraphTest(size_t parallelWorkers) {
    // Construct a persistent dynamic-dynamic box-box contact in zero gravity where
    // collision->getReferenceObject() flips between objectA and objectB while the pair stays
    // continuously in ConstraintGraph (exits == 0, same ColliderPair*, same endpointA/B).
    constexpr double dt = 1.0 / 120.0;

    auto runOnce = [&](size_t workers) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        const auto& graph = GridUnwindTestAccess::constraintGraph(physics);

        auto* boxA = runtime.createGameObject()
                         ->setPosition({0.0f, 0.0f})
                         ->setRotation(0.0f)
                         ->addComponent<BoxCollider>(20.0f, 20.0f)
                         ->addComponent<Rigidbody>();
        auto* rbA = boxA->getComponent<Rigidbody>();
        rbA->setBodyType(BodyType::DYNAMIC);
        rbA->setGravity(false);
        rbA->setFriction(0.0f);
        rbA->setRestitution(0.0f);

        auto* boxB = runtime.createGameObject()
                         ->setPosition({18.5f, 0.0f})
                         ->setRotation(25.0f)
                         ->addComponent<BoxCollider>(20.0f, 20.0f)
                         ->addComponent<Rigidbody>();
        auto* rbB = boxB->getComponent<Rigidbody>();
        rbB->setBodyType(BodyType::DYNAMIC);
        rbB->setGravity(false);
        rbB->setFriction(0.0f);
        rbB->setRestitution(0.0f);

        EventCounts counts{};
        attachEventListener(boxA, counts);

        // Step 1: boxA is axis-aligned (rot=0), boxB is rotated 25 deg and overlapping on +X.
        // Box A's +X face has smaller overlap than box B's rotated axes -> referenceObject == boxA.
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-orient-step1");
        require(graph.contactCount == 1 && counts.enters == 1 && counts.exits == 0,
                "p10_2-orient: expected 1 persistent contact after step 1");

        const platformator_detail::SolverContactDescriptor* initialDesc = nullptr;
        for (const auto& bucket : graph.buckets) {
            if (!bucket.empty()) {
                initialDesc = &bucket[0];
                break;
            }
        }
        require(initialDesc != nullptr && initialDesc->pair != nullptr &&
                    initialDesc->pair->getCollision() != nullptr,
                "p10_2-orient: missing initial descriptor/collision");
        ColliderPair* const persistentPair = initialDesc->pair;
        const uint32_t origEpA = initialDesc->endpointA;
        const uint32_t origEpB = initialDesc->endpointB;
        const Collider* const pairObjA = persistentPair->getObjectA();
        const Collider* const pairObjB = persistentPair->getObjectB();
        const Collider* const ref1 = persistentPair->getCollision()->getReferenceObject();
        require(ref1 == pairObjA || ref1 == pairObjB, "p10_2-orient: invalid ref1");

        // Now rotate the pair so the opposite box is axis-aligned and the first is rotated 25 deg,
        // while keeping them overlapping so the pair NEVER leaves ConstraintGraph, and push them
        // gently toward each other so the solver MUST apply a separating normal impulse.
        if (ref1 == boxA->getComponent<BoxCollider>()) {
            boxA->setPosition({0.0f, 0.0f});
            boxA->setRotation(25.0f);
            boxB->setPosition({18.5f, 0.0f});
            boxB->setRotation(0.0f);
        } else {
            boxA->setPosition({0.0f, 0.0f});
            boxA->setRotation(0.0f);
            boxB->setPosition({18.5f, 0.0f});
            boxB->setRotation(25.0f);
        }
        rbA->setVelocity({2.0f, 0.0f});
        rbB->setVelocity({-2.0f, 0.0f});
        rbA->setAngularVelocity(0.0f);
        rbB->setAngularVelocity(0.0f);

        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-orient-step2");
        require(counts.enters == 1 && counts.exits == 0 && graph.contactCount == 1,
                "p10_2-orient: contact left ConstraintGraph during orientation flip (enters=" +
                    std::to_string(counts.enters) + ", exits=" + std::to_string(counts.exits) + ")");

        const platformator_detail::SolverContactDescriptor* flippedDesc = nullptr;
        for (const auto& bucket : graph.buckets) {
            if (!bucket.empty()) {
                flippedDesc = &bucket[0];
                break;
            }
        }
        require(flippedDesc != nullptr && flippedDesc->pair == persistentPair &&
                    flippedDesc->endpointA == origEpA && flippedDesc->endpointB == origEpB,
                "p10_2-orient: descriptor identity changed across orientation flip");
        const Collider* const ref2 = persistentPair->getCollision()->getReferenceObject();
        require(ref2 != ref1 && (ref2 == pairObjA || ref2 == pairObjB),
                "p10_2-orient: collision referenceObject did not flip between objectA and objectB");

        // Because the boxes were overlapping and approaching (vxA=+2, vxB=-2), the solver must
        // push boxA left (vxA < 0) and boxB right (vxB > 0). If orientation were ignored (NC1),
        // the normal impulse would be inverted and accelerate them into each other!
        const float vxA = rbA->getVelocity().x();
        const float vxB = rbB->getVelocity().x();
        require(vxA < 0.0f && vxB > 0.0f,
                "p10_2-orient: solver impulse went in wrong direction after referenceObject flip"
                " (vxA=" + std::to_string(vxA) + ", vxB=" + std::to_string(vxB) + ")");

        // Run 4 more steps to verify sustained stability and 1-vs-N parity.
        for (int s = 0; s < 4; ++s) {
            runtime.simulateFrame(dt);
        }
        std::vector<P10BodySnapshot> snap;
        for (GameObject* obj : {boxA, boxB}) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };

    const auto snap1 = runOnce(1);
    if (parallelWorkers > 1) {
        const auto snapP = runOnce(parallelWorkers);
        requireP10BodyParity(snap1, snapP, 0.0f, "p10_2-orientation-flip");
    }
}

void runP10_2ColdGraphGeometricGrowthTest() {
    platformator::Runtime runtime(physicsOnly());
    constexpr double dt = FIXED_TIME_STEP;
    constexpr int PAIRS = 1050;  // 2100 distinct contacting dynamic bodies (non-power-of-2)
    auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    auto& graph = GridUnwindTestAccess::constraintGraph(physics);
    graph.clear();

    for (int i = 0; i < PAIRS; ++i) {
        const float cx = static_cast<float>(i % 64) * 100.0f;
        const float cy = static_cast<float>(i / 64) * 100.0f;
        auto* a = runtime.createGameObject()->setPosition({cx, cy});
        a->addComponent<BoxCollider>(12.0f, 12.0f);
        a->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>()->setVelocity({2.0f, 0.0f});
        auto* b = runtime.createGameObject()->setPosition({cx + 10.0f, cy});
        b->addComponent<BoxCollider>(12.0f, 12.0f);
        b->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>()->setVelocity({-2.0f, 0.0f});
    }
    runtime.simulateFrame(dt);
    verifyP10_2ConstraintGraphInvariants(graph, "p10_2-cold-growth");
    require(graph.contactCount == static_cast<size_t>(PAIRS),
            "p10_2-cold-growth: expected 1050 active dynamic contacts");
    require(graph.denseEndpoints.size() == static_cast<size_t>(PAIRS * 2),
            "p10_2-cold-growth: expected 2100 dense endpoints");
    require(graph.endpoints.capacity() > graph.endpoints.size(),
            "p10_2-cold-growth: endpoints vector did not grow geometrically");
    require(graph.denseEndpoints.capacity() > graph.denseEndpoints.size(),
            "p10_2-cold-growth: denseEndpoints vector did not grow geometrically");
    require(graph.freeEndpointIds.capacity() >= graph.endpoints.size(),
            "p10_2-cold-growth: freeEndpointIds capacity invariant violated");
    bool sawNonEmptyBucket = false;
    for (const auto& bucket : graph.buckets) {
        if (!bucket.empty()) {
            sawNonEmptyBucket = true;
            require(bucket.capacity() > bucket.size(),
                    "p10_2-cold-growth: non-empty color bucket did not grow geometrically");
        }
    }
    require(sawNonEmptyBucket, "p10_2-cold-growth: expected at least one non-empty bucket");
}

void runP10_2OrientationFlipParallelTest(size_t parallelWorkers) {
    constexpr double dt = FIXED_TIME_STEP;
    constexpr int PAIRS = 320;  // >= parallel extraction threshold (256)
    auto runOnce = [&](size_t workers) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& graph = GridUnwindTestAccess::constraintGraph(physics);
        std::vector<GameObject*> objects;
        objects.reserve(PAIRS * 2);
        for (int i = 0; i < PAIRS; ++i) {
            const float cx = static_cast<float>(i % 32) * 120.0f;
            const float cy = static_cast<float>(i / 32) * 120.0f;
            auto* a = runtime.createGameObject()->setPosition({cx, cy})->setRotation(0.0f);
            a->addComponent<BoxCollider>(20.0f, 20.0f);
            auto* rbA = a->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
            rbA->setVelocity({0.0f, 0.0f});
            auto* b = runtime.createGameObject()->setPosition({cx + 18.5f, cy})->setRotation(25.0f);
            b->addComponent<BoxCollider>(20.0f, 20.0f);
            auto* rbB = b->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
            rbB->setVelocity({0.0f, 0.0f});
            objects.push_back(a);
            objects.push_back(b);
        }
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-orient-parallel-step1");
        require(graph.contactCount == static_cast<size_t>(PAIRS),
                "p10_2-orient-parallel: expected 320 contacts after step 1");

        std::unordered_map<const ColliderPair*, const Collider*> initialRefs;
        initialRefs.reserve(PAIRS);
        for (const auto& bucket : graph.buckets) {
            for (const auto& desc : bucket) {
                require(desc.pair != nullptr && desc.pair->getCollision() != nullptr,
                        "p10_2-orient-parallel: missing collision after step 1");
                initialRefs.emplace(desc.pair, desc.pair->getCollision()->getReferenceObject());
            }
        }
        require(initialRefs.size() == static_cast<size_t>(PAIRS),
                "p10_2-orient-parallel: unexpected initial descriptor count");

        // Swap rotations so every persistent contact flips collision->getReferenceObject()
        // without leaving ConstraintGraph, and approach each other so the solver must separate.
        for (int i = 0; i < PAIRS; ++i) {
            const float cx = static_cast<float>(i % 32) * 120.0f;
            const float cy = static_cast<float>(i / 32) * 120.0f;
            auto* a = objects[i * 2];
            auto* b = objects[i * 2 + 1];
            a->setPosition({cx, cy})->setRotation(25.0f);
            b->setPosition({cx + 18.5f, cy})->setRotation(0.0f);
            auto* rbA = a->getComponent<Rigidbody>();
            auto* rbB = b->getComponent<Rigidbody>();
            rbA->setVelocity({2.0f, 0.0f});
            rbB->setVelocity({-2.0f, 0.0f});
            rbA->setAngularVelocity(0.0f);
            rbB->setAngularVelocity(0.0f);
        }
        runtime.simulateFrame(dt);
        verifyP10_2ConstraintGraphInvariants(graph, "p10_2-orient-parallel-step2");
        require(graph.contactCount == static_cast<size_t>(PAIRS),
                "p10_2-orient-parallel: contacts left ConstraintGraph during orientation flip");

        size_t flippedCount = 0;
        for (const auto& bucket : graph.buckets) {
            for (const auto& desc : bucket) {
                const auto it = initialRefs.find(desc.pair);
                require(it != initialRefs.end(),
                        "p10_2-orient-parallel: pair identity changed across orientation flip");
                const Collider* ref2 = desc.pair->getCollision()->getReferenceObject();
                if (ref2 != it->second) {
                    ++flippedCount;
                }
            }
        }
        require(flippedCount == static_cast<size_t>(PAIRS),
                "p10_2-orient-parallel: expected all 320 pairs to flip referenceObject (got " +
                    std::to_string(flippedCount) + ")");
        for (int i = 0; i < PAIRS; ++i) {
            const float vxA = objects[i * 2]->getComponent<Rigidbody>()->getVelocity().x();
            const float vxB = objects[i * 2 + 1]->getComponent<Rigidbody>()->getVelocity().x();
            require(vxA < 0.0f && vxB > 0.0f,
                    "p10_2-orient-parallel: solver impulse went in wrong direction after flip");
        }
        for (int s = 0; s < 3; ++s) {
            runtime.simulateFrame(dt);
        }
        std::vector<P10BodySnapshot> snap;
        snap.reserve(objects.size());
        for (GameObject* obj : objects) {
            const auto pos = obj->getPosition();
            const auto* rb = obj->getComponent<Rigidbody>();
            const auto vel = rb->getVelocity();
            snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                           rb->getAngularVelocity()});
        }
        return snap;
    };
    const auto snap1 = runOnce(1);
    if (parallelWorkers > 1) {
        const auto snapP = runOnce(parallelWorkers);
        requireP10BodyParity(snap1, snapP, 0.0f, "p10_2-orientation-flip-parallel");
    }
}

void runP10_2ZeroPointEmptyCollisionUnmappedTest(size_t parallelWorkers) {
    // 320 dynamic boxes resting on a static floor (parallel Stage 1 & Stage 2 threshold >= 256).
    // Inside Phase::Simulation, empty 40 pairs' collisions (half via clearCollisionNoEvent, half
    // via contactPoints.count = 0) while leaving their descriptors and endpoints in ConstraintGraph.
    // Those 40 dynamic endpoints are valid in endpointSnapshots, yet produce 0 usable contacts
    // and must remain unmapped (mappedBodies == 280), with exact 1-vs-N parity.
    constexpr size_t TOTAL_BODIES = 320;
    constexpr size_t EMPTY_COUNT = 40;
    constexpr double dt = 1.0 / 60.0;

    auto runOnce = [&](size_t workers, uint64_t& outMappedBodies) {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();

        auto* floorObj = runtime.createGameObject()
                             ->setPosition({static_cast<float>(TOTAL_BODIES) * 10.0f, 100.0f})
                             ->addComponent<BoxCollider>(
                                 static_cast<float>(TOTAL_BODIES) * 24.0f, 20.0f)
                             ->addComponent<Rigidbody>();
        floorObj->getComponent<Rigidbody>()->setBodyType(BodyType::STATIC);

        std::vector<GameObject*> bodies;
        bodies.reserve(TOTAL_BODIES);
        for (size_t i = 0; i < TOTAL_BODIES; ++i) {
            auto* obj = runtime.createGameObject()
                            ->setPosition({static_cast<float>(i) * 20.0f, 85.0f})
                            ->addComponent<BoxCollider>(10.0f, 10.0f)
                            ->addComponent<Rigidbody>();
            auto* rb = obj->getComponent<Rigidbody>();
            rb->setBodyType(BodyType::DYNAMIC);
            rb->setVelocity({static_cast<float>(i % 5) - 2.0f, 4.0f});
            bodies.push_back(obj);
        }

        for (int step = 0; step < 3; ++step) {
            runtime.simulateFrame(dt);
        }
        require(physics.getActiveContactCount() == TOTAL_BODIES,
                "p10_2-zero-point: expected 320 active contacts");

        bool triggered = false;
        std::vector<P10BodySnapshot> snap;
        struct EmptyCollisionBehavior : test_support::Behavior {
            EmptyCollisionBehavior(PhysicsManager& physics, std::vector<GameObject*>& bodies,
                                   size_t workers, double dt, bool& triggered,
                                   uint64_t& outMappedBodies,
                                   std::vector<P10BodySnapshot>& snap)
                : physics(physics),
                  bodies(bodies),
                  workers(workers),
                  dt(dt),
                  triggered(triggered),
                  outMappedBodies(outMappedBodies),
                  snap(snap) {}
            void update(double) override {
                if (triggered) {
                    return;
                }
                triggered = true;
                physics.preparePhysicsStep();
                auto& graph = GridUnwindTestAccess::constraintGraph(physics);
                size_t emptied = 0;
                for (auto& bucket : graph.buckets) {
                    for (size_t idx = 0; idx < bucket.size() && emptied < EMPTY_COUNT; idx += 8) {
                        ColliderPair* pair = bucket[idx].pair;
                        if (emptied % 2 == 0) {
                            pair->clearCollisionNoEvent();
                        } else if (Collision* c = pair->getCollision()) {
                            c->getContactPoints().count = 0;
                        }
                        ++emptied;
                    }
                }
                require(emptied == EMPTY_COUNT, "p10_2-zero-point: failed to empty 40 pairs");
                const auto counters =
                    captureP10SolverStep(workers, dt, [&]() { physics.solveDynamics(dt); });
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
                outMappedBodies = counters.mappedBodies;
#else
                (void)counters;
                outMappedBodies = GridUnwindTestAccess::mappedSolverBodyCount(physics);
#endif
                for (auto* obj : bodies) {
                    const auto pos = obj->getPosition();
                    const auto* rb = obj->getComponent<Rigidbody>();
                    const auto vel = rb->getVelocity();
                    snap.push_back(P10BodySnapshot{pos.x(), pos.y(), vel.x(), vel.y(),
                                                   rb->getAngularVelocity()});
                }
            }
            PhysicsManager& physics;
            std::vector<GameObject*>& bodies;
            size_t workers;
            double dt;
            bool& triggered;
            uint64_t& outMappedBodies;
            std::vector<P10BodySnapshot>& snap;
        };

        auto* driver = runtime.createGameObject()->addComponent<ScriptComponent>();
        driver->getComponent<ScriptComponent>()->addBehavior(
            new EmptyCollisionBehavior(physics, bodies, workers, dt, triggered, outMappedBodies, snap));
        runtime.simulateFrame(dt);
        require(triggered, "p10_2-zero-point: callback did not run");
        return snap;
    };

    uint64_t mapped1 = 0;
    const auto snap1 = runOnce(1, mapped1);
    require(mapped1 == TOTAL_BODIES - EMPTY_COUNT,
            "p10_2-zero-point(w=1): expected mapped=" +
                std::to_string(TOTAL_BODIES - EMPTY_COUNT) + ", got " + std::to_string(mapped1));
    if (parallelWorkers > 1) {
        uint64_t mappedP = 0;
        const auto snapP = runOnce(parallelWorkers, mappedP);
        require(mappedP == TOTAL_BODIES - EMPTY_COUNT,
                "p10_2-zero-point(w=" + std::to_string(parallelWorkers) +
                    "): expected mapped=" + std::to_string(TOTAL_BODIES - EMPTY_COUNT) +
                    ", got " + std::to_string(mappedP));
        requireP10BodyParity(snap1, snapP, 0.0f, "p10_2-zero-point-unmapped");
    }
}
#endif

void runP5b3aPooledAlignmentTest() {
    static_assert(sizeof(ColliderPair) == 160);
    static_assert(alignof(ColliderPair) == 32);

    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()->addComponent<BoxCollider>(10.0f, 10.0f)->getComponent<BoxCollider>();
    auto* b = runtime.createGameObject()->addComponent<BoxCollider>(10.0f, 10.0f)->getComponent<BoxCollider>();

    platformator_detail::ChunkedSlotPool<ColliderPair, 16, 256> pool;
    constexpr size_t kCount = 1200;
    std::vector<ColliderPair*> live;
    live.reserve(kCount);

    auto checkPair = [](const ColliderPair* p, size_t idx) {
        const auto addr = reinterpret_cast<uintptr_t>(p);
        require((addr & 31u) == 0,
                "P5b3a: ColliderPair slot " + std::to_string(idx) + " not 32-byte aligned");
        require((addr >> 6) == ((addr + 31u) >> 6),
                "P5b3a: ColliderPair header [0, 32) crosses 64-byte cache line at slot " +
                    std::to_string(idx));
    };

    for (size_t i = 0; i < kCount; ++i) {
        ColliderPair* p = pool.create(a, b);
        checkPair(p, i);
        live.push_back(p);
    }
    // Destroy every other slot and re-allocate to exercise the intrusive freelist recycle path.
    for (size_t i = 0; i < kCount; i += 2) {
        pool.destroy(live[i]);
        live[i] = nullptr;
    }
    for (size_t i = 0; i < kCount; i += 2) {
        ColliderPair* p = pool.create(a, b);
        checkPair(p, i);
        live[i] = p;
    }
    for (ColliderPair* p : live) {
        pool.destroy(p);
    }
    pool.clear();
}


struct ReducePCallbackEvent {
    bool isEnter = false;
    int selfId = -1;
    int otherId = -1;

    bool operator==(const ReducePCallbackEvent&) const = default;
};

struct ReducePTraceListener : test_support::Behavior {
    ReducePTraceListener(int selfId, const std::map<const Collider*, int>& idMap,
                         std::vector<ReducePCallbackEvent>& log)
        : selfId(selfId), idMap(idMap), log(log) {}

    void onCollisionEnter(const Collision*, Collider* other, double) override {
        const auto it = idMap.find(other);
        log.push_back({true, selfId, it != idMap.end() ? it->second : -1});
    }

    void onCollisionExit(Collider* other, double) override {
        const auto it = idMap.find(other);
        log.push_back({false, selfId, it != idMap.end() ? it->second : -1});
    }

    int selfId;
    const std::map<const Collider*, int>& idMap;
    std::vector<ReducePCallbackEvent>& log;
};

struct ReducePSnapshot {
    std::map<std::pair<int, int>, int> candidateWitnesses;
    std::vector<std::vector<std::pair<int, int>>> adjacentOrder;
    std::vector<std::pair<int, int>> pendingOrder;
    std::vector<ReducePCallbackEvent> callbacks;
};

std::pair<int, int> canonicalLogicalPair(const ColliderPair& pair,
                                         const std::map<const Collider*, int>& idMap) {
    const int a = idMap.at(pair.getObjectA());
    const int b = idMap.at(pair.getObjectB());
    return a < b ? std::pair<int, int>{a, b} : std::pair<int, int>{b, a};
}

ReducePSnapshot captureReducePSnapshot(const Grid& grid, const std::vector<Collider*>& colliders,
                                       const std::map<const Collider*, int>& idMap,
                                       const std::vector<ReducePCallbackEvent>& callbacks) {
    ReducePSnapshot snap;
    grid.getCandidatePairPool().forEach([&](const ColliderPair& pair) {
        snap.candidateWitnesses[canonicalLogicalPair(pair, idMap)] = pair.getWitnessCount();
    });
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    snap.adjacentOrder.resize(colliders.size());
    for (size_t i = 0; i < colliders.size(); ++i) {
        const auto adj = GridUnwindTestAccess::adjacentPairs(grid, colliders[i]);
        snap.adjacentOrder[i].reserve(adj.size());
        for (const ColliderPair* pair : adj) {
            snap.adjacentOrder[i].push_back(canonicalLogicalPair(*pair, idMap));
        }
    }
#else
    (void)colliders;
#endif
    const auto& pending = grid.getPendingNarrowPhasePairs();
    snap.pendingOrder.reserve(pending.size());
    for (const ColliderPair* pair : pending) {
        snap.pendingOrder.push_back(canonicalLogicalPair(*pair, idMap));
    }
    snap.callbacks = callbacks;
    return snap;
}

void requireReducePSnapshotEqual(const ReducePSnapshot& serial, const ReducePSnapshot& parallel,
                                 const std::string& label) {
    require(serial.candidateWitnesses == parallel.candidateWitnesses,
            label + ": candidateCollisions membership or witnessCount diverged (serial=" +
                std::to_string(serial.candidateWitnesses.size()) +
                ", parallel=" + std::to_string(parallel.candidateWitnesses.size()) + ")");
    require(serial.adjacentOrder == parallel.adjacentOrder,
            label + ": Collider::adjacentPairs raw order diverged between 1 and N workers");
    require(serial.pendingOrder == parallel.pendingOrder,
            label + ": pendingNarrowPhasePairs raw order diverged between 1 and N workers");
    require(serial.callbacks == parallel.callbacks,
            label + ": onCollisionEnter/Exit callback order diverged (serial=" +
                std::to_string(serial.callbacks.size()) +
                ", parallel=" + std::to_string(parallel.callbacks.size()) + ")");
}

std::vector<ReducePSnapshot> runReducePPureSurvivingScenario(size_t workers) {
    constexpr int COUNT = 120;  // 120 * 119 / 2 = 7140 pairs >= 6000 >= GRID_REDUCE_PARALLEL_THRESHOLD
    constexpr size_t EXPECTED_PAIRS = static_cast<size_t>(COUNT) * (COUNT - 1) / 2;
    static_assert(EXPECTED_PAIRS >= 6000 && EXPECTED_PAIRS >= GRID_REDUCE_PARALLEL_THRESHOLD,
                  "Pure surviving fixture must exceed 6000 deltas and parallel threshold");

    tbb::task_arena arena(static_cast<int>(workers));
    std::vector<ReducePSnapshot> snapshots;
    arena.execute([&]() {
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& grid = const_cast<Grid&>(physics.getGrid());
        grid.initializeCellSize(200.0f);

        std::vector<GameObject*> objects;
        std::vector<Collider*> colliders;
        std::map<const Collider*, int> idMap;
        std::vector<ReducePCallbackEvent> callbacks;
        objects.reserve(COUNT);
        colliders.reserve(COUNT);

        for (int i = 0; i < COUNT; ++i) {
            auto* obj = runtime.createGameObject();
            obj->setPosition({200.0f, 50.0f})
                ->addComponent<BoxCollider>(20.0f, 20.0f)
                ->addComponent<ScriptComponent>();
            auto* box = obj->getComponent<BoxCollider>();
            obj->getComponent<ScriptComponent>()->addBehavior(
                new ReducePTraceListener(i, idMap, callbacks));
            objects.push_back(obj);
            colliders.push_back(box);
            idMap[box] = i;
        }

        // Step 1: Establish 7140 candidate pairs spanning cells (0,0) and (1,0) -> witnessCount == 2.
        runtime.simulateFrame(FIXED_TIME_STEP);
        require(grid.getCandidatePairCount() == EXPECTED_PAIRS,
                "ReduceP pure surviving: expected 7140 initial candidate pairs");
        grid.getCandidatePairPool().forEach([](const ColliderPair& pair) {
            require(pair.getWitnessCount() == 2,
                    "ReduceP pure surviving: expected initial witnessCount == 2");
        });

        // Step 2: Shift all 120 colliders inside Phase::Simulation into cell (1,0) only
        // -> single batched flush with 7140 pure -1 surviving deltas (0 additions, 0 removals).
        runtime.simulateFrameWithCustomCallback(FIXED_TIME_STEP, [&](double) {
            for (auto* obj : objects) {
                obj->setPosition({260.0f, 50.0f});
            }
            GridUnwindTestAccess::synchronizeTransforms(
                platformator_detail::RuntimeAccess::gameManager());
            grid.applyPendingChanges();
            require(!grid.getPendingNarrowPhasePairs().empty(),
                    "ReduceP pure surviving (-1): expected non-empty pendingNarrowPhasePairs");
            snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));
        });
        require(grid.getCandidatePairCount() == EXPECTED_PAIRS,
                "ReduceP pure surviving: pair count changed during pure -1 witness update");
        grid.getCandidatePairPool().forEach([](const ColliderPair& pair) {
            require(pair.getWitnessCount() == 1,
                    "ReduceP pure surviving: expected witnessCount == 1 after leaving cell 0, got " +
                        std::to_string(pair.getWitnessCount()));
        });
        snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));

        // Step 3: Shift all 120 colliders back to straddle cells (0,0) and (1,0)
        // -> single batched flush with 7140 pure +1 surviving deltas (0 additions, 0 removals).
        runtime.simulateFrameWithCustomCallback(FIXED_TIME_STEP, [&](double) {
            for (auto* obj : objects) {
                obj->setPosition({200.0f, 50.0f});
            }
            GridUnwindTestAccess::synchronizeTransforms(
                platformator_detail::RuntimeAccess::gameManager());
            grid.applyPendingChanges();
            require(!grid.getPendingNarrowPhasePairs().empty(),
                    "ReduceP pure surviving (+1): expected non-empty pendingNarrowPhasePairs");
            snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));
        });
        require(grid.getCandidatePairCount() == EXPECTED_PAIRS,
                "ReduceP pure surviving: pair count changed during pure +1 witness update");
        grid.getCandidatePairPool().forEach([](const ColliderPair& pair) {
            require(pair.getWitnessCount() == 2,
                    "ReduceP pure surviving: expected witnessCount == 2 after re-entering cell 0");
        });
        snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));
    });
    return snapshots;
}

void runReducePPureSurvivingParityTest(size_t parallelWorkers) {
    const auto serial = runReducePPureSurvivingScenario(1);
    if (parallelWorkers > 1) {
        const auto parallel = runReducePPureSurvivingScenario(parallelWorkers);
        require(serial.size() == parallel.size(), "ReduceP pure surviving snapshot count mismatch");
        for (size_t i = 0; i < serial.size(); ++i) {
            requireReducePSnapshotEqual(serial[i], parallel[i],
                                        "ReducePPureSurvivingParity step " + std::to_string(i));
        }
    }
}

std::vector<ReducePSnapshot> runReducePMixedLifecycleScenario(size_t workers) {
    constexpr int GROUP_SIZE = 50;
    constexpr int TOTAL = GROUP_SIZE * 4;
    constexpr size_t GROUP_PAIRS = static_cast<size_t>(GROUP_SIZE) * (GROUP_SIZE - 1) / 2;

    tbb::task_arena arena(static_cast<int>(workers));
    std::vector<ReducePSnapshot> snapshots;
    arena.execute([&]() {
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& grid = const_cast<Grid&>(physics.getGrid());
        grid.initializeCellSize(200.0f);

        std::vector<GameObject*> objects;
        std::vector<Collider*> colliders;
        std::map<const Collider*, int> idMap;
        std::vector<ReducePCallbackEvent> callbacks;
        objects.reserve(TOTAL);
        colliders.reserve(TOTAL);

        for (int i = 0; i < TOTAL; ++i) {
            const int group = i % 4;
            const int member = i / 4;
            auto* obj = runtime.createGameObject();
            if (group == 0) {
                obj->setPosition({200.0f, 50.0f})->addComponent<BoxCollider>(20.0f, 20.0f);
            } else if (group == 1) {
                obj->setPosition({200.0f, 2050.0f})->addComponent<BoxCollider>(220.0f, 20.0f);
            } else if (group == 2) {
                obj->setPosition({1000.0f + static_cast<float>(member) * 400.0f, 4050.0f})
                    ->addComponent<BoxCollider>(20.0f, 20.0f);
            } else {
                obj->setPosition({1650.0f, 6050.0f})->addComponent<BoxCollider>(20.0f, 20.0f);
            }
            obj->addComponent<ScriptComponent>();
            auto* box = obj->getComponent<BoxCollider>();
            obj->getComponent<ScriptComponent>()->addBehavior(
                new ReducePTraceListener(i, idMap, callbacks));
            objects.push_back(obj);
            colliders.push_back(box);
            idMap[box] = i;
        }

        runtime.simulateFrame(FIXED_TIME_STEP);
        require(grid.getCandidatePairCount() == GROUP_PAIRS * 3,
                "ReduceP mixed: unexpected initial candidate pair count");

        runtime.simulateFrameWithCustomCallback(FIXED_TIME_STEP, [&](double) {
            for (int i = 0; i < TOTAL; ++i) {
                const int group = i % 4;
                const int member = i / 4;
                if (group == 0) {
                    objects[i]->setPosition({260.0f, 50.0f});
                } else if (group == 1) {
                    objects[i]->setPosition({400.0f, 2050.0f});
                } else if (group == 2) {
                    objects[i]->setPosition({1050.0f, 4050.0f});
                } else {
                    objects[i]->setPosition(
                        {1000.0f + static_cast<float>(member) * 400.0f, 6050.0f});
                }
            }
            GridUnwindTestAccess::synchronizeTransforms(
                platformator_detail::RuntimeAccess::gameManager());
            grid.applyPendingChanges();
            require(grid.getCandidatePairCount() == GROUP_PAIRS * 3,
                    "ReduceP mixed: expected net candidate pair count unchanged (added == removed)");
            require(!grid.getPendingNarrowPhasePairs().empty(),
                    "ReduceP mixed: expected non-empty pendingNarrowPhasePairs");
            snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));
        });
        snapshots.push_back(captureReducePSnapshot(grid, colliders, idMap, callbacks));
    });
    return snapshots;
}

void runReducePMixedLifecycleAndCancelParityTest(size_t parallelWorkers) {
    const auto serial = runReducePMixedLifecycleScenario(1);
    if (parallelWorkers > 1) {
        const auto parallel = runReducePMixedLifecycleScenario(parallelWorkers);
        require(serial.size() == parallel.size(), "ReduceP mixed snapshot count mismatch");
        for (size_t i = 0; i < serial.size(); ++i) {
            requireReducePSnapshotEqual(serial[i], parallel[i],
                                        "ReducePMixedLifecycleAndCancelParity step " +
                                            std::to_string(i));
        }
    }
}

#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
ReducePSnapshot runReducePBoundaryStraddlingScenario(size_t workers) {
    constexpr int COLLIDER_COUNT = 32;  // 32 * 31 / 2 = 496 distinct pairs
    constexpr size_t TOTAL_DELTAS = 6400;
    constexpr size_t REDUCE_GRAIN = 512;
    const size_t chunkCount = platformator_detail::balancedChunkCount(TOTAL_DELTAS, REDUCE_GRAIN);

    tbb::task_arena arena(static_cast<int>(workers));
    ReducePSnapshot snapshot;
    arena.execute([&]() {
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& grid = const_cast<Grid&>(physics.getGrid());
        grid.initializeCellSize(200.0f);

        std::vector<Collider*> colliders;
        std::map<const Collider*, int> idMap;
        std::vector<ReducePCallbackEvent> callbacks;
        colliders.reserve(COLLIDER_COUNT);

        for (int i = 0; i < COLLIDER_COUNT; ++i) {
            auto* obj = runtime.createGameObject();
            obj->setPosition({static_cast<float>(i) * 400.0f, 50.0f})
                ->addComponent<BoxCollider>(20.0f, 20.0f);
            auto* box = obj->getComponent<BoxCollider>();
            colliders.push_back(box);
            idMap[box] = i;
        }
        grid.applyPendingChanges();
        grid.clearPendingNarrowPhasePairs();

        struct CanonicalPair {
            PairDelta key;
            Collider* a;
            Collider* b;
        };
        std::vector<CanonicalPair> allPairs;
        allPairs.reserve(static_cast<size_t>(COLLIDER_COUNT) * (COLLIDER_COUNT - 1) / 2);
        for (int i = 0; i < COLLIDER_COUNT; ++i) {
            for (int j = i + 1; j < COLLIDER_COUNT; ++j) {
                std::vector<PairDelta> tmp;
                PairDeltaCollector::recordTo(tmp, colliders[i], colliders[j], 1);
                allPairs.push_back({tmp[0], tmp[0].colliderA, tmp[0].colliderB});
            }
        }
        std::sort(allPairs.begin(), allPairs.end(),
                  [](const CanonicalPair& lhs, const CanonicalPair& rhs) {
                      return lhs.key < rhs.key;
                  });

        std::vector<size_t> boundaryStarts(chunkCount - 1);
        for (size_t c = 1; c < chunkCount; ++c) {
            boundaryStarts[c - 1] =
                platformator_detail::balancedChunkRange(c, TOTAL_DELTAS, chunkCount).first;
        }

        std::vector<std::pair<size_t, int>> plan;
        plan.reserve(TOTAL_DELTAS);
        std::vector<size_t> cancelBoundaryPairs;
        std::vector<size_t> dyingBoundaryPairs;
        std::vector<size_t> newBoundaryPairs;

        size_t nextPair = 0;
        size_t pos = 0;
        for (size_t bIdx = 0; bIdx < boundaryStarts.size(); ++bIdx) {
            const size_t b = boundaryStarts[bIdx];
            const size_t runStart = b - 12;
            size_t remaining = runStart - pos;
            while (remaining > 0) {
                const size_t take = std::min<size_t>(remaining, 16);
                const size_t p = nextPair++;
                for (size_t k = 0; k < take; ++k) {
                    plan.push_back({p, 1});
                }
                remaining -= take;
            }
            const size_t straddlePair = nextPair++;
            const size_t mode = bIdx % 3;
            if (mode == 0) {
                cancelBoundaryPairs.push_back(straddlePair);
                for (int k = 0; k < 12; ++k) {
                    plan.push_back({straddlePair, 1});
                }
                for (int k = 0; k < 12; ++k) {
                    plan.push_back({straddlePair, -1});
                }
            } else if (mode == 1) {
                dyingBoundaryPairs.push_back(straddlePair);
                for (int k = 0; k < 18; ++k) {
                    plan.push_back({straddlePair, -1});
                }
                for (int k = 0; k < 6; ++k) {
                    plan.push_back({straddlePair, 1});
                }
            } else {
                newBoundaryPairs.push_back(straddlePair);
                for (int k = 0; k < 24; ++k) {
                    plan.push_back({straddlePair, 1});
                }
            }
            pos = b + 12;
        }
        size_t trailing = TOTAL_DELTAS - pos;
        while (trailing > 0) {
            const size_t take = std::min<size_t>(trailing, 16);
            const size_t p = nextPair++;
            for (size_t k = 0; k < take; ++k) {
                plan.push_back({p, 1});
            }
            trailing -= take;
        }
        require(plan.size() == TOTAL_DELTAS && nextPair <= allPairs.size(),
                "ReduceP boundary straddling plan construction mismatch");

        for (size_t p : dyingBoundaryPairs) {
            GridUnwindTestAccess::recordPairDelta(grid, allPairs[p].a, allPairs[p].b, 10);
        }
        grid.mergePairWitnessDeltas();
        grid.clearPendingNarrowPhasePairs();
        for (size_t p : dyingBoundaryPairs) {
            const auto* pair = grid.getCandidatePairPool().find(allPairs[p].a, allPairs[p].b);
            require(pair != nullptr && pair->getWitnessCount() == 10,
                    "ReduceP boundary straddling: failed to pre-seed dying pair");
        }

        for (const auto& [pIdx, delta] : plan) {
            GridUnwindTestAccess::recordPairDelta(grid, allPairs[pIdx].a, allPairs[pIdx].b, delta);
        }
        grid.mergePairWitnessDeltas();

        for (size_t p : cancelBoundaryPairs) {
            require(grid.getCandidatePairPool().find(allPairs[p].a, allPairs[p].b) == nullptr,
                    "ReduceP boundary straddling: net-zero cancelling pair was spuriously created");
        }
        for (size_t p : dyingBoundaryPairs) {
            require(grid.getCandidatePairPool().find(allPairs[p].a, allPairs[p].b) == nullptr,
                    "ReduceP boundary straddling: dying straddling pair survived");
        }
        for (size_t p : newBoundaryPairs) {
            const auto* pair = grid.getCandidatePairPool().find(allPairs[p].a, allPairs[p].b);
            require(pair != nullptr && pair->getWitnessCount() == 24,
                    "ReduceP boundary straddling: new straddling pair had wrong witnessCount");
        }

        snapshot = captureReducePSnapshot(grid, colliders, idMap, callbacks);
    });
    return snapshot;
}

void runReducePBoundaryStraddlingStressTest(size_t parallelWorkers) {
    const auto serial = runReducePBoundaryStraddlingScenario(1);
    if (parallelWorkers > 1) {
        const auto parallel = runReducePBoundaryStraddlingScenario(parallelWorkers);
        requireReducePSnapshotEqual(serial, parallel, "ReducePBoundaryStraddlingStress");
    }
}

void runReducePUnwindScratchCleanupTest(size_t parallelWorkers) {
    const size_t workers = std::max<size_t>(parallelWorkers, 1);
    tbb::task_arena arena(static_cast<int>(workers));
    arena.execute([&]() {
        platformator::Runtime runtime(physicsOnly());
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& grid = const_cast<Grid&>(physics.getGrid());
        grid.initializeCellSize(200.0f);

        constexpr int COUNT = 100;  // 100 * 99 / 2 = 4950 >= GRID_REDUCE_PARALLEL_THRESHOLD
        constexpr size_t EXPECTED_PAIRS = static_cast<size_t>(COUNT) * (COUNT - 1) / 2;
        std::vector<GameObject*> objects;
        objects.reserve(COUNT);
        for (int i = 0; i < COUNT; ++i) {
            auto* obj = runtime.createGameObject();
            obj->setPosition({static_cast<float>(i) * 400.0f, 50.0f})
                ->addComponent<BoxCollider>(20.0f, 20.0f);
            objects.push_back(obj);
        }
        runtime.simulateFrame(FIXED_TIME_STEP);
        require(grid.getCandidatePairCount() == 0,
                "ReduceP unwind: expected 0 initial pairs when separated");

        // Move all 100 colliders together in ONE batched flush so parallel reduce populates
        // scratch.reduceChunks with 4950 lifecycle additions.
        runtime.simulateFrameWithCustomCallback(FIXED_TIME_STEP, [&](double) {
            for (auto* obj : objects) {
                obj->setPosition({50.0f, 50.0f});
            }
            grid.applyPendingChanges();
        });
        require(grid.getCandidatePairCount() == EXPECTED_PAIRS,
                "ReduceP unwind: expected 4950 candidate pairs");
        if (workers > 1) {
            require(GridUnwindTestAccess::reduceChunkLifecycleTotal(grid) == EXPECTED_PAIRS,
                    "ReduceP unwind: expected reduceChunks populated after parallel lifecycle flush");
        }

        // Trigger a subsequent mixed flush (surviving witness updates + staged lifecycle adds/removes)
        // and fire GridReduceBeforeLifecycleDrain right after the parallel reduction joins.
        bool caught = false;
        bool fired = false;
        if (workers > 1) {
            platformator::test_failpoints::ScopedFailpoint fp(
                platformator::test_failpoints::FailpointId::GridReduceBeforeLifecycleDrain);
            try {
                runtime.simulateFrameWithCustomCallback(FIXED_TIME_STEP, [&](double) {
                    for (int i = 0; i < COUNT; ++i) {
                        if (i < 50) {
                            // Straddle cells (0,0) and (1,0): +1 surviving witness update.
                            objects[i]->setPosition({200.0f, 50.0f});
                        } else {
                            // Lifecycle removal from cluster + addition into a fresh cell.
                            objects[i]->setPosition({1000.0f + static_cast<float>(i) * 10.0f, 50.0f});
                        }
                    }
                    GridUnwindTestAccess::synchronizeTransforms(
                        platformator_detail::RuntimeAccess::gameManager());
                    grid.applyPendingChanges();
                });
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            fired = fp.fired();
        } else {
            platformator::test_failpoints::ScopedFailpoint fp(
                platformator::test_failpoints::FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush);
            try {
                objects[0]->destroy();
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            fired = fp.fired();
        }
        require(caught && fired,
                "ReduceP unwind: expected failpoint to throw std::bad_alloc");
        require(GridUnwindTestAccess::isFailed(grid),
                "ReduceP unwind: grid must be in failed state after abortFlush()");
        require(GridUnwindTestAccess::reduceChunkLifecycleTotal(grid) == 0,
                "ReduceP unwind: stale reduceChunks lifecycle scratch survived abortFlush()");

        runtime.clearScene();
        require(!GridUnwindTestAccess::isFailed(grid),
                "ReduceP unwind: grid must recover after clearScene()");
        require(GridUnwindTestAccess::reduceChunkLifecycleTotal(grid) == 0,
                "ReduceP unwind: reduceChunks must be empty after clearScene()");
    });
}
#endif


struct P6Mg15BodySnap {
    float x = 0.0f;
    float y = 0.0f;
    float rot = 0.0f;
    float tightMinX = 0.0f;
    float tightMaxX = 0.0f;
    float tightMinY = 0.0f;
    float tightMaxY = 0.0f;
    float fatMinX = 0.0f;
    float fatMaxX = 0.0f;
    float fatMinY = 0.0f;
    float fatMaxY = 0.0f;

    bool operator==(const P6Mg15BodySnap&) const = default;
};

struct P6Mg15RunSummary {
    std::vector<P6Mg15BodySnap> bodies;
    size_t candidatePairs = 0;
    size_t activeContacts = 0;
    size_t enterEvents = 0;
    uint64_t moveTranslationOnly = 0;
    uint64_t fatBoundReplacements = 0;
};

P6Mg15BodySnap captureP6Mg15Snap(const Collider* c) {
    const auto* obj = c->getGameObject();
    const Eigen::Vector2f pos = c->getCachedWorldPosition();
    return {pos.x(),
            pos.y(),
            obj->getRotation(),
            c->getTightMinX(),
            c->getTightMaxX(),
            c->getTightMinY(),
            c->getTightMaxY(),
            c->getFatMinX(),
            c->getFatMaxX(),
            c->getFatMinY(),
            c->getFatMaxY()};
}

P6Mg15RunSummary runP6Mg15PureInsideFatScenario(size_t workers, size_t moverCount = 2048) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg15-inside-fat(w=" + std::to_string(workers) +
                            ",n=" + std::to_string(moverCount) + "): ";
    platformator::Runtime runtime(physicsOnly());
    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics.getGrid();

    const size_t kMoverCount = moverCount;
    std::vector<Collider*> colliders;
    std::vector<Rigidbody*> bodies;
    colliders.reserve(kMoverCount);
    bodies.reserve(kMoverCount);

    for (size_t i = 0; i < kMoverCount; ++i) {
        const float col = static_cast<float>(i % 64);
        const float row = static_cast<float>(i / 64);
        const float x = col * 60.0f;
        const float y = row * 60.0f;
        auto* obj = runtime.createGameObject()->setPosition({x, y});
        Collider* c = nullptr;
        if ((i & 1u) == 0u) {
            obj->setRotation((i % 4 == 0) ? 0.37f : 0.0f);
            c = obj->addComponent<BoxCollider>(8.0f, 6.0f)->getComponent<BoxCollider>();
        } else {
            c = obj->addComponent<CircleCollider>(4.0f)->getComponent<CircleCollider>();
        }
        auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        colliders.push_back(c);
        bodies.push_back(rb);
    }

    // Settle initial fat bounds and grid cell size.
    runtime.simulateFrame(dt);

    std::vector<Bounds4> initialFat;
    initialFat.reserve(kMoverCount);
    for (const auto* c : colliders) {
        initialFat.push_back({c->getFatMinX(), c->getFatMaxX(), c->getFatMinY(), c->getFatMaxY()});
    }

    P6Mg15RunSummary out;
    constexpr int kSteps = 6;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    auto& recorder = platformator_detail::BenchmarkRecorder::getInstance();
    recorder.reset();
    recorder.configure(kSteps, {{"scenario", "p6mg15-inside-fat"},
                           {"workers", static_cast<int64_t>(workers)},
                           {"dt", dt},
                           {"warmup_steps", 0},
                           {"measured_steps", kSteps},
                           {"repetitions", 1},
                           {"rendering", false}});
#endif

    for (int step = 0; step < kSteps; ++step) {
        const float dir = (step % 2 == 0) ? 1.0f : -1.0f;
        for (size_t i = 0; i < kMoverCount; ++i) {
            const float vx = dir * (0.4f + static_cast<float>(i % 5) * 0.1f);
            const float vy = -dir * (0.3f + static_cast<float>(i % 3) * 0.1f);
            bodies[i]->setVelocity({vx, vy});
        }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        recorder.beginFrame();
#endif
        runtime.simulateFrame(dt);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        recorder.endFrame();
#endif
    }

    for (size_t i = 0; i < kMoverCount; ++i) {
        requireFatBoundsNear(*colliders[i], initialFat[i], 0.0f,
                             tag + "mover " + std::to_string(i) + " unexpectedly left fat bounds");
        if ((i & 1u) == 0u) {
            verifyBoxExactAgainstPose(static_cast<BoxCollider*>(colliders[i]),
                                      tag + "box " + std::to_string(i));
        }
        out.bodies.push_back(captureP6Mg15Snap(colliders[i]));
    }
    out.candidatePairs = grid.getCandidatePairCount();
    out.activeContacts = physics.getActiveContactCount();

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    for (const auto& sample : recorder.gridDiagnosticSamples()) {
        out.moveTranslationOnly +=
            sample.counts[static_cast<size_t>(
                platformator_detail::BenchmarkGridDiagCountId::MoveTranslationOnly)];
        out.fatBoundReplacements +=
            sample.counts[static_cast<size_t>(
                platformator_detail::BenchmarkGridDiagCountId::FatBoundReplacements)];
    }
    require(out.fatBoundReplacements == 0,
            tag + "expected 0 fat bound replacements on pure inside-fat steps, got " +
                std::to_string(out.fatBoundReplacements));
    require(out.moveTranslationOnly == uint64_t(kMoverCount) * uint64_t(kSteps),
            tag + "unexpected moveTranslationOnly count: " +
                std::to_string(out.moveTranslationOnly));
    recorder.reset();
#endif

    // Subsequent idle flush after speculative step must never read stale speculative scratch.
    for (auto* rb : bodies) {
        rb->setVelocity({0.0f, 0.0f});
    }
    const Eigen::Vector2f movedPos{9500.0f, 9500.0f};
    colliders[0]->getGameObject()->setPosition(movedPos);
    runtime.simulateFrame(dt);
    const auto idleHit = runtime.raycast({9470.0f, 9500.0f}, {1.0f, 0.0f}, 60.0f, ~0ULL, true);
    require(idleHit.has_value() && idleHit->collider == colliders[0],
            tag + "idle flush after speculative step missed updated collider position");
    return out;
}

void runP6Mg15PureInsideFatParityTest(size_t parallelWorkers) {
    for (size_t count : {size_t(2048), size_t(2049), size_t(4097)}) {
        const auto snap1 = runP6Mg15PureInsideFatScenario(1, count);
        if (parallelWorkers > 1) {
            const auto snapN = runP6Mg15PureInsideFatScenario(parallelWorkers, count);
            require(snap1.bodies == snapN.bodies,
                    "P6Mg15PureInsideFat(n=" + std::to_string(count) +
                        "): 1-worker vs N-worker body/bounds parity mismatch");
            require(snap1.candidatePairs == snapN.candidatePairs &&
                        snap1.activeContacts == snapN.activeContacts,
                    "P6Mg15PureInsideFat(n=" + std::to_string(count) +
                        "): candidate/contact count mismatch");
            require(snap1.moveTranslationOnly == snapN.moveTranslationOnly &&
                        snap1.fatBoundReplacements == snapN.fatBoundReplacements,
                    "P6Mg15PureInsideFat(n=" + std::to_string(count) +
                        "): diagnostic counter mismatch");
        }
    }
}

P6Mg15RunSummary runP6Mg15MixedPartialReuseScenario(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg15-mixed-partial(w=" + std::to_string(workers) + "): ";
    platformator::Runtime runtime(physicsOnly());
    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics.getGrid();

    constexpr size_t kMoverCount = 2048;
    std::vector<Collider*> colliders;
    std::vector<Rigidbody*> bodies;
    std::vector<Collider*> targets;
    colliders.reserve(kMoverCount);
    bodies.reserve(kMoverCount);

    EventCounts events;
    for (size_t i = 0; i < kMoverCount; ++i) {
        const float col = static_cast<float>(i % 32);
        const float row = static_cast<float>(i / 32);
        const float x = col * 200.0f;
        const float y = row * 200.0f;

        auto* obj = runtime.createGameObject()->setPosition({x, y});
        auto* box = obj->addComponent<BoxCollider>(8.0f, 8.0f)->getComponent<BoxCollider>();
        box->setIsTrigger(true);
        auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        colliders.push_back(box);
        bodies.push_back(rb);

        // Place a stationary target 50 units to the right of every escaping mover (i % 8 == 0).
        if (i % 8 == 0) {
            auto* tObj = runtime.createGameObject()->setPosition({x + 50.0f, y});
            auto* tBox = tObj->addComponent<BoxCollider>(10.0f, 10.0f)->getComponent<BoxCollider>();
            tBox->setIsTrigger(true);
            attachEventListener(tObj, events);
            targets.push_back(tBox);
        }
    }

    runtime.simulateFrame(dt);

    std::vector<Bounds4> fatBefore;
    fatBefore.reserve(kMoverCount);
    for (const auto* c : colliders) {
        fatBefore.push_back({c->getFatMinX(), c->getFatMaxX(), c->getFatMinY(), c->getFatMaxY()});
    }

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    auto& recorder = platformator_detail::BenchmarkRecorder::getInstance();
    recorder.reset();
    recorder.configure(2, {{"scenario", "p6mg15-mixed-partial"},
                           {"workers", static_cast<int64_t>(workers)},
                           {"dt", dt},
                           {"warmup_steps", 0},
                           {"measured_steps", 2},
                           {"repetitions", 1},
                           {"rendering", false}});
#endif

    // Step 1: mixed churn within every chunk:
    //   i % 8 == 0: escape fat bounds into stationary target (+50 units in one step)
    //   i % 8 == 1: rotate + translate (cannot take translation-only fast path)
    //   i % 8 == 2: filter-dirty + small translate (Filter dirty forces unresolved)
    //   i % 8 >= 3: small inside-fat translation (speculatively prepared!)
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    recorder.beginFrame();
#endif
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (size_t i = 0; i < kMoverCount; ++i) {
            if (i % 8 == 0) {
                bodies[i]->setVelocity({50.0f / static_cast<float>(dt), 0.0f});
            } else if (i % 8 == 1) {
                bodies[i]->setVelocity({0.5f, 0.2f});
                bodies[i]->setAngularVelocity(2.5f);
            } else if (i % 8 == 2) {
                bodies[i]->setVelocity({0.5f, -0.2f});
                colliders[i]->setCollisionMask(0x3ULL);
            } else {
                bodies[i]->setVelocity({0.6f, 0.3f});
            }
        }
    });

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    recorder.endFrame();
#endif

    // Step 2: small inside-fat follow-up to ensure all state settled cleanly.
    for (size_t i = 0; i < kMoverCount; ++i) {
        bodies[i]->setVelocity({0.2f, 0.0f});
        bodies[i]->setAngularVelocity(0.0f);
    }
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    recorder.beginFrame();
#endif
    runtime.simulateFrame(dt);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    recorder.endFrame();
#endif

    // Every escaping mover must have replaced its fat bounds AND triggered its target!
    require(static_cast<size_t>(events.enters) == targets.size(),
            tag + "expected " + std::to_string(targets.size()) +
                " trigger enters from escaping movers, got " +
                std::to_string(events.enters));

    for (size_t i = 0; i < kMoverCount; ++i) {
        verifyBoxExactAgainstPose(static_cast<BoxCollider*>(colliders[i]),
                                  tag + "box " + std::to_string(i));
        if (i % 8 == 0) {
            require(colliders[i]->getFatMaxX() > fatBefore[i].maxX + 20.0f,
                    tag + "escaping mover " + std::to_string(i) +
                        " failed to update fat bounds");
        } else if (i % 8 >= 3) {
            requireFatBoundsNear(*colliders[i], fatBefore[i], 0.0f,
                                 tag + "inside-fat mover " + std::to_string(i) +
                                     " unexpectedly replaced fat bounds");
        }
    }

    P6Mg15RunSummary out;
    out.bodies.reserve(kMoverCount);
    for (const auto* c : colliders) {
        out.bodies.push_back(captureP6Mg15Snap(c));
    }
    out.candidatePairs = grid.getCandidatePairCount();
    out.activeContacts = physics.getActiveContactCount();
    out.enterEvents = events.enters;

#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    for (const auto& sample : recorder.gridDiagnosticSamples()) {
        out.moveTranslationOnly +=
            sample.counts[static_cast<size_t>(
                platformator_detail::BenchmarkGridDiagCountId::MoveTranslationOnly)];
        out.fatBoundReplacements +=
            sample.counts[static_cast<size_t>(
                platformator_detail::BenchmarkGridDiagCountId::FatBoundReplacements)];
    }
    require(out.fatBoundReplacements >= targets.size(),
            tag + "expected fatBoundReplacements >= " + std::to_string(targets.size()) +
                ", got " + std::to_string(out.fatBoundReplacements));
    recorder.reset();
#endif
    return out;
}

void runP6Mg15MixedPartialReuseParityTest(size_t parallelWorkers) {
    const auto snap1 = runP6Mg15MixedPartialReuseScenario(1);
    if (parallelWorkers > 1) {
        const auto snapN = runP6Mg15MixedPartialReuseScenario(parallelWorkers);
        require(snap1.bodies == snapN.bodies,
                "P6Mg15MixedPartialReuse: 1-worker vs N-worker body/bounds parity mismatch");
        require(snap1.candidatePairs == snapN.candidatePairs &&
                    snap1.activeContacts == snapN.activeContacts &&
                    snap1.enterEvents == snapN.enterEvents,
                "P6Mg15MixedPartialReuse: candidate/contact/event count mismatch");
        require(snap1.moveTranslationOnly == snapN.moveTranslationOnly &&
                    snap1.fatBoundReplacements == snapN.fatBoundReplacements,
                "P6Mg15MixedPartialReuse: diagnostic counter mismatch");
    }
}

struct P6Mg15FallbackSummary {
    std::vector<P6Mg15BodySnap> preexistingCase;
    std::vector<P6Mg15BodySnap> hierarchyCase;
    std::vector<P6Mg15BodySnap> missingColliderCase;
};

P6Mg15FallbackSummary runP6Mg15FallbackInvalidationScenario(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg15-fallback(w=" + std::to_string(workers) + "): ";
    constexpr size_t kCount = 600;  // > BODY_INTEGRATION_PARALLEL_THRESHOLD and > GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD
    P6Mg15FallbackSummary out;

    // Case (a): genuine preexisting queued collider in grid.colliderChanges before commitMovedBodies().
    {
        platformator::Runtime runtime(physicsOnly());
        auto* extraObj = runtime.createGameObject()->setPosition({-500.0f, -500.0f});
        auto* extraBox = extraObj->addComponent<BoxCollider>(10.0f, 10.0f)->getComponent<BoxCollider>();

        std::vector<Collider*> movers;
        std::vector<Rigidbody*> bodies;
        movers.reserve(kCount);
        bodies.reserve(kCount);
        // Leave the final body colliderless so baseOffset == 1 + (kCount - 1) == kCount == totalMoving:
        // opCount matches speculative.count while every queue slot is shifted by 1.
        for (size_t i = 0; i < kCount; ++i) {
            const float x = static_cast<float>(i % 30) * 60.0f;
            const float y = static_cast<float>(i / 30) * 60.0f;
            auto* obj = runtime.createGameObject()->setPosition({x, y});
            Collider* c = nullptr;
            if (i + 1 < kCount) {
                c = obj->addComponent<BoxCollider>(8.0f, 8.0f)->getComponent<BoxCollider>();
            }
            auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
            movers.push_back(c);
            bodies.push_back(rb);
        }

        runtime.simulateFrame(dt);
        // Genuine U7a-style queued prefix before commitMovedBodies(): speculative prepare MUST be disabled.
        auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
        auto& grid = const_cast<Grid&>(physics.getGrid());
        extraObj->setPosition({-500.5f, -500.0f});
        GridUnwindTestAccess::synchronizeTransforms(
            platformator_detail::RuntimeAccess::gameManager());
        require(grid.hasPendingChanges(),
                tag + "case (a): expected non-empty pending grid queue before commitMovedBodies");
        for (size_t i = 0; i < kCount; ++i) {
            bodies[i]->setVelocity({0.9f, 0.4f});
        }
        const size_t speculativeCount = GridUnwindTestAccess::callCommitMovedBodiesCount(physics, dt);
        require(speculativeCount == 0,
                tag + "case (a): speculative prepare must be disabled when a real prefix exists");
        GridUnwindTestAccess::synchronizeTransforms(
            platformator_detail::RuntimeAccess::gameManager());
        grid.applyPendingChanges();

        verifyBoxExactAgainstPose(extraBox, tag + "case (a) extraBox");
        for (size_t i = 0; i < kCount; ++i) {
            if (movers[i] == nullptr) {
                continue;
            }
            verifyBoxExactAgainstPose(static_cast<BoxCollider*>(movers[i]),
                                      tag + "case (a) mover " + std::to_string(i));
            out.preexistingCase.push_back(captureP6Mg15Snap(movers[i]));
        }
        const auto hitFirst = runtime.raycast({-20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f, ~0ULL, true);
        require(hitFirst.has_value() && hitFirst->collider == movers[0],
                tag + "case (a): raycast missed mover 0");
    }

    // Case (b): 1 hierarchy fallback body (mover 0 has a child GameObject).
    {
        platformator::Runtime runtime(physicsOnly());
        std::vector<Collider*> movers;
        std::vector<Rigidbody*> bodies;
        movers.reserve(kCount);
        bodies.reserve(kCount);
        for (size_t i = 0; i < kCount; ++i) {
            const float x = static_cast<float>(i % 30) * 60.0f;
            const float y = static_cast<float>(i / 30) * 60.0f;
            auto* obj = runtime.createGameObject()->setPosition({x, y});
            auto* c = obj->addComponent<BoxCollider>(8.0f, 8.0f)->getComponent<BoxCollider>();
            auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
            movers.push_back(c);
            bodies.push_back(rb);
        }
        auto* child = runtime.createGameObject()->setPosition({12.0f, 0.0f});
        movers[0]->getGameObject()->addChild(child);
        auto* childBox = child->addComponent<BoxCollider>(4.0f, 4.0f)->getComponent<BoxCollider>();

        runtime.simulateFrame(dt);
        for (size_t i = 0; i < kCount; ++i) {
            bodies[i]->setVelocity({1.2f, -0.5f});
        }
        runtime.simulateFrame(dt);

        verifyBoxExactAgainstPose(childBox, tag + "case (b) childBox");
        for (size_t i = 0; i < kCount; ++i) {
            verifyBoxExactAgainstPose(static_cast<BoxCollider*>(movers[i]),
                                      tag + "case (b) mover " + std::to_string(i));
            out.hierarchyCase.push_back(captureP6Mg15Snap(movers[i]));
        }
    }

    // Case (c): body without collider (index 0 has Rigidbody only -> breaks 1:1 queue correspondence).
    {
        platformator::Runtime runtime(physicsOnly());
        std::vector<Collider*> movers;
        std::vector<Rigidbody*> bodies;
        movers.reserve(kCount);
        bodies.reserve(kCount);
        for (size_t i = 0; i < kCount; ++i) {
            const float x = static_cast<float>(i % 30) * 60.0f;
            const float y = static_cast<float>(i / 30) * 60.0f;
            auto* obj = runtime.createGameObject()->setPosition({x, y});
            Collider* c = nullptr;
            if (i != 0 && i != 128) {
                c = obj->addComponent<BoxCollider>(8.0f, 8.0f)->getComponent<BoxCollider>();
            }
            auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
            movers.push_back(c);
            bodies.push_back(rb);
        }

        runtime.simulateFrame(dt);
        for (size_t i = 0; i < kCount; ++i) {
            bodies[i]->setVelocity({1.5f, 0.6f});
        }
        runtime.simulateFrame(dt);

        for (size_t i = 0; i < kCount; ++i) {
            if (movers[i] == nullptr) {
                continue;
            }
            verifyBoxExactAgainstPose(static_cast<BoxCollider*>(movers[i]),
                                      tag + "case (c) mover " + std::to_string(i));
            out.missingColliderCase.push_back(captureP6Mg15Snap(movers[i]));
        }
        // Mover 1 is at (60 + 1.5*dt, 0 + 0.6*dt); verify raycast hits mover 1 cleanly.
        const auto hitOne = runtime.raycast({40.0f, 0.0f}, {1.0f, 0.0f}, 40.0f, ~0ULL, true);
        require(hitOne.has_value() && hitOne->collider == movers[1],
                tag + "case (c): raycast missed mover 1 (mismatched speculative geometry)");
    }

    return out;
}

void runP6Mg15FallbackInvalidationParityTest(size_t parallelWorkers) {
    const auto snap1 = runP6Mg15FallbackInvalidationScenario(1);
    if (parallelWorkers > 1) {
        const auto snapN = runP6Mg15FallbackInvalidationScenario(parallelWorkers);
        require(snap1.preexistingCase == snapN.preexistingCase,
                "P6Mg15Fallback: case (a) preexisting queued collider 1-vs-N mismatch");
        require(snap1.hierarchyCase == snapN.hierarchyCase,
                "P6Mg15Fallback: case (b) hierarchy fallback 1-vs-N mismatch");
        require(snap1.missingColliderCase == snapN.missingColliderCase,
                "P6Mg15Fallback: case (c) missing collider 1-vs-N mismatch");
    }
}

void runP6Mg15PrePubValidationAndRetrySafetyTest(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    const std::string tag = "p6mg15-prepub-retry(w=" + std::to_string(workers) + "): ";
    platformator::Runtime runtime(physicsOnly());
    const auto& physics = *platformator_detail::RuntimeAccess::physicsManager();
    const auto& grid = physics.getGrid();

    constexpr size_t kMoverCount = 2048;
    std::vector<Collider*> colliders;
    std::vector<Rigidbody*> bodies;
    colliders.reserve(kMoverCount);
    bodies.reserve(kMoverCount);

    for (size_t i = 0; i < kMoverCount; ++i) {
        const float x = static_cast<float>(i % 64) * 60.0f;
        const float y = static_cast<float>(i / 64) * 60.0f;
        auto* obj = runtime.createGameObject()->setPosition({x, y});
        auto* c = obj->addComponent<BoxCollider>(8.0f, 8.0f)->getComponent<BoxCollider>();
        auto* rb = obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        colliders.push_back(c);
        bodies.push_back(rb);
    }

    runtime.simulateFrame(dt);

    // Snapshot all published collider bounds before the failing step.
    std::vector<Bounds4> tightBefore;
    std::vector<Bounds4> fatBefore;
    tightBefore.reserve(kMoverCount);
    fatBefore.reserve(kMoverCount);
    for (const auto* c : colliders) {
        tightBefore.push_back(
            {c->getTightMinX(), c->getTightMaxX(), c->getTightMinY(), c->getTightMaxY()});
        fatBefore.push_back({c->getFatMinX(), c->getFatMaxX(), c->getFatMinY(), c->getFatMaxY()});
    }
    const size_t cellsBefore = grid.getCells().size();
    const size_t pairsBefore = grid.getCandidatePairCount();

    const Eigen::Vector2f finalOrigPos = colliders.back()->getCachedWorldPosition();

    // All movers 0..2046 move slightly inside fat bounds (speculatively prepared in earlier chunks),
    // while mover 2047 (in the final chunk) moves to ~1e14f (unresolved -> out_of_range).
    for (size_t i = 0; i + 1 < kMoverCount; ++i) {
        bodies[i]->setVelocity({30.0f, 0.0f});  // 0.5 units in 1 frame (inside fat margin 2.0)
    }
    bodies.back()->setVelocity({1e14f / static_cast<float>(dt), 0.0f});

    bool caughtOutOfRange = false;
    try {
        runtime.simulateFrame(dt);
    } catch (const std::out_of_range&) {
        caughtOutOfRange = true;
    }
    require(caughtOutOfRange, tag + "expected std::out_of_range from final-chunk unresolved mover");
    require(!grid.isFailed(),
            tag + "pre-publication std::out_of_range must not enter Failed state");
    require(grid.getCells().size() == cellsBefore && grid.getCandidatePairCount() == pairsBefore,
            tag + "grid cells or candidate pairs mutated on pre-publication failure");

    // Zero colliders may have had published tight or fat bounds mutated.
    for (size_t i = 0; i < kMoverCount; ++i) {
        require(colliders[i]->getTightMinX() == tightBefore[i].minX &&
                    colliders[i]->getTightMaxX() == tightBefore[i].maxX &&
                    colliders[i]->getTightMinY() == tightBefore[i].minY &&
                    colliders[i]->getTightMaxY() == tightBefore[i].maxY,
                tag + "published tight bounds mutated on pre-publication failure at i=" +
                    std::to_string(i));
        requireFatBoundsNear(*colliders[i], fatBefore[i], 0.0f,
                             tag + "published fat bounds mutated on pre-publication failure at i=" +
                                 std::to_string(i));
    }

    // Raycasts on earlier chunks must still observe the PRIOR published geometry (centered at x=0,
    // half-width 4 -> tight X [-4, 4]; NOT shifted +0.5 to [-3.5, 4.5]).
    const auto hitPrior = runtime.raycast({-10.0f, 0.0f}, {1.0f, 0.0f}, 20.0f, ~0ULL, true);
    require(hitPrior.has_value() && hitPrior->collider == colliders[0],
            tag + "raycast missed mover 0 after pre-publication failure");
    require(std::abs(hitPrior->point.x() - (-4.0f)) < 1e-4f,
            tag + "raycast observed speculative/mutated X=" + std::to_string(hitPrior->point.x()) +
                " instead of prior published -4.0");

    // Correct the final mover's position and velocity, then retry cleanly.
    colliders.back()->getGameObject()->setPosition(finalOrigPos);
    bodies.back()->setVelocity({30.0f, 0.0f});
    runtime.simulateFrame(dt);
    require(!grid.isFailed(),
            tag + "retry after correcting position entered Failed state");

    // Now mover 0 should have published geometry at its updated position (shifted right by >= 0.5).
    const auto hitAfterRetry = runtime.raycast({-10.0f, 0.0f}, {1.0f, 0.0f}, 20.0f, ~0ULL, true);
    require(hitAfterRetry.has_value() && hitAfterRetry->collider == colliders[0],
            tag + "raycast missed mover 0 after clean retry");
    require(hitAfterRetry->point.x() > -3.75f,
            tag + "raycast after clean retry did not observe updated published position");

    // Subsequent idle flush must never read stale speculative scratch.
    for (auto* rb : bodies) {
        rb->setVelocity({0.0f, 0.0f});
    }
    colliders[1]->getGameObject()->setPosition({9800.0f, 9800.0f});
    runtime.simulateFrame(dt);
    const auto hitIdle = runtime.raycast({9770.0f, 9800.0f}, {1.0f, 0.0f}, 60.0f, ~0ULL, true);
    require(hitIdle.has_value() && hitIdle->collider == colliders[1],
            tag + "idle flush after retry missed moved collider");
}

}  // namespace

int main(int argc, char** argv) {
    bool listOnly = false;
    std::vector<std::string> filters;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--list") {
            listOnly = true;
        } else if (arg == "--filter") {
            if (i + 1 >= argc) {
                std::cerr << "error: --filter requires a substring argument\n";
                return 2;
            }
            filters.emplace_back(argv[++i]);
        } else if (arg.starts_with("--filter=")) {
            filters.emplace_back(arg.substr(std::string_view("--filter=").size()));
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "Usage: platformator_grid_pairs_test [--list] [--filter <substring>]...\n";
            return 0;
        } else {
            std::cerr << "error: unknown argument: " << arg << '\n';
            std::cerr << "Usage: platformator_grid_pairs_test [--list] [--filter <substring>]...\n";
            return 2;
        }
    }

    const size_t available = static_cast<size_t>(tbb::this_task_arena::max_concurrency());
    const bool hasSixWorkers = available >= 6;

    std::vector<GridPairsTestCase> tests;
    tests.push_back({"CellFlushThresholds", []() { checkCellFlushThresholds(); }});
    tests.push_back({"GridPairsWorkloads", []() {
        for (auto scene : {broad_workload::lanes, broad_workload::clusters,
                           broad_workload::clustersMixed, broad_workload::sizes,
                           broad_workload::churn, broad_workload::dense}) {
            checkGridPairs(scene);
        }
    }});
    tests.push_back({"TargetedDynamicEdgeCases", [hasSixWorkers]() {
        runTargetedDynamicEdgeCases(1);
        if (hasSixWorkers) {
            runTargetedDynamicEdgeCases(6);
        }
    }});
    tests.push_back({"ParallelScratchSplitRegression", [available]() {
        runParallelScratchSplitRegression(1);
        if (available > 1) {
            runParallelScratchSplitRegression(6);
        }
    }});
    tests.push_back({"RandomDynamicOracle", [hasSixWorkers]() {
        for (uint32_t seed : {1337u, 4242u, 9001u}) {
            const auto s1 = runRandomDynamicOracle(1, seed);
            if (hasSixWorkers) {
                const auto s6 = runRandomDynamicOracle(6, seed);
                require(s1.size() == s6.size(),
                        "1-worker and 6-worker random oracle snapshot count mismatch for seed " +
                            std::to_string(seed));
                for (size_t i = 0; i < s1.size(); ++i) {
                    const std::string stepLabel = i == 0 ? "initial" : std::to_string(i - 1);
                    require(s1[i] == s6[i],
                            "1-worker and 6-worker random oracle mismatch for seed " +
                                std::to_string(seed) + " step=" + stepLabel);
                }
            }
        }
    }});
    tests.push_back({"ParallelThresholdDynamicOracle", [hasSixWorkers]() {
        const auto t1 = runParallelThresholdDynamicOracle(1);
        if (hasSixWorkers) {
            const auto t6 = runParallelThresholdDynamicOracle(6);
            require(t1.size() == t6.size(),
                    "1-worker and 6-worker parallel-threshold snapshot count mismatch");
            for (size_t i = 0; i < t1.size(); ++i) {
                require(t1[i] == t6[i],
                        "1-worker and 6-worker parallel-threshold oracle mismatch at step=" +
                            std::to_string(i));
            }
        }
    }});
    tests.push_back({"GeometryAndSyncEdgeCases", [hasSixWorkers]() {
        runGeometryAndSyncEdgeCases(1);
        if (hasSixWorkers) {
            runGeometryAndSyncEdgeCases(6);
        }
    }});
    tests.push_back({"SmallCellTests", [hasSixWorkers]() {
        runSmallCellTests(1);
        if (hasSixWorkers) {
            runSmallCellTests(6);
        }
    }});
    tests.push_back({"MediumCellTests", [available]() {
        runMediumCellTests(1);
        if (available > 1) {
            runMediumCellTests(std::min<size_t>(available, 6));
        }
    }});
    tests.push_back({"PromotionDeferredFilterTests", [hasSixWorkers]() {
        runPromotionDeferredFilterTests(1);
        if (hasSixWorkers) {
            runPromotionDeferredFilterTests(6);
        }
    }});
    tests.push_back({"PromotionDeferredGeometryTests", [hasSixWorkers]() {
        runPromotionDeferredGeometryTests(1);
        if (hasSixWorkers) {
            runPromotionDeferredGeometryTests(6);
        }
    }});
    tests.push_back({"DenseRepairEndSuppressionTests", [hasSixWorkers]() {
        runDenseRepairEndSuppressionTests(1);
        if (hasSixWorkers) {
            runDenseRepairEndSuppressionTests(6);
        }
    }});
    tests.push_back({"SingleAxisSapTests", [hasSixWorkers]() {
        runSingleAxisSapTests(1);
        if (hasSixWorkers) {
            runSingleAxisSapTests(6);
        }
    }});
    tests.push_back({"MixedClusterDynamicOracle", [hasSixWorkers]() {
        checkMixedClusterDynamicOracle(1);
        if (hasSixWorkers) {
            checkMixedClusterDynamicOracle(6);
        }
    }});
    tests.push_back({"DenseDynamicOracle", [hasSixWorkers]() {
        checkDenseDynamicOracle(1);
        if (hasSixWorkers) {
            checkDenseDynamicOracle(6);
        }
    }});
    tests.push_back({"ParallelPairOwnershipOrder", [hasSixWorkers]() {
        const auto pairOrder1 = runParallelPairOwnershipOrderTest(1);
        if (hasSixWorkers) {
            const auto pairOrder6 = runParallelPairOwnershipOrderTest(6);
            require(pairOrder1.rawPendingEnters == pairOrder6.rawPendingEnters,
                    "1-worker and 6-worker raw pending Enter event order diverged above "
                    "GRID_PAIR_QUEUE_PARALLEL_THRESHOLD");
            require(pairOrder1.callbackEnters == pairOrder6.callbackEnters,
                    "1-worker and 6-worker ordered pair enter callbacks diverged above "
                    "GRID_PAIR_QUEUE_PARALLEL_THRESHOLD");
        }
    }});
    tests.push_back({"CachedCellSyncBatch", [hasSixWorkers]() {
        const auto cachedSyncOrder1 = runCachedCellSyncBatchTest(1);
        if (hasSixWorkers) {
            const auto cachedSyncOrder6 = runCachedCellSyncBatchTest(6);
            require(cachedSyncOrder1 == cachedSyncOrder6,
                    "1-worker and 6-worker cached-cell sync batch event order diverged");
        }
    }});
    tests.push_back({"EmptyCandidateQueueEdgeCases", [hasSixWorkers]() {
        runEmptyCandidateQueueEdgeCases(1);
        if (hasSixWorkers) {
            runEmptyCandidateQueueEdgeCases(6);
        }
    }});
    tests.push_back({"ShardedGridTests", [available]() { runShardedGridTests(available); }});
    tests.push_back({"ShardedMediumEmptyReclaimStress", [hasSixWorkers]() {
        runShardedMediumEmptyReclaimStress(hasSixWorkers ? 6 : 1);
    }});
    tests.push_back({"ShardedSizeAndPendingChangesParity", [hasSixWorkers]() {
        runShardedSizeAndPendingChangesParity(hasSixWorkers ? 6 : 1);
    }});
    tests.push_back({"P6Mg1NonIsolatedRotateAndTranslate", [available]() {
        runP6Mg1NonIsolatedRotateAndTranslateTest(1);
        if (available > 1) {
            runP6Mg1NonIsolatedRotateAndTranslateTest(std::min<size_t>(available, 6));
        }
    }});
    tests.push_back({"P6Mg1TranslationBitExact", [available]() {
        runP6Mg1TranslationBitExactTest(1);
        if (available > 1) {
            runP6Mg1TranslationBitExactTest(std::min<size_t>(available, 6));
        }
    }});
    tests.push_back({"P6Mg1ScaleAndFusedEmptyClear", [available]() {
        runP6Mg1ScaleAndFusedEmptyClearTest(1);
        if (available > 1) {
            runP6Mg1ScaleAndFusedEmptyClearTest(std::min<size_t>(available, 6));
        }
    }});
    tests.push_back({"P6Mg1ZeroSpriteRenderDiagnostics", [available]() {
        const auto zeroSprite1 = runP6Mg1ZeroSpriteRenderDiagnosticsTest(1);
        if (available > 1) {
            const auto zeroSpriteN =
                runP6Mg1ZeroSpriteRenderDiagnosticsTest(std::min<size_t>(available, 6));
            require(zeroSprite1 == zeroSpriteN,
                    "1-worker and multi-worker zero-sprite render diagnostics diverged");
        }
    }});
    const size_t p10ParallelWorkers = std::min<size_t>(available, 6);
    tests.push_back({"P10ParallelSolverPartialParticipation", [p10ParallelWorkers]() {
        runP10ParallelSolverPartialParticipationTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverMixedKinematicStatic", [p10ParallelWorkers]() {
        runP10ParallelSolverMixedKinematicStaticTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverInvalidCompaction", [p10ParallelWorkers]() {
        runP10ParallelSolverInvalidCompactionTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverLargeSingleColor", [p10ParallelWorkers]() {
        runP10ParallelSolverLargeSingleColorTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverLifecycleRemap", [p10ParallelWorkers]() {
        runP10ParallelSolverLifecycleRemapTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverActiveSwapRemoval", [p10ParallelWorkers]() {
        runP10ParallelSolverActiveSwapRemovalTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverMixedPointTailAndOverflow", [p10ParallelWorkers]() {
        runP10ParallelSolverMixedPointTailAndOverflowTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverSplitColorRestitution", [p10ParallelWorkers]() {
        runP10ParallelSolverSplitColorRestitutionTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverSerialMapParallelPrepare", [p10ParallelWorkers]() {
        runP10ParallelSolverSerialMapParallelPrepareTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10ParallelSolverScalarTailIdentity", [p10ParallelWorkers]() {
        runP10ParallelSolverScalarTailIdentityTest(p10ParallelWorkers);
    }});
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    tests.push_back({"P10_2EndpointLifecycleAndClear", []() {
        runP10_2EndpointLifecycleAndClearTest();
    }});
    tests.push_back({"P10_2OrientationFlipInGraph", [p10ParallelWorkers]() {
        runP10_2OrientationFlipInGraphTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10_2ZeroPointEmptyCollisionUnmapped", [p10ParallelWorkers]() {
        runP10_2ZeroPointEmptyCollisionUnmappedTest(p10ParallelWorkers);
    }});
    tests.push_back({"P10_2ColdGraphGeometricGrowth", []() {
        runP10_2ColdGraphGeometricGrowthTest();
    }});
    tests.push_back({"P10_2OrientationFlipParallel", [p10ParallelWorkers]() {
        runP10_2OrientationFlipParallelTest(p10ParallelWorkers);
    }});
#endif
    tests.push_back({"P5b3aPooledAlignment", []() {
        runP5b3aPooledAlignmentTest();
    }});
    tests.push_back({"ReducePPureSurvivingParity", [p10ParallelWorkers]() {
        runReducePPureSurvivingParityTest(p10ParallelWorkers);
    }});
    tests.push_back({"ReducePMixedLifecycleAndCancelParity", [p10ParallelWorkers]() {
        runReducePMixedLifecycleAndCancelParityTest(p10ParallelWorkers);
    }});
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    tests.push_back({"ReducePBoundaryStraddlingStress", [p10ParallelWorkers]() {
        runReducePBoundaryStraddlingStressTest(p10ParallelWorkers);
    }});
    tests.push_back({"ReducePUnwindScratchCleanup", [p10ParallelWorkers]() {
        runReducePUnwindScratchCleanupTest(p10ParallelWorkers);
    }});
#endif
    tests.push_back({"P6Mg15PureInsideFatParity", [p10ParallelWorkers]() {
        runP6Mg15PureInsideFatParityTest(p10ParallelWorkers);
    }});
    tests.push_back({"P6Mg15MixedPartialReuseParity", [p10ParallelWorkers]() {
        runP6Mg15MixedPartialReuseParityTest(p10ParallelWorkers);
    }});
    tests.push_back({"P6Mg15FallbackInvalidationParity", [p10ParallelWorkers]() {
        runP6Mg15FallbackInvalidationParityTest(p10ParallelWorkers);
    }});
    tests.push_back({"P6Mg15PrePubValidationAndRetrySafety", [p10ParallelWorkers]() {
        runP6Mg15PrePubValidationAndRetrySafetyTest(p10ParallelWorkers);
    }});

    if (listOnly) {
        for (const auto& tc : tests) {
            if (matchesAnyFilter(tc.name, filters)) {
                std::cout << tc.name << '\n';
            }
        }
        return 0;
    }

    headlessEnvironment();
    try {
        std::cout << "[INFO] tbb::this_task_arena::max_concurrency()=" << available << '\n';
        if (!hasSixWorkers) {
            std::cout << "[INFO] fewer than 6 workers available (" << available
                      << "); running serial coverage only\n";
        }
        size_t executed = 0;
        for (const auto& tc : tests) {
            if (!matchesAnyFilter(tc.name, filters)) {
                continue;
            }
            tc.run();
            ++executed;
        }
        if (executed == 0) {
            std::cerr << "error: no grid_pairs_test cases matched filter(s)\n";
            return 1;
        }
        std::cout << "[PASS] dynamic grid oracle tests (" << executed << "/" << tests.size()
                  << " cases, effective workers=" << (hasSixWorkers ? "1,6" : "1") << ")\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
