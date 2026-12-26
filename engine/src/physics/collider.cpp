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
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"
#include "platformator/rigidbody.h"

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

Collider::Collider(GameObject* gameObject, ColliderType colliderType)
    : Component(gameObject, ComponentType::COLLIDER),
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
    scheduleShapeSync();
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

void Collider::scheduleShapeSync() {
    PLATFORMATOR_WORK_ADD(colliderSyncRequests, 1);
    markDirty(static_cast<Dirty>(Geometry | ShapeOrRotation));
}

void Collider::markDirty(Dirty change) {
    dirty |= change;
    if (getIsRegisteredInPhysicsManager()) {
        platformator_detail::RuntimeAccess::physicsManager()->queueColliderSync(this);
    }
}

void Collider::syncFromCache(float cellSize) {
    PreparedGeometry geometry;
    PreparedStructuralGeometry structural;
    prepareSyncFromCache(cellSize, geometry, structural);
    publishGeometry(geometry, structural);
}

bool Collider::tryPrepareTranslationInsideFat(PreparedGeometry& geometry) const noexcept {
    const auto* object = getGameObject();
    if (object == nullptr || object->worldDirty || !isFatBoundsValid() ||
        !getIsRegisteredInGrid() || isBroadPhaseSyncNeeded() ||
        (dirty & (ShapeOrRotation | Filter)) != 0) {
        return false;
    }
    const Eigen::Vector2f center = computeOffsetWorldPosition(object, object->worldPosition);
    Eigen::Vector2f extent;
    if (colliderType == ColliderType::BoxCollider) {
        extent = static_cast<const BoxCollider*>(this)->prepareTranslationOnly(geometry.shape);
    } else {
        assert(colliderType == ColliderType::CircleCollider);
        const float r = static_cast<const CircleCollider*>(this)->getPublishedRadius();
        extent = {r, r};
    }
    const Bounds shifted{center.x() - extent.x(), center.x() + extent.x(),
                         center.y() - extent.y(), center.y() + extent.y()};
    if (shifted.minX >= fatMinX && shifted.maxX <= fatMaxX && shifted.minY >= fatMinY &&
        shifted.maxY <= fatMaxY) {
        geometry.center = center;
        geometry.tight = shifted;
        geometry.replaceFatBounds = false;
        geometry.translationOnly = true;
        return true;
    }
    return false;
}

void Collider::prepareSyncFromCache(float cellSize, PreparedGeometry& geometry,
                                    PreparedStructuralGeometry& structural) const {
    const auto* object = getGameObject();
    assert(object && !object->worldDirty);
    geometry.center = computeOffsetWorldPosition(object, object->worldPosition);
    const auto& center = geometry.center;
    if (isFatBoundsValid() && getIsRegisteredInGrid() && !isBroadPhaseSyncNeeded() &&
        (dirty & ShapeOrRotation) == 0) {
        Eigen::Vector2f extent;
        if (colliderType == ColliderType::BoxCollider) {
            extent = static_cast<const BoxCollider*>(this)->prepareTranslationOnly(geometry.shape);
        } else {
            assert(colliderType == ColliderType::CircleCollider);
            const float r = static_cast<const CircleCollider*>(this)->getPublishedRadius();
            extent = {r, r};
        }
        const Bounds shifted{center.x() - extent.x(), center.x() + extent.x(),
                             center.y() - extent.y(), center.y() + extent.y()};
        if (shifted.minX >= fatMinX && shifted.maxX <= fatMaxX && shifted.minY >= fatMinY &&
            shifted.maxY <= fatMaxY) {
            geometry.tight = shifted;
            geometry.replaceFatBounds = false;
            geometry.translationOnly = true;
            return;
        }
    }

    geometry.translationOnly = false;
    Eigen::Vector2f extent;
    if (colliderType == ColliderType::BoxCollider) {
        extent = static_cast<const BoxCollider*>(this)->prepareShape(*object, geometry.shape);
    } else {
        assert(colliderType == ColliderType::CircleCollider);
        extent = static_cast<const CircleCollider*>(this)->prepareShape(*object, geometry.shape);
    }
    geometry.tight = {center.x() - extent.x(), center.x() + extent.x(), center.y() - extent.y(),
                      center.y() + extent.y()};
    const auto [minX, maxX, minY, maxY] = geometry.tight;
    if (isFatBoundsValid() && getIsRegisteredInGrid() && minX >= fatMinX && maxX <= fatMaxX &&
        minY >= fatMinY && maxY <= fatMaxY) {
        if (isBroadPhaseSyncNeeded()) {
            structural.range = computeCellRange(cellSize);
        }
        geometry.replaceFatBounds = false;
        return;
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

    structural.range = computeGridCellRange(newMinX, newMaxX, newMinY, newMaxY, cellSize);
    structural.fat = {newMinX, newMaxX, newMinY, newMaxY};
    geometry.replaceFatBounds = true;
}

void Collider::publishGeometry(const PreparedGeometry& geometry,
                               const PreparedStructuralGeometry& structural) noexcept {
    if (geometry.translationOnly) {
        cachedWorldPosition = geometry.center;
        const auto& tight = geometry.tight;
        setTightBounds(tight.minX, tight.maxX, tight.minY, tight.maxY);
        if (colliderType == ColliderType::BoxCollider) {
            static_cast<BoxCollider*>(this)->publishTranslationOnly(geometry.shape);
        }
        return;
    }

    cachedWorldPosition = geometry.center;
    const auto& tight = geometry.tight;
    setTightBounds(tight.minX, tight.maxX, tight.minY, tight.maxY);
    if (geometry.replaceFatBounds) {
        fatMinX = structural.fat.minX;
        fatMaxX = structural.fat.maxX;
        fatMinY = structural.fat.minY;
        fatMaxY = structural.fat.maxY;
        setFlag(FAT_BOUNDS_VALID, true);
        setFlag(BROADPHASE_SYNC_NEEDED, true);
    }
    if (colliderType == ColliderType::BoxCollider) {
        static_cast<BoxCollider*>(this)->publishShape(geometry.shape);
    } else {
        assert(colliderType == ColliderType::CircleCollider);
        static_cast<CircleCollider*>(this)->publishShape(geometry.shape);
    }
    dirty &= static_cast<uint8_t>(~ShapeOrRotation);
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

void Collider::invalidateResponse() {
    if (getIsRegisteredInPhysicsManager()) {
        platformator_detail::RuntimeAccess::physicsManager()->queueColliderResponse(this);
    }
}

void Collider::updateAttachedRigidbody(Rigidbody* rb) {
    const bool wasNonStatic = hasNonStaticRigidbody();
    const bool nextNonStatic = rb != nullptr && rb->getBodyType() != BodyType::STATIC;
    attachedRigidbody = rb;
    setHasNonStaticRigidbody(nextNonStatic);
    if (wasNonStatic != nextNonStatic) {
        invalidateFatBounds();
        scheduleSync();
    }
    invalidateResponse();
}

static_assert(sizeof(Collider) <= 216, "Collider layout regressed past compact CL1/CL2 packing");
