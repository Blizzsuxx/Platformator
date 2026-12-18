#include "physics/physicsmanager.h"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/parallel_for.h>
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
#include "physics/physicssolvertypes.h"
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

uint8_t PhysicsManager::integrateDynamicBody(Rigidbody* body, double timeDelta) const {
    if (const auto* state = scratch->solverBodies.stateFor(body->activeBodyIndex)) {
        return body->integrateDelta(state->dpX, state->dpY, state->dAngle);
    }
    body->integrateForces(timeDelta, gravityVector);
    return body->integrateLocal(timeDelta);
}

PhysicsManager::MovementResult PhysicsManager::prepareBodyMovement(Rigidbody* body,
                                                                   uint8_t changes) {
    if (changes == 0) {
        return {};
    }

    GameObject* object = body->getGameObject();
    if (object->parent != nullptr || !object->children.empty() ||
        object->transformQueueIndex != SIZE_MAX) {
        return {changes, nullptr};
    }

    // Workers can update an isolated object's world pose without touching shared queues.
    const bool translated = (changes & MOVED_TRANSLATED) != 0;
    const bool rotated = (changes & MOVED_ROTATED) != 0;
    bool worldChanged = false;
    if (translated) {
        worldChanged = object->worldPosition != object->position;
        object->worldPosition = object->position;
        object->worldDirty = false;
    }

    MovementResult result{static_cast<uint8_t>(changes | MOVED_FAST_ROOT_LEAF), nullptr};
    if (!worldChanged && !rotated) {
        return result;
    }

    auto* collider = object->getComponent<Collider>();
    if (collider && (worldChanged || collider->rotationAffectsGeometry())) {
        collider->dirty |= Collider::Geometry;
        if (collider->getIsRegisteredInPhysicsManager()) {
            result.colliderToSync = collider;
        }
    }
    return result;
}

void PhysicsManager::publishBodyMovement(Rigidbody* body, MovementResult movement,
                                         GameManager& manager) {
    const auto [flags, colliderToSync] = movement;
    if (flags == 0) {
        return;
    }
    GameObject* object = body->getGameObject();
    manager.invalidateSpriteVisibility(*object);
    const bool translated = (flags & MOVED_TRANSLATED) != 0;
    const bool rotated = (flags & MOVED_ROTATED) != 0;
    if ((flags & MOVED_FAST_ROOT_LEAF) != 0) {
        if (translated) {
            PLATFORMATOR_WORK_ADD(transformVisits, 1);
        }
        if (colliderToSync != nullptr) {
            PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
            grid.queueSyncCollider(colliderToSync);
        }
        return;
    }
    if (translated) {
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

    if (totalMoving < BODY_INTEGRATION_PARALLEL_THRESHOLD || !hasParallelPhysicsWorkers()) {
        const auto commitMovement = [&](Rigidbody* body, uint8_t changes) {
            publishBodyMovement(body, prepareBodyMovement(body, changes), manager);
        };
        for (auto* body : awakeDynamicBodies) {
            commitMovement(body, integrateDynamicBody(body, timeDelta));
        }
        for (auto* body : movingKinematicBodies) {
            commitMovement(body, body->integrateLocal(timeDelta));
        }
        return;
    }

    // Keep flags contiguous so publication can skip unchanged bodies without loading pointers.
    auto& moveScratch = scratch->move;
    moveScratch.bodyChanges.resize(totalMoving);
    moveScratch.fastColliders.resize(totalMoving);
    const size_t awakeCount = awakeDynamicBodies.size();
    tbb::parallel_for(tbb::blocked_range<size_t>(0, totalMoving, 64), [&](const auto& range) {
        for (size_t i = range.begin(); i != range.end(); ++i) {
            const bool isDynamic = i < awakeCount;
            auto* body = isDynamic ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
            const auto changes =
                isDynamic ? integrateDynamicBody(body, timeDelta) : body->integrateLocal(timeDelta);
            const auto movement = prepareBodyMovement(body, changes);
            moveScratch.bodyChanges[i] = movement.changes;
            moveScratch.fastColliders[i] = movement.colliderToSync;
        }
    });

    for (size_t i = 0; i < totalMoving; ++i) {
        if (moveScratch.bodyChanges[i] == 0) {
            continue;
        }
        auto* body = i < awakeCount ? awakeDynamicBodies[i] : movingKinematicBodies[i - awakeCount];
        publishBodyMovement(body, {moveScratch.bodyChanges[i], moveScratch.fastColliders[i]},
                            manager);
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
    indexedAdd(colliderComponents, colliderComponent, &Collider::physicsManagerIndex);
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
    indexedRemove(pendingBodyChanges, rigidBodyComponent, &Rigidbody::participationQueueIndex);
    reconcileBodyParticipation(rigidBodyComponent);
}

void PhysicsManager::removeColliderComponent(Collider* colliderComponent) {
    assert(colliderComponent != nullptr && colliderComponent->getIsRegisteredInPhysicsManager());
    grid.queueRemoveCollider(colliderComponent);
    indexedRemove(colliderComponents, colliderComponent, &Collider::physicsManagerIndex);
}

bool PhysicsManager::hasPendingCommitWork(Grid::ChangeScope scope) const noexcept {
    return !pendingPhysicsEvents.empty() || !pendingColliderResponses.empty() ||
           grid.hasPendingChanges(scope);
}

void PhysicsManager::commitPhysicsChanges(Grid::ChangeScope scope) {
    // Retirement exits follow any step events still queued after a failure.
    advanceEventStage();
    commitGridAndContactChanges(scope);
    reconcileBodyParticipationChanges();
}

void PhysicsManager::commitGridAndContactChanges(Grid::ChangeScope scope) {
#if PLATFORMATOR_ENABLE_BENCHMARKS
    // Preserve the existing timing boundary. Only full commits charge responses to the grid.
    std::optional<platformator_detail::BenchmarkScopeTimer> timer;
    if (grid.hasPendingChanges(scope) ||
        (scope == Grid::ChangeScope::All && !pendingColliderResponses.empty())) {
        timer.emplace(platformator_detail::BenchmarkScopeId::DeferredGridFlush);
    }
#endif
    grid.applyPendingChanges(scope);
#if PLATFORMATOR_ENABLE_BENCHMARKS
    if (scope == Grid::ChangeScope::RetirementsOnly) {
        timer.reset();
    }
#endif
    refreshChangedContactResponses();
}

void PhysicsManager::broadPhase() {
    PLATFORMATOR_BENCH_SCOPE(BroadPhase);

    grid.applyPendingChanges();

    PLATFORMATOR_WORK_ADD(broadPhasePasses, 1);
    PLATFORMATOR_BENCH_ADD_COUNTER(BroadPhasePassCount, 1);
}

void PhysicsManager::synchronizeTransformsAndRefreshCollisions(CollisionPhase phase) {
    platformator_detail::RuntimeAccess::gameManager().synchronizeTransforms();
    refreshCollisions(phase);
}

void PhysicsManager::refreshCollisions(CollisionPhase phase) {
    if (grid.hasPendingChanges()) {
        broadPhase();
    }
    refreshChangedContactResponses();

    // Setup can leave pairs pending even when there is no new grid work.
    if (!grid.getPendingNarrowPhasePairs().empty()) {
        narrowPhase(phase);
    }
    reconcileBodyParticipationChanges();
}

void PhysicsManager::step(double timeDelta) {
    // Pick up changes since the previous step, including user edits to transforms.
    synchronizeTransformsAndRefreshCollisions(CollisionPhase::PreSolve);
    advanceEventStage();

    if (resolveKinematicPairs() == KinematicResolution::PositionChanged) {
        // Corrections can create or separate contacts. Refresh after traversal because
        // this may change kinematicSolverPairs itself.
        synchronizeTransformsAndRefreshCollisions(CollisionPhase::KinematicCorrection);
        advanceEventStage();
    } else {
        // A velocity-only change can still affect participation.
        reconcileBodyParticipationChanges();
    }

    solveDynamics(timeDelta);
    commitMovedBodies(timeDelta);
    // Events and sleeping decisions need contacts at the committed positions.
    synchronizeTransformsAndRefreshCollisions(CollisionPhase::PostSolve);

    // End-of-physics snapshots must also be recorded on steps with empty queues.
    PLATFORMATOR_BENCH_SET_COUNTER(OccupiedCellCount, grid.getCells().size());
    PLATFORMATOR_BENCH_SET_COUNTER(CandidatePairCount, grid.getCandidatePairCount());
    PLATFORMATOR_BENCH_SET_COUNTER(ActiveCollisionCount, activeContactCount);

    updateSleepingStates(timeDelta);
    emitNarrowPhaseDebugDraw();
    PLATFORMATOR_BENCH_SET_COUNTER(AwakeDynamicBodyCount, awakeDynamicBodies.size());
}

void PhysicsManager::resetBodyState(Rigidbody& body) noexcept {
    body.activeBodyIndex = Rigidbody::INVALID_INDEX;
    body.activeBodyList = Rigidbody::ActiveList::NONE;
    body.participationQueueIndex = Rigidbody::INVALID_INDEX;
    body.supportContactCount = 0;
    body.islandId = ColliderPair::INVALID_ISLAND_ID;
    body.islandBodyIndex = Rigidbody::INVALID_INDEX;
    body.solverColorMask = 0;
}

void PhysicsManager::clearAll() {
    // The scene retirement pass has reset every body, including detached components.
    for (Collider* collider : colliderComponents) {
        collider->physicsManagerIndex = Collider::INVALID_INDEX;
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
    pendingPhysicsEvents.clear();
    currentEventStage = 0;

    freeIslandIds.clear();
    activeIslandIds.clear();
    dirtySplitIslandIds.clear();
    kinematicSolverPairs.clear();

    scratch->clear();
}

// ============================================================================
// Physics Events & Gravity
// ============================================================================

namespace {
// Script registration can still be pending when a contact is recorded.
ScriptComponent* collisionListener(const Collider* collider) noexcept {
    if (!collider || !collider->getIsCallbackEligible()) {
        return nullptr;
    }
    const auto* owner = collider->getGameObject();
    return owner ? owner->getComponent<ScriptComponent>() : nullptr;
}

bool hasEligibleListener(const Collider* collider) noexcept {
    const auto* script = collisionListener(collider);
    return script && script->getIsCallbackEligible();
}
}  // namespace

void PhysicsManager::recordContactTransition(PhysicsEvent::EventType type, const ColliderPair* pair,
                                             const Collision* collision) {
    if (type == PhysicsEvent::COLLISION_ENTER) {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionEnterEventCount, 1);
    } else {
        PLATFORMATOR_BENCH_ADD_COUNTER(CollisionExitEventCount, 1);
    }

    if (!collisionListener(pair->getObjectA()) && !collisionListener(pair->getObjectB())) {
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

void PhysicsManager::deliverPhysicsEvent(const PhysicsEvent& event, Collider* receiver,
                                         Collider* other, double timeDelta,
                                         std::exception_ptr& error) {
    // The other endpoint's callback may have removed the collider or replaced its script.
    auto* script = collisionListener(receiver);
    if (!script) {
        return;
    }
    try {
        if (event.type == PhysicsEvent::COLLISION_ENTER) {
            script->dispatchCollisionEnter(event.collision ? &*event.collision : nullptr, other,
                                           timeDelta);
        } else {
            script->dispatchCollisionExit(other, timeDelta);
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

    // Slots cannot be reused until dispatch and retirement finish. Equal endpoint
    // slots therefore identify the same pair, with enqueue order breaking ties.
    std::sort(sortKeys.begin(), sortKeys.end(), [](const auto& a, const auto& b) {
        return std::tie(a.stageFamily, a.slotA, a.slotB, a.index) <
               std::tie(b.stageFamily, b.slotA, b.slotB, b.index);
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
