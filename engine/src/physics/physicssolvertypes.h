#pragma once

#include "buildconfig.h"
#include "physics/colliderpair.h"
#include "physics/disjointset.h"
#include "physics/physicssolver_simd.h"
#include "platformator/collisiontypes.h"
#include "platformator/rigidbody.h"

#include <oneapi/tbb/enumerable_thread_specific.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

class Collider;
class Collision;

namespace platformator_detail
{
inline constexpr uint32_t STATIC_SOLVER_BODY_SLOT = 0;
inline constexpr uint32_t UNMAPPED_SOLVER_BODY = std::numeric_limits<uint32_t>::max();

struct SoftStepParams
{
    float h = 0.0f;
    float invH = 0.0f;
    float biasRate = 0.0f;
    float massScale = 1.0f;
    float impulseScale = 0.0f;
    float negMaxPushSpeed = -30.0f;
    float slop = 0.01f;
    float restitutionThreshold = 1.0f;
    size_t subSteps = 4;
};

struct alignas(16) SolverBodyForce
{
    float accelX = 0.0f;
    float accelY = 0.0f;
    float angAccel = 0.0f;
    float pad = 0.0f;
};
static_assert(sizeof(SolverBodyForce) == 16 && alignof(SolverBodyForce) >= 16);

struct SolverBodyDelta
{
    float dx = 0.0f;
    float dy = 0.0f;
    float dAngle = 0.0f;
    uint32_t step = 0;
};

struct alignas(16) SolverBodyState
{
    float vx = 0.0f;
    float vy = 0.0f;
    float w = 0.0f;
    float inverseMass = 0.0f;
    float dpX = 0.0f;
    float dpY = 0.0f;
    float dAngle = 0.0f;
    float inverseMomentOfInertia = 0.0f;
};
static_assert(sizeof(SolverBodyState) == 32 && alignof(SolverBodyState) >= 16);
static_assert(offsetof(SolverBodyState, dpX) == 16);

struct WritableSolverBody
{
    uint32_t localIndex = 0;
    Rigidbody *body = nullptr;
};

struct IslandWorkUnit
{
    uint32_t begin = 0;
    uint8_t count = 0;
    uint32_t contactWeight = 0;
};

struct SolverConstraint
{
    ClipPointsWithData *contactPoints = nullptr;
    uint32_t bodyIndexA = 0;
    uint32_t bodyIndexB = 0;
    Eigen::Vector2f normal = Eigen::Vector2f::Zero();
    float rnA[2] = {0.0f, 0.0f};
    float rnB[2] = {0.0f, 0.0f};
    float rtA[2] = {0.0f, 0.0f};
    float rtB[2] = {0.0f, 0.0f};
    float massNormal[2] = {0.0f, 0.0f};
    float massTangent[2] = {0.0f, 0.0f};
    float baseSeparation[2] = {0.0f, 0.0f};
    float relativeVelocity[2] = {0.0f, 0.0f};
    float accumulatedNormalImpulse[2] = {0.0f, 0.0f};
    float accumulatedTangentImpulse[2] = {0.0f, 0.0f};
    float solverFriction = 0.0f;
    float solverRestitution = 0.0f;
    uint8_t pointCount = 0;
};

struct BodyPrepCache
{
    float posX = 0.0f;
    float posY = 0.0f;
    float friction = 0.0f;
    float restitution = 0.0f;
};

struct SolverPreStepJob
{
    Collision *collision = nullptr;
    Rigidbody *rbA = nullptr;
    Rigidbody *rbB = nullptr;
    uint32_t bodyIndexA = 0;
    uint32_t bodyIndexB = 0;
};

inline SolverBodyState makeDynamicBodyState(const Rigidbody *rb) noexcept
{
    const auto &v = rb->getVelocity();
    return SolverBodyState{v.x(), v.y(), rb->getAngularVelocity(), rb->getInverseMass(), 0.0f, 0.0f, 0.0f,
                           rb->getInverseMomentOfInertia()};
}

inline SolverBodyState makeKinematicBodyState(const Rigidbody *rb) noexcept
{
    const auto &v = rb->getVelocity();
    return SolverBodyState{v.x(), v.y(), rb->getAngularVelocity(), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
}

inline SolverBodyForce makeSolverBodyForce(const Rigidbody *rb, const Eigen::Vector2f &gravityVector) noexcept
{
    const Eigen::Vector2f accel =
        rb->getForce() * rb->getInverseMass() + (rb->getGravity() ? gravityVector : Eigen::Vector2f::Zero());
    const float angAccel = rb->getTorque() * rb->getInverseMomentOfInertia();
    return SolverBodyForce{accel.x(), accel.y(), angAccel, 0.0f};
}

inline BodyPrepCache makeBodyPrepCache(const Rigidbody *rb) noexcept
{
    const auto &pos = PhysicsManager::bodyWorldPosition(rb);
    return BodyPrepCache{pos.x(), pos.y(), rb->getFriction(), rb->getRestitution()};
}

// Reusable body-slot buffers shared by scalar, 8-wide island-group, and graph-colored solvers.
struct SolverBodyBuffers
{
    std::vector<SolverBodyState> states;
    std::vector<SolverBodyForce> forces;
    std::vector<BodyPrepCache> prep;
    std::vector<WritableSolverBody> writable;
    std::vector<uint32_t> localIndices;
    std::vector<std::pair<Rigidbody *, uint32_t>> kinematics;

    void reset(size_t expectedDynamicBodies, size_t localSlots, bool withPrep)
    {
        states.clear();
        forces.clear();
        if (withPrep)
            prep.clear();
        writable.clear();
        kinematics.clear();

        if (expectedDynamicBodies > 0 && states.capacity() < expectedDynamicBodies + 1)
        {
            states.reserve(expectedDynamicBodies + 1);
            forces.reserve(expectedDynamicBodies + 1);
            writable.reserve(expectedDynamicBodies);
            if (withPrep)
                prep.reserve(expectedDynamicBodies + 1);
        }

        // STATIC_SOLVER_BODY_SLOT (0): shared read-only zero-velocity body for static/sleeping endpoints.
        states.push_back(SolverBodyState{});
        forces.push_back(SolverBodyForce{});
        if (withPrep)
            prep.push_back(BodyPrepCache{});

        localIndices.assign(localSlots, UNMAPPED_SOLVER_BODY);
    }

    uint32_t appendDynamic(Rigidbody *body, const Eigen::Vector2f &gravityVector, bool withPrep)
    {
        const auto index = static_cast<uint32_t>(states.size());
        states.push_back(makeDynamicBodyState(body));
        forces.push_back(makeSolverBodyForce(body, gravityVector));
        if (withPrep)
            prep.push_back(makeBodyPrepCache(body));
        writable.push_back(WritableSolverBody{index, body});
        return index;
    }

    uint32_t findOrAddKinematic(Rigidbody *rb, bool withPrep)
    {
        for (const auto &[kinBody, kinSlot] : kinematics)
        {
            if (kinBody == rb)
            {
                return kinSlot;
            }
        }
        const uint32_t localIdx = static_cast<uint32_t>(states.size());
        states.push_back(makeKinematicBodyState(rb));
        forces.push_back(SolverBodyForce{});
        if (withPrep)
            prep.push_back(makeBodyPrepCache(rb));
        kinematics.emplace_back(rb, localIdx);
        return localIdx;
    }

    void clear() noexcept
    {
        states.clear();
        forces.clear();
        prep.clear();
        writable.clear();
        localIndices.clear();
        kinematics.clear();
    }
};

struct IslandSolverScratch
{
    std::vector<SolverConstraint> constraints;
    SolverBodyBuffers bodies;
    std::vector<platformator_solver_simd::WideConstraint8> wideSteps;
    std::vector<platformator_solver_simd::WideConstraint8Cold> wideCold;

    void clear() noexcept
    {
        constraints.clear();
        bodies.clear();
        wideSteps.clear();
        wideCold.clear();
    }
};

struct SleepScratch
{
    DisjointSet dsu;
    std::vector<uint8_t> compQuiet;
    std::vector<double> compTimer;
    std::vector<Rigidbody *> toSleep;

    void clear() noexcept
    {
        dsu.clear();
        compQuiet.clear();
        compTimer.clear();
        toSleep.clear();
    }
};

struct IslandColorGraph
{
    static constexpr uint8_t MAX_PARALLEL_COLORS = 16;
    static constexpr uint8_t OVERFLOW_COLOR = 16;
    static constexpr uint8_t TOTAL_BUCKETS = 17;

    std::array<std::vector<ColliderPair *>, TOTAL_BUCKETS> buckets;
};

struct PersistentIsland
{
    int32_t id = ColliderPair::INVALID_ISLAND_ID;
    size_t activeListIndex = SIZE_MAX;
    std::vector<Rigidbody *> bodies;
    std::vector<ColliderPair *> contacts;
    std::unique_ptr<IslandColorGraph> colorGraph;
    uint64_t splitCooldownUntilStep = 0;
    bool maySplit = false;
    bool splitQueued = false;
    bool hasSleepingEndpoint = false;
};

struct IslandSplitScratch
{
    DisjointSet dsu;
    std::vector<int32_t> componentOfBody;
    std::vector<ColliderPair *> remainingContacts;
    std::vector<Rigidbody *> oldBodies;
    std::vector<size_t> componentContactCounts;
    std::vector<int32_t> contactComponents;
    std::vector<int32_t> componentIslandIds;

    void clear() noexcept
    {
        dsu.clear();
        componentOfBody.clear();
        remainingContacts.clear();
        oldBodies.clear();
        componentContactCounts.clear();
        contactComponents.clear();
        componentIslandIds.clear();
    }
};

struct ColoredSolverScratch
{
    std::vector<SolverPreStepJob> preStepJobs;
    std::vector<SolverConstraint> constraints;
    SolverBodyBuffers bodies;
    std::array<std::vector<platformator_solver_simd::WideConstraint8>, IslandColorGraph::MAX_PARALLEL_COLORS>
        colorWideBlocks;
    std::array<std::vector<platformator_solver_simd::WideConstraint8Cold>, IslandColorGraph::MAX_PARALLEL_COLORS>
        colorWideColdBlocks;
    std::array<std::vector<SolverConstraint>, IslandColorGraph::MAX_PARALLEL_COLORS> colorTailConstraints;
    std::vector<SolverConstraint> overflowConstraints;
    std::vector<uint8_t> bodyTouched;

    void clear() noexcept
    {
        preStepJobs.clear();
        constraints.clear();
        bodies.clear();
        for (auto &blocks : colorWideBlocks)
            blocks.clear();
        for (auto &coldBlocks : colorWideColdBlocks)
            coldBlocks.clear();
        for (auto &tails : colorTailConstraints)
            tails.clear();
        overflowConstraints.clear();
        bodyTouched.clear();
    }
};

struct IslandScheduleScratch
{
    std::vector<int32_t> bucketedIslandIds;
    std::vector<IslandWorkUnit> islandWorkUnits;
    std::vector<size_t> jobEnds;

    void clear() noexcept
    {
        bucketedIslandIds.clear();
        islandWorkUnits.clear();
        jobEnds.clear();
    }
};

struct NarrowPhaseScratch
{
    std::vector<std::vector<ColliderPair *>> transitionChunks;
#if PLATFORMATOR_ENABLE_WORK_PROBES
    std::vector<uint64_t> geometryCounts;
#endif
    void clear() noexcept
    {
        for (auto &chunk : transitionChunks)
            chunk.clear();
#if PLATFORMATOR_ENABLE_WORK_PROBES
        geometryCounts.clear();
#endif
    }
};

struct MoveCommitScratch
{
    std::vector<uint8_t> bodyChanges;
    std::vector<Collider *> fastColliders;

    void clear() noexcept
    {
        bodyChanges.clear();
        fastColliders.clear();
    }
};

struct PhysicsScratch
{
    std::vector<PersistentIsland> persistentIslands;
    IslandSplitScratch split;
    ColoredSolverScratch colored;
    IslandScheduleScratch schedule;
    NarrowPhaseScratch narrow;
    MoveCommitScratch move;
    std::vector<SolverBodyDelta> solverBodyDeltas;
    IslandSolverScratch serialSolver;
    tbb::enumerable_thread_specific<IslandSolverScratch> parallelSolver;
    SleepScratch serialSleep;
    tbb::enumerable_thread_specific<SleepScratch> parallelSleep;
    std::vector<Rigidbody *> bodiesToSleep;

    void clear() noexcept
    {
        persistentIslands.clear();
        split.clear();
        colored.clear();
        schedule.clear();
        narrow.clear();
        move.clear();
        solverBodyDeltas.clear();
        serialSolver.clear();
        for (auto &local : parallelSolver)
            local.clear();
        serialSleep.clear();
        for (auto &local : parallelSleep)
            local.clear();
        bodiesToSleep.clear();
    }
};

inline bool constraintHasActiveRestitution(const SolverConstraint &constraint, float restitutionThreshold) noexcept
{
    if (constraint.solverRestitution <= 0.0f)
    {
        return false;
    }
    for (uint8_t i = 0; i < constraint.pointCount; ++i)
    {
        if (constraint.relativeVelocity[i] < -restitutionThreshold)
        {
            return true;
        }
    }
    return false;
}

template <typename IntegrateVel, typename WarmStart, typename Solve, typename IntegratePos, typename Restitution>
inline void runSoftSteps(const SoftStepParams &params, bool hasRestitution, IntegrateVel &&integrateVelocities,
                         WarmStart &&warmStart, Solve &&solve, IntegratePos &&integratePositions,
                         Restitution &&restitution)
{
    for (size_t substep = 0; substep < params.subSteps; ++substep)
    {
        if (params.h > 0.0f)
            integrateVelocities();
        if (params.h > 0.0f || substep == 0)
            warmStart();
        solve(std::true_type{});
        if (params.h > 0.0f)
            integratePositions();
        solve(std::false_type{});
    }
    if (hasRestitution)
        restitution();
}
} // namespace platformator_detail
