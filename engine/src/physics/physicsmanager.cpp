#include "physics/physicsmanager.h"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <exception>
#include <tuple>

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

// ============================================================================
// Lifecycle & Worker Detection
// ============================================================================

size_t PhysicsManager::parallelPhysicsWorkerCount() noexcept {
    const size_t allowed =
        tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism);
    if (allowed <= 1) {
        return allowed;
    }
    return std::min(allowed, static_cast<size_t>(tbb::this_task_arena::max_concurrency()));
}

bool PhysicsManager::hasParallelPhysicsWorkers() noexcept {
    return parallelPhysicsWorkerCount() > 1;
}

PhysicsManager::PhysicsManager()
    : colliderComponents(),
      pendingPhysicsEvents(),
      scratch(std::make_unique<platformator_detail::PhysicsScratch>()),
      grid(this),
      gravityVector(GRAVITY_VECTOR_X, GRAVITY_VECTOR_Y),
      gravityVectorNormalized(gravityVector.normalized()) {}

PhysicsManager::~PhysicsManager() = default;

// ============================================================================
// Body Movement Commit & Transform Publication
// ============================================================================

uint8_t PhysicsManager::integrateAndClassifyBody(Rigidbody* body, bool isDynamic, double timeDelta,
                                                 bool hasSolverDeltas,
                                                 Collider*& outFastCollider) const {
    outFastCollider = nullptr;
    uint8_t changes = 0;
    if (isDynamic) {
        const auto& solverBodyDeltas = scratch->solverBodyDeltas;
        const uint32_t awakeIndex = body->activeBodyIndex;
        if (hasSolverDeltas && awakeIndex < solverBodyDeltas.size() &&
            solverBodyDeltas[awakeIndex].step == solverStep) {
            const SolverBodyDelta& delta = solverBodyDeltas[awakeIndex];
            changes = body->integrateDelta(delta.dx, delta.dy, delta.dAngle);
        } else {
            body->integrateForces(timeDelta, gravityVector);
            changes = body->integrateLocal(timeDelta);
        }
    } else {
        changes = body->integrateLocal(timeDelta);
    }
    if (changes == 0) {
        return 0;
    }

    GameObject* object = body->getGameObject();
    if (object->parent == nullptr && object->children.empty() &&
        object->transformQueueIndex == SIZE_MAX) {
        const bool translated = (changes & MOVED_TRANSLATED) != 0;
        const bool rotated = (changes & MOVED_ROTATED) != 0;
        bool worldChanged = false;
        if (translated) {
            worldChanged = object->worldPosition != object->position;
            object->worldPosition = object->position;
            object->worldDirty = false;
        }
        const uint8_t flags = static_cast<uint8_t>(changes | MOVED_FAST_ROOT_LEAF);
        if (worldChanged || rotated) {
            if (auto* collider = object->getComponent<Collider>();
                collider && (worldChanged || collider->rotationAffectsGeometry())) {
                collider->dirty |= Collider::Geometry;
                if (collider->getIsRegisteredInPhysicsManager()) {
                    outFastCollider = collider;
                }
            }
        }
        return flags;
    }
    return changes;
}

void PhysicsManager::finishMovedBody(Rigidbody* body, uint8_t flags, Collider* fastCollider,
                                     GameManager& manager, bool& checkSpriteMovement) {
    if (flags == 0) {
        return;
    }
    GameObject* object = body->getGameObject();
    if (checkSpriteMovement) {
        manager.invalidateSpriteVisibility(*object);
        checkSpriteMovement = !manager.getWindow()->isSpriteVisibilityDirty();
    }
    const bool translated = (flags & MOVED_TRANSLATED) != 0;
    const bool rotated = (flags & MOVED_ROTATED) != 0;
    if ((flags & MOVED_FAST_ROOT_LEAF) != 0) {
        if (translated) {
            PLATFORMATOR_WORK_ADD(transformVisits, 1);
        }
        if (fastCollider != nullptr) {
            PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
            grid.queueSyncCollider(fastCollider);
        }
        return;
    }
    if (translated) {
        // Mark hierarchies after workers join so moving ancestors and descendants stay disjoint.
        object->noteLargeLocalPosition();
        object->markWorldPositionDirty();
        manager.queueTransform(object);
    } else if (rotated) {
        object->updateColliderForRotation();
    }
}

void PhysicsManager::commitMovedBodies(double timeDelta) {
    const size_t totalMoving = awakeDynamicBodies.size() + movingKinematicBodies.size();
    PLATFORMATOR_WORK_ADD(movingBodies, totalMoving);
    if (totalMoving == 0) {
        return;
    }

    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    bool checkSpriteMovement = !manager.getWindow()->isSpriteVisibilityDirty();
    const bool hasSolverDeltas = !activeIslandIds.empty();

    if (totalMoving < BODY_INTEGRATION_PARALLEL_THRESHOLD || !hasParallelPhysicsWorkers()) {
        for (auto* body : awakeDynamicBodies) {
            Collider* fastCollider = nullptr;
            const uint8_t flags =
                integrateAndClassifyBody(body, true, timeDelta, hasSolverDeltas, fastCollider);
            finishMovedBody(body, flags, fastCollider, manager, checkSpriteMovement);
        }
        for (auto* body : movingKinematicBodies) {
            Collider* fastCollider = nullptr;
            const uint8_t flags =
                integrateAndClassifyBody(body, false, timeDelta, hasSolverDeltas, fastCollider);
            finishMovedBody(body, flags, fastCollider, manager, checkSpriteMovement);
        }
        return;
    }

    auto& moveScratch = scratch->move;
    moveScratch.bodyChanges.resize(totalMoving);
    moveScratch.fastColliders.resize(totalMoving);
    const size_t awakeCount = awakeDynamicBodies.size();
    platformator_detail::parallelForIsolated(
        tbb::blocked_range<size_t>(0, totalMoving, 64), [&](const auto& range) {
            for (size_t i = range.begin(); i != range.end(); ++i) {
                const bool isDynamic = i < awakeCount;
                auto* body =
                    isDynamic ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
                moveScratch.bodyChanges[i] = integrateAndClassifyBody(
                    body, isDynamic, timeDelta, hasSolverDeltas, moveScratch.fastColliders[i]);
            }
        });

    for (size_t i = 0; i < totalMoving; ++i) {
        if (moveScratch.bodyChanges[i] == 0) {
            continue;
        }
        auto* body = i < awakeCount ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
        finishMovedBody(body, moveScratch.bodyChanges[i], moveScratch.fastColliders[i], manager,
                        checkSpriteMovement);
    }
}

// ============================================================================
// Component Registration, Grid Access & World Reset
// ============================================================================

const Grid& PhysicsManager::getGrid() const {
    return grid;
}

const std::vector<Collider*>& PhysicsManager::getColliders() const {
    return colliderComponents;
}

void PhysicsManager::addRigidBodyComponent(Rigidbody* rigidBodyComponent) {
    assert(rigidBodyComponent != nullptr && rigidBodyComponent->getGameObject() != nullptr);
    queueBodyParticipationChange(rigidBodyComponent);
    if (auto* collider = rigidBodyComponent->getGameObject()->getComponent<Collider>();
        collider != nullptr && collider->getIsRegisteredInPhysicsManager()) {
        collider->invalidateResponse();
    }
}

void PhysicsManager::addColliderComponent(Collider* colliderComponent) {
    assert(colliderComponent != nullptr && !colliderComponent->getIsRegisteredInPhysicsManager());
    grid.queueAddCollider(colliderComponent);
    membership(colliderComponents, colliderComponent, &Collider::physicsManagerIndex, true);
    if (colliderComponent->getIsRegisteredInGrid()) {
        colliderComponent->invalidateResponse();
    }
}

void PhysicsManager::queueColliderSync(Collider* colliderComponent) {
    grid.queueSyncCollider(colliderComponent);
}

void PhysicsManager::removeRigidBodyComponent(Rigidbody* rigidBodyComponent) {
    assert(rigidBodyComponent != nullptr && rigidBodyComponent->getGameObject() != nullptr);
    if (auto* collider = rigidBodyComponent->getGameObject()->getComponent<Collider>();
        collider != nullptr && collider->getAttachedRigidbody() == rigidBodyComponent) {
        // Clear the pair's support bits. The departing body's counters are reset below.
        detachColliderSupport(collider, nullptr);
        if (collider->getIsRegisteredInPhysicsManager()) {
            collider->invalidateResponse();
        }
    }
    rigidBodyComponent->supportContactCount = 0;
    cancelBodyParticipationChange(rigidBodyComponent);
    reconcileBodyParticipation(rigidBodyComponent);
}

void PhysicsManager::removeColliderComponent(Collider* colliderComponent) {
    assert(colliderComponent != nullptr && colliderComponent->getIsRegisteredInPhysicsManager());
    grid.queueRemoveCollider(colliderComponent);
    membership(colliderComponents, colliderComponent, &Collider::physicsManagerIndex, false);
}

void PhysicsManager::flushPendingColliderOperations() {
    if (grid.hasPendingOperations() || !pendingColliderResponses.empty()) {
        PLATFORMATOR_BENCH_SCOPE(DeferredGridFlush);
        grid.flushPendingCellUpdates();
        flushColliderResponses();
    }
    reconcileChangedBodies();
}

void PhysicsManager::flushRetiredColliders() {
    if (grid.hasPendingRetirements()) {
        PLATFORMATOR_BENCH_SCOPE(DeferredGridFlush);
        grid.flushRetiredColliders();
    }
    flushColliderResponses();
    reconcileChangedBodies();
}

void PhysicsManager::synchronizeCollisions(CollisionPhase phase) {
    platformator_detail::RuntimeAccess::gameManager().synchronizeTransforms();
    if (grid.hasPendingOperations()) {
        broadPhase();
    } else {
        flushColliderResponses();
    }

    // Setup can leave pairs pending even when there is no new grid work.
    const size_t pairs = grid.getPendingNarrowPhasePairs()->size();
    if (pairs != 0) {
        if (phase == CollisionPhase::PreSolve) {
            PLATFORMATOR_WORK_ADD(preSolveGeometryPairs, pairs);
            PLATFORMATOR_BENCH_ADD_COUNTER(PreSolveGeometryPairs, pairs);
        } else if (phase == CollisionPhase::KinematicCorrection) {
            PLATFORMATOR_WORK_ADD(kinematicCorrectionGeometryPairs, pairs);
            PLATFORMATOR_BENCH_ADD_COUNTER(KinematicCorrectionGeometryPairs, pairs);
        } else {
            PLATFORMATOR_WORK_ADD(postSolveGeometryPairs, pairs);
            PLATFORMATOR_BENCH_ADD_COUNTER(PostSolveGeometryPairs, pairs);
        }
        narrowPhase();
    }
    reconcileChangedBodies();
}

void PhysicsManager::prepareForSolve() {
    // A pending wake can reactivate a contact. Apply edits before solving even in a sleeping world.
    synchronizeCollisions(CollisionPhase::PreSolve);
    advanceEventStage();
}

void PhysicsManager::checkForCollisions() {
    synchronizeCollisions(CollisionPhase::PostSolve);
    // End-of-physics snapshots must also be recorded on steps with empty queues.
    PLATFORMATOR_BENCH_SET_COUNTER(OccupiedCellCount, grid.getCells().size());
    PLATFORMATOR_BENCH_SET_COUNTER(CandidatePairCount, grid.getCandidatePairCount());
    PLATFORMATOR_BENCH_SET_COUNTER(ActiveCollisionCount, activeContactCount);
}

void PhysicsManager::resetBodyState(Rigidbody* body) noexcept {
    if (body == nullptr) {
        return;
    }
    body->activeBodyIndex = Rigidbody::INVALID_INDEX;
    body->activeBodyList = Rigidbody::ActiveList::NONE;
    body->participationQueueIndex = Rigidbody::INVALID_INDEX;
    body->supportContactCount = 0;
    body->solverIslandId = ColliderPair::INVALID_ISLAND_ID;
    body->solverIslandBodyIndex = Rigidbody::INVALID_INDEX;
    body->solverColorMask = 0;
}

void PhysicsManager::clearAll() {
    for (const auto* list : {&awakeDynamicBodies, &movingKinematicBodies, &pendingBodyChanges}) {
        for (Rigidbody* body : *list) {
            resetBodyState(body);
        }
    }
    for (Collider* collider : colliderComponents) {
        resetBodyState(collider->getAttachedRigidbody());
        collider->physicsManagerIndex = Collider::INVALID_INDEX;
    }
    for (const auto& island : scratch->persistentIslands) {
        for (Rigidbody* body : island.bodies) {
            resetBodyState(body);
        }
    }
    for (Collider* collider : pendingColliderResponses) {
        collider->setFlag(ColliderFlags::RESPONSE_QUEUED, false);
    }

    grid.clearAll();
    awakeDynamicBodies.clear();
    movingKinematicBodies.clear();
    pendingBodyChanges.clear();
    colliderComponents.clear();
    pendingColliderResponses.clear();
    activeContactCount = 0;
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

bool PhysicsManager::hasPotentialEventListener(const Collider* collider) noexcept {
    if (collider == nullptr || !collider->getIsCallbackEligible()) {
        return false;
    }
    const auto* owner = collider->getGameObject();
    return owner != nullptr && owner->getComponent<ScriptComponent>() != nullptr;
}

void PhysicsManager::recordContactTransition(PhysicsEvent::EventType type, const ColliderPair* pair,
                                             const Collision* collision) {
    if (type == PhysicsEvent::COLLISION_ENTER) {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionEnterEventCount, 1);
    } else {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionExitEventCount, 1);
    }

    if (!hasPotentialEventListener(pair->getObjectA()) &&
        !hasPotentialEventListener(pair->getObjectB())) {
        return;
    }

    pendingPhysicsEvents.push_back(
        PhysicsEvent{type, currentEventStage, pair->getObjectA(), pair->getObjectB(),
                     collision ? std::optional<Collision>(*collision) : std::nullopt});
    PLATFORMATOR_WORK_ADD(contactEventRecords, 1);
}

const std::vector<PhysicsEvent>& PhysicsManager::getPendingPhysicsEvents() const {
    return pendingPhysicsEvents;
}

void PhysicsManager::clearPendingPhysicsEvents() {
    pendingPhysicsEvents.clear();
    currentEventStage = 0;
}

bool PhysicsManager::hasEligibleListener(const Collider* collider) noexcept {
    if (!collider->getIsCallbackEligible()) {
        return false;
    }
    const auto* script = collider->getGameObject()->getComponent<ScriptComponent>();
    return script != nullptr && script->getIsCallbackEligible();
}

void PhysicsManager::deliverPhysicsEvent(const PhysicsEvent& event, Collider* receiver,
                                         Collider* other, double timeDelta,
                                         std::exception_ptr& error) {
    try {
        if (event.type == PhysicsEvent::COLLISION_ENTER) {
            receiver->triggerCollisionEnter(event.collision ? &*event.collision : nullptr, other,
                                            timeDelta);
        } else {
            receiver->triggerCollisionExit(other, timeDelta);
        }
    } catch (...) {
        if (!error) {
            error = std::current_exception();
        }
    }
}

void PhysicsManager::handlePendingPhysicsEvents(double timeDelta) {
    if (pendingPhysicsEvents.empty()) {
        return;
    }

    std::vector<PhysicsEvent> events;
    events.swap(pendingPhysicsEvents);
    currentEventStage = 0;

    auto& sortKeys = scratch->eventSortKeys;
    sortKeys.clear();
    for (size_t i = 0; i < events.size(); ++i) {
        const PhysicsEvent& event = events[i];
        if (!hasEligibleListener(event.colliderA) && !hasEligibleListener(event.colliderB)) {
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

    std::sort(
        sortKeys.begin(), sortKeys.end(),
        [&events](const platformator_detail::EventSortKey& a,
                  const platformator_detail::EventSortKey& b) {
            if (a.stageFamily != b.stageFamily) {
                return a.stageFamily < b.stageFamily;
            }
            if (a.slotA != b.slotA) {
                return a.slotA < b.slotA;
            }
            if (a.slotB != b.slotB) {
                return a.slotB < b.slotB;
            }
            const PhysicsEvent& evA = events[a.index];
            const PhysicsEvent& evB = events[b.index];
            return std::tuple{evA.colliderA->getHandle(), evA.colliderB->getHandle(), a.index} <
                   std::tuple{evB.colliderA->getHandle(), evB.colliderB->getHandle(), b.index};
        });

    std::exception_ptr error;
    for (const auto& entry : sortKeys) {
        const PhysicsEvent& event = events[entry.index];
        deliverPhysicsEvent(event, event.colliderA, event.colliderB, timeDelta, error);
        deliverPhysicsEvent(event, event.colliderB, event.colliderA, timeDelta, error);
    }
    sortKeys.clear();
    if (pendingPhysicsEvents.empty()) {
        events.clear();
        pendingPhysicsEvents.swap(events);
    }
    if (error) {
        std::rethrow_exception(error);
    }
}

const Eigen::Vector2f& PhysicsManager::getGravityVector() const {
    return gravityVector;
}

const Eigen::Vector2f& PhysicsManager::getGravityVectorNormalized() const {
    return gravityVectorNormalized;
}

std::optional<platformator::RaycastHit> PhysicsManager::raycast(const Eigen::Vector2f& origin,
                                                                const Eigen::Vector2f& direction,
                                                                float maxDistance,
                                                                uint64_t collisionMask,
                                                                bool includeTriggers) const {
    platformator::RaycastHit hit;
    if (!raycast(origin, direction, maxDistance, hit, collisionMask, includeTriggers)) {
        return std::nullopt;
    }
    return hit;
}

bool PhysicsManager::raycast(const Eigen::Vector2f& origin, const Eigen::Vector2f& direction,
                             float maxDistance, platformator::RaycastHit& outHit,
                             uint64_t collisionMask, bool includeTriggers) const {
    return physics_raycast::raycastClosest(grid, origin, direction, maxDistance, outHit,
                                           collisionMask, includeTriggers);
}

std::vector<platformator::RaycastHit> PhysicsManager::raycastAll(const Eigen::Vector2f& origin,
                                                                 const Eigen::Vector2f& direction,
                                                                 float maxDistance,
                                                                 uint64_t collisionMask,
                                                                 bool includeTriggers) const {
    return physics_raycast::raycastAll(grid, origin, direction, maxDistance, collisionMask,
                                       includeTriggers);
}
