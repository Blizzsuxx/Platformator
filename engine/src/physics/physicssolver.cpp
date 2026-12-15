#include <algorithm>
#include <cassert>
#include <cstdint>
#include <numbers>

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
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

uint32_t PhysicsManager::mapSolverBody(Rigidbody* body, bool withPrep) {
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
        slot = dynamic ? buf.appendDynamic(body, gravityVector, withPrep)
                       : buf.appendKinematic(body, withPrep);
    }
    return slot;
}

void PhysicsManager::commitWritableBodies(const std::vector<WritableSolverBody>& writable,
                                          const std::vector<SolverBodyState>& states) noexcept {
    auto& solverBodyDeltas = scratch->solverBodyDeltas;
    for (const WritableSolverBody& entry : writable) {
        const SolverBodyState& state = states[entry.localIndex];
        entry.body->velocity = Eigen::Vector2f(state.vx, state.vy);
        entry.body->angularVelocity = state.w;
        assert(entry.body->isInAwakeDynamicList());
        solverBodyDeltas[entry.body->activeBodyIndex] =
            SolverBodyDelta{state.dpX, state.dpY, state.dAngle, solverStep};
    }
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
    PLATFORMATOR_BENCH_SCOPE(ResolveCollisions);
    splitDirtyIslands();
    wakePersistentIslandEndpoints();
    reconcileChangedBodies();

    PLATFORMATOR_WORK_ADD(forceBodies, awakeDynamicBodies.size());
    auto& solverBodyDeltas = scratch->solverBodyDeltas;
    // Only deltas written during this solve may be committed by the movement pass.
    // Contact loss and reused registration slots both fall back to fresh integration.
    if (++solverStep == 0) {
        for (auto& delta : solverBodyDeltas) {
            delta.step = 0;
        }
        ++solverStep;
    }
    if (scratch->graph.contactCount != 0) {
        if (solverBodyDeltas.size() < awakeDynamicBodies.size()) {
            PLATFORMATOR_WORK_ADD(solverDeltaSlotsInitialized,
                                  awakeDynamicBodies.size() - solverBodyDeltas.size());
            solverBodyDeltas.resize(awakeDynamicBodies.size());
        }
        solveConstraintIterations(makeSoftStepParams(timeDelta));
    }
}

// ============================================================================
// Kinematic Collision Resolution
// ============================================================================

bool PhysicsManager::resolveKinematicPairs() {
    if (kinematicSolverPairs.empty()) {
        return false;
    }
    PLATFORMATOR_BENCH_SCOPE(ResolveCollisions);
    for (ColliderPair* pair : kinematicSolverPairs) {
        SolverContactPair contact;
        if (extractSolverContactPair(pair, contact)) {
            resolveKinematicCollision(contact.collision, contact.refBody, contact.incBody);
        }
    }
    // Pre-solve synchronization drained this queue. applyLocalPosition queues only real moves.
    return !platformator_detail::RuntimeAccess::gameManager().dirtyTransforms.empty();
}

void PhysicsManager::resolveKinematicCollision(const Collision* collision, Rigidbody* refBody,
                                               Rigidbody* incBody) {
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
    if (perBodyCorrection > 0.0f) {
        const Eigen::Vector2f offset = perBodyCorrection * normal;
        if (referenceIsKinematic) {
            refBody->getGameObject()->applyLocalPosition(refBody->getGameObject()->position -
                                                         offset);
        }
        if (incidentIsKinematic) {
            incBody->getGameObject()->applyLocalPosition(incBody->getGameObject()->position +
                                                         offset);
        }
    }
}
