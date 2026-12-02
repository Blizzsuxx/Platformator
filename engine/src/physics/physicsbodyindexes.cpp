#include "physics/physicsmanager.h"

#include "benchmark/workprobe.h"
#include "core/membership.h"

void PhysicsManager::queueBodyParticipationChange(Rigidbody *body)
{
    if (membership(pendingBodyChanges, body, &Rigidbody::participationQueueIndex, true))
    {
        PLATFORMATOR_WORK_ADD(bodyParticipationEnqueues, 1);
    }
}

void PhysicsManager::cancelBodyParticipationChange(Rigidbody *body)
{
    membership(pendingBodyChanges, body, &Rigidbody::participationQueueIndex, false);
}

void PhysicsManager::reconcileBodyParticipation(Rigidbody *body)
{
    // Derive memberships from current physical state after queued changes coalesce.
    const bool live =
        body->getIsRegisteredInPhysicsManager() && !body->isRetired() && body->getGameObject()->getActive();

    const bool awake = live && body->isAwakeDynamic();
    membership(awakeDynamicBodies, body, &Rigidbody::awakeDynamicIndex, awake);
    membership(movingKinematicBodies, body, &Rigidbody::movingKinematicIndex, live && body->isMovingKinematic());
    membership(sleepCandidates, body, &Rigidbody::sleepCandidateIndex,
               awake && (body->hasSupportContact() || !body->getGravity()));

    if (auto *collider = body->getGameObject()->getComponent<Collider>())
    {
        refreshSolverPairs(collider);
    }

    if ((!live || body->getBodyType() != DYNAMIC) && body->solverIslandId != ColliderPair::INVALID_ISLAND_ID)
    {
        detachBodyFromPersistentIsland(body);
    }
}

void PhysicsManager::reconcileChangedBodies()
{
    // No integration or callback occurs here; participation and affected solver neighbors catch up.
    for (auto *body : pendingBodyChanges)
    {
        body->participationQueueIndex = Rigidbody::INVALID_INDEX;
        reconcileBodyParticipation(body);
    }
    pendingBodyChanges.clear();
}
