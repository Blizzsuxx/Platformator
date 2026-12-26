#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "buildconfig.h"
#include "core/flathash.h"
#include "core/flattable.h"
#include "physics/colliderpair.h"
#include "physics/disjointset.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolver_simd.h"
#include "platformator/collisiontypes.h"
#include "platformator/rigidbody.h"

class Collider;
class Collision;

namespace platformator_detail {
struct SoftStepParams {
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

template <typename T>
struct DefaultInitAllocator : std::allocator<T> {
    using Base = std::allocator<T>;
    using Base::Base;

    constexpr DefaultInitAllocator() noexcept = default;
    template <typename U>
    constexpr DefaultInitAllocator(const DefaultInitAllocator<U>&) noexcept {}

    template <typename U>
    struct rebind {
        using other = DefaultInitAllocator<U>;
    };

    template <typename U>
    void construct(U* ptr) noexcept(std::is_nothrow_default_constructible_v<U>) {
        ::new (static_cast<void*>(ptr)) U;
    }

    template <typename U, typename Arg, typename... Args>
    void construct(U* ptr, Arg&& arg, Args&&... args) noexcept(
        std::is_nothrow_constructible_v<U, Arg, Args...>) {
        ::new (static_cast<void*>(ptr)) U(std::forward<Arg>(arg), std::forward<Args>(args)...);
    }
};

template <typename T>
using DefaultInitVector = std::vector<T, DefaultInitAllocator<T>>;

struct alignas(16) SolverBodyForce {
    float accelX;
    float accelY;
    float angAccel;
    float pad;
};

static_assert(sizeof(SolverBodyForce) == 16 && alignof(SolverBodyForce) >= 16);
static_assert(std::is_trivially_default_constructible_v<SolverBodyForce>);

struct alignas(16) SolverBodyState {
    float vx;
    float vy;
    float w;
    float inverseMass;
    float dpX;
    float dpY;
    float dAngle;
    float inverseMomentOfInertia;
};

static_assert(sizeof(SolverBodyState) == 32 && alignof(SolverBodyState) >= 16);
static_assert(offsetof(SolverBodyState, dpX) == 16);
static_assert(std::is_trivially_default_constructible_v<SolverBodyState>);

struct SolverConstraint {
    ClipPointsWithData* contactPoints = nullptr;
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

struct BodyPrepCache {
    float posX;
    float posY;
    float friction;
    float restitution;
};

static_assert(std::is_trivially_default_constructible_v<BodyPrepCache>);

struct SolverPreStepJob {
    Collision* collision;
    Rigidbody* rbA;
    Rigidbody* rbB;
    uint32_t bodyIndexA;
    uint32_t bodyIndexB;
};

static_assert(std::is_trivially_default_constructible_v<SolverPreStepJob>);

inline SolverBodyState makeDynamicBodyState(const Rigidbody* rb) noexcept {
    const auto& v = rb->getVelocity();
    return SolverBodyState{v.x(), v.y(), rb->getAngularVelocity(),       rb->getInverseMass(), 0.0f,
                           0.0f,  0.0f,  rb->getInverseMomentOfInertia()};
}

inline SolverBodyState makeKinematicBodyState(const Rigidbody* rb) noexcept {
    const auto& v = rb->getVelocity();
    return SolverBodyState{v.x(), v.y(), rb->getAngularVelocity(), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
}

inline SolverBodyForce makeSolverBodyForce(const Rigidbody* rb,
                                           const Eigen::Vector2f& gravityVector) noexcept {
    const Eigen::Vector2f accel = rb->getForce() * rb->getInverseMass() +
                                  (rb->getGravity() ? gravityVector : Eigen::Vector2f::Zero());
    const float angAccel = rb->getTorque() * rb->getInverseMomentOfInertia();
    return SolverBodyForce{accel.x(), accel.y(), angAccel, 0.0f};
}

inline BodyPrepCache makeBodyPrepCache(const Rigidbody* rb) noexcept {
    const auto& pos = PhysicsManager::bodyWorldPosition(rb);
    return BodyPrepCache{pos.x(), pos.y(), rb->getFriction(), rb->getRestitution()};
}

enum class SolverPreparation { WithCache, WithoutCache };

// Active list indices map to compact solver slots only for participating bodies.
struct SolverBodyBuffers {
    DefaultInitVector<SolverBodyState> states;
    DefaultInitVector<SolverBodyForce> forces;
    DefaultInitVector<BodyPrepCache> prep;
    DefaultInitVector<uint32_t> localIndices;

    const SolverBodyState* stateFor(size_t activeIndex) const noexcept {
        if (localIndices.empty()) {
            return nullptr;
        }
        const uint32_t slot = localIndices[activeIndex];
        return slot == UNMAPPED_SOLVER_BODY ? nullptr : &states[slot];
    }

    // The static slot exists in every enabled buffer, even before the first moving body.
    bool hasPrepCache() const noexcept {
        return !prep.empty();
    }

    void reset(size_t bodyCount, SolverPreparation mode) {
        states.clear();
        forces.clear();
        prep.clear();

        states.reserve(bodyCount + 1);
        forces.reserve(bodyCount + 1);
        if (mode == SolverPreparation::WithCache) {
            prep.reserve(bodyCount + 1);
        }

        // STATIC_SOLVER_BODY_SLOT (0): shared read-only zero-velocity body for static/sleeping
        // endpoints.
        states.push_back(SolverBodyState{});
        forces.push_back(SolverBodyForce{});
        if (mode == SolverPreparation::WithCache) {
            prep.push_back(BodyPrepCache{});
        }

        localIndices.assign(bodyCount, UNMAPPED_SOLVER_BODY);
    }

    void prepareDirect(size_t bodyCount, SolverPreparation mode) {
        const size_t slotCount = bodyCount + 1;
        // Clear before resize so capacity growth never relocates uninitialized DefaultInit elements.
        states.clear();
        forces.clear();
        prep.clear();
        localIndices.clear();
        states.resize(slotCount);
        forces.resize(slotCount);
        if (mode == SolverPreparation::WithCache) {
            prep.resize(slotCount);
        }
        localIndices.resize(bodyCount);

        // STATIC_SOLVER_BODY_SLOT (0): shared read-only zero-velocity body for static/sleeping
        // endpoints.
        states[STATIC_SOLVER_BODY_SLOT] = SolverBodyState{};
        forces[STATIC_SOLVER_BODY_SLOT] = SolverBodyForce{};
        if (mode == SolverPreparation::WithCache) {
            prep[STATIC_SOLVER_BODY_SLOT] = BodyPrepCache{};
        }
    }

    uint32_t appendDynamic(Rigidbody* body, const Eigen::Vector2f& gravityVector) {
        const auto index = static_cast<uint32_t>(states.size());
        states.push_back(makeDynamicBodyState(body));
        forces.push_back(makeSolverBodyForce(body, gravityVector));
        if (hasPrepCache()) {
            prep.push_back(makeBodyPrepCache(body));
        }
        return index;
    }

    uint32_t appendKinematic(Rigidbody* rb) {
        const uint32_t localIdx = static_cast<uint32_t>(states.size());
        states.push_back(makeKinematicBodyState(rb));
        forces.push_back(SolverBodyForce{});
        if (hasPrepCache()) {
            prep.push_back(makeBodyPrepCache(rb));
        }
        return localIdx;
    }

    void clear() noexcept {
        states.clear();
        forces.clear();
        prep.clear();
        localIndices.clear();
    }
};

template <typename T>
inline void reserveGeometric(std::vector<T>& vec, size_t minCapacity) {
    if (vec.capacity() < minCapacity) {
        const size_t grown = vec.capacity() == 0 ? size_t(16) : vec.capacity() * 2;
        vec.reserve(std::max(minCapacity, grown));
    }
}

struct SolverContactDescriptor {
    ColliderPair* pair;
    uint32_t endpointA;
    uint32_t endpointB;
};
static_assert(sizeof(SolverContactDescriptor) == 16);

struct SolverEndpoint {
    Rigidbody* body;
    uint32_t referenceCount;
    uint32_t denseIndex;
};
static_assert(sizeof(SolverEndpoint) == 16);

struct SolverEndpointSnapshot {
    static constexpr uint32_t FLAG_VALID = 1u << 0;
    static constexpr uint32_t FLAG_MOVING_KINEMATIC = 1u << 1;

    uint32_t solverSlot;
    uint32_t flags;
};
static_assert(sizeof(SolverEndpointSnapshot) == 8);
static_assert(std::is_trivially_default_constructible_v<SolverEndpointSnapshot>);

// One graph schedules contacts across all islands. Overflow contacts run serially.
struct ConstraintGraph {
    static constexpr uint8_t MAX_PARALLEL_COLORS = 16;
    static constexpr uint8_t OVERFLOW_COLOR = MAX_PARALLEL_COLORS;
    static constexpr uint8_t TOTAL_BUCKETS = MAX_PARALLEL_COLORS + 1;
    static constexpr uint32_t INVALID_ENDPOINT_ID = UINT32_MAX;

    struct EndpointLookupSlot {
        Rigidbody* key = nullptr;
        uint32_t endpointId = INVALID_ENDPOINT_ID;
    };

    struct EndpointLookupTraits {
        using KeyType = Rigidbody*;

        static Rigidbody* const& key(const EndpointLookupSlot& slot) noexcept {
            return slot.key;
        }

        static bool isEmpty(const EndpointLookupSlot& slot) noexcept {
            return slot.key == nullptr;
        }

        static size_t hash(Rigidbody* const& k) noexcept {
            return FlatPointerHash<Rigidbody>{}(k);
        }

        static bool equals(Rigidbody* const& lhs, Rigidbody* const& rhs) noexcept {
            return lhs == rhs;
        }
    };

    using EndpointLookupMap = FlatHashTable<EndpointLookupSlot, EndpointLookupTraits, 16>;

    std::array<std::vector<SolverContactDescriptor>, TOTAL_BUCKETS> buckets;
    std::vector<SolverEndpoint> endpoints;
    std::vector<uint32_t> denseEndpoints;
    std::vector<uint32_t> freeEndpointIds;
    EndpointLookupMap endpointLookup;
    DefaultInitVector<SolverEndpointSnapshot> endpointSnapshots;
    size_t contactCount = 0;

    uint32_t acquireEndpoint(Rigidbody* body) {
        assert(body != nullptr);
        if (const EndpointLookupSlot* existing = endpointLookup.find(body); existing != nullptr) {
            const uint32_t id = existing->endpointId;
            assert(id < endpoints.size() && endpoints[id].body == body &&
                   endpoints[id].referenceCount > 0);
            ++endpoints[id].referenceCount;
            return id;
        }
        const bool reuseFree = !freeEndpointIds.empty();
        if (!reuseFree) {
            reserveGeometric(endpoints, endpoints.size() + 1);
            reserveGeometric(freeEndpointIds, endpoints.size() + 1);
        }
        reserveGeometric(denseEndpoints, denseEndpoints.size() + 1);
        endpointLookup.reserve(endpointLookup.size() + 1);

        uint32_t id = INVALID_ENDPOINT_ID;
        if (reuseFree) {
            id = freeEndpointIds.back();
            freeEndpointIds.pop_back();
            assert(id < endpoints.size() && endpoints[id].body == nullptr &&
                   endpoints[id].referenceCount == 0);
        } else {
            id = static_cast<uint32_t>(endpoints.size());
            endpoints.push_back(SolverEndpoint{nullptr, 0u, INVALID_ENDPOINT_ID});
        }
        const uint32_t denseIdx = static_cast<uint32_t>(denseEndpoints.size());
        denseEndpoints.push_back(id);
        endpoints[id] = SolverEndpoint{body, 1u, denseIdx};
        endpointLookup.insertOrAssign(
            body, [&]() { return EndpointLookupSlot{body, id}; },
            [&](EndpointLookupSlot& slot) { slot.endpointId = id; });
        return id;
    }

    void releaseEndpoint(uint32_t id) noexcept {
        assert(id < endpoints.size());
        SolverEndpoint& ep = endpoints[id];
        assert(ep.body != nullptr && ep.referenceCount > 0);
        if (--ep.referenceCount > 0) {
            return;
        }
        const bool erased = endpointLookup.erase(ep.body);
        assert(erased);
        (void)erased;

        const uint32_t denseIdx = ep.denseIndex;
        assert(denseIdx < denseEndpoints.size() && denseEndpoints[denseIdx] == id);
        const uint32_t movedId = denseEndpoints.back();
        denseEndpoints[denseIdx] = movedId;
        denseEndpoints.pop_back();
        if (movedId != id) {
            endpoints[movedId].denseIndex = denseIdx;
        }
        ep.body = nullptr;
        ep.denseIndex = INVALID_ENDPOINT_ID;
        assert(freeEndpointIds.size() < freeEndpointIds.capacity());
        freeEndpointIds.push_back(id);
    }

    void clear() noexcept {
        for (auto& bucket : buckets) {
            bucket.clear();
        }
        endpoints.clear();
        denseEndpoints.clear();
        freeEndpointIds.clear();
        endpointLookup.clear();
        endpointSnapshots.clear();
        contactCount = 0;
    }
};

// Dynamic bodies connected by contacts share sleep and wake decisions across steps.
struct ContactIsland {
    int32_t id = ColliderPair::INVALID_ISLAND_ID;
    size_t activeListIndex = SIZE_MAX;
    std::vector<Rigidbody*> bodies;
    std::vector<ColliderPair*> contacts;
    bool maySplit = false;
    bool splitQueued = false;
    bool hasSleepingEndpoint = false;
};

struct IslandSplitScratch {
    DisjointSet dsu;
    std::vector<int32_t> componentOfBody;
    std::vector<ColliderPair*> remainingContacts;
    std::vector<Rigidbody*> oldBodies;
    std::vector<int32_t> contactComponents;
    std::vector<int32_t> componentIslandIds;

    void clear() noexcept {
        dsu.clear();
        componentOfBody.clear();
        remainingContacts.clear();
        oldBodies.clear();
        contactComponents.clear();
        componentIslandIds.clear();
    }
};

struct SolverBatch {
    DefaultInitVector<SolverPreStepJob> jobs;
    DefaultInitVector<uint8_t> jobKinds;
    std::vector<SolverConstraint> scalar;
    DefaultInitVector<platformator_solver_simd::WideConstraint8> wide;
    DefaultInitVector<platformator_solver_simd::WideConstraint8Cold> cold;
    bool restitution = false;

    void clear() noexcept {
        jobs.clear();
        jobKinds.clear();
        scalar.clear();
        wide.clear();
        cold.clear();
        restitution = false;
    }
};

struct alignas(64) SolverPrepareChunkScratch {
    std::array<std::array<SolverPreStepJob, 8>, 2> tailLanes;
    std::array<uint8_t, 2> tailCounts{};
    bool restitution = false;
};

struct NarrowPhaseTransition {
    ColliderPair* pair;
    Rigidbody* sleeper;
    bool hadContact;
};

struct NarrowPhaseScratch {
    std::vector<std::vector<NarrowPhaseTransition>> transitionChunks;

    void clear() noexcept {
        for (auto& chunk : transitionChunks) {
            chunk.clear();
        }
    }
};

struct MoveFallbackEntry {
    size_t bodyIndex = 0;
    uint32_t fastColliderOffset = 0;
    uint8_t flags = 0;
};

struct alignas(64) MovePublishChunk {
    std::vector<Collider*> fastColliders;
    std::vector<MoveFallbackEntry> fallbackBodies;
    uint64_t transformVisits = 0;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
    uint64_t unchanged = 0;
    uint64_t isolatedRoots = 0;
    uint64_t translationOnly = 0;
    uint64_t rotationOnly = 0;
    uint64_t bothTransRot = 0;
#endif

    void reset() noexcept {
        fastColliders.clear();
        fallbackBodies.clear();
        transformVisits = 0;
#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS
        unchanged = 0;
        isolatedRoots = 0;
        translationOnly = 0;
        rotationOnly = 0;
        bothTransRot = 0;
#endif
    }
};

struct MoveCommitScratch {
    std::vector<uint8_t> bodyChanges;
    std::vector<Collider*> fastColliders;
    std::vector<MovePublishChunk> publishChunks;
    std::vector<size_t> publishOffsets;
    std::vector<uint64_t> speculativePreparedBits;

    void clear() noexcept {
        bodyChanges.clear();
        fastColliders.clear();
        for (auto& chunk : publishChunks) {
            chunk.reset();
        }
        publishOffsets.clear();
        speculativePreparedBits.clear();
    }
};

struct EventSortKey {
    uint32_t slotA = 0;
    uint32_t slotB = 0;
    uint32_t index = 0;
    uint16_t stageFamily = 0;
};

struct SolverPrepareTask {
    size_t color;
    size_t jobBegin;
    size_t jobEnd;
    size_t wideOffset;
    size_t scalarOffset;
    size_t chunkScratchIdx;
    size_t expectedWide;
    size_t expectedScalar;
    size_t startRank[2];
    size_t wideLimit[2];
    bool allowWide;
    bool isSplit;
};

struct PhysicsScratch {
    std::vector<ContactIsland> islands;
    IslandSplitScratch split;
    ConstraintGraph graph;
    SolverBodyBuffers solverBodies;
    std::array<SolverBatch, ConstraintGraph::TOTAL_BUCKETS> batches;
    std::vector<uint8_t> solverParticipating;
    std::vector<SolverPrepareChunkScratch> solverPrepareChunks;
    std::vector<SolverPrepareTask> solverPrepareTasks;
    NarrowPhaseScratch narrow;
    MoveCommitScratch move;
    std::vector<Rigidbody*> bodiesToSleep;
    std::vector<std::vector<Rigidbody*>> sleepToSleepChunks;
    std::vector<Rigidbody*> wakeQueue;
    std::vector<EventSortKey> eventSortKeys;

    void clear() noexcept {
        islands.clear();
        split.clear();
        graph.clear();
        solverBodies.clear();
        for (auto& batch : batches) {
            batch.clear();
        }
        solverParticipating.clear();
        solverPrepareChunks.clear();
        solverPrepareTasks.clear();
        narrow.clear();
        move.clear();
        bodiesToSleep.clear();
        for (auto& chunk : sleepToSleepChunks) {
            chunk.clear();
        }
        wakeQueue.clear();
        eventSortKeys.clear();
    }
};
}  // namespace platformator_detail
