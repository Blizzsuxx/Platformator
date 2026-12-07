#include "platformator/circlecollider.h"

#include "core/inputvalidation.h"

CircleCollider::CircleCollider()
    : Collider(ComponentType::COLLIDER, ColliderType::CircleCollider),
      radius(1.0f),
      publishedRadius(1.0f) {}

CircleCollider::CircleCollider(GameObject* gameObject, const float radius)
    : Collider(gameObject, ComponentType::COLLIDER, ColliderType::CircleCollider),
      radius(radius),
      publishedRadius(radius) {
    platformator_detail::positive(radius, "circle.radius");
}

CircleCollider::~CircleCollider() = default;

Component* CircleCollider::clone() const {
    auto cloned = std::make_unique<CircleCollider>();
    cloned->setRadius(radius);
    copyColliderSettingsTo(*cloned);
    return cloned.release();
}

float CircleCollider::getRadius() const {
    const GameObject* object = getGameObject();
    return object ? radius * std::max(object->getScale().x(), object->getScale().y()) : radius;
}

void CircleCollider::setRadius(const float radius) {
    platformator_detail::positive(radius, "circle.radius");
    if (this->radius == radius) {
        return;
    }
    this->radius = radius;
    notifyShapeChanged();
}

GridCellRange CircleCollider::updateColliderGeometry(const Eigen::Vector2f& position,
                                                     float cellSize) {
    const float nextRadius = getRadius();
    const GridCellRange nextRange =
        publishTightBounds(position.x() - nextRadius, position.x() + nextRadius,
                           position.y() - nextRadius, position.y() + nextRadius, cellSize);
    publishedRadius = nextRadius;
    return nextRange;
}

float CircleCollider::getRadiusWithoutScale() const {
    return radius;
}

float CircleCollider::computeTightExtent() const noexcept {
    const GameObject* object = getGameObject();
    return object ? 2.0f * getRadius() : 0.0f;
}
