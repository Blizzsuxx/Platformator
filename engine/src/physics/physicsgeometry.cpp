#include "physics/physicsgeometry.h"

#include <cmath>
#include <limits>

#include "physics/colliderpair.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"

namespace physics_geometry {
namespace {
// Circle dispatch builds its own manifold; clipping below is exclusively box/box.
constexpr uint32_t FEATURE_CIRCLE_CIRCLE = 0x100u;
constexpr uint32_t FEATURE_CIRCLE_BOX_BASE = 0x200u;
// Hysteresis favoring box A axes over box B axes to prevent face-flipping jitter on near-ties.
constexpr float SAT_RELATIVE_AXIS_BIAS = 0.98f;
constexpr float SAT_ABSOLUTE_AXIS_SLOP = 0.001f;

void calculateBoxContactPoints(Collision* collision, const BoxCollider* referenceBox,
                               const BoxCollider* incidentBox, int refAxis, bool refPositive,
                               int incAxis, bool incPositive);

void circleCircleCollision(ColliderPair& pair, const Eigen::Vector2f& gravityDirection) {
    const auto* a = static_cast<const CircleCollider*>(pair.getObjectA());
    const auto* b = static_cast<const CircleCollider*>(pair.getObjectB());
    const float radiusA = a->getPublishedRadius();
    const float radiusB = b->getPublishedRadius();
    const Eigen::Vector2f delta = b->getCachedWorldPosition() - a->getCachedWorldPosition();
    const float radius = radiusA + radiusB;
    const float squared = delta.squaredNorm();
    if (squared > radius * radius) {
        pair.clearCollisionNoEvent();
        return;
    }
    const float distance = std::sqrt(squared);
    const Eigen::Vector2f normal = distance > 0 ? (delta / distance).eval() : Eigen::Vector2f(1, 0);
    auto* collision = pair.getOrCreateCollisionNoEvent();
    collision->setReferenceObject(a);
    collision->setIncidentObject(b);
    collision->setNormal(normal);
    collision->getContactPoints().setSinglePoint((a->getCachedWorldPosition() + normal * radiusA +
                                                  b->getCachedWorldPosition() - normal * radiusB) *
                                                     0.5f,
                                                 ContactFeature(FEATURE_CIRCLE_CIRCLE),
                                                 distance - radius);
    collision->updateSupportState(gravityDirection);
}

void circleBoxCollision(ColliderPair& pair, const Eigen::Vector2f& gravityDirection) {
    const bool boxIsA = pair.getObjectA()->getColliderType() == ColliderType::BoxCollider;
    const auto* box =
        static_cast<const BoxCollider*>(boxIsA ? pair.getObjectA() : pair.getObjectB());
    const auto* circle =
        static_cast<const CircleCollider*>(boxIsA ? pair.getObjectB() : pair.getObjectA());
    const auto& axes = box->getAxes();
    const Eigen::Vector2f delta = circle->getCachedWorldPosition() - box->getCachedWorldPosition();
    const Eigen::Vector2f local(delta.dot(axes[0]), delta.dot(axes[1]));
    const Eigen::Vector2f half(box->getPublishedHalfWidth(), box->getPublishedHalfHeight());
    const Eigen::Vector2f closest = local.cwiseMax(-half).cwiseMin(half);
    const Eigen::Vector2f gap = local - closest;
    const float radius = circle->getPublishedRadius();
    const float squared = gap.squaredNorm();
    if (squared > radius * radius) {
        pair.clearCollisionNoEvent();
        return;
    }
    Eigen::Vector2f localNormal;
    float separation;
    uint32_t feature = FEATURE_CIRCLE_BOX_BASE;
    if (squared > 0) {
        const float distance = std::sqrt(squared);
        localNormal = gap / distance;
        separation = distance - radius;
        if (gap.x() != 0) {
            feature |= gap.x() > 0 ? 1 : 2;
        }
        if (gap.y() != 0) {
            feature |= gap.y() > 0 ? 4 : 8;
        }
    } else {
        const Eigen::Vector2f distances = half - local.cwiseAbs();
        const int axis = distances.x() <= distances.y() ? 0 : 1;
        localNormal = Eigen::Vector2f::Zero();
        localNormal[axis] = local[axis] >= 0 ? 1.f : -1.f;
        separation = -(distances[axis] + radius);
        feature |= axis == 0 ? (localNormal.x() > 0 ? 1 : 2) : (localNormal.y() > 0 ? 4 : 8);
    }
    const Eigen::Vector2f normal = localNormal.x() * axes[0] + localNormal.y() * axes[1];
    auto* collision = pair.getOrCreateCollisionNoEvent();
    collision->setReferenceObject(box);
    collision->setIncidentObject(circle);
    collision->setNormal(normal);
    collision->getContactPoints().setSinglePoint(circle->getCachedWorldPosition() - normal * radius,
                                                 ContactFeature(feature), separation);
    collision->updateSupportState(gravityDirection);
}

void boxBoxCollision(ColliderPair& pair, const BoxCollider* boxA, const BoxCollider* boxB,
                     const Eigen::Vector2f& gravityDirection) {
    // Analytical 2D OBB SAT: avoids virtual calls and 4-vertex projection loops.
    const auto& axesA = boxA->getAxes();
    const auto& axesB = boxB->getAxes();
    const float hAx = boxA->getPublishedHalfWidth();
    const float hAy = boxA->getPublishedHalfHeight();
    const float hBx = boxB->getPublishedHalfWidth();
    const float hBy = boxB->getPublishedHalfHeight();

    const Eigen::Vector2f delta = boxB->getCachedWorldPosition() - boxA->getCachedWorldPosition();

    const BoxCollider* referenceBox;
    const BoxCollider* incidentBox;
    Eigen::Vector2f minNormal;
    int refAxis;
    bool refPositive;
    int incAxis;
    bool incPositive;

    if (axesA[0].y() == 0.0f && axesB[0].y() == 0.0f && axesA[0].x() > 0.0f &&
        axesB[0].x() > 0.0f) {
        // Fast path for unrotated axis-aligned boxes: exact match with general SAT.
        const float overlapX = (hAx + hBx) - std::abs(delta.x());
        if (overlapX < 0.0f) {
            pair.clearCollisionNoEvent();
            return;
        }
        const float overlapY = (hAy + hBy) - std::abs(delta.y());
        if (overlapY < 0.0f) {
            pair.clearCollisionNoEvent();
            return;
        }

        referenceBox = boxA;
        incidentBox = boxB;
        if (overlapY < overlapX) {
            refAxis = 1;
            refPositive = delta.y() >= 0.0f;
            minNormal = Eigen::Vector2f(0.0f, refPositive ? 1.0f : -1.0f);
        } else {
            refAxis = 0;
            refPositive = delta.x() >= 0.0f;
            minNormal = Eigen::Vector2f(refPositive ? 1.0f : -1.0f, 0.0f);
        }
        incAxis = refAxis;
        incPositive = !refPositive;
    } else {
        const float r00 = axesA[0].dot(axesB[0]);
        const float r01 = axesA[0].dot(axesB[1]);
        const float absR00 = std::abs(r00);
        const float absR01 = std::abs(r01);

        // Both box frames are 2D orthonormal: A1·B0 == -A0·B1 and A1·B1 == A0·B0.
        struct SatAxis {
            const Eigen::Vector2f* axis;
            float extent;
            bool isB;
            int idx;
        };

        const SatAxis axes[4] = {
            {&axesA[0], hAx + hBx * absR00 + hBy * absR01, false, 0},
            {&axesA[1], hAy + hBx * absR01 + hBy * absR00, false, 1},
            {&axesB[0], hBx + hAx * absR00 + hAy * absR01, true, 0},
            {&axesB[1], hBy + hAx * absR01 + hAy * absR00, true, 1},
        };

        float minOverlap = std::numeric_limits<float>::infinity();
        bool swapped = false;
        for (const SatAxis& a : axes) {
            const float dist = delta.dot(*a.axis);
            const float overlap = a.extent - std::abs(dist);
            if (overlap < 0.0f) {
                pair.clearCollisionNoEvent();
                return;
            }
            const bool better =
                (!a.isB || swapped)
                    ? (overlap < minOverlap)
                    : (overlap < minOverlap * SAT_RELATIVE_AXIS_BIAS - SAT_ABSOLUTE_AXIS_SLOP);
            if (better) {
                minOverlap = overlap;
                swapped = a.isB;
                refAxis = a.idx;
                refPositive = a.isB ? (dist <= 0.0f) : (dist >= 0.0f);
                minNormal = refPositive ? *a.axis : (-(*a.axis)).eval();
            }
        }

        referenceBox = swapped ? boxB : boxA;
        incidentBox = swapped ? boxA : boxB;

        // Derive (-minNormal)·incidentAxes directly from the already-computed orthonormal dots
        // (r00, r01).
        const float sign = refPositive ? -1.0f : 1.0f;
        float incProjX;
        float incProjY;
        if (!swapped) {
            incProjX = sign * (refAxis == 0 ? r00 : -r01);
            incProjY = sign * (refAxis == 0 ? r01 : r00);
        } else {
            incProjX = sign * (refAxis == 0 ? r00 : r01);
            incProjY = sign * (refAxis == 0 ? -r01 : r00);
        }
        if (std::abs(incProjX) > std::abs(incProjY)) {
            incAxis = 0;
            incPositive = incProjX > 0.0f;
        } else {
            incAxis = 1;
            incPositive = incProjY > 0.0f;
        }
    }

    Collision* collision = pair.getOrCreateCollisionNoEvent();
    collision->setIncidentObject(incidentBox);
    collision->setReferenceObject(referenceBox);
    collision->setNormal(minNormal);

    calculateBoxContactPoints(collision, referenceBox, incidentBox, refAxis, refPositive, incAxis,
                              incPositive);
    // Float SAT can round a sub-ulp separating gap to overlap. Clipping must
    // produce an actual manifold before this pair contributes events or support.
    if (!collision->getContactPoints().count) {
        pair.clearCollisionNoEvent();
        return;
    }
    collision->updateSupportState(gravityDirection);
}
}  // namespace

void updateContactGeometry(ColliderPair& pair, const Eigen::Vector2f& gravityDirection) {
    const Collider* colliderA = pair.getObjectA();
    const Collider* colliderB = pair.getObjectB();

    if (!colliderA->overlapsTightBounds(*colliderB)) {
        pair.clearCollisionNoEvent();
        return;
    }

    const ColliderType typeA = colliderA->getColliderType();
    const ColliderType typeB = colliderB->getColliderType();
    if (typeA == ColliderType::BoxCollider && typeB == ColliderType::BoxCollider) {
        boxBoxCollision(pair, static_cast<const BoxCollider*>(colliderA),
                        static_cast<const BoxCollider*>(colliderB), gravityDirection);
    } else if (typeA == ColliderType::CircleCollider && typeB == ColliderType::CircleCollider) {
        circleCircleCollision(pair, gravityDirection);
    } else {
        circleBoxCollision(pair, gravityDirection);
    }
}

namespace {
void calculateBoxContactPoints(Collision* collision, const BoxCollider* referenceBox,
                               const BoxCollider* incidentBox, int refAxis, bool refPositive,
                               int incAxis, bool incPositive) {
    const Eigen::Vector2f& normal = collision->getNormal();

    Eigen::Vector2f referenceEdgeVector;
    const Edge referenceEdge =
        referenceBox->getFaceEdge(refAxis, refPositive, &referenceEdgeVector);
    const Edge incidentEdge = incidentBox->getFaceEdge(incAxis, incPositive);

    collision->setReferenceEdge(referenceEdge.edgeNumber);

    ClipVertex incidentVertices[2];
    incidentVertices[0] = ClipVertex(
        incidentEdge.v1,
        makeContactFeature(NO_EDGE, NO_EDGE, getStartVertexAdjacentEdge(incidentEdge.edgeNumber),
                           incidentEdge.edgeNumber));
    incidentVertices[1] = ClipVertex(
        incidentEdge.v2,
        makeContactFeature(NO_EDGE, NO_EDGE, getEndVertexAdjacentEdge(incidentEdge.edgeNumber),
                           incidentEdge.edgeNumber));

    ClipVertex clippedVertices1[2];
    ClipVertex clippedVertices2[2];

    int clippedCount = clipSegmentToLineRelative(
        clippedVertices1, incidentVertices, referenceEdgeVector, referenceEdge.v1,
        getStartVertexAdjacentEdge(referenceEdge.edgeNumber));
    if (clippedCount == 0) {
        collision->getContactPoints().count = 0;
        return;
    }

    // Clip what's left of the incident edge by the second vertex of the reference edge.
    if (clippedCount == 1) {
        if (referenceEdgeVector.dot(referenceEdge.v2 - clippedVertices1[0].point) < 0.0f) {
            collision->getContactPoints().count = 0;
            return;
        }
        clippedVertices2[0] = clippedVertices1[0];
    } else {
        clippedCount = clipSegmentToLineRelative(
            clippedVertices2, clippedVertices1, -referenceEdgeVector, referenceEdge.v2,
            getEndVertexAdjacentEdge(referenceEdge.edgeNumber));
        if (clippedCount == 0) {
            collision->getContactPoints().count = 0;
            return;
        }
    }

    ClipPointsWithData& dst = collision->getContactPoints();
    const auto warm = dst.snapshotWarmStart();

    uint32_t outCount = 0;
    for (int i = 0; i < clippedCount; ++i) {
        const float separation = normal.dot(clippedVertices2[i].point - referenceEdge.v1);
        if (separation <= 0.0f) {
            ClipPointWithData& out = dst.points[outCount++];
            out.point = clippedVertices2[i];
            out.separation = separation;
            warm.restore(out, clippedVertices2[i].feature.key);
        }
    }
    dst.count = outCount;
}
}  // namespace
}  // namespace physics_geometry
