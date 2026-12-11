#include <cassert>

#include "benchmark/workprobe.h"
#include "physics/physicsmanager.h"

bool PhysicsManager::isLiveContact(const ColliderPair* pair) noexcept {
    const Collider* a = pair->getObjectA();
    const Collider* b = pair->getObjectB();
    return pair->getCollision() != nullptr && a->getIsRegisteredInPhysicsManager() &&
           b->getIsRegisteredInPhysicsManager();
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
    if (collider == nullptr) {
        return;
    }
    if (auto* pairs = grid.getTouchingPairs(collider)) {
        for (ColliderPair* pair : *pairs) {
            reconcileEndpointSupport(pair, pair->endpointBit(collider), departingBody, false);
        }
    }
}

void PhysicsManager::refreshContactParticipation(ColliderPair* pair, bool live) {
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
    const bool hasDynamicResponse =
        live && pair->getCollision()->getResolutionType() == Collision::DYNAMIC;
    if (pair->hasDynamicResponse && !hasDynamicResponse) {
        for (const Collider* collider : {pair->getObjectA(), pair->getObjectB()}) {
            auto* body = collider->getAttachedRigidbody();
            if (isActiveSolverBody(body) && body->getBodyType() == DYNAMIC &&
                body->getIsSleeping()) {
                body->wakeUp();
            }
        }
    }
    pair->hasDynamicResponse = hasDynamicResponse;

    refreshSolverParticipation(pair, live);
}

void PhysicsManager::refreshSolverParticipation(ColliderPair* pair, bool live) {
    Collision::CollisionType response = Collision::NONE_COLLISIONS;
    Rigidbody* rbA = nullptr;
    Rigidbody* rbB = nullptr;
    bool solve = false;

    if (live) {
        const Collider* a = pair->getObjectA();
        const Collider* b = pair->getObjectB();
        if (!a->getIsTrigger() && !b->getIsTrigger()) {
            rbA = a->getAttachedRigidbody();
            rbB = b->getAttachedRigidbody();
            if (isActiveSolverBody(rbA) && isActiveSolverBody(rbB)) {
                const BodyType typeA = rbA->getBodyType();
                const BodyType typeB = rbB->getBodyType();
                if (typeA == BodyType::DYNAMIC || typeB == BodyType::DYNAMIC) {
                    response = Collision::DYNAMIC;
                    solve = rbA->isAwakeDynamic() || rbB->isAwakeDynamic() ||
                            rbA->isMovingKinematic() || rbB->isMovingKinematic();
                } else if (typeA == BodyType::KINEMATIC || typeB == BodyType::KINEMATIC) {
                    response = Collision::KINEMATIC;
                    solve = true;
                }
            }
        }
    }

    updatePersistentIslandContact(pair, solve, response, rbA, rbB);
}

void PhysicsManager::refreshSolverPairs(Collider* collider) {
    if (auto* pairs = grid.getTouchingPairs(collider)) {
        for (ColliderPair* pair : *pairs) {
            PLATFORMATOR_WORK_ADD(solverRefreshPairs, 1);
            refreshSolverParticipation(pair, isLiveContact(pair));
        }
    }
}

void PhysicsManager::refreshResponse(Collider* collider) {
    if (auto* pairs = grid.getTouchingPairs(collider)) {
        const bool wakeNeighbors =
            collider->hasFlag(ColliderFlags::BODY_RESPONSE_CHANGED) && !collider->getIsTrigger() &&
            isActiveSolverBody(collider->getAttachedRigidbody());
        for (ColliderPair* pair : *pairs) {
            if (auto* collision = pair->getCollision()) {
                collision->updateSupportState(gravityVectorNormalized);
            }
            const bool live = isLiveContact(pair);
            if (wakeNeighbors && live) {
                const Collider* other =
                    pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
                auto* body = other->getAttachedRigidbody();
                if (!other->getIsTrigger() && isActiveSolverBody(body) &&
                    body->getBodyType() == DYNAMIC && body->getIsSleeping()) {
                    body->wakeUp();
                }
            }
            reconcilePairSupport(pair);
            refreshContactParticipation(pair, live);
        }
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
        collider->setFlag(ColliderFlags::BODY_RESPONSE_CHANGED, false);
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
    refreshContactParticipation(pair, false);
}
