#pragma once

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
enum class CommitPoint;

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
struct SolverBodyState;
struct SolverBodyBuffers;
struct SolverConstraint;
struct SolverPreStepJob;
struct SolverBatch;
struct ConstraintGraph;
struct ContactIsland;
struct NarrowPhaseTransition;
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

    void step(double timeDelta);
    void updateSleepingStates(double timeDelta);

    void preparePhysicsStep();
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
        const auto* object = rb->getGameObject();
        assert(!object->worldDirty);
        return object->worldPosition;
    }

   private:
#if defined(PLATFORMATOR_ENABLE_TEST_FAILPOINTS) && PLATFORMATOR_ENABLE_TEST_FAILPOINTS
    friend struct GridUnwindTestAccess;
#endif
    using SoftStepParams = platformator_detail::SoftStepParams;
    using SolverBodyForce = platformator_detail::SolverBodyForce;
    using SolverBodyState = platformator_detail::SolverBodyState;
    using SolverConstraint = platformator_detail::SolverConstraint;
    using SolverPreStepJob = platformator_detail::SolverPreStepJob;
    using SolverBatch = platformator_detail::SolverBatch;
    using ConstraintGraph = platformator_detail::ConstraintGraph;
    using ContactIsland = platformator_detail::ContactIsland;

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

    void advanceEventStage() noexcept {
        if (!pendingPhysicsEvents.empty()) {
            assert(currentEventStage < UINT8_MAX);
            ++currentEventStage;
        }
    }

    void commitPhysicsChanges(CommitPoint point);

    bool hasPendingEvents() const noexcept {
        return !pendingPhysicsEvents.empty();
    }

    bool hasFailedTransaction() const noexcept {
        return grid.isFailed() || movementCommitFailed;
    }

    void queueColliderResponse(Collider* collider);
    void reconcileContactResponses();

    void clearAll();

    bool movementCommitFailed = false;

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
    // Narrow Phase & Body Participation
    // ------------------------------------------------------------------------
    enum MovedBodyFlags : uint8_t {
        MOVED_TRANSLATED = Rigidbody::INTEGRATE_TRANSLATED,
        MOVED_ROTATED = Rigidbody::INTEGRATE_ROTATED,
        MOVED_FAST_ROOT_LEAF = 1u << 2,
    };

    enum class CollisionPhase { PreSolve, KinematicCorrection, PostSolve };

    void broadPhase(Grid::SpeculativePreparedGeometry* speculative = nullptr);
    void synchronizeTransformsAndBroadPhase(
        Grid::SpeculativePreparedGeometry* speculative = nullptr);
    void refreshCollisions(CollisionPhase phase,
                           Grid::SpeculativePreparedGeometry* speculative = nullptr);
    void narrowPhase(CollisionPhase phase);
    void processNarrowPhaseRange(
        const std::vector<ColliderPair*>& pendingPairs, size_t start, size_t end,
        std::vector<platformator_detail::NarrowPhaseTransition>& transitions);
    static Rigidbody* sleeperAgainstStationaryCollider(const ColliderPair& pair,
                                                       uint8_t changedEndpoints);
    void applyNarrowPhaseTransition(ColliderPair* pair, bool hadContact, Rigidbody* sleeper);
    void emitNarrowPhaseDebugDraw() const;

    // A live overlap can have no physical response (for example, two static bodies).
    struct ContactResponse {
        bool live = false;
        Collision::CollisionType type = Collision::NONE_COLLISIONS;
    };

    static ContactResponse classifyContact(const ColliderPair* pair);
    void refreshContactParticipation(ColliderPair* pair, ContactResponse response);
    void updateSolverMembership(ColliderPair* pair, Collision::CollisionType response);
    void refreshSolverPairs(Collider* collider);
    void refreshResponse(Collider* collider);
    void onCandidatePairRemoved(ColliderPair* pair);
    std::vector<Rigidbody*>* activeListFor(Rigidbody::ActiveList list) noexcept;
    void queueBodyParticipationChange(Rigidbody* body);
    void setActiveList(Rigidbody* body, Rigidbody::ActiveList list);
    void reconcileBodyParticipation(Rigidbody* body);
    void reconcileBodyParticipationChanges();

    uint8_t integrateDynamicBody(Rigidbody* body, double timeDelta) const;

    struct MovementResult {
        uint8_t changes;
        Collider* colliderToSync;
    };

    static MovementResult prepareBodyMovement(Rigidbody* body, uint8_t changes);
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    struct MoveDiagCounts {
        uint64_t unchanged = 0;
        uint64_t isolatedRoots = 0;
        uint64_t fallbackBodies = 0;
        uint64_t translationOnly = 0;
        uint64_t rotationOnly = 0;
        uint64_t bothTransRot = 0;
        uint64_t isolatedSyncRequests = 0;
        uint64_t isolatedSyncEnqueues = 0;
        uint64_t visAlreadyDirty = 0;
        uint64_t visSpriteLookups = 0;
        uint64_t visInvalidations = 0;
    };
    static void recordMoveKind(uint8_t flags, MoveDiagCounts& diag) noexcept;
    void publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync,
                                        MoveDiagCounts& diag);
    void publishBodyMovement(Rigidbody* body, MovementResult movement, GameManager& manager,
                             MoveDiagCounts& diag);
#elif PLATFORMATOR_ENABLE_BENCHMARKS
    void publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync,
                                        uint64_t& isolatedSyncEnqueues);
    void publishBodyMovement(Rigidbody* body, MovementResult movement, GameManager& manager,
                             uint64_t& isolatedSyncEnqueues);
#else
    void publishIsolatedRootSideEffects(bool translated, Collider* colliderToSync);
    void publishBodyMovement(Rigidbody* body, MovementResult movement, GameManager& manager);
#endif
    static void resetBodyState(Rigidbody& body) noexcept;
    static void deliverPhysicsEvent(const PhysicsEvent& event, Collider* receiver, Collider* other,
                                    double timeDelta, std::exception_ptr& error);
    Grid::SpeculativePreparedGeometry commitMovedBodies(double timeDelta);

    // ------------------------------------------------------------------------
    // Contact Island & Color-Graph Management
    // ------------------------------------------------------------------------
    static bool hasSleepingBody(const Rigidbody* rbA, const Rigidbody* rbB) noexcept;
    int32_t acquireIsland();
    int32_t ensureIsland(Rigidbody* body);
    void recycleIsland(int32_t islandId);
    void setIslandActive(ContactIsland& island, bool active);
    void queueIslandSplit(ContactIsland& island);
    void addBodyToIsland(ContactIsland& island, Rigidbody* body);
    void detachBodyFromIsland(Rigidbody* body);
    int32_t mergeIslands(int32_t islandIdA, int32_t islandIdB);
    void removeContactFromIsland(ColliderPair* pair);
    void ensureDynamicContact(ColliderPair* pair, Rigidbody* rbA, Rigidbody* rbB);
    int32_t findIslandComponents(ContactIsland& island);
    void partitionIslandByComponents(int32_t islandId, int32_t componentCount);
    void splitDirtyIslands();
    void enqueueWakeBody(Rigidbody* body);
    void wakeIslandEndpoints();
    void insertContactIntoGraph(ColliderPair* pair);
    void removeContactFromGraph(ColliderPair* pair);

    // ------------------------------------------------------------------------
    // Sleeping Evaluation
    // ------------------------------------------------------------------------
    static bool isBodyQuiet(const Rigidbody* body) noexcept;
    static void advanceSleepTimer(Rigidbody* body, double timer, std::vector<Rigidbody*>& toSleep);
    static void evaluateIslandSleep(const ContactIsland& island, double timeDelta,
                                    bool hasMovingKinematics, std::vector<Rigidbody*>& toSleep);
    static bool hasWakeMotion(const Rigidbody* body) noexcept;

    // ------------------------------------------------------------------------
    // Graph-Colored Soft-Contact Solver
    // ------------------------------------------------------------------------
    SoftStepParams makeSoftStepParams(double timeDelta) const noexcept;
    static void integrateSolverVelocities(SolverBodyState* states, const SolverBodyForce* forces,
                                          size_t begin, size_t end, float h) noexcept;
    static void integrateSolverPositions(SolverBodyState* states, size_t begin, size_t end,
                                         float h) noexcept;
    uint32_t mapSolverBody(Rigidbody* body);
    enum class BatchMode { Scalar, AllowWide };
    void prepareSolverBatch(SolverBatch& batch, const SoftStepParams& params, BatchMode mode);
    void solveConstraintIterations(const SoftStepParams& params);

    static void packWideContactPoint(platformator_solver_simd::WideConstraint8& wide, size_t lane,
                                     size_t pointIndex, const ClipPointWithData& cp, uint32_t idxA,
                                     uint32_t idxB, float posAx, float posAy, float posBx,
                                     float posBy, float nX, float nY) noexcept;
    static bool packWideContactLane(platformator_solver_simd::WideConstraint8& wide,
                                    platformator_solver_simd::WideConstraint8Cold& cold,
                                    size_t lane, const SolverPreStepJob& job,
                                    const platformator_detail::SolverBodyBuffers& buf,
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
    enum class KinematicResolution { NoPositionChange, PositionChanged };
    KinematicResolution resolveKinematicPairs();
    KinematicResolution resolveKinematicCollision(const Collision* collision, Rigidbody* refBody,
                                                  Rigidbody* incBody);

    // ------------------------------------------------------------------------
    // Registered Entities & Persistent World State
    // ------------------------------------------------------------------------
    std::vector<Rigidbody*> awakeDynamicBodies;
    std::vector<Rigidbody*> movingKinematicBodies;
    std::vector<Rigidbody*> pendingBodyChanges;
    std::vector<Collider*> colliderComponents;
    std::vector<Collider*> pendingColliderResponses;
    size_t activeContactCount = 0;
    std::vector<PhysicsEvent> pendingPhysicsEvents;
    uint8_t currentEventStage = 0;

    // Contact island & kinematic solver membership
    std::vector<int32_t> freeIslandIds;
    std::vector<int32_t> activeIslandIds;
    std::vector<int32_t> dirtySplitIslandIds;
    std::vector<ColliderPair*> kinematicSolverPairs;

    // Internal solver/island scratch buffers (defined in physicssolvertypes.h)
    std::unique_ptr<platformator_detail::PhysicsScratch> scratch;

    Grid grid;

    Eigen::Vector2f gravityVector;
    Eigen::Vector2f gravityVectorNormalized;
};
