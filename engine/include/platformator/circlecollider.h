#pragma once

#include <algorithm>
#include <json.hpp>

#include "platformator/collider.h"

class CircleCollider : public Collider {
   public:
    CircleCollider();
    CircleCollider(GameObject* gameObject, float radius);
    ~CircleCollider() override;
    Component* clone() const override;

    float getRadius() const;
    float getRadiusWithoutScale() const;

    float getPublishedRadius() const noexcept {
        return publishedRadius;
    }

    void setRadius(float radius);

   private:
    friend class Collider;

    float radius;
    float publishedRadius;

    float scaledRadius(const GameObject& object) const noexcept {
        return radius * std::max(object.getScale().x(), object.getScale().y());
    }

    Eigen::Vector2f prepareShape(const GameObject& object, PreparedShape& shape) const noexcept {
        shape.radius = scaledRadius(object);
        return Eigen::Vector2f::Constant(shape.radius);
    }

    void publishShape(const PreparedShape& shape) noexcept {
        publishedRadius = shape.radius;
    }

    float computeTightExtent() const noexcept final;
};

template <>
struct ComponentTypeFor<CircleCollider> {
    static constexpr ComponentType value = ComponentType::COLLIDER;
};

void to_json(nlohmann::json& j, const CircleCollider& circleCollider);
void from_json(const nlohmann::json& j, CircleCollider& circleCollider);
