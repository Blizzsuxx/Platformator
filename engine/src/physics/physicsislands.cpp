#include "physics/physicsmanager.h"

#include "core/constants.h"
#include "core/membership.h"
#include "physics/physicssolvertypes.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>

bool PhysicsManager::hasWakeMotion(const Rigidbody *other) noexcept
{
    if (other->getBodyType() == BodyType::KINEMATIC)
    {
        return other->isMovingKinematic();
    }
    if (!other->isAwakeDynamic())
    {
        return false;
    }
    return other->getVelocity().squaredNorm() > WAKE_LINEAR_EPSILON_SQUARED ||
           std::abs(other->getAngularVelocity()) > WAKE_ANGULAR_EPSILON || !other->getForce().isZero(0) ||
           other->getTorque() != 0.0f || (other->getGravity() && !other->hasSupportContact());
}

namespace
{
bool hasSleepingBody(const Rigidbody *rbA, const Rigidbody *rbB) noexcept
{
    return (rbA != nullptr && rbA->getIsSleeping()) || (rbB != nullptr && rbB->getIsSleeping());
}
} // namespace

// ============================================================================
// Persistent Island Lifecycle & Color-Graph Management
// ============================================================================

int32_t PhysicsManager::acquirePersistentIsland()
{
    auto &persistentIslands = scratch->persistentIslands;
    int32_t id = ColliderPair::INVALID_ISLAND_ID;
    if (!freeIslandIds.empty())
    {
        id = freeIslandIds.back();
        freeIslandIds.pop_back();
    }
    else
    {
        id = static_cast<int32_t>(persistentIslands.size());
        persistentIslands.emplace_back();
    }
    PersistentIsland &island = persistentIslands[static_cast<size_t>(id)];
    island.id = id;
    island.activeListIndex = SIZE_MAX;
    island.bodies.clear();
    island.contacts.clear();
    island.colorGraph.reset();
    island.splitCooldownUntilStep = 0;
    island.maySplit = false;
    island.hasSleepingEndpoint = false;
    return id;
}

void PhysicsManager::clearIslandColorGraph(PersistentIsland &island)
{
    if (!island.colorGraph)
    {
        return;
    }
    for (Rigidbody *body : island.bodies)
    {
        body->solverColorMask = 0;
    }
    for (ColliderPair *pair : island.contacts)
    {
        pair->clearColorState();
    }
    island.colorGraph.reset();
}

void PhysicsManager::insertContactIntoColorGraph(IslandColorGraph &graph, ColliderPair *pair)
{
    if (pair->solverColor != ColliderPair::UNCOLORED)
    {
        return;
    }
    const auto [rbA, rbB] = pairRigidbodies(pair);
    const bool dynA = rbA != nullptr && rbA->getBodyType() == BodyType::DYNAMIC;
    const bool dynB = rbB != nullptr && rbB->getBodyType() == BodyType::DYNAMIC;
    const uint32_t usedMask = (dynA ? rbA->solverColorMask : 0u) | (dynB ? rbB->solverColorMask : 0u);
    static_assert(IslandColorGraph::MAX_PARALLEL_COLORS <= 16, "solverColorMask uses uint16_t");
    constexpr uint32_t allColorsMask = (1u << IslandColorGraph::MAX_PARALLEL_COLORS) - 1u;
    const uint32_t freeMask = (~usedMask) & allColorsMask;
    uint8_t color = IslandColorGraph::OVERFLOW_COLOR;
    if (freeMask != 0u)
    {
        color = static_cast<uint8_t>(std::countr_zero(freeMask));
        const uint16_t bit = static_cast<uint16_t>(1u << color);
        if (dynA)
        {
            rbA->solverColorMask |= bit;
        }
        if (dynB)
        {
            rbB->solverColorMask |= bit;
        }
    }
    auto &bucket = graph.buckets[color];
    pair->solverColor = color;
    pair->solverColorSlot = static_cast<uint32_t>(bucket.size());
    pair->solverColoredMask = (dynA ? 1u : 0u) | (dynB ? 2u : 0u);
    bucket.push_back(pair);
}

void PhysicsManager::removeContactFromColorGraph(IslandColorGraph &graph, int32_t islandId, ColliderPair *pair)
{
    const uint8_t color = pair->solverColor;
    if (color == ColliderPair::UNCOLORED)
    {
        return;
    }
    const uint8_t coloredMask = pair->solverColoredMask;
    membership(graph.buckets[color], pair, &ColliderPair::solverColorSlot, false);
    pair->clearColorState();
    if (color < IslandColorGraph::MAX_PARALLEL_COLORS)
    {
        const uint16_t clearMask = static_cast<uint16_t>(~(1u << color));
        const auto [rbA, rbB] = pairRigidbodies(pair);
        if ((coloredMask & 1u) != 0 && rbA != nullptr && rbA->solverIslandId == islandId)
        {
            rbA->solverColorMask &= clearMask;
        }
        if ((coloredMask & 2u) != 0 && rbB != nullptr && rbB->solverIslandId == islandId)
        {
            rbB->solverColorMask &= clearMask;
        }
    }
}

void PhysicsManager::ensureIslandColorGraph(PersistentIsland &island)
{
    if (island.colorGraph)
    {
        return;
    }
    island.colorGraph = std::make_unique<IslandColorGraph>();
    for (Rigidbody *body : island.bodies)
    {
        body->solverColorMask = 0;
    }
    for (ColliderPair *pair : island.contacts)
    {
        pair->clearColorState();
        insertContactIntoColorGraph(*island.colorGraph, pair);
    }
}

void PhysicsManager::setPersistentIslandActive(PersistentIsland &island, bool active)
{
    auto &persistentIslands = scratch->persistentIslands;
    if (active)
    {
        if (island.activeListIndex == SIZE_MAX)
        {
            island.activeListIndex = activeIslandIds.size();
            activeIslandIds.push_back(island.id);
        }
    }
    else if (island.activeListIndex != SIZE_MAX)
    {
        swapRemoveIndexed(
            activeIslandIds, island.id,
            [&](int32_t id) { return persistentIslands[static_cast<size_t>(id)].activeListIndex; },
            [&](int32_t id, size_t idx) { persistentIslands[static_cast<size_t>(id)].activeListIndex = idx; });
    }
}

void PhysicsManager::recyclePersistentIsland(int32_t islandId)
{
    PersistentIsland &island = scratch->persistentIslands[static_cast<size_t>(islandId)];
    island.colorGraph.reset();
    setPersistentIslandActive(island, false);
    for (Rigidbody *body : island.bodies)
    {
        body->solverIslandId = ColliderPair::INVALID_ISLAND_ID;
        body->solverIslandBodyIndex = Rigidbody::INVALID_INDEX;
        body->solverColorMask = 0;
    }
    for (ColliderPair *pair : island.contacts)
    {
        pair->clearIslandState();
    }
    island.bodies.clear();
    island.contacts.clear();
    island.splitCooldownUntilStep = 0;
    island.maySplit = false;
    island.hasSleepingEndpoint = false;
    island.id = ColliderPair::INVALID_ISLAND_ID;
    freeIslandIds.push_back(islandId);
}

void PhysicsManager::queuePersistentIslandSplit(PersistentIsland &island)
{
    island.maySplit = true;
    if (!island.splitQueued && island.id != ColliderPair::INVALID_ISLAND_ID)
    {
        island.splitQueued = true;
        dirtySplitIslandIds.push_back(island.id);
    }
}

// ============================================================================
// Body & Contact Island Membership (small-to-large merge, deferred split)
// ============================================================================

void PhysicsManager::addBodyToPersistentIsland(PersistentIsland &island, Rigidbody *body)
{
    assert(body->solverIslandId == ColliderPair::INVALID_ISLAND_ID);
    body->solverIslandId = island.id;
    body->solverIslandBodyIndex = static_cast<uint32_t>(island.bodies.size());
    island.bodies.push_back(body);
}

void PhysicsManager::detachRetiredBody(Rigidbody *body)
{
    if (body != nullptr && body->solverIslandId != ColliderPair::INVALID_ISLAND_ID)
    {
        detachBodyFromPersistentIsland(body);
    }
}

void PhysicsManager::detachBodyFromPersistentIsland(Rigidbody *body)
{
    const int32_t islandId = body->solverIslandId;
    if (islandId == ColliderPair::INVALID_ISLAND_ID)
    {
        return;
    }
    PersistentIsland &island = scratch->persistentIslands[static_cast<size_t>(islandId)];
    if (island.colorGraph)
    {
        clearIslandColorGraph(island);
    }
    membership(island.bodies, body, &Rigidbody::solverIslandBodyIndex, false);
    body->solverIslandId = ColliderPair::INVALID_ISLAND_ID;
    body->solverColorMask = 0;

    if (island.bodies.empty() || island.contacts.empty())
    {
        recyclePersistentIsland(islandId);
    }
    else
    {
        island.splitCooldownUntilStep = 0;
        queuePersistentIslandSplit(island);
    }
}

int32_t PhysicsManager::mergePersistentIslands(int32_t islandIdA, int32_t islandIdB)
{
    if (islandIdA == islandIdB)
    {
        return islandIdA;
    }
    auto &persistentIslands = scratch->persistentIslands;
    PersistentIsland &a = persistentIslands[static_cast<size_t>(islandIdA)];
    PersistentIsland &b = persistentIslands[static_cast<size_t>(islandIdB)];
    int32_t keepId = islandIdA;
    int32_t dropId = islandIdB;
    const bool aColored = a.colorGraph != nullptr;
    const bool bColored = b.colorGraph != nullptr;
    if ((bColored && !aColored) ||
        (aColored == bColored && a.bodies.size() + a.contacts.size() < b.bodies.size() + b.contacts.size()))
    {
        keepId = islandIdB;
        dropId = islandIdA;
    }

    PersistentIsland &keep = persistentIslands[static_cast<size_t>(keepId)];
    PersistentIsland &drop = persistentIslands[static_cast<size_t>(dropId)];
    clearIslandColorGraph(drop);

    keep.bodies.reserve(keep.bodies.size() + drop.bodies.size());
    for (Rigidbody *body : drop.bodies)
    {
        body->solverIslandId = keepId;
        body->solverIslandBodyIndex = static_cast<uint32_t>(keep.bodies.size());
        body->solverColorMask = 0;
        keep.bodies.push_back(body);
    }
    keep.contacts.reserve(keep.contacts.size() + drop.contacts.size());
    for (ColliderPair *pair : drop.contacts)
    {
        pair->solverIslandId = keepId;
        pair->solverIslandContactIndex = static_cast<uint32_t>(keep.contacts.size());
        keep.contacts.push_back(pair);
        if (keep.colorGraph)
        {
            insertContactIntoColorGraph(*keep.colorGraph, pair);
        }
    }
    keep.hasSleepingEndpoint |= drop.hasSleepingEndpoint;
    if (drop.maySplit)
    {
        queuePersistentIslandSplit(keep);
    }

    drop.bodies.clear();
    drop.contacts.clear();
    recyclePersistentIsland(dropId);
    setPersistentIslandActive(keep, !keep.contacts.empty());
    return keepId;
}

void PhysicsManager::removeContactFromPersistentIsland(ColliderPair *pair)
{
    const int32_t islandId = pair->solverIslandId;
    if (islandId == ColliderPair::INVALID_ISLAND_ID)
    {
        return;
    }
    PersistentIsland &island = scratch->persistentIslands[static_cast<size_t>(islandId)];
    if (island.colorGraph)
    {
        removeContactFromColorGraph(*island.colorGraph, islandId, pair);
    }
    membership(island.contacts, pair, &ColliderPair::solverIslandContactIndex, false);
    pair->clearIslandState();

    if (island.contacts.empty())
    {
        recyclePersistentIsland(islandId);
    }
    else
    {
        if (island.colorGraph && island.contacts.size() < 128)
        {
            clearIslandColorGraph(island);
        }
        if (island.bodies.size() > 1)
        {
            queuePersistentIslandSplit(island);
        }
    }
}

void PhysicsManager::updatePersistentIslandContact(ColliderPair *pair, bool solve,
                                                   Collision::CollisionType response, Rigidbody *rbA, Rigidbody *rbB)
{
    if (!solve)
    {
        removeContactFromPersistentIsland(pair);
        membership(kinematicSolverPairs, pair, &ColliderPair::kinematicSolverIndex, false);
        pair->cachedRbA = nullptr;
        pair->cachedRbB = nullptr;
        return;
    }

    if (response == Collision::KINEMATIC)
    {
        removeContactFromPersistentIsland(pair);
        membership(kinematicSolverPairs, pair, &ColliderPair::kinematicSolverIndex, true);
        pair->cachedRbA = rbA;
        pair->cachedRbB = rbB;
        return;
    }

    membership(kinematicSolverPairs, pair, &ColliderPair::kinematicSolverIndex, false);

    const bool dynA = rbA != nullptr && rbA->getBodyType() == BodyType::DYNAMIC;
    const bool dynB = rbB != nullptr && rbB->getBodyType() == BodyType::DYNAMIC;
    if (!dynA && !dynB)
    {
        removeContactFromPersistentIsland(pair);
        pair->cachedRbA = nullptr;
        pair->cachedRbB = nullptr;
        return;
    }

    auto &persistentIslands = scratch->persistentIslands;
    const int32_t existingId = pair->solverIslandId;
    if (existingId != ColliderPair::INVALID_ISLAND_ID)
    {
        const bool matchA = !dynA || rbA->solverIslandId == existingId;
        const bool matchB = !dynB || rbB->solverIslandId == existingId;
        const uint8_t desiredColoredMask = (dynA ? 1u : 0u) | (dynB ? 2u : 0u);
        const bool colorValid = !persistentIslands[static_cast<size_t>(existingId)].colorGraph ||
                                pair->solverColoredMask == desiredColoredMask;
        if (matchA && matchB && colorValid)
        {
            pair->cachedRbA = rbA;
            pair->cachedRbB = rbB;
            if (hasSleepingBody(rbA, rbB))
            {
                persistentIslands[static_cast<size_t>(existingId)].hasSleepingEndpoint = true;
            }
            return;
        }
        removeContactFromPersistentIsland(pair);
    }

    int32_t targetId = ColliderPair::INVALID_ISLAND_ID;
    if (dynA && dynB)
    {
        const int32_t idA = rbA->solverIslandId;
        const int32_t idB = rbB->solverIslandId;
        if (idA == ColliderPair::INVALID_ISLAND_ID && idB == ColliderPair::INVALID_ISLAND_ID)
        {
            targetId = acquirePersistentIsland();
            PersistentIsland &island = persistentIslands[static_cast<size_t>(targetId)];
            addBodyToPersistentIsland(island, rbA);
            addBodyToPersistentIsland(island, rbB);
        }
        else if (idA != ColliderPair::INVALID_ISLAND_ID && idB == ColliderPair::INVALID_ISLAND_ID)
        {
            targetId = idA;
            addBodyToPersistentIsland(persistentIslands[static_cast<size_t>(targetId)], rbB);
        }
        else if (idA == ColliderPair::INVALID_ISLAND_ID && idB != ColliderPair::INVALID_ISLAND_ID)
        {
            targetId = idB;
            addBodyToPersistentIsland(persistentIslands[static_cast<size_t>(targetId)], rbA);
        }
        else
        {
            targetId = mergePersistentIslands(idA, idB);
        }
    }
    else
    {
        Rigidbody *dynBody = dynA ? rbA : rbB;
        if (dynBody->solverIslandId == ColliderPair::INVALID_ISLAND_ID)
        {
            targetId = acquirePersistentIsland();
            addBodyToPersistentIsland(persistentIslands[static_cast<size_t>(targetId)], dynBody);
        }
        else
        {
            targetId = dynBody->solverIslandId;
        }
    }

    PersistentIsland &island = persistentIslands[static_cast<size_t>(targetId)];
    pair->cachedRbA = rbA;
    pair->cachedRbB = rbB;
    pair->solverIslandId = targetId;
    pair->solverIslandContactIndex = static_cast<uint32_t>(island.contacts.size());
    island.contacts.push_back(pair);
    if (island.colorGraph)
    {
        insertContactIntoColorGraph(*island.colorGraph, pair);
    }
    if (hasSleepingBody(rbA, rbB))
    {
        island.hasSleepingEndpoint = true;
    }
    setPersistentIslandActive(island, true);
}

// ============================================================================
// Island Splitting & Wake Propagation
// ============================================================================

int32_t PhysicsManager::findIslandComponents(PersistentIsland &island)
{
    auto &splitScratch = scratch->split;
    const size_t bodyCount = island.bodies.size();
    splitScratch.dsu.reset(bodyCount);

    size_t remainingComponents = bodyCount;
    for (const ColliderPair *pair : island.contacts)
    {
        const auto [rbA, rbB] = pairRigidbodies(pair);
        if (rbA != nullptr && rbB != nullptr && rbA->solverIslandId == island.id && rbB->solverIslandId == island.id)
        {
            if (splitScratch.dsu.unite(rbA->solverIslandBodyIndex, rbB->solverIslandBodyIndex))
            {
                if (--remainingComponents == 1)
                {
                    break;
                }
            }
        }
    }

    if (remainingComponents <= 1)
    {
        if (bodyCount >= 32)
        {
            island.splitCooldownUntilStep =
                solverStep + std::min<size_t>(24, std::max<size_t>(12, bodyCount / 8));
        }
        return 1;
    }

    splitScratch.componentOfBody.assign(bodyCount, -1);
    int32_t componentCount = 0;
    for (size_t i = 0; i < bodyCount; ++i)
    {
        const uint32_t root = splitScratch.dsu.find(static_cast<uint32_t>(i));
        if (splitScratch.componentOfBody[root] == -1)
        {
            splitScratch.componentOfBody[root] = componentCount++;
        }
        splitScratch.componentOfBody[i] = splitScratch.componentOfBody[root];
    }
    return componentCount;
}

void PhysicsManager::partitionIslandByComponents(int32_t islandId, int32_t componentCount)
{
    auto &persistentIslands = scratch->persistentIslands;
    auto &splitScratch = scratch->split;
    PersistentIsland &island = persistentIslands[static_cast<size_t>(islandId)];
    island.splitCooldownUntilStep = 0;

    // Separate bodies and contacts across connected components, preserving relative contact order
    // and keeping the highest-contact-count component's existing color graph intact.
    auto &remainingContacts = splitScratch.remainingContacts;
    auto &oldBodies = splitScratch.oldBodies;
    auto &componentContactCounts = splitScratch.componentContactCounts;
    auto &contactComponents = splitScratch.contactComponents;
    auto &componentIslandIds = splitScratch.componentIslandIds;
    const auto &componentOfBody = splitScratch.componentOfBody;

    remainingContacts.clear();
    remainingContacts.swap(island.contacts);
    oldBodies.clear();
    oldBodies.swap(island.bodies);
    const bool hadSleeping = island.hasSleepingEndpoint;
    island.hasSleepingEndpoint = false;

    componentContactCounts.assign(static_cast<size_t>(componentCount), 0);
    contactComponents.resize(remainingContacts.size());
    for (size_t i = 0; i < remainingContacts.size(); ++i)
    {
        const ColliderPair *pair = remainingContacts[i];
        const auto [rbA, rbB] = pairRigidbodies(pair);
        int32_t comp = -1;
        if (rbA != nullptr && rbA->solverIslandId == islandId)
        {
            comp = componentOfBody[rbA->solverIslandBodyIndex];
        }
        else if (rbB != nullptr && rbB->solverIslandId == islandId)
        {
            comp = componentOfBody[rbB->solverIslandBodyIndex];
        }
        contactComponents[i] = comp;
        if (comp >= 0)
        {
            ++componentContactCounts[static_cast<size_t>(comp)];
        }
    }

    int32_t primaryComp = -1;
    size_t primaryContactCount = 0;
    for (int32_t comp = 0; comp < componentCount; ++comp)
    {
        const size_t count = componentContactCounts[static_cast<size_t>(comp)];
        if (count > primaryContactCount)
        {
            primaryContactCount = count;
            primaryComp = comp;
        }
    }

    componentIslandIds.assign(static_cast<size_t>(componentCount), ColliderPair::INVALID_ISLAND_ID);
    bool reusedPrimary = false;
    for (int32_t comp = 0; comp < componentCount; ++comp)
    {
        if (componentContactCounts[static_cast<size_t>(comp)] == 0)
        {
            continue;
        }
        if (comp == primaryComp)
        {
            componentIslandIds[static_cast<size_t>(comp)] = islandId;
            reusedPrimary = true;
        }
        else
        {
            componentIslandIds[static_cast<size_t>(comp)] = acquirePersistentIsland();
        }
    }

    PersistentIsland &primaryIsland = persistentIslands[static_cast<size_t>(islandId)];
    const bool keepColorGraph = reusedPrimary && primaryContactCount >= 128;
    IslandColorGraph *preservedColorGraph = keepColorGraph ? primaryIsland.colorGraph.get() : nullptr;
    if (!keepColorGraph && primaryIsland.colorGraph)
    {
        primaryIsland.colorGraph.reset();
        for (ColliderPair *pair : remainingContacts)
        {
            pair->clearColorState();
        }
    }

    if (preservedColorGraph != nullptr)
    {
        for (size_t i = 0; i < remainingContacts.size(); ++i)
        {
            if (contactComponents[i] != primaryComp)
            {
                removeContactFromColorGraph(*preservedColorGraph, islandId, remainingContacts[i]);
            }
        }
    }

    // Re-home bodies (components with 0 contacts detach cleanly).
    for (size_t i = 0; i < oldBodies.size(); ++i)
    {
        Rigidbody *body = oldBodies[i];
        const int32_t comp = componentOfBody[i];
        const int32_t targetId = componentIslandIds[static_cast<size_t>(comp)];
        body->solverIslandId = ColliderPair::INVALID_ISLAND_ID;
        body->solverIslandBodyIndex = Rigidbody::INVALID_INDEX;
        if (!keepColorGraph || comp != primaryComp)
        {
            body->solverColorMask = 0;
        }
        if (targetId != ColliderPair::INVALID_ISLAND_ID)
        {
            addBodyToPersistentIsland(persistentIslands[static_cast<size_t>(targetId)], body);
        }
    }

    // Re-home contacts preserving relative order.
    for (size_t i = 0; i < remainingContacts.size(); ++i)
    {
        ColliderPair *pair = remainingContacts[i];
        const int32_t comp = contactComponents[i];
        const int32_t targetId =
            comp >= 0 ? componentIslandIds[static_cast<size_t>(comp)] : ColliderPair::INVALID_ISLAND_ID;
        if (targetId != ColliderPair::INVALID_ISLAND_ID)
        {
            PersistentIsland &target = persistentIslands[static_cast<size_t>(targetId)];
            pair->solverIslandId = targetId;
            pair->solverIslandContactIndex = static_cast<uint32_t>(target.contacts.size());
            target.contacts.push_back(pair);
            if (hadSleeping)
            {
                const auto [rbA, rbB] = pairRigidbodies(pair);
                if (hasSleepingBody(rbA, rbB))
                {
                    target.hasSleepingEndpoint = true;
                }
            }
        }
        else
        {
            pair->clearIslandState();
        }
    }

    for (int32_t targetId : componentIslandIds)
    {
        if (targetId != ColliderPair::INVALID_ISLAND_ID)
        {
            setPersistentIslandActive(persistentIslands[static_cast<size_t>(targetId)], true);
        }
    }

    if (!reusedPrimary)
    {
        recyclePersistentIsland(islandId);
    }
}

void PhysicsManager::splitPersistentIsland(int32_t islandId)
{
    PersistentIsland &island = scratch->persistentIslands[static_cast<size_t>(islandId)];
    island.splitQueued = false;
    if (island.id == ColliderPair::INVALID_ISLAND_ID || !island.maySplit)
    {
        return;
    }
    island.maySplit = false;

    if (island.bodies.size() <= 1 || island.contacts.empty())
    {
        if (island.contacts.empty() && island.id != ColliderPair::INVALID_ISLAND_ID)
        {
            recyclePersistentIsland(islandId);
        }
        return;
    }

    const int32_t componentCount = findIslandComponents(island);
    if (componentCount > 1)
    {
        partitionIslandByComponents(islandId, componentCount);
    }
}

void PhysicsManager::splitDirtyIslands()
{
    if (dirtySplitIslandIds.empty())
    {
        return;
    }
    auto &persistentIslands = scratch->persistentIslands;
    size_t keepCount = 0;
    const size_t count = dirtySplitIslandIds.size();
    for (size_t i = 0; i < count; ++i)
    {
        const int32_t islandId = dirtySplitIslandIds[i];
        PersistentIsland &island = persistentIslands[static_cast<size_t>(islandId)];
        if (island.id == ColliderPair::INVALID_ISLAND_ID || !island.maySplit)
        {
            island.splitQueued = false;
            continue;
        }
        if (solverStep < island.splitCooldownUntilStep)
        {
            dirtySplitIslandIds[keepCount++] = islandId;
            continue;
        }
        splitPersistentIsland(islandId);
    }
    dirtySplitIslandIds.resize(keepCount);
}

void PhysicsManager::wakePersistentIslandEndpoints()
{
    auto &persistentIslands = scratch->persistentIslands;
    auto &wakeQueue = scratch->wakeQueue;
    wakeQueue.clear();
    const auto enqueueWake = [&](Rigidbody *body) {
        if (body != nullptr && body->getBodyType() == BodyType::DYNAMIC && body->getIsSleeping())
        {
            body->wakeUp();
            wakeQueue.push_back(body);
        }
    };

    for (int32_t islandId : activeIslandIds)
    {
        PersistentIsland &island = persistentIslands[static_cast<size_t>(islandId)];
        if (!island.hasSleepingEndpoint)
        {
            continue;
        }
        bool stillHasSleeping = false;
        for (ColliderPair *pair : island.contacts)
        {
            if (pair->getCollision() == nullptr)
            {
                continue;
            }
            const auto [rbA, rbB] = pairRigidbodies(pair);
            if (rbA == nullptr || rbB == nullptr)
            {
                continue;
            }
            if (rbA->getIsSleeping() && hasWakeMotion(rbB))
            {
                enqueueWake(rbA);
            }
            if (rbB->getIsSleeping() && hasWakeMotion(rbA))
            {
                enqueueWake(rbB);
            }
            stillHasSleeping |= rbA->getIsSleeping() || rbB->getIsSleeping();
        }
        island.hasSleepingEndpoint = stillHasSleeping;
    }

    // Transitively wake connected sleeping dynamic bodies in the same frame so downstream sleepers
    // do not act as static walls during this step's solve.
    for (size_t head = 0; head < wakeQueue.size(); ++head)
    {
        Rigidbody *woken = wakeQueue[head];
        GameObject *owner = woken->getGameObject();
        Collider *collider = owner != nullptr ? owner->getComponent<Collider>() : nullptr;
        if (collider == nullptr)
        {
            continue;
        }
        auto *pairs = grid.getTouchingPairs(collider);
        if (pairs == nullptr)
        {
            continue;
        }
        for (ColliderPair *pair : *pairs)
        {
            const Collision *collision = pair->getCollision();
            if (collision == nullptr || collision->getResolutionType() != Collision::DYNAMIC)
            {
                continue;
            }
            const Collider *otherCollider = pair->getObjectA() == collider ? pair->getObjectB() : pair->getObjectA();
            enqueueWake(otherCollider->getAttachedRigidbody());
        }
    }
}
