#include <cassert>

#include "benchmark/workprobe.h"
#include "physics/physicsmanager.h"

PhysicsManager::ContactResponse PhysicsManager::classifyContact(const ColliderPair* pair) {
    const auto* collision = pair->getCollision();
    if (collision == nullptr || !pair->getObjectA()->getIsRegisteredInPhysicsManager() ||
        !pair->getObjectB()->getIsRegisteredInPhysicsManager()) {
        return {};
    }
    return {true, collision->getResolutionType()};
}

void PhysicsManager::reconcilePairSupport(ColliderPair* pair) {
    auto* a = pair->getObjectA()->getAttachedRigidbody();
    auto* b = pair->getObjectB()->getAttachedRigidbody();
    const bool bothActive = isActiveSolverBody(a) && isActiveSolverBody(b);
    const uint8_t supportMask = bothActive ? pairSupportMask(pair, pair->getCollision()) : 0u;
    reconcileEndpointSupport(pair, ColliderPair::ENDPOINT_BIT_A, a,
                             (supportMask & ColliderPair::ENDPOINT_BIT_A) != 0);
    reconcileEndpointSupport(pair, ColliderPair::ENDPOINT_BIT_B, b,
                             (supportMask & ColliderPair::ENDPOINT_BIT_B) != 0);
}

void PhysicsManager::reconcileEndpointSupport(ColliderPair* pair, uint8_t bit,
                                              Rigidbody* currentBody, bool desired) {
    const bool hadSupport = (pair->contributedSupportMask & bit) != 0;
    if (hadSupport == desired) {
        return;
    }
    if (desired) {
        assert(currentBody != nullptr);
        pair->contributedSupportMask |= bit;
        ++currentBody->supportContactCount;
    } else {
        pair->contributedSupportMask &= static_cast<uint8_t>(~bit);
        if (currentBody != nullptr && currentBody->getIsRegisteredInPhysicsManager()) {
            assert(currentBody->supportContactCount > 0);
            --currentBody->supportContactCount;
        }
    }
}

void PhysicsManager::detachColliderSupport(Collider* collider, Rigidbody* departingBody) {
    for (ColliderPair* pair : grid.adjacentPairs(collider)) {
        reconcileEndpointSupport(pair, pair->endpointBit(collider), departingBody, false);
    }
}

void PhysicsManager::refreshContactParticipation(ColliderPair* pair, ContactResponse response) {
    const bool live = response.live;
    if (pair->isActiveContact != live) {
        pair->isActiveContact = live;
        if (live) {
            ++activeContactCount;
        } else {
            assert(activeContactCount > 0);
            --activeContactCount;
        }
    }

    // Sleeping solid contacts may have no solver membership. Remember their response until
    // pair removal, narrow-phase separation, or a collider response change ends the contact.
    const bool hasDynamicResponse = response.type == Collision::DYNAMIC;
    if (pair->hasDynamicResponse && !hasDynamicResponse) {
        for (const Collider* collider : {pair->getObjectA(), pair->getObjectB()}) {
            auto* body = collider->getAttachedRigidbody();
            if (isActiveSolverBody(body) && body->getBodyType() == DYNAMIC) {
                // A body about to sleep can still be below the speed threshold as it falls.
                body->wakeUp()->setSleepTimer(0.0);
            }
        }
    }
    pair->hasDynamicResponse = hasDynamicResponse;

    refreshSolverParticipation(pair, response.type);
}

void PhysicsManager::refreshSolverParticipation(ColliderPair* pair,
                                                Collision::CollisionType response) {
    // Read current attachments in pair order. Cached island endpoints may be changing.
    auto* rbA = pair->getObjectA()->getAttachedRigidbody();
    auto* rbB = pair->getObjectB()->getAttachedRigidbody();
    const bool solve =
        response == Collision::KINEMATIC ||
        (response == Collision::DYNAMIC && (rbA->isAwakeDynamic() || rbB->isAwakeDynamic() ||
                                            rbA->isMovingKinematic() || rbB->isMovingKinematic()));
    updatePersistentIslandContact(pair, solve, response, rbA, rbB);
}

void PhysicsManager::refreshSolverPairs(Collider* collider) {
    for (ColliderPair* pair : grid.adjacentPairs(collider)) {
        PLATFORMATOR_WORK_ADD(solverRefreshPairs, 1);
        refreshSolverParticipation(pair, classifyContact(pair).type);
    }
}

void PhysicsManager::refreshResponse(Collider* collider) {
    for (ColliderPair* pair : grid.adjacentPairs(collider)) {
        if (auto* collision = pair->getCollision()) {
            collision->updateSupportState(gravityVectorNormalized);
        }
        const auto response = classifyContact(pair);
        if (response.type == Collision::DYNAMIC) {
            // Either endpoint can own the trigger that just became solid.
            for (const Collider* endpoint : {pair->getObjectA(), pair->getObjectB()}) {
                auto* body = endpoint->getAttachedRigidbody();
                if (body->getIsSleeping()) {
                    body->wakeUp();
                }
            }
        }
        reconcilePairSupport(pair);
        refreshContactParticipation(pair, response);
    }
}

void PhysicsManager::queueColliderResponse(Collider* collider) {
    if (!collider->isResponseQueued()) {
        pendingColliderResponses.push_back(collider);
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, true);
    }
}

void PhysicsManager::flushColliderResponses() {
    for (auto* collider : pendingColliderResponses) {
        if (collider->getIsRegisteredInPhysicsManager()) {
            refreshResponse(collider);
        }
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, false);
    }
    pendingColliderResponses.clear();
}

void PhysicsManager::removePair(ColliderPair* pair) {
    // This is the explicit end boundary for contacts lost with their final cell witness.
    if (pair->getCollision()) {
        recordContactTransition(PhysicsEvent::COLLISION_EXIT, pair, nullptr);
    }
    reconcileEndpointSupport(pair, ColliderPair::ENDPOINT_BIT_A,
                             pair->getObjectA()->getAttachedRigidbody(), false);
    reconcileEndpointSupport(pair, ColliderPair::ENDPOINT_BIT_B,
                             pair->getObjectB()->getAttachedRigidbody(), false);
    refreshContactParticipation(pair, {});
}
