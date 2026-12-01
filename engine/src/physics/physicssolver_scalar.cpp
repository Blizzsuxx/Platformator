#include "physics/physicsmanager.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "physics/physicssolvertypes.h"
#include "physics/solvercontactmath.h"

namespace
{
inline void applyLinearImpulsePair(platformator_detail::SolverBodyState &bodyA,
                                   platformator_detail::SolverBodyState &bodyB, float impX, float impY, float wA,
                                   float wB) noexcept
{
    if (bodyA.inverseMass != 0.0f || bodyA.inverseMomentOfInertia != 0.0f)
    {
        bodyA.vx -= bodyA.inverseMass * impX;
        bodyA.vy -= bodyA.inverseMass * impY;
        bodyA.w = wA;
    }
    if (bodyB.inverseMass != 0.0f || bodyB.inverseMomentOfInertia != 0.0f)
    {
        bodyB.vx += bodyB.inverseMass * impX;
        bodyB.vy += bodyB.inverseMass * impY;
        bodyB.w = wB;
    }
}
} // namespace

// ============================================================================
// Scalar Single-Island Soft-Step Solver
// ============================================================================

void PhysicsManager::solvePersistentIsland(const PersistentIsland &island, const SoftStepParams &params,
                                           IslandSolverScratch &solverScratch)
{
    auto &local = solverScratch.constraints;
    auto &buf = solverScratch.bodies;
    local.clear();
    if (local.capacity() < island.contacts.size())
    {
        local.reserve(island.contacts.size());
    }
    buf.reset(0, island.bodies.size(), false);

    const auto mapBody = [&](Rigidbody *rb) -> uint32_t {
        if (!rb->isAwakeDynamic())
        {
            return rb->isMovingKinematic() ? buf.findOrAddKinematic(rb, false) : STATIC_SOLVER_BODY_SLOT;
        }
        if (uint32_t *mapped = findIslandBodySlot(rb, island.id, buf.localIndices.size(), buf.localIndices.data()))
        {
            if (*mapped == UNMAPPED_SOLVER_BODY)
            {
                *mapped = buf.appendDynamic(rb, gravityVector, false);
            }
            return *mapped;
        }
        for (const WritableSolverBody &entry : buf.writable)
        {
            if (entry.body == rb)
            {
                return entry.localIndex;
            }
        }
        return buf.appendDynamic(rb, gravityVector, false);
    };

    bool anyRestitution = false;
    for (ColliderPair *pair : island.contacts)
    {
        SolverContactPair contact;
        if (!extractSolverContactPair(pair, contact))
        {
            continue;
        }
        const uint32_t idxA = mapBody(contact.refBody);
        const uint32_t idxB = mapBody(contact.incBody);
        local.emplace_back();
        SolverConstraint &c = local.back();
        prepareSolverConstraint(SolverPreStepJob{contact.collision, contact.refBody, contact.incBody, idxA, idxB},
                                buf.states.data(), buf.forces.data(), params, c);
        anyRestitution |= platformator_detail::constraintHasActiveRestitution(c, params.restitutionThreshold);
    }

    if (local.empty())
    {
        return;
    }

    auto &bodies = buf.states;
    const size_t bodyCount = bodies.size();
    const float h = params.h;

    platformator_detail::runSoftSteps(
        params, anyRestitution,
        [&] { integrateSolverVelocities(bodies.data(), buf.forces.data(), 1, bodyCount, h); },
        [&] {
            for (const SolverConstraint &constraint : local)
            {
                applyWarmStart(constraint, bodies[constraint.bodyIndexA], bodies[constraint.bodyIndexB]);
            }
        },
        [&](auto useBias) {
            for (SolverConstraint &constraint : local)
            {
                solveConstraintSoft<decltype(useBias)::value>(constraint, bodies[constraint.bodyIndexA],
                                                              bodies[constraint.bodyIndexB], params);
            }
        },
        [&] { integrateSolverPositions(bodies.data(), 1, bodyCount, h); },
        [&] {
            for (const SolverConstraint &constraint : local)
            {
                applyRestitutionSoft(constraint, bodies[constraint.bodyIndexA], bodies[constraint.bodyIndexB], params);
            }
        });

    for (const SolverConstraint &constraint : local)
    {
        storeConstraintImpulses(constraint);
    }
    commitWritableBodies(buf.writable, bodies);
}

// ============================================================================
// Constraint Pre-Step & Scalar Soft-Step Kernels
// ============================================================================

void PhysicsManager::prepareSolverConstraint(const SolverPreStepJob &job, const SolverBodyState *bodies,
                                             const SolverBodyForce *bodyForces, const SoftStepParams &params,
                                             SolverConstraint &outConstraint) noexcept
{
    Collision *collision = job.collision;
    const Rigidbody *rbA = job.rbA;
    const Rigidbody *rbB = job.rbB;

    const SolverBodyState &bA = bodies[job.bodyIndexA];
    const SolverBodyState &bB = bodies[job.bodyIndexB];
    const bool activeA = job.bodyIndexA != STATIC_SOLVER_BODY_SLOT;
    const bool activeB = job.bodyIndexB != STATIC_SOLVER_BODY_SLOT;
    const float invMassA = bA.inverseMass;
    const float invMassB = bB.inverseMass;
    const float invInertiaA = bA.inverseMomentOfInertia;
    const float invInertiaB = bB.inverseMomentOfInertia;

    const Eigen::Vector2f positionA = activeA ? rbA->getGameObject()->worldPosition : Eigen::Vector2f::Zero();
    const Eigen::Vector2f positionB = activeB ? rbB->getGameObject()->worldPosition : Eigen::Vector2f::Zero();

    const Eigen::Vector2f &normal = collision->getNormal();
    const float nX = normal.x();
    const float nY = normal.y();
    const float inverseMassSum = invMassA + invMassB;
    ClipPointsWithData &contactPoints = collision->getContactPoints();
    const uint8_t pointCount = static_cast<uint8_t>(std::min<size_t>(contactPoints.count, 2));

    const auto material = platformator_detail::mixContactMaterial(
        rbA->getFriction(), rbB->getFriction(), rbA->getRestitution(), rbB->getRestitution());

    outConstraint.contactPoints = &contactPoints;
    outConstraint.bodyIndexA = job.bodyIndexA;
    outConstraint.bodyIndexB = job.bodyIndexB;
    outConstraint.normal = normal;
    outConstraint.solverFriction = material.friction;
    outConstraint.solverRestitution = material.restitution;
    outConstraint.pointCount = pointCount;

    platformator_detail::PredictedContactVelocity predicted{0.0f, 0.0f, 0.0f};
    if (material.restitution > 0.0f)
    {
        predicted = platformator_detail::predictContactVelocity(bA, bodyForces[job.bodyIndexA], bB,
                                                                bodyForces[job.bodyIndexB], nX, nY, params.h);
    }

    for (uint8_t i = 0; i < pointCount; ++i)
    {
        const ClipPointWithData &cp = contactPoints.points[i];
        const float px = cp.point.point.x();
        const float py = cp.point.point.y();
        const float rAx = activeA ? (px - positionA.x()) : 0.0f;
        const float rAy = activeA ? (py - positionA.y()) : 0.0f;
        const float rBx = activeB ? (px - positionB.x()) : 0.0f;
        const float rBy = activeB ? (py - positionB.y()) : 0.0f;

        const auto [rnA, rtA] = platformator_detail::projectContactOffset(rAx, rAy, nX, nY);
        const auto [rnB, rtB] = platformator_detail::projectContactOffset(rBx, rBy, nX, nY);
        outConstraint.rnA[i] = rnA;
        outConstraint.rnB[i] = rnB;
        outConstraint.rtA[i] = rtA;
        outConstraint.rtB[i] = rtB;

        const float kNormal = inverseMassSum + invInertiaA * rnA * rnA + invInertiaB * rnB * rnB;
        outConstraint.massNormal[i] = kNormal > 0.0f ? 1.0f / kNormal : 0.0f;

        const float kTangent = inverseMassSum + invInertiaA * rtA * rtA + invInertiaB * rtB * rtB;
        outConstraint.massTangent[i] = kTangent > 0.0f ? 1.0f / kTangent : 0.0f;

        outConstraint.baseSeparation[i] = cp.separation;
        outConstraint.relativeVelocity[i] =
            material.restitution > 0.0f
                ? platformator_detail::contactPointNormalVelocity(predicted.dvN, predicted.wA, predicted.wB, rnA, rnB)
                : 0.0f;
        outConstraint.accumulatedNormalImpulse[i] = cp.accumulatedNormalImpulse;
        outConstraint.accumulatedTangentImpulse[i] = cp.accumulatedTangentImpulse;
    }
}

void PhysicsManager::applyWarmStart(const SolverConstraint &constraint, SolverBodyState &bodyA,
                                    SolverBodyState &bodyB) noexcept
{
    float sumN = 0.0f;
    float sumT = 0.0f;
    float angA = 0.0f;
    float angB = 0.0f;
    for (uint8_t i = 0; i < constraint.pointCount; ++i)
    {
        const float aN = constraint.accumulatedNormalImpulse[i];
        const float aT = constraint.accumulatedTangentImpulse[i];
        sumN += aN;
        sumT += aT;
        angA += aN * constraint.rnA[i] + aT * constraint.rtA[i];
        angB += aN * constraint.rnB[i] + aT * constraint.rtB[i];
    }

    const float nX = constraint.normal.x();
    const float nY = constraint.normal.y();
    const float impX = sumN * nX - sumT * nY;
    const float impY = sumN * nY + sumT * nX;
    applyLinearImpulsePair(bodyA, bodyB, impX, impY, bodyA.w - bodyA.inverseMomentOfInertia * angA,
                           bodyB.w + bodyB.inverseMomentOfInertia * angB);
}

template <bool UseBias>
void PhysicsManager::solveConstraintSoft(SolverConstraint &constraint, SolverBodyState &bodyA, SolverBodyState &bodyB,
                                         const SoftStepParams &params) noexcept
{
    const float invMassA = bodyA.inverseMass;
    const float invInertiaA = bodyA.inverseMomentOfInertia;
    const float invMassB = bodyB.inverseMass;
    const float invInertiaB = bodyB.inverseMomentOfInertia;
    const float invMassSum = invMassA + invMassB;

    const float nX = constraint.normal.x();
    const float nY = constraint.normal.y();
    const float dvX = bodyB.vx - bodyA.vx;
    const float dvY = bodyB.vy - bodyA.vy;
    float dvN = dvX * nX + dvY * nY;
    float dvT = dvY * nX - dvX * nY;
    float wA = bodyA.w;
    float wB = bodyB.w;
    float dpN = 0.0f;
    if constexpr (UseBias)
    {
        dpN = (bodyB.dpX - bodyA.dpX) * nX + (bodyB.dpY - bodyA.dpY) * nY;
    }

    float totalN = 0.0f;
    float totalT = 0.0f;
    for (uint8_t i = 0; i < constraint.pointCount; ++i)
    {
        const float rnA = constraint.rnA[i];
        const float rnB = constraint.rnB[i];
        const float vn = dvN + wB * rnB - wA * rnA;

        float normalImpulse = 0.0f;
        if constexpr (UseBias)
        {
            const float sep = constraint.baseSeparation[i] + dpN + bodyB.dAngle * rnB - bodyA.dAngle * rnA;
            float bias = 0.0f;
            if (sep > 0.0f)
            {
                bias = sep * params.invH;
            }
            else
            {
                const float penDepth = std::min(0.0f, sep + params.slop);
                bias = std::max(params.biasRate * penDepth, params.negMaxPushSpeed);
            }
            const float rhs =
                params.massScale * (vn + bias) + params.impulseScale * constraint.accumulatedNormalImpulse[i];
            normalImpulse = -constraint.massNormal[i] * rhs;
        }
        else
        {
            (void)params;
            normalImpulse = -constraint.massNormal[i] * vn;
        }

        const float oldNormal = constraint.accumulatedNormalImpulse[i];
        const float newNormal = std::max(oldNormal + normalImpulse, 0.0f);
        constraint.accumulatedNormalImpulse[i] = newNormal;
        const float appliedNormal = newNormal - oldNormal;
        totalN += appliedNormal;
        dvN += invMassSum * appliedNormal;
        wA -= invInertiaA * rnA * appliedNormal;
        wB += invInertiaB * rnB * appliedNormal;

        const float rtA = constraint.rtA[i];
        const float rtB = constraint.rtB[i];
        const float vt = dvT + wB * rtB - wA * rtA;
        const float rawTangent = -constraint.massTangent[i] * vt;

        const float oldTangent = constraint.accumulatedTangentImpulse[i];
        const float maxTangent = constraint.solverFriction * newNormal;
        const float newTangent = std::clamp(oldTangent + rawTangent, -maxTangent, maxTangent);
        constraint.accumulatedTangentImpulse[i] = newTangent;
        const float appliedTangent = newTangent - oldTangent;
        totalT += appliedTangent;
        dvT += invMassSum * appliedTangent;
        wA -= invInertiaA * rtA * appliedTangent;
        wB += invInertiaB * rtB * appliedTangent;
    }

    const float impX = totalN * nX - totalT * nY;
    const float impY = totalN * nY + totalT * nX;
    applyLinearImpulsePair(bodyA, bodyB, impX, impY, wA, wB);
}

template void PhysicsManager::solveConstraintSoft<true>(SolverConstraint &, SolverBodyState &, SolverBodyState &,
                                                        const SoftStepParams &) noexcept;
template void PhysicsManager::solveConstraintSoft<false>(SolverConstraint &, SolverBodyState &, SolverBodyState &,
                                                         const SoftStepParams &) noexcept;

void PhysicsManager::applyRestitutionSoft(const SolverConstraint &constraint, SolverBodyState &bodyA,
                                          SolverBodyState &bodyB, const SoftStepParams &params) noexcept
{
    const float restitution = constraint.solverRestitution;
    if (restitution <= 0.0f)
    {
        return;
    }

    const float invMassA = bodyA.inverseMass;
    const float invInertiaA = bodyA.inverseMomentOfInertia;
    const float invMassB = bodyB.inverseMass;
    const float invInertiaB = bodyB.inverseMomentOfInertia;
    const float invMassSum = invMassA + invMassB;

    const float nX = constraint.normal.x();
    const float nY = constraint.normal.y();
    float dvN = (bodyB.vx - bodyA.vx) * nX + (bodyB.vy - bodyA.vy) * nY;
    float wA = bodyA.w;
    float wB = bodyB.w;
    float totalN = 0.0f;
    bool changed = false;

    for (uint8_t i = 0; i < constraint.pointCount; ++i)
    {
        const float relVel = constraint.relativeVelocity[i];
        if (relVel >= -params.restitutionThreshold)
        {
            continue;
        }
        const float rnA = constraint.rnA[i];
        const float rnB = constraint.rnB[i];
        const float vn = dvN + wB * rnB - wA * rnA;
        const float applied = std::max(constraint.massNormal[i] * (-restitution * relVel - vn), 0.0f);
        if (applied <= 0.0f)
        {
            continue;
        }
        totalN += applied;
        dvN += invMassSum * applied;
        wA -= invInertiaA * rnA * applied;
        wB += invInertiaB * rnB * applied;
        changed = true;
    }

    if (!changed)
    {
        return;
    }
    const float impX = totalN * nX;
    const float impY = totalN * nY;
    applyLinearImpulsePair(bodyA, bodyB, impX, impY, wA, wB);
}

void PhysicsManager::storeConstraintImpulses(const SolverConstraint &constraint) noexcept
{
    ClipPointsWithData &contactPoints = *constraint.contactPoints;
    for (uint8_t i = 0; i < constraint.pointCount; ++i)
    {
        contactPoints.points[i].accumulatedNormalImpulse = constraint.accumulatedNormalImpulse[i];
        contactPoints.points[i].accumulatedTangentImpulse = constraint.accumulatedTangentImpulse[i];
    }
}
