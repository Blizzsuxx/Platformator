#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>

#include "core/constants.h"
#include "core/membership.h"
#include "core/testfailpoints.h"
#include "physics/physicsmanager.h"
#include "physics/physicssolvertypes.h"

bool PhysicsManager::hasWakeMotion(const Rigidbody* other) noexcept {
    if (other->getBodyType() == BodyType::KINEMATIC) {
        return other->isMovingKinematic();
    }
    if (!other->isAwakeDynamic()) {
        return false;
    }
    return other->getVelocity().squaredNorm() > WAKE_LINEAR_EPSILON_SQUARED ||
           std::abs(other->getAngularVelocity()) > WAKE_ANGULAR_EPSILON ||
           !other->getForce().isZero(0) || other->getTorque() != 0.0f;
}

bool PhysicsManager::hasSleepingBody(const Rigidbody* rbA, const Rigidbody* rbB) noexcept {
    return (rbA != nullptr && rbA->getIsSleeping()) || (rbB != nullptr && rbB->getIsSleeping());
}

// ============================================================================
// Contact Island Lifecycle
// ============================================================================

int32_t PhysicsManager::acquireIsland() {
    auto& islands = scratch->islands;
    int32_t id = ColliderPair::INVALID_ISLAND_ID;
    if (!freeIslandIds.empty()) {
        id = freeIslandIds.back();
        freeIslandIds.pop_back();
    } else {
        id = static_cast<int32_t>(islands.size());
        islands.emplace_back();
    }
    ContactIsland& island = islands[static_cast<size_t>(id)];
    island.id = id;
    return id;
}

void PhysicsManager::setIslandActive(ContactIsland& island, bool active) {
    auto& islands = scratch->islands;
    if (active) {
        if (island.activeListIndex == SIZE_MAX) {
            island.activeListIndex = activeIslandIds.size();
            activeIslandIds.push_back(island.id);
        }
    } else if (island.activeListIndex != SIZE_MAX) {
        swapRemoveIndexed(
            activeIslandIds, island.id,
            [&](int32_t id) { return islands[static_cast<size_t>(id)].activeListIndex; },
            [&](int32_t id, size_t idx) {
                islands[static_cast<size_t>(id)].activeListIndex = idx;
            });
    }
}

void PhysicsManager::recycleIsland(int32_t islandId) {
    ContactIsland& island = scratch->islands[static_cast<size_t>(islandId)];
    setIslandActive(island, false);
    for (Rigidbody* body : island.bodies) {
        body->islandId = ColliderPair::INVALID_ISLAND_ID;
        body->islandBodyIndex = Rigidbody::INVALID_INDEX;
    }
    for (ColliderPair* pair : island.contacts) {
        removeContactFromGraph(pair);
        pair->clearIslandState();
    }
    island.bodies.clear();
    island.contacts.clear();
    island.maySplit = false;
    island.hasSleepingEndpoint = false;
    island.id = ColliderPair::INVALID_ISLAND_ID;
    freeIslandIds.push_back(islandId);
}

void PhysicsManager::queueIslandSplit(ContactIsland& island) {
    island.maySplit = true;
    if (!island.splitQueued && island.id != ColliderPair::INVALID_ISLAND_ID) {
        island.splitQueued = true;
        dirtySplitIslandIds.push_back(island.id);
    }
}

// ============================================================================
// Body & Contact Island Membership (small-to-large merge, deferred split)
// ============================================================================

void PhysicsManager::addBodyToIsland(ContactIsland& island, Rigidbody* body) {
    assert(body->islandId == ColliderPair::INVALID_ISLAND_ID);
    body->islandId = island.id;
    body->islandBodyIndex = static_cast<uint32_t>(island.bodies.size());
    island.bodies.push_back(body);
}

void PhysicsManager::detachBodyFromIsland(Rigidbody* body) {
    if (body == nullptr || body->islandId == ColliderPair::INVALID_ISLAND_ID) {
        return;
    }
    const int32_t islandId = body->islandId;
    ContactIsland& island = scratch->islands[static_cast<size_t>(islandId)];
    indexedRemove(island.bodies, body, &Rigidbody::islandBodyIndex);
    body->islandId = ColliderPair::INVALID_ISLAND_ID;

    if (island.bodies.empty() || island.contacts.empty()) {
        recycleIsland(islandId);
    } else {
        queueIslandSplit(island);
    }
}

int32_t PhysicsManager::mergeIslands(int32_t islandIdA, int32_t islandIdB) {
    if (islandIdA == islandIdB) {
        return islandIdA;
    }
    auto& islands = scratch->islands;
    ContactIsland& a = islands[static_cast<size_t>(islandIdA)];
    ContactIsland& b = islands[static_cast<size_t>(islandIdB)];
    int32_t keepId = islandIdA;
    int32_t dropId = islandIdB;
    if (a.bodies.size() + a.contacts.size() < b.bodies.size() + b.contacts.size()) {
        keepId = islandIdB;
        dropId = islandIdA;
    }

    ContactIsland& keep = islands[static_cast<size_t>(keepId)];
    ContactIsland& drop = islands[static_cast<size_t>(dropId)];

    platformator_detail::reserveGeometric(keep.bodies, keep.bodies.size() + drop.bodies.size());
    for (Rigidbody* body : drop.bodies) {
        body->islandId = ColliderPair::INVALID_ISLAND_ID;
        addBodyToIsland(keep, body);
    }
    platformator_detail::reserveGeometric(keep.contacts,
                                          keep.contacts.size() + drop.contacts.size());
    for (ColliderPair* pair : drop.contacts) {
        pair->islandId = keepId;
        pair->islandContactIndex = static_cast<uint32_t>(keep.contacts.size());
        keep.contacts.push_back(pair);
    }
    keep.hasSleepingEndpoint |= drop.hasSleepingEndpoint;
    if (drop.maySplit) {
        queueIslandSplit(keep);
    }

    drop.bodies.clear();
    drop.contacts.clear();
    recycleIsland(dropId);
    setIslandActive(keep, !keep.contacts.empty());
    return keepId;
}

void PhysicsManager::removeContactFromIsland(ColliderPair* pair) {
    const int32_t islandId = pair->islandId;
    if (islandId == ColliderPair::INVALID_ISLAND_ID) {
        return;
    }
    ContactIsland& island = scratch->islands[static_cast<size_t>(islandId)];
    // Only a contact between two dynamic bodies connects island members.
    // Use the original endpoints because a body may already have changed type.
    const bool connectedBodies = pair->solverColoredMask == 3u;
    removeContactFromGraph(pair);
    indexedRemove(island.contacts, pair, &ColliderPair::islandContactIndex);
    pair->clearIslandState();

    if (island.contacts.empty()) {
        recycleIsland(islandId);
    } else if (connectedBodies && island.bodies.size() > 1) {
        queueIslandSplit(island);
    }
}

int32_t PhysicsManager::ensureIsland(Rigidbody* body) {
    if (body->islandId == ColliderPair::INVALID_ISLAND_ID) {
        const int32_t id = acquireIsland();
        addBodyToIsland(scratch->islands[static_cast<size_t>(id)], body);
        return id;
    }
    return body->islandId;
}

void PhysicsManager::ensureDynamicContact(ColliderPair* pair, Rigidbody* rbA, Rigidbody* rbB) {
    assert(rbA != nullptr && rbB != nullptr);
    const bool dynA = rbA->getBodyType() == BodyType::DYNAMIC;
    const bool dynB = rbB->getBodyType() == BodyType::DYNAMIC;
    assert(dynA || dynB);

    auto& islands = scratch->islands;
    const int32_t existingId = pair->islandId;
    if (existingId != ColliderPair::INVALID_ISLAND_ID) {
        // Attachment and type changes must release the old endpoints' color first.
        const uint8_t mask = (dynA ? 1u : 0u) | (dynB ? 2u : 0u);
        if (pair->cachedRbA == rbA && pair->cachedRbB == rbB && pair->solverColoredMask == mask &&
            (!dynA || rbA->islandId == existingId) && (!dynB || rbB->islandId == existingId)) {
            if (hasSleepingBody(rbA, rbB)) {
                islands[static_cast<size_t>(existingId)].hasSleepingEndpoint = true;
            }
            return;
        }
    }
    try {
        if (existingId != ColliderPair::INVALID_ISLAND_ID) {
            removeContactFromIsland(pair);
        }

        int32_t targetId = ColliderPair::INVALID_ISLAND_ID;
        if (dynA && dynB) {
            const int32_t idA = rbA->islandId;
            const int32_t idB = rbB->islandId;
            if (idA != ColliderPair::INVALID_ISLAND_ID && idB != ColliderPair::INVALID_ISLAND_ID) {
                targetId = mergeIslands(idA, idB);
            } else if (idB != ColliderPair::INVALID_ISLAND_ID) {
                targetId = idB;
                addBodyToIsland(islands[static_cast<size_t>(targetId)], rbA);
            } else {
                targetId = ensureIsland(rbA);
                addBodyToIsland(islands[static_cast<size_t>(targetId)], rbB);
            }
        } else {
            targetId = ensureIsland(dynA ? rbA : rbB);
        }

        ContactIsland& island = islands[static_cast<size_t>(targetId)];
        platformator_detail::reserveGeometric(island.contacts, island.contacts.size() + 1);
        platformator_detail::reserveGeometric(activeIslandIds, activeIslandIds.size() + 1);
        pair->cachedRbA = rbA;
        pair->cachedRbB = rbB;
        try {
            insertContactIntoGraph(pair);
        } catch (...) {
            pair->cachedRbA = nullptr;
            pair->cachedRbB = nullptr;
            throw;
        }
        pair->islandId = targetId;
        pair->islandContactIndex = static_cast<uint32_t>(island.contacts.size());
        island.contacts.push_back(pair);
        if (hasSleepingBody(rbA, rbB)) {
            island.hasSleepingEndpoint = true;
        }
        PLATFORMATOR_TEST_FAILPOINT(SolverIslandSetActive);
        setIslandActive(island, true);
    } catch (...) {
        physicsTransactionFailed = true;
        throw;
    }
}

// ============================================================================
// Island Splitting & Wake Propagation
// ============================================================================

int32_t PhysicsManager::findIslandComponents(ContactIsland& island) {
    auto& splitScratch = scratch->split;
    const size_t bodyCount = island.bodies.size();
    splitScratch.dsu.reset(bodyCount);

    size_t remainingComponents = bodyCount;
    for (const ColliderPair* pair : island.contacts) {
        const auto [rbA, rbB] = pairRigidbodies(pair);
        if (rbA != nullptr && rbB != nullptr && rbA->islandId == island.id &&
            rbB->islandId == island.id) {
            if (splitScratch.dsu.unite(rbA->islandBodyIndex, rbB->islandBodyIndex)) {
                if (--remainingComponents == 1) {
                    return 1;
                }
            }
        }
    }

    splitScratch.componentOfBody.assign(bodyCount, -1);
    int32_t componentCount = 0;
    for (size_t i = 0; i < bodyCount; ++i) {
        const uint32_t root = splitScratch.dsu.find(static_cast<uint32_t>(i));
        if (splitScratch.componentOfBody[root] == -1) {
            splitScratch.componentOfBody[root] = componentCount++;
        }
        splitScratch.componentOfBody[i] = splitScratch.componentOfBody[root];
    }
    return componentCount;
}

void PhysicsManager::partitionIslandByComponents(int32_t islandId, int32_t componentCount) {
    auto& islands = scratch->islands;
    auto& splitScratch = scratch->split;
    ContactIsland& island = islands[static_cast<size_t>(islandId)];

    // Reuse the original island for the first component with contacts. Colors
    // belong to the world and survive any change in island connectivity.
    auto& remainingContacts = splitScratch.remainingContacts;
    auto& oldBodies = splitScratch.oldBodies;
    auto& contactComponents = splitScratch.contactComponents;
    auto& componentIslandIds = splitScratch.componentIslandIds;
    const auto& componentOfBody = splitScratch.componentOfBody;

    try {
        remainingContacts.clear();
        remainingContacts.swap(island.contacts);
        oldBodies.clear();
        oldBodies.swap(island.bodies);
        PLATFORMATOR_TEST_FAILPOINT(SolverIslandPartitionAfterSwap);
        const bool hadSleeping = island.hasSleepingEndpoint;
        island.hasSleepingEndpoint = false;

        componentIslandIds.assign(static_cast<size_t>(componentCount),
                                  ColliderPair::INVALID_ISLAND_ID);
        bool reusedIsland = false;
        contactComponents.resize(remainingContacts.size());
        for (size_t i = 0; i < remainingContacts.size(); ++i) {
            const ColliderPair* pair = remainingContacts[i];
            const auto [rbA, rbB] = pairRigidbodies(pair);
            int32_t comp = -1;
            if (rbA != nullptr && rbA->islandId == islandId) {
                comp = componentOfBody[rbA->islandBodyIndex];
            } else if (rbB != nullptr && rbB->islandId == islandId) {
                comp = componentOfBody[rbB->islandBodyIndex];
            }
            contactComponents[i] = comp;
            if (comp >= 0 && componentIslandIds[comp] == ColliderPair::INVALID_ISLAND_ID) {
                componentIslandIds[comp] = reusedIsland ? acquireIsland() : islandId;
                reusedIsland = true;
            }
        }

        // Re-home bodies (components with 0 contacts detach cleanly).
        for (size_t i = 0; i < oldBodies.size(); ++i) {
            Rigidbody* body = oldBodies[i];
            const int32_t comp = componentOfBody[i];
            const int32_t targetId = componentIslandIds[static_cast<size_t>(comp)];
            body->islandId = ColliderPair::INVALID_ISLAND_ID;
            body->islandBodyIndex = Rigidbody::INVALID_INDEX;
            if (targetId != ColliderPair::INVALID_ISLAND_ID) {
                addBodyToIsland(islands[static_cast<size_t>(targetId)], body);
            }
        }

        // Re-home contacts preserving relative order.
        for (size_t i = 0; i < remainingContacts.size(); ++i) {
            ColliderPair* pair = remainingContacts[i];
            const int32_t comp = contactComponents[i];
            const int32_t targetId = comp >= 0 ? componentIslandIds[static_cast<size_t>(comp)]
                                               : ColliderPair::INVALID_ISLAND_ID;
            if (targetId != ColliderPair::INVALID_ISLAND_ID) {
                ContactIsland& target = islands[static_cast<size_t>(targetId)];
                pair->islandId = targetId;
                pair->islandContactIndex = static_cast<uint32_t>(target.contacts.size());
                target.contacts.push_back(pair);
                if (hadSleeping) {
                    const auto [rbA, rbB] = pairRigidbodies(pair);
                    if (hasSleepingBody(rbA, rbB)) {
                        target.hasSleepingEndpoint = true;
                    }
                }
            } else {
                removeContactFromGraph(pair);
                pair->clearIslandState();
            }
        }

        for (int32_t targetId : componentIslandIds) {
            if (targetId != ColliderPair::INVALID_ISLAND_ID) {
                setIslandActive(islands[static_cast<size_t>(targetId)], true);
            }
        }

        if (!reusedIsland) {
            recycleIsland(islandId);
        }
    } catch (...) {
        physicsTransactionFailed = true;
        throw;
    }
}

void PhysicsManager::splitDirtyIslands() {
    auto& islands = scratch->islands;
    try {
        for (int32_t islandId : dirtySplitIslandIds) {
            ContactIsland& island = islands[static_cast<size_t>(islandId)];
            island.splitQueued = false;
            if (!island.maySplit) {
                continue;
            }
            island.maySplit = false;
            assert(!island.contacts.empty());
            if (island.bodies.size() > 1) {
                const int32_t componentCount = findIslandComponents(island);
                if (componentCount > 1) {
                    partitionIslandByComponents(islandId, componentCount);
                }
            }
        }
        dirtySplitIslandIds.clear();
    } catch (...) {
        physicsTransactionFailed = true;
        throw;
    }
}

void PhysicsManager::enqueueWakeBody(Rigidbody* body) {
    if (body != nullptr && body->getBodyType() == BodyType::DYNAMIC && body->getIsSleeping()) {
        body->wakeUp();
        scratch->wakeQueue.push_back(body);
    }
}

void PhysicsManager::wakeIslandEndpoints() {
    auto& islands = scratch->islands;
    auto& wakeQueue = scratch->wakeQueue;
    wakeQueue.clear();

    for (int32_t islandId : activeIslandIds) {
        ContactIsland& island = islands[static_cast<size_t>(islandId)];
        if (!island.hasSleepingEndpoint) {
            continue;
        }
        bool stillHasSleeping = false;
        for (ColliderPair* pair : island.contacts) {
            assert(pair->getCollision() != nullptr);
            const auto [rbA, rbB] = pairRigidbodies(pair);
            assert(rbA != nullptr && rbB != nullptr);
            if (rbA->getIsSleeping() && hasWakeMotion(rbB)) {
                enqueueWakeBody(rbA);
            }
            if (rbB->getIsSleeping() && hasWakeMotion(rbA)) {
                enqueueWakeBody(rbB);
            }
            stillHasSleeping |= rbA->getIsSleeping() || rbB->getIsSleeping();
        }
        island.hasSleepingEndpoint = stillHasSleeping;
    }

    // Transitively wake connected sleeping dynamic bodies in the same frame so
    // downstream sleepers do not act as static walls during this step's solve.
    for (size_t head = 0; head < wakeQueue.size(); ++head) {
        Rigidbody* woken = wakeQueue[head];
        GameObject* owner = woken->getGameObject();
        Collider* collider = owner != nullptr ? owner->getComponent<Collider>() : nullptr;
        for (ColliderPair* pair : grid.adjacentPairs(collider)) {
            const Collision* collision = pair->getCollision();
            if (collision == nullptr || collision->getResolutionType() != Collision::DYNAMIC) {
                continue;
            }
            const Collider* otherCollider =
                pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
            enqueueWakeBody(otherCollider->getAttachedRigidbody());
        }
    }
}
