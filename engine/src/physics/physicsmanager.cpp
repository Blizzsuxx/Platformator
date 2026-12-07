#include "physics/physicsmanager.h"

#include "benchmark/benchmark.h"
#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/membership.h"
#include "core/runtimeaccess.h"
#include "physics/physicsraycast.h"
#include "physics/physicssolvertypes.h"
#include "physics/physicstaskcontext.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <exception>
#include <tuple>

// ============================================================================
// Lifecycle & Worker Detection
// ============================================================================

size_t PhysicsManager::parallelPhysicsWorkerCount() noexcept
{
    const size_t allowed = tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism);
    if (allowed <= 1)
    {
        return allowed;
    }
    return std::min(allowed, static_cast<size_t>(tbb::this_task_arena::max_concurrency()));
}

bool PhysicsManager::hasParallelPhysicsWorkers() noexcept
{
    return parallelPhysicsWorkerCount() > 1;
}

PhysicsManager::PhysicsManager()
    : colliderComponents(), pendingPhysicsEvents(),
      scratch(std::make_unique<platformator_detail::PhysicsScratch>()), grid(this),
      gravityVector(GRAVITY_VECTOR_X, GRAVITY_VECTOR_Y), gravityVectorNormalized(gravityVector.normalized())
{
}

PhysicsManager::~PhysicsManager() = default;

// ============================================================================
// Body Movement Commit & Transform Publication
// ============================================================================

uint8_t PhysicsManager::integrateAndClassifyBody(Rigidbody *body, bool isDynamic, double timeDelta,
                                                 bool hasSolverDeltas, Collider *&outFastCollider) const
{
    outFastCollider = nullptr;
    uint8_t changes = 0;
    if (isDynamic)
    {
        const auto &solverBodyDeltas = scratch->solverBodyDeltas;
        const uint32_t awakeIndex = body->activeBodyIndex;
        if (hasSolverDeltas && awakeIndex < solverBodyDeltas.size() &&
            solverBodyDeltas[awakeIndex].step == solverStep)
        {
            const SolverBodyDelta &delta = solverBodyDeltas[awakeIndex];
            changes = body->integrateDelta(delta.dx, delta.dy, delta.dAngle);
        }
        else
        {
            body->integrateForces(timeDelta, gravityVector);
            changes = body->integrateLocal(timeDelta);
        }
    }
    else
    {
        changes = body->integrateLocal(timeDelta);
    }
    if (changes == 0)
    {
        return 0;
    }

    GameObject *object = body->getGameObject();
    if (object->parent == nullptr && object->children.empty() && object->transformQueueIndex == SIZE_MAX)
    {
        const bool translated = (changes & MOVED_TRANSLATED) != 0;
        const bool rotated = (changes & MOVED_ROTATED) != 0;
        bool worldChanged = false;
        if (translated)
        {
            worldChanged = object->worldPosition != object->position;
            object->worldPosition = object->position;
            object->immediateWorldPosition = object->position;
        }
        uint8_t flags = static_cast<uint8_t>(changes | MOVED_FAST_ROOT_LEAF);
        if (worldChanged || rotated)
        {
            flags |= MOVED_NEED_PUBLISH;
            if (auto *collider = object->getComponent<Collider>())
            {
                collider->dirty |= Collider::Geometry;
                if (collider->getIsRegisteredInPhysicsManager())
                {
                    outFastCollider = collider;
                }
            }
        }
        return flags;
    }
    return changes;
}

void PhysicsManager::finishMovedBody(Rigidbody *body, uint8_t flags, Collider *fastCollider, GameManager &manager,
                                     bool &checkSpriteMovement)
{
    if (flags == 0)
    {
        return;
    }
    GameObject *object = body->getGameObject();
    if (checkSpriteMovement)
    {
        manager.invalidateSpriteVisibility(*object);
        checkSpriteMovement = !manager.getWindow()->isSpriteVisibilityDirty();
    }
    const bool translated = (flags & MOVED_TRANSLATED) != 0;
    const bool rotated = (flags & MOVED_ROTATED) != 0;
    if ((flags & MOVED_FAST_ROOT_LEAF) != 0)
    {
        if (translated)
        {
            PLATFORMATOR_WORK_ADD(transformVisits, 1);
        }
        if ((flags & MOVED_NEED_PUBLISH) != 0 && fastCollider != nullptr)
        {
            PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
            grid.queueSyncCollider(fastCollider);
        }
        return;
    }
    const bool handledBySubtreeSync = translated && object->parent == nullptr && object->position != object->worldPosition;
    if (rotated && !handledBySubtreeSync)
    {
        object->updateCollider();
    }
    if (translated)
    {
        // The manager synchronizes this batch before any callbacks or reads.
        manager.queueTransform(object);
    }
}

void PhysicsManager::commitMovedBodies(double timeDelta)
{
    const size_t totalMoving = awakeDynamicBodies.size() + movingKinematicBodies.size();
    PLATFORMATOR_WORK_ADD(movingBodies, totalMoving);
    if (totalMoving == 0)
    {
        return;
    }

    auto &manager = platformator_detail::RuntimeAccess::gameManager();
    bool checkSpriteMovement = !manager.getWindow()->isSpriteVisibilityDirty();
    const bool hasSolverDeltas = !activeIslandIds.empty();

    if (totalMoving < BODY_INTEGRATION_PARALLEL_THRESHOLD || !hasParallelPhysicsWorkers())
    {
        for (auto *body : awakeDynamicBodies)
        {
            Collider *fastCollider = nullptr;
            const uint8_t flags = integrateAndClassifyBody(body, true, timeDelta, hasSolverDeltas, fastCollider);
            finishMovedBody(body, flags, fastCollider, manager, checkSpriteMovement);
        }
        for (auto *body : movingKinematicBodies)
        {
            Collider *fastCollider = nullptr;
            const uint8_t flags = integrateAndClassifyBody(body, false, timeDelta, hasSolverDeltas, fastCollider);
            finishMovedBody(body, flags, fastCollider, manager, checkSpriteMovement);
        }
        return;
    }

    auto &moveScratch = scratch->move;
    moveScratch.bodyChanges.resize(totalMoving);
    moveScratch.fastColliders.resize(totalMoving);
    const size_t awakeCount = awakeDynamicBodies.size();
    platformator_detail::parallelForIsolated(tbb::blocked_range<size_t>(0, totalMoving, 64), [&](const auto &range) {
        for (size_t i = range.begin(); i != range.end(); ++i)
        {
            const bool isDynamic = i < awakeCount;
            auto *body = isDynamic ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
            moveScratch.bodyChanges[i] =
                integrateAndClassifyBody(body, isDynamic, timeDelta, hasSolverDeltas, moveScratch.fastColliders[i]);
        }
    });

    for (size_t i = 0; i < totalMoving; ++i)
    {
        if (moveScratch.bodyChanges[i] == 0)
        {
            continue;
        }
        auto *body = i < awakeCount ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
        finishMovedBody(body, moveScratch.bodyChanges[i], moveScratch.fastColliders[i], manager, checkSpriteMovement);
    }
}

// ============================================================================
// Component Registration, Grid Access & World Reset
// ============================================================================

const Grid &PhysicsManager::getGrid() const
{
    return grid;
}

const std::vector<Collider *> &PhysicsManager::getColliders() const
{
    return colliderComponents;
}

void PhysicsManager::addRigidBodyComponent(Rigidbody *rigidBodyComponent)
{
    if (rigidBodyComponent == nullptr)
    {
        return;
    }

    auto *collider = rigidBodyComponent->getGameObject()->getComponent<Collider>();
    const bool refreshCollider = collider != nullptr && collider->getIsRegisteredInPhysicsManager();
    queueBodyParticipationChange(rigidBodyComponent);
    if (refreshCollider)
    {
        collider->invalidateResponse();
    }
}

void PhysicsManager::addColliderComponent(Collider *colliderComponent)
{
    if (colliderComponent == nullptr || colliderComponent->getIsRegisteredInPhysicsManager())
    {
        return;
    }

    grid.queueAddCollider(colliderComponent);
    membership(colliderComponents, colliderComponent, &Collider::physicsManagerIndex, true);
}

void PhysicsManager::queueColliderSync(Collider *colliderComponent)
{
    grid.queueSyncCollider(colliderComponent);
}

void PhysicsManager::removeRigidBodyComponent(Rigidbody *rigidBodyComponent)
{
    if (rigidBodyComponent == nullptr)
    {
        return;
    }

    if (auto *owner = rigidBodyComponent->getGameObject())
    {
        if (auto *collider = owner->getComponent<Collider>();
            collider != nullptr && collider->getAttachedRigidbody() == rigidBodyComponent)
        {
            detachColliderSupport(collider, rigidBodyComponent);
            if (collider->getIsRegisteredInPhysicsManager())
            {
                collider->invalidateResponse();
            }
        }
    }
    cancelSupportDelta(rigidBodyComponent);
    cancelBodyParticipationChange(rigidBodyComponent);
    reconcileBodyParticipation(rigidBodyComponent);
}

void PhysicsManager::removeColliderComponent(Collider *colliderComponent)
{
    if (colliderComponent == nullptr || !colliderComponent->getIsRegisteredInPhysicsManager())
    {
        return;
    }

    grid.queueRemoveCollider(colliderComponent);
    membership(colliderComponents, colliderComponent, &Collider::physicsManagerIndex, false);
}

void PhysicsManager::flushPendingColliderOperations()
{
    if (grid.hasPendingOperations() || !pendingColliderResponses.empty())
    {
        PLATFORMATOR_BENCH_SCOPE(DeferredGridFlush);
        grid.flushPendingCellUpdates();
        flushColliderResponses();
    }
    flushSupportDeltas();
}

void PhysicsManager::flushRetiredColliders()
{
    if (grid.hasPendingRetirements())
    {
        PLATFORMATOR_BENCH_SCOPE(DeferredGridFlush);
        grid.flushRetiredColliders();
    }
    if (!pendingColliderResponses.empty())
    {
        flushColliderResponses();
    }
    flushSupportDeltas();
}

void PhysicsManager::prepareForSolve()
{
    auto &manager = platformator_detail::RuntimeAccess::gameManager();
    if (!grid.getPendingNarrowPhasePairs()->empty() &&
        (!manager.dirtyTransforms.empty() || grid.hasPendingOperations()))
    {
        // Idle setup added overlapping colliders and then moved them before the first step.
        manager.synchronizeTransforms();
        checkForCollisions();
        advanceEventStage();
        return;
    }
    if (grid.hasPendingRetirements())
    {
        grid.flushRetiredColliders();
    }
    if (!pendingColliderResponses.empty())
    {
        flushColliderResponses();
    }
    flushSupportDeltas();
    if (!grid.getPendingNarrowPhasePairs()->empty())
    {
        narrowPhase();
    }
    advanceEventStage();
}

void PhysicsManager::resetBodyState(Rigidbody *body) noexcept
{
    if (body == nullptr)
    {
        return;
    }
    body->activeBodyIndex = Rigidbody::INVALID_INDEX;
    body->activeBodyList = Rigidbody::ActiveList::NONE;
    body->sleepCandidateIndex = Rigidbody::INVALID_INDEX;
    body->participationQueueIndex = Rigidbody::INVALID_INDEX;
    body->supportDeltaIndex = Rigidbody::INVALID_INDEX;
    body->supportDelta = 0;
    body->supportContactCount = 0;
    body->solverIslandId = ColliderPair::INVALID_ISLAND_ID;
    body->solverIslandBodyIndex = Rigidbody::INVALID_INDEX;
    body->solverColorMask = 0;
}

void PhysicsManager::clearAll()
{
    for (const auto *list : {&awakeDynamicBodies, &movingKinematicBodies, &pendingBodyChanges, &supportDeltaBodies})
    {
        for (Rigidbody *body : *list)
        {
            resetBodyState(body);
        }
    }
    for (Collider *collider : colliderComponents)
    {
        resetBodyState(collider->getAttachedRigidbody());
        collider->physicsManagerIndex = Collider::INVALID_INDEX;
    }
    for (const auto &island : scratch->persistentIslands)
    {
        for (Rigidbody *body : island.bodies)
        {
            resetBodyState(body);
        }
    }
    for (Collider *collider : pendingColliderResponses)
    {
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, false);
    }

    grid.clearAll();
    awakeDynamicBodies.clear();
    movingKinematicBodies.clear();
    sleepCandidates.clear();
    pendingBodyChanges.clear();
    colliderComponents.clear();
    pendingColliderResponses.clear();
    activeContactCount = 0;
    supportDeltaBodies.clear();
    clearPendingPhysicsEvents();

    freeIslandIds.clear();
    activeIslandIds.clear();
    dirtySplitIslandIds.clear();
    kinematicSolverPairs.clear();

    scratch->clear();
    solverStep = 0;
}

// ============================================================================
// Physics Events & Gravity
// ============================================================================

bool PhysicsManager::hasPotentialEventListener(const Collider *collider) noexcept
{
    if (collider == nullptr || !collider->getIsCallbackEligible())
    {
        return false;
    }
    const auto *owner = collider->getGameObject();
    return owner != nullptr && owner->getComponent<ScriptComponent>() != nullptr;
}

void PhysicsManager::recordContactTransition(PhysicsEvent::EventType type, const ColliderPair *pair,
                                             const Collision *collision)
{
    if (type == PhysicsEvent::COLLISION_ENTER)
    {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionEnterEventCount, 1);
    }
    else
    {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionExitEventCount, 1);
    }

    if (!hasPotentialEventListener(pair->getObjectA()) && !hasPotentialEventListener(pair->getObjectB()))
    {
        return;
    }

    pendingPhysicsEvents.push_back(PhysicsEvent{
        type, currentEventStage, pair->getObjectA(), pair->getObjectB(),
        collision ? std::optional<Collision>(*collision) : std::nullopt});
    PLATFORMATOR_WORK_ADD(contactEventRecords, 1);
}

const std::vector<PhysicsEvent> &PhysicsManager::getPendingPhysicsEvents() const
{
    return pendingPhysicsEvents;
}

void PhysicsManager::clearPendingPhysicsEvents()
{
    pendingPhysicsEvents.clear();
    currentEventStage = 0;
}

bool PhysicsManager::hasEligibleListener(const Collider *collider) noexcept
{
    if (!collider->getIsCallbackEligible())
    {
        return false;
    }
    const auto *script = collider->getGameObject()->getComponent<ScriptComponent>();
    return script != nullptr && script->getIsCallbackEligible();
}

void PhysicsManager::deliverPhysicsEvent(const PhysicsEvent &event, Collider *receiver, Collider *other,
                                         double timeDelta, std::exception_ptr &error)
{
    try
    {
        if (event.type == PhysicsEvent::COLLISION_ENTER)
        {
            receiver->triggerCollisionEnter(event.collision ? &*event.collision : nullptr, other, timeDelta);
        }
        else
        {
            receiver->triggerCollisionExit(other, timeDelta);
        }
    }
    catch (...)
    {
        if (!error)
        {
            error = std::current_exception();
        }
    }
}

void PhysicsManager::handlePendingPhysicsEvents(double timeDelta)
{
    if (pendingPhysicsEvents.empty())
    {
        return;
    }

    auto &sortKeys = scratch->eventSortKeys;
    sortKeys.clear();
    const size_t eventCount = pendingPhysicsEvents.size();
    for (size_t i = 0; i < eventCount; ++i)
    {
        const PhysicsEvent &event = pendingPhysicsEvents[i];
        if (!hasEligibleListener(event.colliderA) && !hasEligibleListener(event.colliderB))
        {
            continue;
        }
        const uint16_t family = event.type == PhysicsEvent::COLLISION_EXIT ? 0u : 1u;
        sortKeys.push_back(platformator_detail::EventSortKey{
            event.colliderA->getHandle().slot,
            event.colliderB->getHandle().slot,
            static_cast<uint32_t>(i),
            static_cast<uint16_t>((static_cast<uint16_t>(event.stage) << 1u) | family),
        });
    }

    if (sortKeys.empty())
    {
        clearPendingPhysicsEvents();
        return;
    }

    if (sortKeys.size() > 1)
    {
        std::sort(sortKeys.begin(), sortKeys.end(),
                  [&](const platformator_detail::EventSortKey &a, const platformator_detail::EventSortKey &b) {
                      if (a.stageFamily != b.stageFamily)
                      {
                          return a.stageFamily < b.stageFamily;
                      }
                      if (a.slotA != b.slotA)
                      {
                          return a.slotA < b.slotA;
                      }
                      if (a.slotB != b.slotB)
                      {
                          return a.slotB < b.slotB;
                      }
                      const PhysicsEvent &evA = pendingPhysicsEvents[a.index];
                      const PhysicsEvent &evB = pendingPhysicsEvents[b.index];
                      return std::tuple{evA.colliderA->getHandle(), evA.colliderB->getHandle()} <
                             std::tuple{evB.colliderA->getHandle(), evB.colliderB->getHandle()};
                  });
    }

    std::exception_ptr error;
    for (const auto &entry : sortKeys)
    {
        const PhysicsEvent &event = pendingPhysicsEvents[entry.index];
        deliverPhysicsEvent(event, event.colliderA, event.colliderB, timeDelta, error);
        deliverPhysicsEvent(event, event.colliderB, event.colliderA, timeDelta, error);
    }
    sortKeys.clear();
    clearPendingPhysicsEvents();
    if (error)
    {
        std::rethrow_exception(error);
    }
}

const Eigen::Vector2f &PhysicsManager::getGravityVector() const
{
    return gravityVector;
}

const Eigen::Vector2f &PhysicsManager::getGravityVectorNormalized() const
{
    return gravityVectorNormalized;
}

std::optional<platformator::RaycastHit> PhysicsManager::raycast(const Eigen::Vector2f &origin,
                                                                const Eigen::Vector2f &direction, float maxDistance,
                                                                uint64_t collisionMask, bool includeTriggers) const
{
    platformator::RaycastHit hit;
    if (!raycast(origin, direction, maxDistance, hit, collisionMask, includeTriggers))
    {
        return std::nullopt;
    }
    return hit;
}

bool PhysicsManager::raycast(const Eigen::Vector2f &origin, const Eigen::Vector2f &direction, float maxDistance,
                             platformator::RaycastHit &outHit, uint64_t collisionMask, bool includeTriggers) const
{
    return physics_raycast::raycastClosest(grid, origin, direction, maxDistance, outHit, collisionMask,
                                           includeTriggers);
}

std::vector<platformator::RaycastHit> PhysicsManager::raycastAll(const Eigen::Vector2f &origin,
                                                                 const Eigen::Vector2f &direction, float maxDistance,
                                                                 uint64_t collisionMask, bool includeTriggers) const
{
    return physics_raycast::raycastAll(grid, origin, direction, maxDistance, collisionMask, includeTriggers);
}
