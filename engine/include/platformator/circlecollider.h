#pragma once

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
    float radius;
    float publishedRadius;

    Eigen::Vector2f prepareShape(PreparedShape& shape) const noexcept final;
    void publishShape(const PreparedShape& shape) noexcept final;
    float computeTightExtent() const noexcept final;
};

template <>
struct ComponentTypeFor<CircleCollider> {
    static constexpr ComponentType value = ComponentType::COLLIDER;
};

void to_json(nlohmann::json& j, const CircleCollider& circleCollider);
void from_json(const nlohmann::json& j, CircleCollider& circleCollider);
