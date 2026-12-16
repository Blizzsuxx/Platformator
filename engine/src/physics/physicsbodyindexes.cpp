#include "benchmark/workprobe.h"
#include "core/membership.h"
#include "physics/physicsmanager.h"

void PhysicsManager::queueBodyParticipationChange(Rigidbody* body) {
    if (indexedAdd(pendingBodyChanges, body, &Rigidbody::participationQueueIndex)) {
        PLATFORMATOR_WORK_ADD(bodyParticipationEnqueues, 1);
    }
}

std::vector<Rigidbody*>* PhysicsManager::activeListFor(Rigidbody::ActiveList list) noexcept {
    if (list == Rigidbody::ActiveList::AWAKE_DYNAMIC) {
        return &awakeDynamicBodies;
    }
    if (list == Rigidbody::ActiveList::MOVING_KINEMATIC) {
        return &movingKinematicBodies;
    }
    return nullptr;
}

void PhysicsManager::reconcileBodyParticipation(Rigidbody* body) {
    // Derive memberships from current physical state after queued changes coalesce.
    const bool live = body->getIsRegisteredInPhysicsManager();

    const bool dynamic = live && body->getBodyType() == DYNAMIC;
    const bool awake = dynamic && !body->getIsSleeping();
    const bool movingKinematic = live && body->isMovingKinematic();
    const Rigidbody::ActiveList desiredList =
        awake ? Rigidbody::ActiveList::AWAKE_DYNAMIC
              : (movingKinematic ? Rigidbody::ActiveList::MOVING_KINEMATIC
                                 : Rigidbody::ActiveList::NONE);
    const bool activeListChanged = body->activeBodyList != desiredList;
    if (activeListChanged) {
        if (auto* oldList = activeListFor(body->activeBodyList)) {
            indexedRemove(*oldList, body, &Rigidbody::activeBodyIndex);
        }
        body->activeBodyList = desiredList;
        if (auto* newList = activeListFor(desiredList)) {
            indexedAdd(*newList, body, &Rigidbody::activeBodyIndex);
        }
    }
    if (activeListChanged || !dynamic) {
        if (auto* collider = body->getGameObject()->getComponent<Collider>()) {
            refreshSolverPairs(collider);
        }
    }

    if (!dynamic && body->islandId != ColliderPair::INVALID_ISLAND_ID) {
        detachBodyFromIsland(body);
    }
}

void PhysicsManager::reconcileChangedBodies() {
    // No integration or callback occurs here; participation and affected solver neighbors catch up.
    for (auto* body : pendingBodyChanges) {
        body->participationQueueIndex = Rigidbody::INVALID_INDEX;
        reconcileBodyParticipation(body);
    }
    pendingBodyChanges.clear();
}
