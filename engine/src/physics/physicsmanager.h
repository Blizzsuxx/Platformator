#pragma once

#include <oneapi/tbb/task_group.h>

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "buildconfig.h"
#include "physics/broadphase/grid.h"
#include "platformator/collider.h"
#include "platformator/collision.h"
#include "platformator/collisiontypes.h"
#include "platformator/rigidbody.h"

class GameManager;

namespace platformator_solver_simd {
struct WideConstraint8;
struct WideConstraint8Cold;
}  // namespace platformator_solver_simd

namespace platformator_detail {
// Slot 0 in every solver body array is a shared read-only zero-velocity body for static/sleeping
// endpoints.
inline constexpr uint32_t STATIC_SOLVER_BODY_SLOT = 0;
inline constexpr uint32_t UNMAPPED_SOLVER_BODY = std::numeric_limits<uint32_t>::max();

struct SoftStepParams;
struct SolverBodyForce;
struct SolverBodyDelta;
struct SolverBodyState;
struct SolverBodyBuffers;
struct WritableSolverBody;
struct SolverConstraint;
struct BodyPrepCache;
struct SolverPreStepJob;
struct IslandSolverScratch;
struct SleepScratch;
struct IslandColorGraph;
struct PersistentIsland;
struct PhysicsScratch;
struct PhysicsRegistrationTest;
}  // namespace platformator_detail

struct PhysicsEvent {
    enum EventType : uint8_t { COLLISION_ENTER, COLLISION_EXIT };

    EventType type;
    uint8_t stage;
    Collider* colliderA;
    Collider* colliderB;
    std::optional<Collision> collision;
};

class PhysicsManager {
    friend class GameManager;
    friend class Grid;
    friend class Collider;
    friend class Rigidbody;
    friend struct platformator_detail::PhysicsRegistrationTest;

   public:
    PhysicsManager();
    ~PhysicsManager();

    void advanceBodies(double timeDelta);
    void finishStep(double timeDelta);

    void advanceEventStage() noexcept {
        if (!pendingPhysicsEvents.empty()) {
            assert(currentEventStage < UINT8_MAX);
            ++currentEventStage;
        }
    }

    void checkForCollisions();
    void solveDynamics(double timeDelta);
    const Grid& getGrid() const;

    float getGridCellSize() const noexcept {
        return grid.getCellSize();
    }

    static bool isActiveSolverBody(const Rigidbody* rb) noexcept {
        return rb != nullptr && rb->getIsRegisteredInPhysicsManager() && !rb->isRetired() &&
               rb->getGameObject() != nullptr && rb->getGameObject()->getActive();
    }

    const std::vector<Collider*>& getColliders() const;

    size_t getActiveContactCount() const noexcept {
        return activeContactCount;
    }

    template <typename Fn>
    void forEachContactPair(Fn&& fn) const {
        grid.getCandidatePairPool().forEach([&](ColliderPair& pair) {
            if (pair.isActiveContact) {
                fn(&pair);
            }
        });
    }

    void queueColliderSync(Collider* colliderComponent);

    void recordContactTransition(PhysicsEvent::EventType type, const ColliderPair* pair,
                                 const Collision* collision);
    const std::vector<PhysicsEvent>& getPendingPhysicsEvents() const;
    void clearPendingPhysicsEvents();
    void handlePendingPhysicsEvents(double timeDelta);

    const Eigen::Vector2f& getGravityVector() const;
    const Eigen::Vector2f& getGravityVectorNormalized() const;
#if PLATFORMATOR_ENABLE_BENCHMARKS
    void disableSleepingForBenchmark() {
        benchmarkSleepingDisabled = true;
    }
#endif
    std::optional<platformator::RaycastHit> raycast(const Eigen::Vector2f& origin,
                                                    const Eigen::Vector2f& direction,
                                                    float maxDistance,
                                                    uint64_t collisionMask = ~uint64_t{0},
                                                    bool includeTriggers = false) const;
    bool raycast(const Eigen::Vector2f& origin, const Eigen::Vector2f& direction, float maxDistance,
                 platformator::RaycastHit& outHit, uint64_t collisionMask = ~uint64_t{0},
                 bool includeTriggers = false) const;
    std::vector<platformator::RaycastHit> raycastAll(const Eigen::Vector2f& origin,
                                                     const Eigen::Vector2f& direction,
                                                     float maxDistance,
                                                     uint64_t collisionMask = ~uint64_t{0},
                                                     bool includeTriggers = false) const;
    static size_t parallelPhysicsWorkerCount() noexcept;
    static bool hasParallelPhysicsWorkers() noexcept;

    static const Eigen::Vector2f& bodyWorldPosition(const Rigidbody* rb) noexcept {
        return rb->getGameObject()->worldPosition;
    }

   private:
    using SoftStepParams = platformator_detail::SoftStepParams;
    using SolverBodyForce = platformator_detail::SolverBodyForce;
    using SolverBodyDelta = platformator_detail::SolverBodyDelta;
    using SolverBodyState = platformator_detail::SolverBodyState;
    using WritableSolverBody = platformator_detail::WritableSolverBody;
    using SolverConstraint = platformator_detail::SolverConstraint;
    using BodyPrepCache = platformator_detail::BodyPrepCache;
    using SolverPreStepJob = platformator_detail::SolverPreStepJob;
    using IslandSolverScratch = platformator_detail::IslandSolverScratch;
    using SleepScratch = platformator_detail::SleepScratch;
    using IslandColorGraph = platformator_detail::IslandColorGraph;
    using PersistentIsland = platformator_detail::PersistentIsland;

    // Slot 0 in every solver body array is a shared read-only zero-velocity body for
    // static/sleeping endpoints.
    static constexpr uint32_t STATIC_SOLVER_BODY_SLOT =
        platformator_detail::STATIC_SOLVER_BODY_SLOT;
    static constexpr uint32_t UNMAPPED_SOLVER_BODY = platformator_detail::UNMAPPED_SOLVER_BODY;

#if PLATFORMATOR_ENABLE_BENCHMARKS
    bool benchmarkSleepingDisabled = false;
#endif
    void addRigidBodyComponent(Rigidbody* rigidBodyComponent);
    void addColliderComponent(Collider* colliderComponent);
    void removeRigidBodyComponent(Rigidbody* rigidBodyComponent);
    void removeColliderComponent(Collider* colliderComponent);
    void flushPendingColliderOperations();
    void flushRetiredColliders();
    void prepareForSolve();
    void queueColliderResponse(Collider* collider);
    void flushColliderResponses();

    bool hasPendingRetirements() const noexcept {
        return grid.hasPendingRetirements() || !pendingColliderResponses.empty() ||
               !supportDeltaBodies.empty();
    }

    bool hasPendingColliderOperations() const noexcept {
        return grid.hasPendingOperations() || !pendingColliderResponses.empty() ||
               !supportDeltaBodies.empty();
    }

    void clearAll();

    // Pair-ordered (handle order) endpoint rigidbodies using cached island pointers when valid.
    static std::pair<Rigidbody*, Rigidbody*> pairRigidbodies(const ColliderPair* pair) noexcept {
        Rigidbody* rbA = pair->cachedRbA;
        Rigidbody* rbB = pair->cachedRbB;
        if (rbA != nullptr && rbB != nullptr && !rbA->isRetired() && !rbB->isRetired()) {
            return {rbA, rbB};
        }
        return {pair->getObjectA()->getAttachedRigidbody(),
                pair->getObjectB()->getAttachedRigidbody()};
    }

    static uint8_t pairSupportMask(const ColliderPair* pair, const Collision* collision) noexcept {
        if (collision == nullptr) {
            return 0;
        }
        const bool referenceIsA = collision->getReferenceObject() == pair->getObjectA();
        const bool supportsA =
            (collision->supportState &
             (referenceIsA ? Collision::SUPPORTS_REFERENCE : Collision::SUPPORTS_INCIDENT)) != 0;
        const bool supportsB =
            (collision->supportState &
             (referenceIsA ? Collision::SUPPORTS_INCIDENT : Collision::SUPPORTS_REFERENCE)) != 0;
        return (supportsA ? ColliderPair::ENDPOINT_BIT_A : 0u) |
               (supportsB ? ColliderPair::ENDPOINT_BIT_B : 0u);
    }

    // Reference/incident-ordered contact endpoints (collision->getNormal() points refBody ->
    // incBody).
    struct SolverContactPair {
        Collision* collision = nullptr;
        Rigidbody* refBody = nullptr;
        Rigidbody* incBody = nullptr;
    };

    static bool extractSolverContactPair(ColliderPair* pair, SolverContactPair& out) noexcept {
        out.collision = pair->getCollision();
        if (out.collision == nullptr || out.collision->getContactPoints().count == 0) {
            return false;
        }
        const auto [rbA, rbB] = pairRigidbodies(pair);
        if (!isActiveSolverBody(rbA) || !isActiveSolverBody(rbB)) {
            return false;
        }
        const bool refIsA = out.collision->getReferenceObject() == pair->getObjectA();
        out.refBody = refIsA ? rbA : rbB;
        out.incBody = refIsA ? rbB : rbA;
        return true;
    }

    // ------------------------------------------------------------------------
    // Narrow-Phase, Support & Body Participation
    // ------------------------------------------------------------------------
    enum MovedBodyFlags : uint8_t {
        MOVED_TRANSLATED = Rigidbody::INTEGRATE_TRANSLATED,
        MOVED_ROTATED = Rigidbody::INTEGRATE_ROTATED,
        MOVED_FAST_ROOT_LEAF = 1u << 2,
    };

    void broadPhase();
    void narrowPhase();
    template <typename OnTransition>
    void processNarrowPhaseRange(const std::vector<ColliderPair*>& pendingPairs, size_t start,
                                 size_t end, bool noPendingBodyChanges,
                                 OnTransition&& onTransition);
    bool needsNarrowPhaseTransition(const ColliderPair* pair, bool hadContact,
                                    bool noPendingBodyChanges) const noexcept;
    static Rigidbody* sleeperAgainstStationaryCollider(const ColliderPair& pair,
                                                         uint8_t changedEndpoints);
    void applyNarrowPhaseTransition(ColliderPair* pair, bool hadContact, Rigidbody* sleeper);
    void emitNarrowPhaseDebugDraw() const;
    static bool isLiveContact(const ColliderPair* pair) noexcept;
    void refreshContactParticipation(ColliderPair* pair, bool live);
    void refreshSolverParticipation(ColliderPair* pair, bool live);
    void refreshSolverPairs(Collider* collider);
    void refreshResponse(Collider* collider);
    void removePair(ColliderPair* pair);
    void reconcilePairSupport(ColliderPair* pair);
    void reconcileEndpointSupport(ColliderPair* pair, uint8_t bit, Rigidbody* currentBody,
                                  bool desired);
    void detachColliderSupport(Collider* collider, Rigidbody* departingBody);
    void queueSupportDelta(Rigidbody* body, int delta);
    void cancelSupportDelta(Rigidbody* body) noexcept;
    void flushSupportDeltas();
    std::vector<Rigidbody*>* activeListFor(Rigidbody::ActiveList list) noexcept;
    void queueBodyParticipationChange(Rigidbody* body);
    void cancelBodyParticipationChange(Rigidbody* body);
    void reconcileBodyParticipation(Rigidbody* body);
    void reconcileChangedBodies();

    uint8_t integrateAndClassifyBody(Rigidbody* body, bool isDynamic, double timeDelta,
                                     bool hasSolverDeltas, Collider*& outFastCollider) const;
    void finishMovedBody(Rigidbody* body, uint8_t flags, Collider* fastCollider,
                         GameManager& manager, bool& checkSpriteMovement);
    static void resetBodyState(Rigidbody* body) noexcept;
    static bool hasEligibleListener(const Collider* collider) noexcept;
    static void deliverPhysicsEvent(const PhysicsEvent& event, Collider* receiver, Collider* other,
                                    double timeDelta, std::exception_ptr& error);
    void commitMovedBodies(double timeDelta);
    void updateSleepingStates(double timeDelta);

    // ------------------------------------------------------------------------
    // Persistent Island & Color-Graph Management
    // ------------------------------------------------------------------------
    static bool hasSleepingBody(const Rigidbody* rbA, const Rigidbody* rbB) noexcept;
    int32_t acquirePersistentIsland();
    int32_t ensurePersistentIsland(Rigidbody* body);
    void recyclePersistentIsland(int32_t islandId);
    void setPersistentIslandActive(PersistentIsland& island, bool active);
    void queuePersistentIslandSplit(PersistentIsland& island);
    void addBodyToPersistentIsland(PersistentIsland& island, Rigidbody* body);
    void detachBodyFromPersistentIsland(Rigidbody* body);
    int32_t mergePersistentIslands(int32_t islandIdA, int32_t islandIdB);
    void removeContactFromPersistentIsland(ColliderPair* pair);
    void updatePersistentIslandContact(ColliderPair* pair, bool solve,
                                       Collision::CollisionType response, Rigidbody* rbA,
                                       Rigidbody* rbB);
    int32_t findIslandComponents(PersistentIsland& island);
    void partitionIslandByComponents(int32_t islandId, int32_t componentCount);
    void splitDirtyIslands();
    void enqueueWakeBody(Rigidbody* body);
    void wakePersistentIslandEndpoints();
    static void clearIslandColorGraph(PersistentIsland& island);
    static void insertContactIntoColorGraph(IslandColorGraph& graph, ColliderPair* pair);
    static void removeContactFromColorGraph(IslandColorGraph& graph, int32_t islandId,
                                            ColliderPair* pair);
    static void ensureIslandColorGraph(PersistentIsland& island);

    // ------------------------------------------------------------------------
    // Sleeping Evaluation
    // ------------------------------------------------------------------------
    static bool isBodyQuiet(const Rigidbody* body) noexcept;
    static void advanceSleepTimer(Rigidbody* body, double timer, std::vector<Rigidbody*>& toSleep);
    static size_t evaluateIslandSleep(const PersistentIsland& island, double timeDelta,
                                      bool hasMovingKinematics, SleepScratch& scratch,
                                      std::vector<Rigidbody*>& toSleep);
    static bool hasWakeMotion(const Rigidbody* body) noexcept;
    static void evaluateMixedIslandSleep(const PersistentIsland& island, double timeDelta,
                                         bool checkNonCandidateWakeMotion, SleepScratch& scratch,
                                         std::vector<Rigidbody*>& toSleep);

    // ------------------------------------------------------------------------
    // Soft-Contact Solver (Scalar, 8-Wide Island Group, & Graph-Colored)
    // ------------------------------------------------------------------------
    SoftStepParams makeSoftStepParams(double timeDelta) const noexcept;
    void commitWritableBodies(const std::vector<WritableSolverBody>& writable,
                              const std::vector<SolverBodyState>& states,
                              const uint8_t* touchedMask = nullptr) noexcept;
    static void integrateSolverVelocities(SolverBodyState* states, const SolverBodyForce* forces,
                                          size_t begin, size_t end, float h) noexcept;
    static void integrateSolverPositions(SolverBodyState* states, size_t begin, size_t end,
                                         float h) noexcept;
    uint32_t mapSolverBody(const PersistentIsland& island,
                           platformator_detail::SolverBodyBuffers& buffers, Rigidbody* body,
                           size_t bodyOffset, bool withPrep, bool allowKinematic = true);
    static void markSolverBodyTouched(uint8_t* touchedData, uint32_t slot) noexcept;
    static uint32_t lookupAwakeDynamicBodySlot(const Rigidbody* rb, const PersistentIsland& island,
                                               const uint32_t* islandLocalIndices) noexcept;
    void emitColoredWideOrTailBatch(
        const SolverPreStepJob* batch, size_t count, const SoftStepParams& params,
        std::vector<platformator_solver_simd::WideConstraint8>& wideOut,
        std::vector<platformator_solver_simd::WideConstraint8Cold>& coldOut,
        std::vector<SolverConstraint>& tailOut, size_t& wideCount, bool& localRestitution);
    void packColoredWideBucket(const PersistentIsland& island, uint8_t color,
                               const SoftStepParams& params,
                               std::atomic<uint32_t>& restitutionColorMask, uint8_t* touchedData);
    void storeColoredWideBucket(uint8_t color);
    template <typename Fn>
    static void runColoredActiveBuckets(const uint8_t* activeColors, size_t activeColorCount,
                                        bool allowParallel, tbb::task_group_context& context,
                                        Fn&& fn);
    template <typename WideRangeFn, typename ScalarFn>
    void runColoredWidePass(const uint8_t* activeColors, size_t activeColorCount,
                            uint32_t colorFilterMask, bool allowParallel,
                            tbb::task_group_context& context, WideRangeFn&& wideRangeFn,
                            ScalarFn&& scalarFn);
    template <typename ScalarFn>
    void runColoredScalarPass(const size_t* colorBegin, const size_t* colorEnd, bool allowParallel,
                              tbb::task_group_context& context, ScalarFn&& fn);
    void solveColoredIslandWideAVX2(const PersistentIsland& island, const SoftStepParams& params,
                                    bool allowParallel);
    void solveColoredIslandScalar(const PersistentIsland& island, const SoftStepParams& params,
                                  bool allowParallel, bool hasMovingKinematic);
    void solveColoredIsland(PersistentIsland& island, const SoftStepParams& params,
                            bool allowParallel);

    static void packWideContactPoint(platformator_solver_simd::WideConstraint8& wide, size_t lane,
                                     size_t pointIndex, const ClipPointWithData& cp, uint32_t idxA,
                                     uint32_t idxB, float posAx, float posAy, float posBx,
                                     float posBy, float nX, float nY) noexcept;
    static bool packWideContactLane(platformator_solver_simd::WideConstraint8& wide,
                                    platformator_solver_simd::WideConstraint8Cold& cold,
                                    size_t lane, Collision* collision, const Rigidbody* rbA,
                                    const Rigidbody* rbB, uint32_t idxA, uint32_t idxB,
                                    const SolverBodyState* bodies,
                                    const SolverBodyForce* bodyForces,
                                    const BodyPrepCache* bodyPrep,
                                    const SoftStepParams& params) noexcept;
    static void applyLinearImpulsePair(SolverBodyState& bodyA, SolverBodyState& bodyB, float impX,
                                       float impY, float wA, float wB) noexcept;
    static bool prepareSolverConstraint(const SolverPreStepJob& job, const SolverBodyState* bodies,
                                        const SolverBodyForce* bodyForces,
                                        const SoftStepParams& params,
                                        SolverConstraint& outConstraint) noexcept;
    static void applyWarmStart(const SolverConstraint& constraint, SolverBodyState& bodyA,
                               SolverBodyState& bodyB) noexcept;
    template <bool UseBias>
    static void solveConstraintSoft(SolverConstraint& constraint, SolverBodyState& bodyA,
                                    SolverBodyState& bodyB, const SoftStepParams& params) noexcept;
    static void applyRestitutionSoft(const SolverConstraint& constraint, SolverBodyState& bodyA,
                                     SolverBodyState& bodyB, const SoftStepParams& params) noexcept;
    static void storeConstraintImpulses(const SolverConstraint& constraint) noexcept;
    void solvePersistentIsland(const PersistentIsland& island, const SoftStepParams& params,
                               IslandSolverScratch& scratch);
    void solvePersistentIslandGroup8(const int32_t* islandIds, size_t groupSize,
                                     const SoftStepParams& params, IslandSolverScratch& scratch);
    void buildIslandWorkUnits();
    void executeIslandWorkUnits(size_t beginUnit, size_t endUnit, const SoftStepParams& params,
                                IslandSolverScratch& scratch);
    void solveConstraintIterations(const SoftStepParams& params);
    void solveConstraintsSerial(const SoftStepParams& params);
    void solveIslands(const SoftStepParams& params, size_t totalContacts);
    static bool hasPotentialEventListener(const Collider* collider) noexcept;
    void resolveKinematicPairs();
    void resolveKinematicCollision(const Collision* collision, Rigidbody* refBody,
                                   Rigidbody* incBody);

    // ------------------------------------------------------------------------
    // Registered Entities & Persistent World State
    // ------------------------------------------------------------------------
    std::vector<Rigidbody*> awakeDynamicBodies;
    std::vector<Rigidbody*> movingKinematicBodies;
    std::vector<Rigidbody*> sleepCandidates;
    std::vector<Rigidbody*> pendingBodyChanges;
    std::vector<Collider*> colliderComponents;
    std::vector<Collider*> pendingColliderResponses;
    size_t activeContactCount = 0;
    std::vector<Rigidbody*> supportDeltaBodies;
    std::vector<PhysicsEvent> pendingPhysicsEvents;
    uint8_t currentEventStage = 0;

    // Persistent island & kinematic solver membership
    std::vector<int32_t> freeIslandIds;
    std::vector<int32_t> activeIslandIds;
    std::vector<int32_t> dirtySplitIslandIds;
    std::vector<ColliderPair*> kinematicSolverPairs;

    // Internal solver/island scratch buffers (defined in physicssolvertypes.h)
    std::unique_ptr<platformator_detail::PhysicsScratch> scratch;
    uint32_t solverStep = 0;

    Grid grid;

    Eigen::Vector2f gravityVector;
    Eigen::Vector2f gravityVectorNormalized;
};
