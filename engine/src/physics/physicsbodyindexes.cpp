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
    const bool live = body->getIsRegisteredInPhysicsManager();

    const bool awake = live && body->isAwakeDynamic();
    const bool movingKinematic = live && body->isMovingKinematic();
    const Rigidbody::ActiveList desiredList =
        awake ? Rigidbody::ActiveList::AWAKE_DYNAMIC
              : (movingKinematic ? Rigidbody::ActiveList::MOVING_KINEMATIC : Rigidbody::ActiveList::NONE);
    const bool activeListChanged = body->activeBodyList != desiredList;
    if (activeListChanged)
    {
        if (body->activeBodyList == Rigidbody::ActiveList::AWAKE_DYNAMIC)
        {
            membership(awakeDynamicBodies, body, &Rigidbody::activeBodyIndex, false);
        }
        else if (body->activeBodyList == Rigidbody::ActiveList::MOVING_KINEMATIC)
        {
            membership(movingKinematicBodies, body, &Rigidbody::activeBodyIndex, false);
        }
        body->activeBodyList = desiredList;
        if (desiredList == Rigidbody::ActiveList::AWAKE_DYNAMIC)
        {
            membership(awakeDynamicBodies, body, &Rigidbody::activeBodyIndex, true);
        }
        else if (desiredList == Rigidbody::ActiveList::MOVING_KINEMATIC)
        {
            membership(movingKinematicBodies, body, &Rigidbody::activeBodyIndex, true);
        }
    }
    membership(sleepCandidates, body, &Rigidbody::sleepCandidateIndex,
               awake && (body->hasSupportContact() || !body->getGravity()));

    if (activeListChanged || !live || body->getBodyType() != DYNAMIC)
    {
        if (auto *collider = body->getGameObject()->getComponent<Collider>())
        {
            refreshSolverPairs(collider);
        }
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
