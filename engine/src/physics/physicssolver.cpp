#include <algorithm>
#include <cassert>
#include <cstdint>
#include <numbers>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"

#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
#include <xmmintrin.h>
#endif

// ============================================================================
// Soft-Step Parameters & Body Integration Helpers
// ============================================================================

PhysicsManager::SoftStepParams PhysicsManager::makeSoftStepParams(double timeDelta) const noexcept {
    SoftStepParams params;
    params.subSteps = COLLISION_SOLVER_SUBSTEPS;
    if (timeDelta > 0.0) {
        params.h = static_cast<float>(timeDelta) / static_cast<float>(params.subSteps);
        params.invH = 1.0f / params.h;
        const float contactHertz = std::min(CONTACT_HERTZ, 0.25f * params.invH);
        const float omega = 2.0f * static_cast<float>(std::numbers::pi) * contactHertz;
        const float a1 = 2.0f * CONTACT_DAMPING_RATIO + params.h * omega;
        const float a2 = params.h * omega * a1;
        params.biasRate = omega / a1;
        params.impulseScale = 1.0f / (1.0f + a2);
        params.massScale = a2 / (1.0f + a2);
    }

    params.negMaxPushSpeed = -std::max(30.0f, gravityVector.norm() * 0.35f);
    params.slop = COLLISION_ALLOWED_PENETRATION;
    params.restitutionThreshold = RESTITUTION_VELOCITY_THRESHOLD;
    return params;
}

uint32_t PhysicsManager::mapSolverBody(Rigidbody* body) {
    const bool dynamic = body->isAwakeDynamic();
    if (!dynamic && !body->isMovingKinematic()) {
        return STATIC_SOLVER_BODY_SLOT;
    }
    // Both active lists are stable for the duration of the solve.
    auto& buf = scratch->solverBodies;
    const size_t index = body->activeBodyIndex + (dynamic ? 0 : awakeDynamicBodies.size());
    assert(index < buf.localIndices.size());
    uint32_t& slot = buf.localIndices[index];
    if (slot == UNMAPPED_SOLVER_BODY) {
        slot = dynamic ? buf.appendDynamic(body, gravityVector) : buf.appendKinematic(body);
    }
    return slot;
}

void PhysicsManager::integrateSolverVelocities(SolverBodyState* states,
                                               const SolverBodyForce* forces, size_t begin,
                                               size_t end, float h) noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
    const __m128 hVec = _mm_setr_ps(h, h, h, 0.0f);
    for (size_t i = begin; i < end; ++i) {
        const __m128 v = _mm_load_ps(&states[i].vx);
        const __m128 a = _mm_load_ps(&forces[i].accelX);
        _mm_store_ps(&states[i].vx, _mm_add_ps(v, _mm_mul_ps(a, hVec)));
    }
#else
    for (size_t i = begin; i < end; ++i) {
        states[i].vx += forces[i].accelX * h;
        states[i].vy += forces[i].accelY * h;
        states[i].w += forces[i].angAccel * h;
    }
#endif
}

void PhysicsManager::integrateSolverPositions(SolverBodyState* states, size_t begin, size_t end,
                                              float h) noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_AMD64)
    const __m128 hVec = _mm_setr_ps(h, h, h, 0.0f);
    for (size_t i = begin; i < end; ++i) {
        const __m128 v = _mm_load_ps(&states[i].vx);
        const __m128 dp = _mm_load_ps(&states[i].dpX);
        _mm_store_ps(&states[i].dpX, _mm_add_ps(dp, _mm_mul_ps(v, hVec)));
    }
#else
    for (size_t i = begin; i < end; ++i) {
        states[i].dpX += states[i].vx * h;
        states[i].dpY += states[i].vy * h;
        states[i].dAngle += states[i].w * h;
    }
#endif
}

// ============================================================================
// Dynamics Entry Points
// ============================================================================

void PhysicsManager::solveDynamics(double timeDelta) {
    PLATFORMATOR_BENCH_PHASE(ResolveCollisions);
    {
        PLATFORMATOR_GRID_DIAG_SCOPE(SolverIslandsNs);
        // Kinematic resolution can change velocity without moving either endpoint.
        // Settle those memberships before inspecting islands, then include newly woken bodies.
        reconcileBodyParticipationChanges();
        splitDirtyIslands();
        wakeIslandEndpoints();
        reconcileBodyParticipationChanges();
    }

    PLATFORMATOR_WORK_ADD(forceBodies, awakeDynamicBodies.size());
    if (scratch->graph.contactCount == 0) {
        // A contact-free step must not reuse the preceding solve's active body slots.
        scratch->solverBodies.localIndices.clear();
    } else {
        solveConstraintIterations(makeSoftStepParams(timeDelta));
    }
}

// ============================================================================
// Kinematic Collision Resolution
// ============================================================================

PhysicsManager::KinematicResolution PhysicsManager::resolveKinematicPairs() {
    auto result = KinematicResolution::NoPositionChange;
    if (kinematicSolverPairs.empty()) {
        return result;
    }
    PLATFORMATOR_BENCH_PHASE(ResolveCollisions);
    PLATFORMATOR_GRID_DIAG_SCOPE(SolverKinematicNs);
    for (ColliderPair* pair : kinematicSolverPairs) {
        SolverContactPair contact;
        if (!extractSolverContactPair(pair, contact)) {
            continue;
        }
        const auto correction =
            resolveKinematicCollision(contact.collision, contact.refBody, contact.incBody);
        if (correction == KinematicResolution::PositionChanged) {
            result = correction;
        }
    }
    return result;
}

PhysicsManager::KinematicResolution PhysicsManager::resolveKinematicCollision(
    const Collision* collision, Rigidbody* refBody, Rigidbody* incBody) {
    const bool referenceIsKinematic = refBody->getBodyType() == BodyType::KINEMATIC;
    const bool incidentIsKinematic = incBody->getBodyType() == BodyType::KINEMATIC;

    float maxPenetrationDepth = 0.0f;
    const ClipPointsWithData& contactPoints = collision->getContactPoints();
    for (size_t i = 0; i < contactPoints.count; ++i) {
        maxPenetrationDepth = std::max(maxPenetrationDepth, -contactPoints.points[i].separation);
    }

    const float share = (referenceIsKinematic && incidentIsKinematic) ? 0.5f : 1.0f;
    const Eigen::Vector2f& normal = collision->getNormal();
    const Eigen::Vector2f vRef =
        referenceIsKinematic ? refBody->getVelocity() : Eigen::Vector2f::Zero();
    const Eigen::Vector2f vInc =
        incidentIsKinematic ? incBody->getVelocity() : Eigen::Vector2f::Zero();
    const float relNormalSpeed = (vRef - vInc).dot(normal);
    if (relNormalSpeed > 0.0f) {
        const Eigen::Vector2f delta = (share * relNormalSpeed) * normal;
        if (referenceIsKinematic) {
            refBody->setVelocity(vRef - delta);
        }
        if (incidentIsKinematic) {
            incBody->setVelocity(vInc + delta);
        }
    }

    const float perBodyCorrection =
        share * std::max(0.0f, maxPenetrationDepth - COLLISION_ALLOWED_PENETRATION);
    if (perBodyCorrection <= 0.0f) {
        return KinematicResolution::NoPositionChange;
    }
    // A nonzero correction can still round to the original position.
    const Eigen::Vector2f offset = perBodyCorrection * normal;
    bool moved = false;
    if (referenceIsKinematic) {
        auto* object = refBody->getGameObject();
        moved = object->applyLocalPosition(object->position - offset);
    }
    if (incidentIsKinematic) {
        auto* object = incBody->getGameObject();
        moved |= object->applyLocalPosition(object->position + offset);
    }
    return moved ? KinematicResolution::PositionChanged : KinematicResolution::NoPositionChange;
}
