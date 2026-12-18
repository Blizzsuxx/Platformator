#pragma once

#include <cstdint>

#include "platformator/collider.h"

class Collision {
   public:
    enum CollisionType { DYNAMIC, KINEMATIC, TRIGGER, NONE_COLLISIONS };

    Collision();
    Collision(Collider* colliderA, Collider* colliderB);
    ~Collision() = default;

    const Eigen::Vector2f& getNormal() const noexcept {
        return normal;
    }

    const ClipPointsWithData& getContactPoints() const noexcept {
        return contactPoints;
    }

    ClipPointsWithData& getContactPoints() noexcept {
        return contactPoints;
    }

    const Collider* getReferenceObject() const noexcept {
        return referenceObject;
    }

    const Collider* getIncidentObject() const noexcept {
        return incidentObject;
    }

    CollisionType getResolutionType() const;

    void setNormal(const Eigen::Vector2f& normal) noexcept {
        this->normal = normal;
    }

    // Changing the reference collider invalidates cached contact points (resets count to 0).
    void setReferenceObject(const Collider* colliderA) noexcept {
        if (referenceObject != colliderA) {
            contactPoints.count = 0;
            referenceEdgeNumber = NO_EDGE;
        }
        this->referenceObject = colliderA;
    }

    void setReferenceEdge(EdgeNumber edgeNumber) noexcept {
        const auto nextEdge = static_cast<uint8_t>(edgeNumber);
        if (referenceEdgeNumber != nextEdge) {
            contactPoints.count = 0;
            referenceEdgeNumber = nextEdge;
        }
    }

    void setIncidentObject(const Collider* colliderB) noexcept {
        this->incidentObject = colliderB;
    }

    bool isVerticalCollision() const;
    bool isHorizontalCollision() const;

   private:
    const Collider* referenceObject;
    const Collider* incidentObject;
    Eigen::Vector2f normal;
    ClipPointsWithData contactPoints;
    uint8_t referenceEdgeNumber = NO_EDGE;
};
