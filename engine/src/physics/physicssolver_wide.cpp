#include "physics/physicsmanager.h"

#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"
#include "physics/solvercontactmath.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

// ============================================================================
// 8-Wide AVX2 Independent Island-Group Soft-Step Solver
// ============================================================================

bool PhysicsManager::packWideContactLane(platformator_solver_simd::WideConstraint8 &wide,
                                         platformator_solver_simd::WideConstraint8Cold &cold, size_t lane,
                                         Collision *collision, const Rigidbody *rbA, const Rigidbody *rbB,
                                         uint32_t idxA, uint32_t idxB, const SolverBodyState *bodies,
                                         const SolverBodyForce *bodyForces, const BodyPrepCache *bodyPrep,
                                         const SoftStepParams &params) noexcept
{
    ClipPointsWithData &contactPoints = collision->getContactPoints();
    const uint8_t pointCount = static_cast<uint8_t>(std::min<size_t>(contactPoints.count, 2));
    if (pointCount == 0)
    {
        platformator_solver_simd::clearWideLane(wide, cold, lane);
        return false;
    }

    const uint8_t laneBit = static_cast<uint8_t>(1u << lane);
    const SolverBodyState &bA = bodies[idxA];
    const SolverBodyState &bB = bodies[idxB];
    const float posAx = idxA != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxA].posX : 0.0f;
    const float posAy = idxA != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxA].posY : 0.0f;
    const float posBx = idxB != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxB].posX : 0.0f;
    const float posBy = idxB != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxB].posY : 0.0f;
    const float frictionA = idxA != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxA].friction : rbA->getFriction();
    const float frictionB = idxB != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxB].friction : rbB->getFriction();
    const float restitutionA = idxA != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxA].restitution : rbA->getRestitution();
    const float restitutionB = idxB != STATIC_SOLVER_BODY_SLOT ? bodyPrep[idxB].restitution : rbB->getRestitution();
    const auto material = platformator_detail::mixContactMaterial(frictionA, frictionB, restitutionA, restitutionB);

    const Eigen::Vector2f &normal = collision->getNormal();
    const float nX = normal.x();
    const float nY = normal.y();

    wide.bodyIndexA[lane] = idxA;
    wide.bodyIndexB[lane] = idxB;
    wide.normalX[lane] = nX;
    wide.normalY[lane] = nY;
    wide.friction[lane] = material.friction;
    wide.invIA[lane] = bA.inverseMomentOfInertia;
    wide.invIB[lane] = bB.inverseMomentOfInertia;
    if (idxA != STATIC_SOLVER_BODY_SLOT)
    {
        wide.readMaskA |= laneBit;
    }
    if (idxB != STATIC_SOLVER_BODY_SLOT)
    {
        wide.readMaskB |= laneBit;
    }
    if (bA.inverseMass != 0.0f || bA.inverseMomentOfInertia != 0.0f)
    {
        wide.writeMaskA |= laneBit;
    }
    if (bB.inverseMass != 0.0f || bB.inverseMomentOfInertia != 0.0f)
    {
        wide.writeMaskB |= laneBit;
    }

    cold.contactPoints[lane] = &contactPoints;
    cold.pointCount[lane] = pointCount;
    cold.restitution[lane] = material.restitution;

    const auto packPoint = [&](size_t pointIndex, const ClipPointWithData &cp) noexcept {
        const float px = cp.point.point.x();
        const float py = cp.point.point.y();
        const float rAx = idxA != STATIC_SOLVER_BODY_SLOT ? (px - posAx) : 0.0f;
        const float rAy = idxA != STATIC_SOLVER_BODY_SLOT ? (py - posAy) : 0.0f;
        const float rBx = idxB != STATIC_SOLVER_BODY_SLOT ? (px - posBx) : 0.0f;
        const float rBy = idxB != STATIC_SOLVER_BODY_SLOT ? (py - posBy) : 0.0f;
        const auto armA = platformator_detail::projectContactOffset(rAx, rAy, nX, nY);
        const auto armB = platformator_detail::projectContactOffset(rBx, rBy, nX, nY);
        auto &pt = wide.points[pointIndex];
        pt.rnA[lane] = armA.normal;
        pt.rnB[lane] = armB.normal;
        pt.rtA[lane] = armA.tangent;
        pt.rtB[lane] = armB.tangent;
        pt.baseSep[lane] = cp.separation;
        pt.accumNormal[lane] = cp.accumulatedNormalImpulse;
        pt.accumTangent[lane] = cp.accumulatedTangentImpulse;
    };

    packPoint(0, contactPoints.points[0]);
    if (pointCount == 2)
    {
        packPoint(1, contactPoints.points[1]);
        wide.twoPointMask |= laneBit;
    }
    else
    {
        wide.points[1].clearLane(lane);
    }

    if (material.restitution > 0.0f)
    {
        const auto predicted =
            platformator_detail::predictContactVelocity(bA, bodyForces[idxA], bB, bodyForces[idxB], nX, nY, params.h);
        const float rv0 = platformator_detail::contactPointNormalVelocity(
            predicted.dvN, predicted.wA, predicted.wB, wide.points[0].rnA[lane], wide.points[0].rnB[lane]);
        cold.relVel[0][lane] = rv0;
        const float rv1 = pointCount == 2 ? platformator_detail::contactPointNormalVelocity(
                                                predicted.dvN, predicted.wA, predicted.wB, wide.points[1].rnA[lane],
                                                wide.points[1].rnB[lane])
                                          : 0.0f;
        cold.relVel[1][lane] = rv1;
        if (rv0 < -params.restitutionThreshold || (pointCount == 2 && rv1 < -params.restitutionThreshold))
        {
            wide.restitutionMask |= laneBit;
            return true;
        }
    }
    else
    {
        cold.relVel[0][lane] = 0.0f;
        cold.relVel[1][lane] = 0.0f;
    }
    return false;
}

bool PhysicsManager::solvePersistentIslandGroup8(const int32_t *islandIds, size_t groupSize,
                                                 const SoftStepParams &params, IslandSolverScratch &solverScratch)
{
#if PLATFORMATOR_HAS_RUNTIME_AVX2
    using namespace platformator_solver_simd;
    const auto &persistentIslands = scratch->persistentIslands;
    auto &buf = solverScratch.bodies;
    auto &wideSteps = solverScratch.wideSteps;
    auto &wideCold = solverScratch.wideCold;

    size_t maxPossibleSteps = 0;
    size_t laneBodyOffset[8] = {};
    size_t totalLaneBodies = 0;
    for (size_t lane = 0; lane < groupSize; ++lane)
    {
        const PersistentIsland &island = persistentIslands[static_cast<size_t>(islandIds[lane])];
        maxPossibleSteps = std::max(maxPossibleSteps, island.contacts.size());
        laneBodyOffset[lane] = totalLaneBodies;
        totalLaneBodies += island.bodies.size();
    }
    if (maxPossibleSteps == 0)
    {
        return true;
    }

    buf.reset(totalLaneBodies, totalLaneBodies, true);

    // Pre-populate dynamic body slots once per island to eliminate per-contact GameObject pointer chasing.
    for (size_t lane = 0; lane < groupSize; ++lane)
    {
        const PersistentIsland &island = persistentIslands[static_cast<size_t>(islandIds[lane])];
        const size_t bodyBase = laneBodyOffset[lane];
        for (size_t bi = 0; bi < island.bodies.size(); ++bi)
        {
            Rigidbody *rb = island.bodies[bi];
            if (!rb->isAwakeDynamic())
            {
                continue;
            }
            buf.localIndices[bodyBase + bi] = buf.appendDynamic(rb, gravityVector, true);
        }
    }

    bool allIndexed = true;
    const auto mapBody = [&](const PersistentIsland &island, size_t bodyBase, Rigidbody *rb) -> uint32_t {
        if (!rb->isAwakeDynamic())
        {
            return rb->isMovingKinematic() ? buf.findOrAddKinematic(rb, true) : STATIC_SOLVER_BODY_SLOT;
        }
        const uint32_t mapped =
            lookupIslandBodySlot(rb, island.id, island.bodies.size(), buf.localIndices.data() + bodyBase);
        if (mapped == UNMAPPED_SOLVER_BODY)
        {
            allIndexed = false;
            return STATIC_SOLVER_BODY_SLOT;
        }
        return mapped;
    };

    wideSteps.resize(maxPossibleSteps);
    wideCold.resize(maxPossibleSteps);

    const PersistentIsland *laneIslands[8] = {};
    ColliderPair *const *laneContacts[8] = {};
    size_t laneContactSizes[8] = {};
    size_t laneCursors[8] = {};
    for (size_t lane = 0; lane < groupSize; ++lane)
    {
        const PersistentIsland &island = persistentIslands[static_cast<size_t>(islandIds[lane])];
        laneIslands[lane] = &island;
        laneContacts[lane] = island.contacts.data();
        laneContactSizes[lane] = island.contacts.size();
    }

    size_t stepCount = 0;
    bool anyRestitution = false;
    const float h = params.h;

    // Step-major packing keeps WideConstraint8 (832 B) hot in L1D across all 8 lanes and fuses AVX2 mass finalization.
    while (true)
    {
        WideConstraint8 &wide = wideSteps[stepCount];
        WideConstraint8Cold &cold = wideCold[stepCount];
        wide.resetMasks();
        bool anyLaneActive = false;

        for (size_t lane = 0; lane < 8; ++lane)
        {
            if (lane >= groupSize)
            {
                clearWideLane(wide, cold, lane);
                continue;
            }
            const PersistentIsland &island = *laneIslands[lane];
            ColliderPair *const *contacts = laneContacts[lane];
            const size_t totalContacts = laneContactSizes[lane];
            size_t &cursor = laneCursors[lane];

            SolverContactPair contact;
            bool found = false;

            while (cursor < totalContacts)
            {
                if (cursor + 4 < totalContacts)
                {
                    platformator_detail::prefetchColliderPair(contacts[cursor + 4]);
                }
                ColliderPair *pair = contacts[cursor++];
                if (extractSolverContactPair(pair, contact) && contact.collision->getContactPoints().count > 0)
                {
                    found = true;
                    break;
                }
            }

            if (!found)
            {
                clearWideLane(wide, cold, lane);
                continue;
            }

            anyLaneActive = true;
            const size_t bodyBase = laneBodyOffset[lane];
            const uint32_t idxA = mapBody(island, bodyBase, contact.refBody);
            const uint32_t idxB = mapBody(island, bodyBase, contact.incBody);
            if (!allIndexed)
            {
                return false;
            }

            anyRestitution |= packWideContactLane(wide, cold, lane, contact.collision, contact.refBody, contact.incBody,
                                                  idxA, idxB, buf.states.data(), buf.forces.data(), buf.prep.data(),
                                                  params);
        }

        if (!anyLaneActive)
        {
            break;
        }
        finalizeWideEffectiveMasses8AVX2(wide, buf.states.data());
        ++stepCount;
        if (stepCount == maxPossibleSteps)
        {
            break;
        }
    }

    if (stepCount == 0)
    {
        return true;
    }

    wideSteps.resize(stepCount);
    wideCold.resize(stepCount);
    SolverBodyState *bodyData = buf.states.data();
    const size_t bodyCount = buf.states.size();

    platformator_detail::runSoftSteps(
        params, anyRestitution,
        [&] { integrateSolverVelocities(bodyData, buf.forces.data(), 1, bodyCount, h); },
        [&] { applyWarmStartWide8RangeAVX2(wideSteps.data(), 0, stepCount, bodyData); },
        [&](auto useBias) {
            solveWide8SoftRangeAVX2<decltype(useBias)::value>(wideSteps.data(), 0, stepCount, bodyData, params);
        },
        [&] { integrateSolverPositions(bodyData, 1, bodyCount, h); },
        [&] { applyRestitutionWide8RangeAVX2(wideSteps.data(), wideCold.data(), 0, stepCount, bodyData, params); });

    for (size_t step = 0; step < stepCount; ++step)
    {
        storeWideImpulses(wideSteps[step], wideCold[step]);
    }

    commitWritableBodies(buf.writable, buf.states);
    return true;
#else
    (void)islandIds;
    (void)groupSize;
    (void)params;
    (void)solverScratch;
    return false;
#endif
}
