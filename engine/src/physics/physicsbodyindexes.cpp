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

void PhysicsManager::setActiveList(Rigidbody* body, Rigidbody::ActiveList list) {
    if (auto* previous = activeListFor(body->activeBodyList)) {
        indexedRemove(*previous, body, &Rigidbody::activeBodyIndex);
    }
    body->activeBodyList = list;
    if (auto* next = activeListFor(list)) {
        indexedAdd(*next, body, &Rigidbody::activeBodyIndex);
    }
}

void PhysicsManager::reconcileBodyParticipation(Rigidbody* body) {
    assert(body->getIsRegisteredInPhysicsManager());
    const bool dynamic = body->getBodyType() == DYNAMIC;
    auto desiredList = Rigidbody::ActiveList::NONE;
    if (dynamic && !body->getIsSleeping()) {
        desiredList = Rigidbody::ActiveList::AWAKE_DYNAMIC;
    } else if (body->isMovingKinematic()) {
        desiredList = Rigidbody::ActiveList::MOVING_KINEMATIC;
    }

    if (body->activeBodyList != desiredList) {
        setActiveList(body, desiredList);
        if (auto* collider = body->getGameObject()->getComponent<Collider>()) {
            refreshSolverPairs(collider);
        }
    }

    if (!dynamic && body->islandId != ColliderPair::INVALID_ISLAND_ID) {
        detachBodyFromIsland(body);
    }
}

void PhysicsManager::reconcileBodyParticipationChanges() {
    if (pendingBodyChanges.empty()) {
        return;
    }
    // No integration or callback occurs here; participation and affected solver neighbors catch up.
    try {
        for (auto* body : pendingBodyChanges) {
            body->participationQueueIndex = Rigidbody::INVALID_INDEX;
            reconcileBodyParticipation(body);
        }
        pendingBodyChanges.clear();
    } catch (...) {
        physicsTransactionFailed = true;
        throw;
    }
}
