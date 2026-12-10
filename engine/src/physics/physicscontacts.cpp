#include <cassert>

#include "benchmark/workprobe.h"
#include "core/membership.h"
#include "physics/physicsmanager.h"

bool PhysicsManager::isLiveContact(const ColliderPair* pair) noexcept {
    const Collider* a = pair->getObjectA();
    const Collider* b = pair->getObjectB();
    return pair->getCollision() != nullptr && a->getIsRegisteredInPhysicsManager() &&
           b->getIsRegisteredInPhysicsManager();
}

void PhysicsManager::queueSupportDelta(Rigidbody* body, int delta) {
    assert(delta != 0);
    if (body->supportDeltaIndex == Rigidbody::INVALID_INDEX) {
        body->supportDeltaIndex = static_cast<uint32_t>(supportDeltaBodies.size());
        supportDeltaBodies.push_back(body);
    }
    body->supportDelta += delta;
}

void PhysicsManager::cancelSupportDelta(Rigidbody* body) noexcept {
    membership(supportDeltaBodies, body, &Rigidbody::supportDeltaIndex, false);
    body->supportDelta = 0;
    body->supportContactCount = 0;
}

void PhysicsManager::reconcilePairSupport(ColliderPair* pair) {
    auto* a = pair->getObjectA()->getAttachedRigidbody();
    auto* b = pair->getObjectB()->getAttachedRigidbody();
    if (!isActiveSolverBody(a)) {
        a = nullptr;
    }
    if (!isActiveSolverBody(b)) {
        b = nullptr;
    }
    const bool bothActive = a != nullptr && b != nullptr;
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
        queueSupportDelta(currentBody, 1);
    } else {
        pair->contributedSupportMask &= static_cast<uint8_t>(~bit);
        if (currentBody != nullptr && currentBody->getIsRegisteredInPhysicsManager()) {
            queueSupportDelta(currentBody, -1);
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

void PhysicsManager::flushSupportDeltas() {
    if (!supportDeltaBodies.empty()) {
        // Commit the net change once: losing and gaining support in this batch must not wake at an
        // interim zero.
        for (auto* body : supportDeltaBodies) {
            const auto next = static_cast<int64_t>(body->supportContactCount) + body->supportDelta;
            assert(next >= 0);
            const bool lostSupport = body->supportDelta < 0;
            const bool changedSupport = (body->supportContactCount == 0) != (next == 0);
            body->supportContactCount = static_cast<uint32_t>(next);
            body->supportDelta = 0;
            body->supportDeltaIndex = Rigidbody::INVALID_INDEX;
            if (lostSupport && !body->isRetired()) {
                body->wakeUp();
            }
            if (changedSupport && body->isInAwakeDynamicList()) {
                membership(sleepCandidates, body, &Rigidbody::sleepCandidateIndex,
                           body->hasSupportContact() || !body->getGravity());
            }
        }
        supportDeltaBodies.clear();
    }
    reconcileChangedBodies();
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
        // Trigger-only edits retain the batched support-loss policy.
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
