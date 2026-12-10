#include "platformator/collider.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "core/gamemanager.h"
#include "core/inputvalidation.h"
#include "core/runtimeaccess.h"
#include "platformator/rigidbody.h"
#include "platformator/scriptcomponent.h"

int Collider::computeCellIndex(float projection, float cellSize) {
    const double index = std::floor(projection / static_cast<double>(cellSize));
    // GridCellRange reserves both integer limits and steps past inclusive endpoints.
    if (!(index > std::numeric_limits<int>::min() && index < std::numeric_limits<int>::max())) {
        throw std::out_of_range("Collider projection is outside the supported grid range");
    }
    return static_cast<int>(index);
}

GridCellRange Collider::computeGridCellRange(float minX, float maxX, float minY, float maxY,
                                             float cellSize) {
    return GridCellRange(computeCellIndex(minX, cellSize), computeCellIndex(maxX, cellSize),
                         computeCellIndex(minY, cellSize), computeCellIndex(maxY, cellSize));
}

Eigen::Vector2f Collider::computeOffsetWorldPosition(
    const GameObject* object, const Eigen::Vector2f& basePosition) const noexcept {
    if (offset.x() == 0.0f && offset.y() == 0.0f) {
        return basePosition;
    }
    const float c = object->getCosRotation();
    const float s = object->getSinRotation();
    return basePosition +
           Eigen::Vector2f(offset.x() * c - offset.y() * s, offset.x() * s + offset.y() * c);
}

Collider::Collider(GameObject* gameObject, ComponentType type, ColliderType colliderType)
    : Component(gameObject, type),
      physicsManagerIndex(INVALID_INDEX),
      attachedRigidbody(gameObject ? gameObject->getComponent<Rigidbody>() : nullptr),
      colliderType(colliderType),
      flags(BROADPHASE_SYNC_NEEDED),
      offset(Eigen::Vector2f::Zero()),
      collisionGroup(1),
      collisionMask(1),
      gridCellRange() {
    setHasNonStaticRigidbody(attachedRigidbody != nullptr &&
                             attachedRigidbody->getBodyType() != BodyType::STATIC);
}

Collider::Collider(ComponentType type, ColliderType colliderType)
    : Component(type),
      physicsManagerIndex(INVALID_INDEX),
      colliderType(colliderType),
      flags(BROADPHASE_SYNC_NEEDED),
      offset(Eigen::Vector2f::Zero()),
      collisionGroup(1),
      collisionMask(1),
      gridCellRange() {}

Collider::~Collider() = default;

const Eigen::Vector2f& Collider::getOffset() const {
    return offset;
}

void Collider::setOffset(const Eigen::Vector2f& offset) {
    platformator_detail::finite(offset, "collider.offset");
    if (this->offset == offset) {
        return;
    }
    this->offset = offset;

    notifyShapeChanged(false);
}

void Collider::notifyShapeChanged(bool refreshInertia) {
    if (getGameObject() == nullptr) {
        return;
    }

    if (attachedRigidbody != nullptr) {
        if (refreshInertia) {
            attachedRigidbody->refreshMomentOfInertiaCache();
        }
        attachedRigidbody->wakeUp();
    }

    invalidateFatBounds();
    scheduleSync();
}

Eigen::Vector2f Collider::getWorldPosition() const {
    const GameObject* gameObject = getGameObject();
    if (gameObject == nullptr) {
        return offset;
    }
    return computeOffsetWorldPosition(gameObject, gameObject->getPosition());
}

void Collider::setIsTrigger(const bool isTrigger) {
    if (getIsTrigger() == isTrigger) {
        return;
    }
    setFlag(IS_TRIGGER, isTrigger);
    invalidateResponse();
}

void Collider::scheduleSync() {
    PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
    markDirty(Geometry);
}

void Collider::markDirty(Dirty change) {
    dirty |= change;
    if (getIsRegisteredInPhysicsManager()) {
        platformator_detail::RuntimeAccess::physicsManager()->queueColliderSync(this);
    }
}

void Collider::prepareSync() {
    platformator_detail::RuntimeAccess::gameManager().synchronizeTransforms();
    const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    (void)prepareSyncFromCache(physics ? physics->getGridCellSize() : GRID_CELL_SIZE);
}

GridCellRange Collider::prepareSyncFromCache(float cellSize) {
    const auto* object = getGameObject();
    if (object == nullptr) {
        return gridCellRange;
    }
    const Eigen::Vector2f nextCachedPos = computeOffsetWorldPosition(object, object->worldPosition);
    if (!nextCachedPos.allFinite()) {
        throw std::out_of_range("Collider world position must be finite");
    }
    const GridCellRange nextRange = updateColliderGeometry(nextCachedPos, cellSize);
    cachedWorldPosition = nextCachedPos;
    return nextRange;
}

GridCellRange Collider::publishTightBounds(float minX, float maxX, float minY, float maxY,
                                           float cellSize) {
    if (isFatBoundsValid() && getIsRegisteredInGrid() && minX >= fatMinX && maxX <= fatMaxX &&
        minY >= fatMinY && maxY <= fatMaxY) {
        // The cached fat bounds may still be waiting for a previously interrupted grid flush.
        setTightBounds(minX, maxX, minY, maxY);
        return isBroadPhaseSyncNeeded() ? computeCellRange(cellSize) : gridCellRange;
    }

    float newMinX = minX;
    float newMaxX = maxX;
    float newMinY = minY;
    float newMaxY = maxY;
    if (const auto* rb = attachedRigidbody; rb != nullptr && hasNonStaticRigidbody()) {
        const float minExtent = std::min(maxX - minX, maxY - minY);
        const float maxExtent = std::max(maxX - minX, maxY - minY);
        const float margin = std::clamp(minExtent * 0.125f, 0.1f, FAT_AABB_MARGIN);
        newMinX -= margin;
        newMaxX += margin;
        newMinY -= margin;
        newMaxY += margin;

        const Eigen::Vector2f& vel = rb->getVelocity();
        const float leadScale = static_cast<float>(FIXED_TIME_STEP) * FAT_AABB_VELOCITY_LEAD_STEPS;
        const float maxLead = std::clamp(maxExtent * 0.75f, 0.5f, FAT_AABB_MAX_VELOCITY_LEAD);
        const float leadX = std::clamp(vel.x() * leadScale, -maxLead, maxLead);
        const float leadY = std::clamp(vel.y() * leadScale, -maxLead, maxLead);
        if (leadX > 0.0f) {
            newMaxX += leadX;
        } else {
            newMinX += leadX;
        }
        if (leadY > 0.0f) {
            newMaxY += leadY;
        } else {
            newMinY += leadY;
        }
    }

    const GridCellRange nextRange =
        computeGridCellRange(newMinX, newMaxX, newMinY, newMaxY, cellSize);
    setTightBounds(minX, maxX, minY, maxY);
    fatMinX = newMinX;
    fatMaxX = newMaxX;
    fatMinY = newMinY;
    fatMaxY = newMaxY;
    setFlag(FAT_BOUNDS_VALID, true);
    setFlag(BROADPHASE_SYNC_NEEDED, true);
    return nextRange;
}

void Collider::triggerCollisionEnter(const Collision* collision, Collider* other,
                                     double timeDelta) const {
    if (!getIsCallbackEligible()) {
        return;
    }
    assert(!isRetired());
    if (ScriptComponent* scriptComponent = getGameObject()->getComponent<ScriptComponent>()) {
        scriptComponent->dispatchCollisionEnter(collision, other, timeDelta);
    }
}

void Collider::triggerCollisionExit(Collider* other, double timeDelta) const {
    if (!getIsCallbackEligible()) {
        return;
    }
    assert(!isRetired());
    if (ScriptComponent* scriptComponent = getGameObject()->getComponent<ScriptComponent>()) {
        scriptComponent->dispatchCollisionExit(other, timeDelta);
    }
}

void Collider::setCollisionGroup(const uint64_t collisionGroup) {
    if (this->collisionGroup == collisionGroup) {
        return;
    }
    this->collisionGroup = collisionGroup;
    markDirty(Filter);
}

void Collider::setCollisionMask(const uint64_t collisionMask) {
    if (this->collisionMask == collisionMask) {
        return;
    }
    this->collisionMask = collisionMask;
    markDirty(Filter);
}

GridCellRange Collider::computeCellRange(float cellSize) const {
    return computeGridCellRange(fatMinX, fatMaxX, fatMinY, fatMaxY, cellSize);
}

void Collider::invalidateResponse(bool bodyChanged) {
    if (getIsRegisteredInPhysicsManager()) {
        if (bodyChanged) {
            setFlag(BODY_RESPONSE_CHANGED, true);
        }
        platformator_detail::RuntimeAccess::physicsManager()->queueColliderResponse(this);
    }
}

void Collider::updateAttachedRigidbody(Rigidbody* rb) {
    if (attachedRigidbody != rb && attachedRigidbody != nullptr) {
        if (auto* physics = platformator_detail::RuntimeAccess::physicsManager()) {
            physics->detachColliderSupport(this, attachedRigidbody);
        }
    }
    const bool wasNonStatic = hasNonStaticRigidbody();
    const bool nextNonStatic = rb != nullptr && rb->getBodyType() != BodyType::STATIC;
    attachedRigidbody = rb;
    setHasNonStaticRigidbody(nextNonStatic);
    if (wasNonStatic != nextNonStatic) {
        invalidateFatBounds();
        scheduleSync();
    }
    invalidateResponse(rb != nullptr);
}

static_assert(sizeof(Collider) <= 216, "Collider layout regressed past compact CL1/CL2 packing");
