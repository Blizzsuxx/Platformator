#include "platformator/collision.h"

#include "core/constants.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "platformator/rigidbody.h"

Collision::Collision()
    : referenceObject(nullptr),
      incidentObject(nullptr),
      normal(Eigen::Vector2f::Zero()),
      contactPoints() {}

Collision::Collision(Collider* colliderA, Collider* colliderB)
    : referenceObject(colliderA),
      incidentObject(colliderB),
      normal(Eigen::Vector2f::Zero()),
      contactPoints() {}

Collision::CollisionType Collision::getResolutionType() const {
    if (referenceObject == nullptr || incidentObject == nullptr) {
        return CollisionType::NONE_COLLISIONS;
    }

    if (referenceObject->getIsTrigger() || incidentObject->getIsTrigger()) {
        return CollisionType::TRIGGER;
    }

    const Rigidbody* rbA = referenceObject->getAttachedRigidbody();
    const Rigidbody* rbB = incidentObject->getAttachedRigidbody();
    if (!PhysicsManager::isActiveSolverBody(rbA) || !PhysicsManager::isActiveSolverBody(rbB)) {
        return CollisionType::NONE_COLLISIONS;
    }

    if (rbA->getBodyType() == BodyType::DYNAMIC || rbB->getBodyType() == BodyType::DYNAMIC) {
        return CollisionType::DYNAMIC;
    }
    if (rbA->getBodyType() == BodyType::KINEMATIC || rbB->getBodyType() == BodyType::KINEMATIC) {
        return CollisionType::KINEMATIC;
    }

    return CollisionType::NONE_COLLISIONS;
}

bool Collision::isVerticalCollision() const {
    const auto* physicsManager = platformator_detail::RuntimeAccess::physicsManager();
    if (physicsManager == nullptr) {
        return false;
    }
    const Eigen::Vector2f& gravityVectorNormalized = physicsManager->getGravityVectorNormalized();
    return std::abs(normal.dot(gravityVectorNormalized)) >= SUPPORT_NORMAL_THRESHOLD;
}

bool Collision::isHorizontalCollision() const {
    return !isVerticalCollision();
}
