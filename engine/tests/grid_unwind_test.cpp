#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/info.h>
#include <oneapi/tbb/task_arena.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <numbers>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "core/testfailpoints.h"
#include "physics/broadphase/grid.h"
#include "physics/broadphase/gridcell.h"
#include "physics/broadphase/gridmaps.h"
#include "physics/colliderpair.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"
#include "test_support.h"

struct GridUnwindTestAccess {
    static bool isFailed(const Grid& grid) noexcept {
        return grid.failed;
    }

    static size_t activeMediumCellCount(const Grid& grid) noexcept {
        return grid.activeMediumCellCount;
    }

    static size_t pendingRetiredCount(const Grid& grid) noexcept {
        return grid.pendingRetiredColliders.size();
    }

    static size_t dirtyCellCount(const Grid& grid) noexcept {
        return grid.cellsWithOperations.size();
    }

    static size_t shardDirtyCellTotal(const Grid& grid) noexcept {
        size_t total = 0;
        for (const auto& ws : grid.scratch.shardWork) {
            total += ws.dirtyCells.size();
        }
        return total;
    }

    static size_t shardNonNullTransferTotal(const Grid& grid) noexcept {
        size_t total = 0;
        for (const auto& ws : grid.scratch.shardWork) {
            for (const MediumCell* ptr : ws.mediumCellTransfer) {
                if (ptr != nullptr) {
                    ++total;
                }
            }
        }
        for (const MediumCell* ptr : grid.scratch.mediumCellTransfer) {
            if (ptr != nullptr) {
                ++total;
            }
        }
        return total;
    }

    static size_t immediateChangeCount(const Grid& grid) noexcept {
        return grid.colliderChanges.immediate().size();
    }

    static const Collider* immediateChangeAt(const Grid& grid, size_t idx) noexcept {
        return grid.colliderChanges.immediate()[idx];
    }

    static bool anyImmediateNull(const Grid& grid) noexcept {
        for (const Collider* c : grid.colliderChanges.immediate()) {
            if (c == nullptr) {
                return true;
            }
        }
        return false;
    }

    static void queueSyncCollider(Grid& grid, Collider* collider) {
        grid.queueSyncCollider(collider);
    }

    static size_t localPairDeltaTotal(const Grid& grid) noexcept {
        size_t total = 0;
        for (const auto& local : grid.activePairDeltaCollector.localPairDeltas) {
            total += local.size();
        }
        return total;
    }

    static size_t reduceChunkLifecycleTotal(const Grid& grid) noexcept {
        size_t total = 0;
        for (const auto& chunk : grid.scratch.reduceChunks) {
            total += chunk.lifecycleDeltas.size();
        }
        return total;
    }

    static GridCell& getOrCreateCell(Grid& grid, const GridCellKey& key) {
        return grid.cells.getOrCreate(key, &grid);
    }

    static uint32_t pendingOpIndex(const GridCell& cell) noexcept {
        return cell.pendingOpIndex;
    }

    static GridCellPendingOps& callEnsureCellPendingOps(Grid& grid, GridCell& cell) {
        return grid.ensureCellPendingOps(cell);
    }

    static GridCellPendingOps& callEnsureShardPendingOps(Grid& grid, size_t shardIdx,
                                                         GridCell& cell) {
        return Grid::ensureShardPendingOps(grid.scratch.shardWork[shardIdx], cell);
    }

    static bool shardDirtyEmpty(const Grid& grid, size_t shardIdx) noexcept {
        return grid.scratch.shardWork[shardIdx].dirtyCells.empty();
    }

    static void callCommitMovedBodies(PhysicsManager& physics, double dt) {
        physics.commitMovedBodies(dt);
    }

    static void synchronizeTransforms(GameManager& gm) {
        gm.synchronizeTransforms();
    }

    static void injectPendingSceneRequest(GameManager& gm, std::optional<std::string> path) {
        gm.pendingSceneRequest = GameManager::SceneRequest{std::move(path)};
    }

    static void callCommitMutationsAndSceneChanges(GameManager& gm) {
        gm.commitMutationsAndSceneChanges(CommitPoint::Immediate);
    }

    static bool hasFailedTransaction(const PhysicsManager& physics) noexcept {
        return physics.hasFailedTransaction();
    }

    static size_t graphEndpointCount(const PhysicsManager& physics) noexcept {
        return physics.scratch->graph.denseEndpoints.size();
    }

    static size_t graphContactCount(const PhysicsManager& physics) noexcept {
        return physics.scratch->graph.contactCount;
    }

    static uint8_t solverColor(const ColliderPair& pair) noexcept {
        return pair.solverColor;
    }

    static Grid& mutableGrid(PhysicsManager& physics) noexcept {
        return physics.grid;
    }

    template <typename Fn>
    static void forEachCandidatePair(const Grid& grid, Fn&& fn) {
        grid.candidateCollisions.forEach(fn);
    }
};

namespace {
using namespace test_support;
using platformator::test_failpoints::FailpointId;
using platformator::test_failpoints::ScopedFailpoint;

constexpr double kDt = FIXED_TIME_STEP;
constexpr float kCell = static_cast<float>(GRID_CELL_SIZE);

PhysicsManager& physicsMgr() {
    return *platformator_detail::RuntimeAccess::physicsManager();
}

const Grid& physicsGrid() {
    return physicsMgr().getGrid();
}

struct DestructionTracker : test_support::Behavior {
    explicit DestructionTracker(std::atomic<int>& counter) : counter(counter) {}
    ~DestructionTracker() override {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<int>& counter;
};

struct StepCounterBehavior : test_support::Behavior {
    explicit StepCounterBehavior(std::atomic<int>& counter) : counter(counter) {}
    void fixedUpdate(double) override {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
    void update(double) override {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<int>& counter;
};

void attachDestructionTracker(GameObject* object, std::atomic<int>& counter) {
    if (!object->getComponent<ScriptComponent>()) {
        object->addComponent<ScriptComponent>();
    }
    object->getComponent<ScriptComponent>()->addBehavior(new DestructionTracker(counter));
}

GameObject* spawnObject(platformator::Runtime& runtime, const std::string& name,
                        Eigen::Vector2f pos) {
    auto* go = runtime.createGameObject();
    go->setName(name);
    go->setPosition(pos);
    return go;
}

BoxCollider* addStaticBox(platformator::Runtime& runtime, const std::string& name,
                          Eigen::Vector2f pos, float w, float h,
                          std::atomic<int>* destroyCounter = nullptr) {
    auto* go = spawnObject(runtime, name, pos);
    if (destroyCounter != nullptr) {
        attachDestructionTracker(go, *destroyCounter);
    }
    go->addComponent<BoxCollider>(w, h);
    auto* col = go->getComponent<BoxCollider>();
    col->setCollisionGroup(1ULL);
    col->setCollisionMask(1ULL);
    return col;
}

BoxCollider* addDynamicBox(platformator::Runtime& runtime, const std::string& name,
                           Eigen::Vector2f pos, float w, float h, Eigen::Vector2f vel,
                           float angVel = 0.0f, std::atomic<int>* destroyCounter = nullptr) {
    auto* go = spawnObject(runtime, name, pos);
    if (destroyCounter != nullptr) {
        attachDestructionTracker(go, *destroyCounter);
    }
    go->addComponent<Rigidbody>();
    auto* rb = go->getComponent<Rigidbody>();
    rb->setGravity(0.0f);
    rb->setVelocity(vel);
    rb->setAngularVelocity(angVel);
    go->addComponent<BoxCollider>(w, h);
    auto* col = go->getComponent<BoxCollider>();
    col->setCollisionGroup(1ULL);
    col->setCollisionMask(1ULL);
    return col;
}

std::vector<GridCellKey> collectNonAdjacentKeysForShard(size_t targetShard, size_t count) {
    std::vector<GridCellKey> keys;
    keys.reserve(count);
    for (int iy = 0; keys.size() < count; ++iy) {
        for (int ix = 0; ix < 256 && keys.size() < count; ++ix) {
            const GridCellKey key{ix * 2, iy * 2};
            if (ShardedCellMap<32>::shardIndex(key) == targetShard) {
                keys.push_back(key);
            }
        }
    }
    return keys;
}

void verifyFreshSceneReuse(platformator::Runtime& runtime, const std::string& tag) {
    auto& grid = physicsGrid();
    require(!GridUnwindTestAccess::isFailed(grid), tag + ": grid still failed after clearScene");
    require(!GridUnwindTestAccess::hasFailedTransaction(physicsMgr()),
            tag + ": physics still failed after clearScene");
    require(GridUnwindTestAccess::activeMediumCellCount(grid) == 0,
            tag + ": activeMediumCellCount non-zero after clearScene");

    auto* a = addStaticBox(runtime, "reuse_a", {100.0f, 100.0f}, 24.0f, 24.0f);
    auto* b = addStaticBox(runtime, "reuse_b", {110.0f, 100.0f}, 24.0f, 24.0f);
    runtime.simulateFrame(kDt);

    require(grid.getCells().size() >= 1, tag + ": reuse scene has no occupied cells");
    require(grid.getCandidatePairCount() >= 1, tag + ": reuse scene missing overlapping pair");
    const auto hit = runtime.raycast({20.0f, 100.0f}, {1.0f, 0.0f}, 200.0f, 1ULL, true);
    require(hit.has_value() && (hit->collider == a || hit->collider == b),
            tag + ": reuse raycast failed");
}

void verifyFailClosedInterlock(platformator::Runtime& runtime, const std::string& tag) {
    auto& grid = physicsGrid();
    require(GridUnwindTestAccess::isFailed(grid) ||
                GridUnwindTestAccess::hasFailedTransaction(physicsMgr()),
            tag + ": expected failed transaction state");

    bool simRejected = false;
    try {
        runtime.simulateFrame(kDt);
    } catch (const std::logic_error&) {
        simRejected = true;
    }
    require(simRejected, tag + ": expected simulateFrame() to throw logic_error while failed");

    bool mutateRejected = false;
    try {
        runtime.createGameObject();
    } catch (const std::logic_error&) {
        mutateRejected = true;
    }
    require(mutateRejected,
            tag + ": expected createGameObject() to throw logic_error while failed");

    bool sceneReqRejected = false;
    try {
        runtime.loadScene("/nonexistent/p5d_rev2_rejected_while_failed.json");
    } catch (const std::logic_error&) {
        sceneReqRejected = true;
    }
    require(sceneReqRejected,
            tag + ": expected loadScene()/requestScene() to throw logic_error while failed");
}

// ============================================================================
// U1 — Retirement lifetime (672 retired colliders across 96 cells) &
//      Expanded Interlock Coverage (idle commit, scene install, prep+cleanup,
//      queued scene transition, non-main-thread clearObjects)
// ============================================================================
void testU1RetirementLifetime(size_t workers) {
    constexpr size_t kCellCount = 96;
    constexpr size_t kPerCell = 7;
    constexpr size_t kTotal = kCellCount * kPerCell;  // 672 > 512 parallel threshold

    if (workers < 2) {
        std::cout << "U1a/U1b (parallel retirement lifetime): SKIPPED (max_concurrency="
                  << workers << " < 2)\n";
    } else {
        // Part A: fail after retirement compaction -> verify no premature destruction -> clearScene
        // -> reuse
        {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        std::vector<GameObject*> objects;
        objects.reserve(kTotal);

        for (size_t c = 0; c < kCellCount; ++c) {
            const float cx = static_cast<float>((c % 16) * 2) * kCell + kCell * 0.5f;
            const float cy = static_cast<float>((c / 16) * 2) * kCell + kCell * 0.5f;
            for (size_t k = 0; k < kPerCell; ++k) {
                auto* col = addStaticBox(runtime,
                                         "u1_" + std::to_string(c) + "_" + std::to_string(k),
                                         {cx + static_cast<float>(k) * 2.0f, cy}, 8.0f, 8.0f,
                                         &destroyed);
                objects.push_back(col->getGameObject());
            }
        }
        runtime.simulateFrame(kDt);
        require(destroyed.load() == 0, "U1: unexpected destruction during setup");

        ScopedFailpoint fp(FailpointId::GridRetireBeforeStepA, 0);
        bool caughtBadAlloc = false;
        try {
            runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                for (GameObject* go : objects) {
                    go->destroy();
                }
            });
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }

        require(caughtBadAlloc, "U1: expected std::bad_alloc to propagate");
        require(fp.fired(), "U1: failpoint did not fire");
        // Critical P0 invariant (kills Negative Control 1):
        require(destroyed.load() == 0,
                "U1: retired entities were prematurely destroyed on failed grid flush");

        auto& grid = physicsGrid();
        require(grid.getCells().size() == 0, "U1: grid cells not cleared on abortFlush");
        require(GridUnwindTestAccess::activeMediumCellCount(grid) == 0,
                "U1: leaked medium cells on abortFlush");
        require(GridUnwindTestAccess::pendingRetiredCount(grid) == 0,
                "U1: pendingRetiredColliders not cleared on abortFlush");

        verifyFailClosedInterlock(runtime, "U1");

        // Verify a pre-existing queued scene request cannot bypass Phase::Failed via
        // commitMutationsAndSceneChanges().
        auto& gm = platformator_detail::RuntimeAccess::gameManager();
        GridUnwindTestAccess::injectPendingSceneRequest(gm, std::nullopt);
        bool queuedBypassRejected = false;
        try {
            GridUnwindTestAccess::callCommitMutationsAndSceneChanges(gm);
        } catch (const std::logic_error&) {
            queuedBypassRejected = true;
        }
        require(queuedBypassRejected,
                "U1: queued scene transition bypassed Phase::Failed in "
                "commitMutationsAndSceneChanges");
        require(destroyed.load() == 0,
                "U1: rejected queued scene transition prematurely destroyed entities");

        // Verify non-main-thread clearObjects() rejects safely without reading phase unsafely.
        bool bgClearRejected = false;
        std::thread bg([&] {
            try {
                runtime.clearScene();
            } catch (const std::logic_error&) {
                bgClearRejected = true;
            }
        });
        bg.join();
        require(bgClearRejected, "U1: non-main-thread clearScene() must throw logic_error");
        require(destroyed.load() == 0,
                "U1: non-main-thread clearScene() prematurely destroyed entities");

        runtime.clearScene();
        require(destroyed.load() == static_cast<int>(kTotal),
                "U1: clearScene must destroy each retired entity exactly once");
        verifyFreshSceneReuse(runtime, "U1");
    }

    // Part B: direct runtime shutdown after failure without calling clearScene()
    {
        std::atomic<int> destroyed{0};
        {
            tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
            platformator::Runtime runtime(physicsOnly());
            std::vector<GameObject*> objects;
            objects.reserve(kTotal);
            for (size_t c = 0; c < kCellCount; ++c) {
                const float cx = static_cast<float>((c % 16) * 2) * kCell + kCell * 0.5f;
                const float cy = static_cast<float>((c / 16) * 2) * kCell + kCell * 0.5f;
                for (size_t k = 0; k < kPerCell; ++k) {
                    auto* col = addStaticBox(
                        runtime, "u1b_" + std::to_string(c) + "_" + std::to_string(k),
                        {cx + static_cast<float>(k) * 2.0f, cy}, 8.0f, 8.0f, &destroyed);
                    objects.push_back(col->getGameObject());
                }
            }
            runtime.simulateFrame(kDt);

            ScopedFailpoint fp(FailpointId::GridRetireBeforeStepA, 0);
            bool caughtBadAlloc = false;
            try {
                runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                    for (GameObject* go : objects) {
                        go->destroy();
                    }
                });
            } catch (const std::bad_alloc&) {
                caughtBadAlloc = true;
            }
            require(caughtBadAlloc && fp.fired(), "U1-shutdown: failpoint did not fire");
            require(destroyed.load() == 0,
                    "U1-shutdown: premature destruction before runtime teardown");
        }
        require(destroyed.load() == static_cast<int>(kTotal),
                "U1-shutdown: direct shutdown must destroy each entity exactly once");
    }
    }

    // Part C: Failed idle commit -> fail-closed -> clearScene -> reuse
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        auto* box = addStaticBox(runtime, "u1c_idle", {100.0f, 100.0f}, 16.0f, 16.0f, &destroyed);
        runtime.simulateFrame(kDt);

        ScopedFailpoint fp(FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush, 0);
        bool caughtBadAlloc = false;
        try {
            box->getGameObject()->destroy();
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }
        require(caughtBadAlloc && fp.fired(), "U1c-idle: expected bad_alloc on idle destroy()");
        require(destroyed.load() == 0,
                "U1c-idle: retired entity prematurely destroyed on failed idle commit");
        verifyFailClosedInterlock(runtime, "U1c-idle");
        runtime.clearScene();
        require(destroyed.load() == 1, "U1c-idle: clearScene must destroy retired entity once");
        verifyFreshSceneReuse(runtime, "U1c-idle");
    }

    // Part D: Failed scene installation -> fail-closed -> clearScene -> reuse
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        const std::filesystem::path tempScenePath =
            std::filesystem::temp_directory_path() / "p5d_sg_unwind_rev2_install_scene.json";
        {
            platformator::Runtime runtime(physicsOnly());
            addStaticBox(runtime, "u1d_box_a", {100.0f, 100.0f}, 20.0f, 20.0f);
            addStaticBox(runtime, "u1d_box_b", {300.0f, 100.0f}, 20.0f, 20.0f);
            runtime.saveScene(Scene(tempScenePath.string()));

            ScopedFailpoint fp(FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush, 0);
            bool caughtBadAlloc = false;
            try {
                runtime.loadScene(tempScenePath.string());
            } catch (const std::bad_alloc&) {
                caughtBadAlloc = true;
            }
            require(caughtBadAlloc && fp.fired(),
                    "U1d-install: expected bad_alloc during scene installation");
            verifyFailClosedInterlock(runtime, "U1d-install");
            runtime.clearScene();
            verifyFreshSceneReuse(runtime, "U1d-install");
        }
        std::error_code ec;
        std::filesystem::remove(tempScenePath, ec);
    }

    // Part E: Failed scene preparation followed by failed cleanup -> fail-closed -> clearScene
    {
        struct PrepCleanupTriggerBehavior : test_support::Behavior {
            PrepCleanupTriggerBehavior(platformator::Runtime& runtime, GameObject* target,
                                       bool& triggered)
                : runtime(runtime), target(target), triggered(triggered) {}
            void update(double) override {
                if (triggered) {
                    return;
                }
                triggered = true;
                target->destroy();
                runtime.loadScene("/nonexistent/p5d_rev2_missing_scene_for_prep_cleanup.json");
            }
            platformator::Runtime& runtime;
            GameObject* target;
            bool& triggered;
        };

        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        auto* box = addStaticBox(runtime, "u1e_prep", {100.0f, 100.0f}, 16.0f, 16.0f, &destroyed);
        bool triggered = true;
        auto* triggerObj = spawnObject(runtime, "u1e_trigger", {300.0f, 100.0f});
        triggerObj->addComponent<ScriptComponent>();
        triggerObj->getComponent<ScriptComponent>()->addBehavior(
            new PrepCleanupTriggerBehavior(runtime, box->getGameObject(), triggered));
        runtime.simulateFrame(kDt);
        triggered = false;

        ScopedFailpoint fp(FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush, 0);
        bool caughtBadAlloc = false;
        bool caughtNonBadAlloc = false;
        try {
            runtime.simulateFrame(kDt);
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        } catch (const std::exception&) {
            caughtNonBadAlloc = true;
        }
        require(triggered, "U1e-prep-cleanup: script update callback did not trigger");
        require(fp.fired(), "U1e-prep-cleanup: cleanup failpoint did not fire");
        require(!caughtBadAlloc && caughtNonBadAlloc,
                "U1e-prep-cleanup: expected original non-bad_alloc exception to survive cleanup "
                "bad_alloc");
        require(destroyed.load() == 0,
                "U1e-prep-cleanup: premature retirement after failed scene prep cleanup");
        verifyFailClosedInterlock(runtime, "U1e-prep-cleanup");
        runtime.clearScene();
        require(destroyed.load() == 1,
                "U1e-prep-cleanup: clearScene must destroy surviving retired entity once");
        verifyFreshSceneReuse(runtime, "U1e-prep-cleanup");
    }
}

// ============================================================================
// U2 — Medium preallocation (serial & sharded, with & without pre-existing Medium)
// ============================================================================
void runU2Case(bool sharded, bool withPreexistingMedium, size_t workers) {
    const std::string tag = std::string("U2-") + (sharded ? "sharded-" : "serial-") +
                            (withPreexistingMedium ? "preexisting" : "fresh");

    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, sharded ? workers : 1);
    platformator::Runtime runtime(physicsOnly());

    constexpr size_t kPerMediumCell = GridCell::SMALL_CAPACITY + 2;  // 6 -> triggers MediumCell
    size_t cellIdx = 0;

    if (withPreexistingMedium) {
        for (size_t c = 0; c < 2; ++c, ++cellIdx) {
            const float cx = static_cast<float>(cellIdx * 2) * kCell + kCell * 0.5f;
            for (size_t k = 0; k < kPerMediumCell; ++k) {
                addStaticBox(runtime,
                             tag + "_pre_" + std::to_string(cellIdx) + "_" + std::to_string(k),
                             {cx, kCell * 0.5f}, 6.0f, 6.0f);
            }
        }
        runtime.simulateFrame(kDt);
        require(GridUnwindTestAccess::activeMediumCellCount(physicsGrid()) >= 2,
                tag + ": expected pre-existing MediumCells");
    }

    const size_t newCells = sharded ? 96 : 5;
    const FailpointId fpId =
        sharded ? FailpointId::GridMediumPreallocParallel : FailpointId::GridMediumPreallocSerial;
    ScopedFailpoint fp(fpId, 2);  // Let 2 createMediumCell() calls succeed, then fail on the 3rd.

    bool caughtBadAlloc = false;
    try {
        runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
            for (size_t c = 0; c < newCells; ++c, ++cellIdx) {
                const float cx = static_cast<float>((cellIdx % 32) * 2) * kCell + kCell * 0.5f;
                const float cy = static_cast<float>((cellIdx / 32) * 2) * kCell + kCell * 0.5f;
                for (size_t k = 0; k < kPerMediumCell; ++k) {
                    addStaticBox(runtime,
                                 tag + "_new_" + std::to_string(cellIdx) + "_" + std::to_string(k),
                                 {cx, cy}, 6.0f, 6.0f);
                }
            }
        });
    } catch (const std::bad_alloc&) {
        caughtBadAlloc = true;
    }

    require(caughtBadAlloc && fp.fired(), tag + ": expected std::bad_alloc from medium prealloc");
    auto& grid = physicsGrid();
    require(GridUnwindTestAccess::activeMediumCellCount(grid) == 0,
            tag + ": orphaned MediumCell transfers after abortFlush");
    require(GridUnwindTestAccess::shardNonNullTransferTotal(grid) == 0,
            tag + ": non-null mediumCellTransfer slot remained after abortFlush");

    verifyFailClosedInterlock(runtime, tag);
    runtime.clearScene();
    verifyFreshSceneReuse(runtime, tag);
}

void testU2MediumPreallocation(size_t workers) {
    runU2Case(false, false, workers);
    runU2Case(false, true, workers);
    if (workers < 2) {
        std::cout << "U2-sharded (fresh/preexisting): SKIPPED (max_concurrency=" << workers
                  << " < 2)\n";
        return;
    }
    runU2Case(true, false, workers);
    runU2Case(true, true, workers);
}

// ============================================================================
// U3 — Partial Step B & pendingOpIndex publication ordering
// ============================================================================
void testU3PartialStepB(size_t workers) {
    // Part A: Direct ensureCellPendingOps / ensureShardPendingOps strong exception safety
    // (kills Negative Control 3 if pendingOpIndex is published before dirtyCells.push_back)
    {
        Grid grid(nullptr);
        GridCell& serialCell = GridUnwindTestAccess::getOrCreateCell(grid, GridCellKey{1, 2});
        require(GridUnwindTestAccess::pendingOpIndex(serialCell) == GridCell::INVALID_OP_INDEX,
                "U3a: expected INVALID_OP_INDEX initially");
        {
            ScopedFailpoint fp(FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush, 0);
            bool caught = false;
            try {
                GridUnwindTestAccess::callEnsureCellPendingOps(grid, serialCell);
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            require(caught && fp.fired(), "U3a-serial: failpoint did not fire");
            require(GridUnwindTestAccess::pendingOpIndex(serialCell) == GridCell::INVALID_OP_INDEX,
                    "U3a-serial: stale pendingOpIndex published before dirtyCells.push_back");
            require(GridUnwindTestAccess::dirtyCellCount(grid) == 0,
                    "U3a-serial: dirtyCells not empty after failed push");
        }

        GridCell& shardCell = GridUnwindTestAccess::getOrCreateCell(grid, GridCellKey{3, 4});
        {
            ScopedFailpoint fp(FailpointId::GridEnsureShardPendingOpsBeforeDirtyPush, 0);
            bool caught = false;
            try {
                GridUnwindTestAccess::callEnsureShardPendingOps(grid, 0, shardCell);
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            require(caught && fp.fired(), "U3a-shard: failpoint did not fire");
            require(GridUnwindTestAccess::pendingOpIndex(shardCell) == GridCell::INVALID_OP_INDEX,
                    "U3a-shard: stale pendingOpIndex published before shard dirtyCells.push_back");
            require(GridUnwindTestAccess::shardDirtyEmpty(grid, 0),
                    "U3a-shard: shard dirtyCells not empty after failed push");
        }
        grid.clearAll();
    }

    // Part B: End-to-end partial Step B failure across shards
    if (workers < 2) {
        std::cout << "U3b (partial Step B across shards): SKIPPED (max_concurrency=" << workers
                  << " < 2)\n";
    } else {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        ScopedFailpoint fp(FailpointId::GridStepBAfterPendingOps, 16);
        bool caughtBadAlloc = false;
        try {
            runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                for (size_t i = 0; i < 600; ++i) {
                    const float x = static_cast<float>((i % 30) * 2) * kCell + kCell * 0.5f;
                    const float y = static_cast<float>((i / 30) * 2) * kCell + kCell * 0.5f;
                    addStaticBox(runtime, "u3_" + std::to_string(i), {x, y}, 10.0f, 10.0f);
                }
            });
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }
        require(caughtBadAlloc && fp.fired(), "U3b: expected std::bad_alloc during Step B");

        auto& grid = physicsGrid();
        require(grid.getCells().size() == 0, "U3b: cached cell count not reset to 0");
        require(GridUnwindTestAccess::dirtyCellCount(grid) == 0, "U3b: stale serial dirtyCells");
        require(GridUnwindTestAccess::shardDirtyCellTotal(grid) == 0,
                "U3b: stale shard dirtyCells");
        require(GridUnwindTestAccess::activeMediumCellCount(grid) == 0,
                "U3b: leaked MediumCells");

        verifyFailClosedInterlock(runtime, "U3b");
        runtime.clearScene();
        verifyFreshSceneReuse(runtime, "U3b");
    }
}

// ============================================================================
// U4 — Partial cell flush with genuine MediumCell demotion transfer (mc.count == 0)
// ============================================================================
void runU4Case(bool sharded, size_t workers) {
    const std::string tag = std::string("U4-") + (sharded ? "sharded" : "serial");
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, sharded ? workers : 1);
    platformator::Runtime runtime(physicsOnly());

    constexpr size_t kPerMediumCell = GridCell::SMALL_CAPACITY + 6;  // 10 members (5..32)
    const size_t cellCount = sharded ? 96 : 6;
    std::vector<GameObject*> toRemove;
    toRemove.reserve(cellCount * kPerMediumCell);

    for (size_t c = 0; c < cellCount; ++c) {
        const float cx = static_cast<float>((c % 20) * 2) * kCell + kCell * 0.5f;
        const float cy = static_cast<float>((c / 20) * 2) * kCell + kCell * 0.5f;
        for (size_t k = 0; k < kPerMediumCell; ++k) {
            auto* col = addStaticBox(
                runtime, tag + "_" + std::to_string(c) + "_" + std::to_string(k), {cx, cy}, 6.0f,
                6.0f);
            // Remove ALL 10 members from each Medium cell so flushMediumOperations() hits
            // mc.count == 0 and returns a non-null MediumCell* via the transfer slot.
            toRemove.push_back(col->getGameObject());
        }
    }
    runtime.simulateFrame(kDt);
    require(GridUnwindTestAccess::activeMediumCellCount(physicsGrid()) == cellCount,
            tag + ": expected all cells promoted to MediumCell");

    // PLATFORMATOR_TEST_FAILPOINT_IF only hits when mediumCellTransfer != nullptr.
    // skipCount = 1 lets at least one non-null MediumCell* demotion transfer populate before
    // throwing on the next non-null demotion transfer while other dirty cells remain pending.
    const FailpointId fpId = sharded ? FailpointId::GridCellFlushAfterFlushParallel
                                     : FailpointId::GridCellFlushAfterFlushSerial;
    ScopedFailpoint fp(fpId, 1);

    bool caughtBadAlloc = false;
    try {
        runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
            for (GameObject* go : toRemove) {
                go->destroy();
            }
        });
    } catch (const std::bad_alloc&) {
        caughtBadAlloc = true;
    }

    require(caughtBadAlloc && fp.fired(),
            tag + ": expected std::bad_alloc on non-null MediumCell demotion transfer");
    require(fp.hits() >= 2,
            tag + ": expected >= 2 non-null MediumCell demotion transfer slots before throw");

    auto& grid = physicsGrid();
    require(GridUnwindTestAccess::activeMediumCellCount(grid) == 0,
            tag + ": leaked MediumCell transfer ownership after abortFlush");
    require(GridUnwindTestAccess::shardNonNullTransferTotal(grid) == 0,
            tag + ": non-null mediumCellTransfer slot remained after abortFlush");
    require(GridUnwindTestAccess::dirtyCellCount(grid) == 0 &&
                GridUnwindTestAccess::shardDirtyCellTotal(grid) == 0,
            tag + ": stale dirty cell indices survived");
    require(GridUnwindTestAccess::localPairDeltaTotal(grid) == 0,
            tag + ": worker pair deltas survived abortFlush");
    require(GridUnwindTestAccess::reduceChunkLifecycleTotal(grid) == 0,
            tag + ": reduce chunk lifecycle scratch survived abortFlush");

    verifyFailClosedInterlock(runtime, tag);
    runtime.clearScene();
    verifyFreshSceneReuse(runtime, tag);
}

void testU4PartialCellFlush(size_t workers) {
    runU4Case(false, workers);
    if (workers < 2) {
        std::cout << "U4-sharded (Medium demotion transfer): SKIPPED (max_concurrency=" << workers
                  << " < 2)\n";
        return;
    }
    runU4Case(true, workers);
}

// ============================================================================
// U5 — Partial reclamation (FlatCellMap ownership + >128-cell destroyed-storage
//      coverage for NC5 in both serial and parallel cleanup)
// ============================================================================
void testU5PartialReclamation(size_t workers) {
    // Part A: Direct FlatCellMap::eraseAndMaybeRecycle ownership preservation
    // (kills Negative Control 4 if table.eraseSlot runs before recycledCells.push_back)
    {
        FlatCellMap map;
        map.getOrCreate(GridCellKey{0, 0}, nullptr);
        map.getOrCreate(GridCellKey{1, 0}, nullptr);
        map.getOrCreate(GridCellKey{2, 0}, nullptr);
        require(map.size() == 3, "U5a: expected 3 cells");

        require(map.eraseAndMaybeRecycle(GridCellKey{0, 0}, 4), "U5a: first erase failed");
        require(map.size() == 2, "U5a: expected 2 cells after first erase");

        {
            ScopedFailpoint fp(FailpointId::FlatCellMapBeforeRecycledPush, 0);
            bool caught = false;
            try {
                map.eraseAndMaybeRecycle(GridCellKey{1, 0}, 4);
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            require(caught && fp.fired(), "U5a: failpoint did not fire");
        }
        require(map.find(GridCellKey{1, 0}) != nullptr,
                "U5a: table lost ownership of cell when recycledCells.push_back threw");
        require(map.size() == 2, "U5a: table size corrupted after failed recycle push");
        map.clear();
    }

    // Part B: End-to-end serial & parallel reclamation failures exceeding the 128-cell per-shard
    // recycle cap so reclaimed cells are genuinely destroyed in cellPool before the throw
    // (exercises destroyed-cell pointers in potentiallyEmptyCells to kill Negative Control 5).
    constexpr size_t kMaxRecycledPerShard =
        std::max<size_t>(1, MAX_RECYCLED_GRID_CELLS / ShardedCellMap<32>::SHARD_COUNT);
    constexpr size_t kCellsPerOverfilledShard = kMaxRecycledPerShard + 16;  // 144 > 128

    for (bool parallel : {false, true}) {
        if (parallel && workers < 2) {
            std::cout << "U5-parallel (reclamation >128-cell destroyed cleanup): SKIPPED "
                         "(max_concurrency="
                      << workers << " < 2)\n";
            continue;
        }
        const std::string tag = std::string("U5-") + (parallel ? "parallel" : "serial");
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism,
                                  parallel ? workers : 1);
        platformator::Runtime runtime(physicsOnly());

        std::vector<GridCellKey> targetKeys;
        uint32_t failSkip = 0;
        if (!parallel) {
            // Serial: 144 cells in shard 0 + 10 cells in shard 1 (< 512 total -> serial path).
            // Shard 0 recycles 128 (hits 0..127), genuinely destroys 16 cells, then shard 1's
            // first cell triggers hit #128 and throws std::bad_alloc.
            auto s0 = collectNonAdjacentKeysForShard(0, kCellsPerOverfilledShard);
            auto s1 = collectNonAdjacentKeysForShard(1, 10);
            targetKeys.insert(targetKeys.end(), s0.begin(), s0.end());
            targetKeys.insert(targetKeys.end(), s1.begin(), s1.end());
            failSkip = static_cast<uint32_t>(kMaxRecycledPerShard);
        } else {
            // Parallel: 4 shards x 144 cells = 576 cells (>= 512 -> parallel sharded path).
            // Each shard can trigger FlatCellMapBeforeRecycledPush at most 128 times before
            // entering the destroy branch; skipCount = 400 guarantees >= 1 shard has already
            // exceeded 128 and destroyed cells before the throw.
            for (size_t s = 0; s < 4; ++s) {
                auto sk = collectNonAdjacentKeysForShard(s, kCellsPerOverfilledShard);
                targetKeys.insert(targetKeys.end(), sk.begin(), sk.end());
            }
            failSkip = static_cast<uint32_t>(kMaxRecycledPerShard * 3 + 16);  // 400
        }

        std::vector<GameObject*> objects;
        objects.reserve(targetKeys.size());
        for (size_t i = 0; i < targetKeys.size(); ++i) {
            const float x = static_cast<float>(targetKeys[i].x) * kCell + kCell * 0.5f;
            const float y = static_cast<float>(targetKeys[i].y) * kCell + kCell * 0.5f;
            auto* col = addStaticBox(runtime, tag + "_" + std::to_string(i), {x, y}, 8.0f, 8.0f);
            objects.push_back(col->getGameObject());
        }
        runtime.simulateFrame(kDt);
        require(physicsGrid().getCells().size() == targetKeys.size(),
                tag + ": unexpected initial cell count");

        ScopedFailpoint fp(FailpointId::FlatCellMapBeforeRecycledPush, failSkip);
        bool caughtBadAlloc = false;
        try {
            runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                for (GameObject* go : objects) {
                    go->destroy();
                }
            });
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }
        require(caughtBadAlloc && fp.fired(), tag + ": expected std::bad_alloc during reclaim");
        require(physicsGrid().getCells().size() == 0,
                tag + ": grid cells not cleared on abortFlush");

        verifyFailClosedInterlock(runtime, tag);
        runtime.clearScene();
        verifyFreshSceneReuse(runtime, tag);
    }

    // Part C: Normal multithreaded reclamation pass (for TSan coverage on normal reclamation)
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::vector<GameObject*> objects;
        objects.reserve(640);
        for (size_t i = 0; i < 640; ++i) {
            const float x = static_cast<float>((i % 32) * 2) * kCell + kCell * 0.5f;
            const float y = static_cast<float>((i / 32) * 2) * kCell + kCell * 0.5f;
            auto* col = addStaticBox(runtime, "u5_norm_" + std::to_string(i), {x, y}, 8.0f, 8.0f);
            objects.push_back(col->getGameObject());
        }
        runtime.simulateFrame(kDt);
        runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
            for (GameObject* go : objects) {
                go->destroy();
            }
        });
        require(physicsGrid().getCells().size() == 0, "U5-normal: expected all cells reclaimed");
    }
}

// ============================================================================
// U6 — Pre-publication validation & reactivation ShapeOrRotation control
// ============================================================================
void testU6PrePublicationAndReactivation(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto& grid = physicsGrid();

    auto* rotBox = addStaticBox(runtime, "u6_rot_box", {100.0f, 100.0f}, 60.0f, 10.0f);
    addStaticBox(runtime, "u6_neighbor", {115.0f, 100.0f}, 12.0f, 12.0f);
    auto* triggerBox = addStaticBox(runtime, "u6_trigger", {500.0f, 100.0f}, 16.0f, 16.0f);

    runtime.simulateFrame(kDt);

    const size_t cellsBefore = grid.getCells().size();
    const size_t pairsBefore = grid.getCandidatePairCount();
    const GridCellRange boundsBefore = grid.getActiveCellBounds();
    const auto hitHorizBefore = runtime.raycast({125.0f, 80.0f}, {0.0f, 1.0f}, 40.0f, 1ULL, true);
    require(hitHorizBefore.has_value() && hitHorizBefore->collider == rotBox,
            "U6: expected horizontal box hit before rotation");

    // Part A: Pure pre-publication out-of-range failure preserves grid, raycasts, and candidate set
    bool caughtOutOfRange = false;
    try {
        runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
            triggerBox->getGameObject()->setPosition({1e14f, 0.0f});
        });
    } catch (const std::out_of_range&) {
        caughtOutOfRange = true;
    }
    require(caughtOutOfRange, "U6a: expected std::out_of_range from geometry preparation");
    require(!GridUnwindTestAccess::isFailed(grid),
            "U6a: pre-publication failure must not mark grid failed");
    require(grid.getCells().size() == cellsBefore, "U6a: cell count mutated on prep failure");
    require(grid.getCandidatePairCount() == pairsBefore,
            "U6a: candidate pair count mutated on prep failure");
    require(grid.getActiveCellBounds() == boundsBefore,
            "U6a: activeCellBounds mutated on prep failure");
    const auto hitPreserved = runtime.raycast({125.0f, 80.0f}, {0.0f, 1.0f}, 40.0f, 1ULL, true);
    require(hitPreserved.has_value() && hitPreserved->collider == rotBox,
            "U6a: raycast mutated on prep failure");

    runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
        triggerBox->getGameObject()->setPosition({500.0f, 100.0f});
    });
    require(!GridUnwindTestAccess::isFailed(grid), "U6a: grid failed after clean retry");

    // Part B: Rotated/scaled box deactivation -> out-of-range prep throw -> reactivation.
    caughtOutOfRange = false;
    try {
        triggerBox->getGameObject()->setScale({1e14f, 1.0f});
        rotBox->getGameObject()->setRotation(std::numbers::pi_v<float> * 0.5f);
        rotBox->getGameObject()->setActive(false);
    } catch (const std::out_of_range&) {
        caughtOutOfRange = true;
    }
    require(caughtOutOfRange, "U6b: expected std::out_of_range during idle deactivation prep");
    require(!GridUnwindTestAccess::isFailed(grid),
            "U6b: pre-publication failure must not mark grid failed");

    triggerBox->getGameObject()->setScale({1.0f, 1.0f});
    rotBox->getGameObject()->setActive(true);

    // Verify fresh rotated axes/dimensions were published (kills Negative Control 6).
    const auto hitVertAfter = runtime.raycast({70.0f, 125.0f}, {1.0f, 0.0f}, 60.0f, 1ULL, true);
    require(hitVertAfter.has_value() && hitVertAfter->collider == rotBox,
            "U6: reactivated rotated box missing vertical extent (stale axes/dimensions)");

    const auto hitOldHoriz = runtime.raycast({125.0f, 80.0f}, {0.0f, 1.0f}, 40.0f, 1ULL, true);
    require(!hitOldHoriz.has_value() || hitOldHoriz->collider != rotBox,
            "U6: reactivated rotated box still has stale horizontal extent");
}

// ============================================================================
// U7a — Movement commit failure, per-collider rollback reset & nonempty prefix
// ============================================================================
void testU7MovementCommitFailure(size_t workers) {
    constexpr size_t kBodyCount = BODY_INTEGRATION_PARALLEL_THRESHOLD + 44;  // 300 > 256

    // Part 1: Full simulateFrame() rollback with per-collider !getIsQueuedForSync() check
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        std::vector<Collider*> rolledBackColliders;
        rolledBackColliders.reserve(kBodyCount);

        for (size_t i = 0; i < kBodyCount; ++i) {
            const float x = static_cast<float>((i % 25) * 3) * kCell + kCell * 0.5f;
            const float y = static_cast<float>((i / 25) * 3) * kCell + kCell * 0.5f;
            auto* col = addDynamicBox(runtime, "u7a_" + std::to_string(i), {x, y}, 12.0f, 12.0f,
                                      {30.0f, 15.0f}, 0.0f, &destroyed);
            rolledBackColliders.push_back(col);
        }
        runtime.simulateFrame(kDt);

        ScopedFailpoint fp(FailpointId::PhysicsMoveAfterReserveKnownUnique, 1);
        bool caughtBadAlloc = false;
        try {
            runtime.simulateFrame(kDt);
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }
        require(caughtBadAlloc && fp.fired(),
                "U7a: expected std::bad_alloc during parallel movement commit");

        auto& grid = physicsGrid();
        require(!GridUnwindTestAccess::anyImmediateNull(grid),
                "U7a: null collider entry left in colliderChanges after rollback");
        require(GridUnwindTestAccess::immediateChangeCount(grid) == 0,
                "U7a: reserved suffix not cleanly rolled back");
        for (const Collider* col : rolledBackColliders) {
            require(!col->getIsQueuedForSync(),
                    "U7a: rolled-back collider still marked queued for sync");
        }
        require(destroyed.load() == 0, "U7a: unexpected premature destruction");

        verifyFailClosedInterlock(runtime, "U7a");

        runtime.clearScene();
        require(destroyed.load() == static_cast<int>(kBodyCount),
                "U7a: clearScene must destroy all bodies exactly once");
        verifyFreshSceneReuse(runtime, "U7a");
    }

    // Part 2: Nonempty preserved prefix in colliderChanges — verify prefix stays queued and intact
    // while only the reserved suffix is truncated and reset.
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::vector<Collider*> rolledBackColliders;
        rolledBackColliders.reserve(kBodyCount);

        auto* prefixA = addStaticBox(runtime, "u7a_prefix_a", {-500.0f, -500.0f}, 12.0f, 12.0f);
        auto* prefixB = addStaticBox(runtime, "u7a_prefix_b", {-300.0f, -500.0f}, 12.0f, 12.0f);
        for (size_t i = 0; i < kBodyCount; ++i) {
            const float x = static_cast<float>((i % 25) * 3) * kCell + kCell * 0.5f;
            const float y = static_cast<float>((i / 25) * 3) * kCell + kCell * 0.5f;
            auto* col = addDynamicBox(runtime, "u7a_pref_" + std::to_string(i), {x, y}, 12.0f,
                                      12.0f, {30.0f, 15.0f});
            rolledBackColliders.push_back(col);
        }
        runtime.simulateFrame(kDt);

        auto& physics = physicsMgr();
        auto& grid = GridUnwindTestAccess::mutableGrid(physics);
        prefixA->setOffset({1.0f, 0.0f});
        prefixB->setOffset({2.0f, 0.0f});
        require(GridUnwindTestAccess::immediateChangeCount(grid) == 2,
                "U7a-prefix: expected 2 prefix entries before commitMovedBodies");
        require(prefixA->getIsQueuedForSync() && prefixB->getIsQueuedForSync(),
                "U7a-prefix: prefix colliders not queued");

        ScopedFailpoint fp(FailpointId::PhysicsMoveAfterReserveKnownUnique, 1);
        bool caughtBadAlloc = false;
        try {
            GridUnwindTestAccess::callCommitMovedBodies(physics, kDt);
        } catch (const std::bad_alloc&) {
            caughtBadAlloc = true;
        }
        require(caughtBadAlloc && fp.fired(),
                "U7a-prefix: expected std::bad_alloc during parallel movement commit");
        require(!GridUnwindTestAccess::anyImmediateNull(grid),
                "U7a-prefix: null entry remained after rollback");
        require(GridUnwindTestAccess::immediateChangeCount(grid) == 2,
                "U7a-prefix: rollback must preserve the 2-entry prefix and truncate only suffix");
        require(GridUnwindTestAccess::immediateChangeAt(grid, 0) == prefixA &&
                    GridUnwindTestAccess::immediateChangeAt(grid, 1) == prefixB,
                "U7a-prefix: preserved prefix entries were corrupted or reordered");
        require(prefixA->getIsQueuedForSync() && prefixB->getIsQueuedForSync(),
                "U7a-prefix: preserved prefix colliders lost queued flag");
        for (const Collider* col : rolledBackColliders) {
            require(!col->getIsQueuedForSync(),
                    "U7a-prefix: rolled-back suffix collider still marked queued for sync");
        }

        runtime.clearScene();
        verifyFreshSceneReuse(runtime, "U7a-prefix");
    }
}

// ============================================================================
// U7b — Shared-contact solver determinism across fast & fallback paths
// ============================================================================
struct U7DeterminismResult {
    std::vector<std::pair<int, int>> rawPendingPairs;
    std::vector<std::pair<std::pair<int, int>, uint8_t>> solverColors;
    std::vector<std::array<float, 6>> bodyStates;  // x, y, rot, vx, vy, angVel
    bool hasSharedFastAndFallbackEndpoint = false;
    size_t distinctSharedSolverColors = 0;
};

U7DeterminismResult runU7MixedHierarchy(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());

    // 72 interleaved fast-fallback-fast chains x 4 dynamic bodies = 288 bodies
    // (> BODY_INTEGRATION_PARALLEL_THRESHOLD = 256):
    //   [isoFarLeft (fast)] -- [isoLeft (fast)] -- [parMid (fallback, parented + rotating)] --
    //   [isoRight (fast)]
    // isoLeft participates in BOTH a fast-fast contact and a fast-fallback contact;
    // parMid participates in TWO fallback-fast contacts sharing a dynamic endpoint.
    constexpr size_t kClusters = 72;
    std::unordered_map<const Collider*, int> colliderIds;
    std::unordered_map<int, bool> isFallbackId;
    std::vector<GameObject*> trackedBodies;
    trackedBodies.reserve(kClusters * 4);
    int nextId = 1;

    for (size_t c = 0; c < kClusters; ++c) {
        const float baseX = static_cast<float>((c % 12) * 4) * kCell + kCell * 0.5f;
        const float baseY = static_cast<float>((c / 12) * 4) * kCell + kCell * 0.5f;

        // Body 0: isoFarLeft (fast path)
        auto* c0 = addDynamicBox(runtime, "isoFL_" + std::to_string(c), {baseX - 14.0f, baseY},
                                 24.0f, 24.0f, {22.0f, 2.0f}, 0.0f);
        colliderIds[c0] = nextId;
        isFallbackId[nextId++] = false;
        trackedBodies.push_back(c0->getGameObject());

        // Body 1: isoLeft (fast path) — overlaps isoFarLeft (fast) AND parMid (fallback)
        auto* c1 = addDynamicBox(runtime, "isoL_" + std::to_string(c), {baseX, baseY}, 24.0f,
                                 24.0f, {8.0f, -3.0f}, 0.0f);
        colliderIds[c1] = nextId;
        isFallbackId[nextId++] = false;
        trackedBodies.push_back(c1->getGameObject());

        // Body 2: parMid (fallback path: parented + rotating) — overlaps isoLeft AND isoRight
        auto* parMid = spawnObject(runtime, "parM_" + std::to_string(c), {baseX + 14.0f, baseY});
        parMid->addComponent<Rigidbody>();
        auto* rbMid = parMid->getComponent<Rigidbody>();
        rbMid->setGravity(0.0f);
        rbMid->setVelocity({-6.0f, 4.0f});
        rbMid->setAngularVelocity(1.25f);
        parMid->addComponent<BoxCollider>(24.0f, 24.0f);
        auto* c2 = parMid->getComponent<BoxCollider>();
        c2->setCollisionGroup(1ULL);
        c2->setCollisionMask(1ULL);
        auto* child = spawnObject(runtime, "chM_" + std::to_string(c), {0.0f, 6.0f});
        parMid->addChild(child);
        colliderIds[c2] = nextId;
        isFallbackId[nextId++] = true;
        trackedBodies.push_back(parMid);

        // Static anchor overlapping ONLY parMid (fallback) so fallback publication order
        // directly governs when (parMid, parWall) enters pendingNarrowPhasePairs (kills NC7).
        auto* cWall = addStaticBox(runtime, "parWall_" + std::to_string(c),
                                   {baseX + 14.0f, baseY + 14.0f}, 16.0f, 16.0f);
        colliderIds[cWall] = nextId;
        isFallbackId[nextId++] = true;

        // Body 3: isoRight (fast path) — overlaps parMid (fallback)
        auto* c3 = addDynamicBox(runtime, "isoR_" + std::to_string(c), {baseX + 28.0f, baseY},
                                 24.0f, 24.0f, {-22.0f, -2.0f}, 0.0f);
        colliderIds[c3] = nextId;
        isFallbackId[nextId++] = false;
        trackedBodies.push_back(c3->getGameObject());
    }

    // Initial step to register all colliders and establish initial contacts.
    runtime.simulateFrame(kDt);

    // Capture exact raw pendingNarrowPhasePairs order right after commitMovedBodies() +
    // grid.applyPendingChanges() (before narrowPhase clears the queue).
    U7DeterminismResult out;
    auto& physics = physicsMgr();
    auto& grid = GridUnwindTestAccess::mutableGrid(physics);
    GridUnwindTestAccess::callCommitMovedBodies(physics, kDt);
    GridUnwindTestAccess::synchronizeTransforms(platformator_detail::RuntimeAccess::gameManager());
    grid.applyPendingChanges();

    const auto& rawPending = grid.getPendingNarrowPhasePairs();
    require(!rawPending.empty(), "U7b: expected non-empty pendingNarrowPhasePairs");
    out.rawPendingPairs.reserve(rawPending.size());
    for (const ColliderPair* pair : rawPending) {
        const int idA = colliderIds.at(pair->getObjectA());
        const int idB = colliderIds.at(pair->getObjectB());
        out.rawPendingPairs.emplace_back(idA, idB);
    }

    // Run 4 full simulation steps and collect solver colors + final body states (including angVel).
    for (int step = 0; step < 4; ++step) {
        runtime.simulateFrame(kDt);
    }

    struct EndpointContactStats {
        bool hasFastFast = false;
        bool hasFastFallback = false;
        std::set<uint8_t> colors;
    };
    std::unordered_map<int, EndpointContactStats> endpointStats;

    GridUnwindTestAccess::forEachCandidatePair(grid, [&](const ColliderPair& pair) {
        const uint8_t color = GridUnwindTestAccess::solverColor(pair);
        if (color != ColliderPair::UNCOLORED) {
            const int idA = colliderIds.at(pair.getObjectA());
            const int idB = colliderIds.at(pair.getObjectB());
            out.solverColors.emplace_back(std::make_pair(std::min(idA, idB), std::max(idA, idB)),
                                          color);
            const bool fbA = isFallbackId.at(idA);
            const bool fbB = isFallbackId.at(idB);
            const bool fastFast = (!fbA && !fbB);
            const bool fastFallback = (fbA != fbB);
            for (int ep : {idA, idB}) {
                auto& st = endpointStats[ep];
                st.hasFastFast |= fastFast;
                st.hasFastFallback |= fastFallback;
                st.colors.insert(color);
            }
        }
    });
    std::sort(out.solverColors.begin(), out.solverColors.end());
    require(!out.solverColors.empty(), "U7b: expected colored dynamic contacts");

    for (const auto& [ep, st] : endpointStats) {
        if (st.hasFastFast && st.hasFastFallback) {
            out.hasSharedFastAndFallbackEndpoint = true;
            out.distinctSharedSolverColors =
                std::max(out.distinctSharedSolverColors, st.colors.size());
        }
    }
    require(out.hasSharedFastAndFallbackEndpoint,
            "U7b: expected a dynamic endpoint participating in both fast-fast and fast-fallback "
            "contacts");
    require(out.distinctSharedSolverColors >= 2,
            "U7b: expected >= 2 distinct solver colors across shared fast/fallback contacts");

    out.bodyStates.reserve(trackedBodies.size());
    for (const GameObject* go : trackedBodies) {
        const auto pos = go->getPosition();
        const auto* rb = go->getComponent<Rigidbody>();
        const auto vel = rb->getVelocity();
        out.bodyStates.push_back(
            {pos.x(), pos.y(), go->getRotation(), vel.x(), vel.y(), rb->getAngularVelocity()});
    }
    return out;
}

void testU7MixedHierarchyOrder(size_t workers) {
    const auto serial = runU7MixedHierarchy(1);
    const auto parallel = runU7MixedHierarchy(workers);

    require(serial.rawPendingPairs == parallel.rawPendingPairs,
            "U7b: raw pendingNarrowPhasePairs order diverged between 1 and parallel workers");
    require(serial.solverColors == parallel.solverColors,
            "U7b: solver color assignment diverged between 1 and parallel workers");
    require(serial.bodyStates == parallel.bodyStates,
            "U7b: multi-step body states (pos/rot/vel/angVel) diverged between 1 and parallel "
            "workers");
}

// ============================================================================
// U7c — Interactive loop catch-and-continue interlock (P1.1)
// ============================================================================
void testU7cInteractiveLoopCatchAndContinue(size_t workers) {
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    std::atomic<int> destroyed{0};
    std::atomic<int> simCallbacks{0};

    auto* target = addStaticBox(runtime, "u7c_target", {100.0f, 100.0f}, 16.0f, 16.0f, &destroyed);
    auto* observer = spawnObject(runtime, "u7c_observer", {300.0f, 100.0f});
    observer->addComponent<ScriptComponent>();
    observer->getComponent<ScriptComponent>()->addBehavior(new StepCounterBehavior(simCallbacks));

    // Settle initial scene (1 step), then reset simulation callback counter.
    runtime.simulateFrame(kDt);
    simCallbacks.store(0, std::memory_order_relaxed);
    require(destroyed.load() == 0, "U7c: unexpected destruction during setup");

    int serviceCalls = 0;
    bool caughtInsideService = false;
    bool failpointFired = false;
    bool loopRejected = false;
    try {
        runtime.runWithOwnerService([&]() -> bool {
            ++serviceCalls;
            if (serviceCalls == 1) {
                ScopedFailpoint fp(FailpointId::GridEnsureCellPendingOpsBeforeDirtyPush, 0);
                try {
                    target->getGameObject()->destroy();
                } catch (const std::bad_alloc&) {
                    caughtInsideService = true;
                }
                failpointFired = fp.fired();
                // Request loop continuation despite the failed immediate grid transaction.
                return true;
            }
            return false;
        });
    } catch (const std::logic_error&) {
        loopRejected = true;
    }

    require(caughtInsideService && failpointFired,
            "U7c: expected bad_alloc from immediate grid failure inside ownerService");
    require(loopRejected,
            "U7c: expected loop()/runWithOwnerService() to throw logic_error when continuing "
            "after failed grid transaction");
    require(serviceCalls == 1,
            "U7c: loop() must not invoke ownerService a second time after failed transaction");
    require(simCallbacks.load() == 0,
            "U7c: zero simulation callbacks may execute after failed transaction in loop()");
    require(destroyed.load() == 0,
            "U7c: zero premature entity retirements may occur before explicit clearScene()");

    verifyFailClosedInterlock(runtime, "U7c");
    runtime.clearScene();
    require(destroyed.load() == 1, "U7c: clearScene() must destroy the retired entity once");
    verifyFreshSceneReuse(runtime, "U7c");
}

// ============================================================================
// U9a/U9b — Narrow-phase & solver-membership fail-closed interlock (P1.1)
// ============================================================================
void testU9NarrowPhaseFailClosed(size_t workers) {
    // U9a: SolverGraphBeforeSecondEndpoint unwinds idA allocation-free via EndpointRollback.
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        auto& physics = physicsMgr();
        auto& grid = GridUnwindTestAccess::mutableGrid(physics);

        auto* objA = addStaticBox(runtime, "u9a_a", {100.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        auto* rbA = objA->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>();
        auto* objB = addStaticBox(runtime, "u9a_b", {220.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        objB->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
        (void)rbA;

        runtime.simulateFrame(kDt);
        require(GridUnwindTestAccess::graphContactCount(physics) == 0,
                "U9a: expected 0 initial contacts");
        require(GridUnwindTestAccess::graphEndpointCount(physics) == 0,
                "U9a: expected 0 initial endpoints");

        bool caught = false;
        bool fired = false;
        {
            ScopedFailpoint fp(FailpointId::SolverGraphBeforeSecondEndpoint, 0);
            try {
                runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                    objB->getGameObject()->setPosition({105.0f, 100.0f});
                });
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            fired = fp.fired();
        }
        require(caught && fired, "U9a: expected SolverGraphBeforeSecondEndpoint bad_alloc");
        require(GridUnwindTestAccess::hasFailedTransaction(physics),
                "U9a: hasFailedTransaction() must be true after narrow-phase graph failure");
        require(grid.getPendingNarrowPhasePairs().empty(),
                "U9a: pendingNarrowPhasePairs must be empty after unwind");
        require(GridUnwindTestAccess::graphContactCount(physics) == 0,
                "U9a: graph contactCount must stay 0 after failed insert");
        require(GridUnwindTestAccess::graphEndpointCount(physics) == 0,
                "U9a: EndpointRollback must release idA with zero leaked endpoints");
        require(destroyed.load() == 0,
                "U9a: zero premature entity retirements before clearScene()");
        verifyFailClosedInterlock(runtime, "U9a");
        runtime.clearScene();
        require(destroyed.load() == 2, "U9a: clearScene() must destroy both entities once");
        verifyFreshSceneReuse(runtime, "U9a");
    }

    // U9b: SolverIslandSetActive fails after insertContactIntoGraph; step must interlock & recover.
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        auto& physics = physicsMgr();
        auto& grid = GridUnwindTestAccess::mutableGrid(physics);

        auto* objA = addStaticBox(runtime, "u9b_a", {100.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        objA->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
        auto* objB = addStaticBox(runtime, "u9b_b", {220.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        objB->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);

        runtime.simulateFrame(kDt);
        require(GridUnwindTestAccess::graphContactCount(physics) == 0,
                "U9b: expected 0 initial contacts");

        bool caught = false;
        bool fired = false;
        {
            ScopedFailpoint fp(FailpointId::SolverIslandSetActive, 0);
            try {
                runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                    objB->getGameObject()->setPosition({105.0f, 100.0f});
                });
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            fired = fp.fired();
        }
        require(caught && fired, "U9b: expected SolverIslandSetActive bad_alloc");
        require(GridUnwindTestAccess::hasFailedTransaction(physics),
                "U9b: hasFailedTransaction() must be true after island activation failure");
        require(grid.getPendingNarrowPhasePairs().empty(),
                "U9b: pendingNarrowPhasePairs must be empty after unwind");
        require(destroyed.load() == 0,
                "U9b: zero premature entity retirements before clearScene()");
        verifyFailClosedInterlock(runtime, "U9b");
        runtime.clearScene();
        require(destroyed.load() == 2, "U9b: clearScene() must destroy both entities once");
        verifyFreshSceneReuse(runtime, "U9b");
    }

    // U9c: SolverIslandPartitionAfterSwap fails during splitDirtyIslands() after membership swaps.
    {
        tbb::global_control limit(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        std::atomic<int> destroyed{0};
        auto& physics = physicsMgr();

        // Build a 4-body overlapping chain A-B-C-D (20x20 boxes spaced 18 units apart -> 1 island).
        auto* objA = addStaticBox(runtime, "u9c_a", {100.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        auto* objB = addStaticBox(runtime, "u9c_b", {118.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        auto* objC = addStaticBox(runtime, "u9c_c", {136.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        auto* objD = addStaticBox(runtime, "u9c_d", {154.0f, 100.0f}, 20.0f, 20.0f, &destroyed);
        for (auto* box : {objA, objB, objC, objD}) {
            box->getGameObject()->addComponent<Rigidbody>(DYNAMIC, false);
        }

        runtime.simulateFrame(kDt);
        require(GridUnwindTestAccess::graphContactCount(physics) == 3,
                "U9c: expected 3 contacts in initial 4-body chain island");

        bool caught = false;
        bool fired = false;
        {
            ScopedFailpoint fp(FailpointId::SolverIslandPartitionAfterSwap, 0);
            try {
                // Separate C-D from A-B while keeping A-B and C-D contacting -> triggers split.
                runtime.simulateFrameWithCustomCallback(kDt, [&](double) {
                    objA->getGameObject()->setPosition({100.0f, 100.0f});
                    objB->getGameObject()->setPosition({118.0f, 100.0f});
                    objC->getGameObject()->setPosition({220.0f, 100.0f});
                    objD->getGameObject()->setPosition({238.0f, 100.0f});
                });
            } catch (const std::bad_alloc&) {
                caught = true;
            }
            fired = fp.fired();
        }
        require(caught && fired, "U9c: expected SolverIslandPartitionAfterSwap bad_alloc");
        require(GridUnwindTestAccess::hasFailedTransaction(physics),
                "U9c: hasFailedTransaction() must be true after island partition failure");
        require(destroyed.load() == 0,
                "U9c: zero premature entity retirements before clearScene()");
        verifyFailClosedInterlock(runtime, "U9c");
        runtime.clearScene();
        require(destroyed.load() == 4, "U9c: clearScene() must destroy all 4 entities once");
        verifyFreshSceneReuse(runtime, "U9c");
    }
}

}  // namespace

int main() {
    const int detectedConcurrency = tbb::this_task_arena::max_concurrency();
    const size_t availableWorkers = static_cast<size_t>(std::max(1, detectedConcurrency));
    std::cout << "Detected TBB max_concurrency = " << availableWorkers << "\n";

    testU1RetirementLifetime(availableWorkers);
    std::cout << "U1 (retirement lifetime, shutdown & expanded interlock): PASS\n";

    testU2MediumPreallocation(availableWorkers);
    std::cout << "U2 (medium preallocation serial/sharded, fresh/preexisting): PASS\n";

    testU3PartialStepB(availableWorkers);
    std::cout << "U3 (partial Step B & pendingOpIndex ordering): PASS\n";

    testU4PartialCellFlush(availableWorkers);
    std::cout << "U4 (partial cell flush & real Medium demotion transfer): PASS\n";

    testU5PartialReclamation(availableWorkers);
    std::cout << "U5 (partial reclamation ownership & >128-cell destroyed cleanup): PASS\n";

    testU6PrePublicationAndReactivation(availableWorkers);
    std::cout << "U6 (pre-publication validation & reactivation ShapeOrRotation): PASS\n";

    if (availableWorkers < 2) {
        std::cout << "U7a (movement commit failure, collider reset & preserved prefix): SKIPPED "
                     "(max_concurrency="
                  << availableWorkers << " < 2)\n";
    } else {
        testU7MovementCommitFailure(availableWorkers);
        std::cout << "U7a (movement commit failure, collider reset & preserved prefix): PASS\n";
    }

    if (availableWorkers < 2) {
        std::cout << "U7b (mixed-hierarchy deterministic order): SKIPPED (max_concurrency="
                  << availableWorkers << " < 2)\n";
    } else {
        const size_t parallelWorkers = std::min<size_t>(availableWorkers, 6);
        testU7MixedHierarchyOrder(parallelWorkers);
        std::cout << "U7b (shared-contact fast/fallback determinism 1 vs " << parallelWorkers
                  << " workers): PASS\n";
    }

    testU7cInteractiveLoopCatchAndContinue(availableWorkers);
    std::cout << "U7c (interactive loop catch-and-continue interlock): PASS\n";

    testU9NarrowPhaseFailClosed(availableWorkers);
    std::cout << "U9a/U9b/U9c (narrow-phase, island activation & island partition interlock): PASS\n";

    std::cout << "All grid unwind tests passed.\n";
    return 0;
}
