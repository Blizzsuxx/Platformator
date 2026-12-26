#include <bit>
#include <cassert>

#include "benchmark/workprobe.h"
#include "core/membership.h"
#include "core/testfailpoints.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"

PhysicsManager::ContactResponse PhysicsManager::classifyContact(const ColliderPair* pair) {
    const auto* collision = pair->getCollision();
    if (collision == nullptr || !pair->getObjectA()->getIsRegisteredInPhysicsManager() ||
        !pair->getObjectB()->getIsRegisteredInPhysicsManager()) {
        return {};
    }
    return {true, collision->getResolutionType()};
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

    updateSolverMembership(pair, response.type);
}

void PhysicsManager::updateSolverMembership(ColliderPair* pair, Collision::CollisionType response) {
    // Read current attachments in pair order. Cached island endpoints may be changing.
    auto* rbA = pair->getObjectA()->getAttachedRigidbody();
    auto* rbB = pair->getObjectB()->getAttachedRigidbody();
    const bool solveDynamic =
        response == Collision::DYNAMIC && (rbA->isAwakeDynamic() || rbB->isAwakeDynamic() ||
                                           rbA->isMovingKinematic() || rbB->isMovingKinematic());
    if (solveDynamic) {
        indexedRemove(kinematicSolverPairs, pair, &ColliderPair::kinematicSolverIndex);
        ensureDynamicContact(pair, rbA, rbB);
        return;
    }

    removeContactFromIsland(pair);
    const bool kinematic = response == Collision::KINEMATIC;
    indexedSet(kinematicSolverPairs, pair, &ColliderPair::kinematicSolverIndex, kinematic);
    pair->cachedRbA = kinematic ? rbA : nullptr;
    pair->cachedRbB = kinematic ? rbB : nullptr;
}

void PhysicsManager::refreshSolverPairs(Collider* collider) {
    for (ColliderPair* pair : grid.adjacentPairs(collider)) {
        PLATFORMATOR_WORK_ADD(solverRefreshPairs, 1);
        updateSolverMembership(pair, classifyContact(pair).type);
    }
}

void PhysicsManager::refreshResponse(Collider* collider) {
    for (ColliderPair* pair : grid.adjacentPairs(collider)) {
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
        refreshContactParticipation(pair, response);
    }
}

void PhysicsManager::queueColliderResponse(Collider* collider) {
    if (!collider->isResponseQueued()) {
        pendingColliderResponses.push_back(collider);
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, true);
    }
}

void PhysicsManager::reconcileContactResponses() {
    if (pendingColliderResponses.empty()) {
        return;
    }
    try {
        for (auto* collider : pendingColliderResponses) {
            if (collider->getIsRegisteredInPhysicsManager()) {
                refreshResponse(collider);
            }
            collider->setFlag(ColliderFlags::RESPONSE_QUEUED, false);
        }
        pendingColliderResponses.clear();
    } catch (...) {
        physicsTransactionFailed = true;
        throw;
    }
}

void PhysicsManager::onCandidatePairRemoved(ColliderPair* pair) {
    // This is the explicit end boundary for contacts lost with their final cell witness.
    if (!pair->getCollision()) {
        assert(!pair->isActiveContact);
        assert(!pair->hasDynamicResponse);
        assert(!pair->isInSolver());
        assert(pair->solverColor == ColliderPair::UNCOLORED);
        assert(pair->cachedRbA == nullptr && pair->cachedRbB == nullptr);
        return;
    }
    recordContactTransition(PhysicsEvent::COLLISION_EXIT, pair, nullptr);
    refreshContactParticipation(pair, {});
}

// Each dynamic body can be written by at most one constraint per parallel color.
// The overflow bucket is solved sequentially and never reserves a bit.
void PhysicsManager::insertContactIntoGraph(ColliderPair* pair) {
    assert(pair->solverColor == ColliderPair::UNCOLORED);
    auto& graph = scratch->graph;
    auto* rbA = pair->cachedRbA;
    auto* rbB = pair->cachedRbB;
    const bool dynA = rbA->getBodyType() == BodyType::DYNAMIC;
    const bool dynB = rbB->getBodyType() == BodyType::DYNAMIC;
    const uint32_t usedMask =
        (dynA ? rbA->solverColorMask : 0u) | (dynB ? rbB->solverColorMask : 0u);
    static_assert(ConstraintGraph::MAX_PARALLEL_COLORS <= 16, "solverColorMask uses uint16_t");
    constexpr uint32_t allColorsMask = (1u << ConstraintGraph::MAX_PARALLEL_COLORS) - 1u;
    const uint32_t freeMask = (~usedMask) & allColorsMask;
    uint8_t color = ConstraintGraph::OVERFLOW_COLOR;
    if (freeMask != 0u) {
        color = static_cast<uint8_t>(std::countr_zero(freeMask));
    }

    auto& bucket = graph.buckets[color];
    platformator_detail::reserveGeometric(bucket, bucket.size() + 1);

    const uint32_t idA = graph.acquireEndpoint(rbA);
    struct EndpointRollback {
        ConstraintGraph& graph;
        uint32_t id;
        bool active = true;
        ~EndpointRollback() {
            if (active) {
                graph.releaseEndpoint(id);
            }
        }
    } rollbackA{graph, idA};
    PLATFORMATOR_TEST_FAILPOINT(SolverGraphBeforeSecondEndpoint);
    const uint32_t idB = graph.acquireEndpoint(rbB);
    rollbackA.active = false;

    if (color < ConstraintGraph::MAX_PARALLEL_COLORS) {
        const uint16_t bit = static_cast<uint16_t>(1u << color);
        if (dynA) {
            rbA->solverColorMask |= bit;
        }
        if (dynB) {
            rbB->solverColorMask |= bit;
        }
    }
    pair->solverColor = color;
    pair->solverColorSlot = static_cast<uint32_t>(bucket.size());
    pair->solverColoredMask = (dynA ? 1u : 0u) | (dynB ? 2u : 0u);
    bucket.push_back(platformator_detail::SolverContactDescriptor{pair, idA, idB});
    ++graph.contactCount;
}

void PhysicsManager::removeContactFromGraph(ColliderPair* pair) {
    auto& graph = scratch->graph;
    const uint8_t color = pair->solverColor;
    assert(color != ColliderPair::UNCOLORED && graph.contactCount > 0);
    --graph.contactCount;
    const uint8_t coloredMask = pair->solverColoredMask;
    auto& bucket = graph.buckets[color];
    const uint32_t slot = pair->solverColorSlot;
    assert(slot < bucket.size() && bucket[slot].pair == pair);
    const auto removed = bucket[slot];
    if (slot + 1 < bucket.size()) {
        bucket[slot] = bucket.back();
        bucket[slot].pair->solverColorSlot = slot;
    }
    bucket.pop_back();
    pair->clearColorState();
    if (color < ConstraintGraph::MAX_PARALLEL_COLORS) {
        const uint16_t clearMask = static_cast<uint16_t>(~(1u << color));
        // A replacement body may already be attached. Release the original reservations.
        if ((coloredMask & 1u) != 0) {
            pair->cachedRbA->solverColorMask &= clearMask;
        }
        if ((coloredMask & 2u) != 0) {
            pair->cachedRbB->solverColorMask &= clearMask;
        }
    }
    graph.releaseEndpoint(removed.endpointA);
    graph.releaseEndpoint(removed.endpointB);
}
