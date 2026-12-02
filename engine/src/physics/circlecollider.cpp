#include "platformator/circlecollider.h"

#include "core/inputvalidation.h"
#include "core/objectpool.h"

PLATFORMATOR_DEFINE_POOLED_ALLOCATORS(CircleCollider, CircleCollider)

CircleCollider::CircleCollider()
    : Collider(ComponentType::COLLIDER, ColliderType::CircleCollider), radius(1.0f), publishedRadius(1.0f)
{
}

CircleCollider::CircleCollider(GameObject *gameObject, const float radius)
    : Collider(gameObject, ComponentType::COLLIDER, ColliderType::CircleCollider), radius(radius),
      publishedRadius(radius)
{
    platformator_detail::positive(radius, "circle.radius");
}

CircleCollider::~CircleCollider() = default;

Component *CircleCollider::clone() const
{
    auto cloned = std::make_unique<CircleCollider>();
    cloned->setRadius(radius);
    copyColliderSettingsTo(*cloned);
    return cloned.release();
}

float CircleCollider::getRadius() const
{
    const GameObject *object = getGameObject();
    return object ? radius * std::max(object->getScale().x(), object->getScale().y()) : radius;
}

void CircleCollider::setRadius(const float radius)
{
    platformator_detail::positive(radius, "circle.radius");
    if (this->radius == radius)
        return;
    this->radius = radius;
    notifyShapeChanged();
}

void CircleCollider::updateColliderGeometry(const Eigen::Vector2f &position, float cellSize)
{
    const float nextRadius = getRadius();
    publishTightBounds(position.x() - nextRadius, position.x() + nextRadius, position.y() - nextRadius,
                       position.y() + nextRadius, cellSize);
    publishedRadius = nextRadius;
}

float CircleCollider::getRadiusWithoutScale() const
{
    return radius;
}
