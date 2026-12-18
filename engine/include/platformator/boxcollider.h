#pragma once

#include <array>
#include <json.hpp>

#include "platformator/collider.h"

class BoxCollider : public Collider {
   public:
    BoxCollider(GameObject* gameObject, float width, float height);
    BoxCollider();
    ~BoxCollider() override;
    Component* clone() const override;

    float getWidth() const;
    float getHeight() const;
    float getWidthWithoutScale() const;
    float getHeightWithoutScale() const;

    void setWidth(float width);
    void setHeight(float height);

    const std::array<Eigen::Vector2f, 4>& getVertices() const;

    std::array<Eigen::Vector2f, 2> getAxes() const noexcept {
        return {xAxis, getPublishedYAxis()};
    }

    float getPublishedHalfWidth() const noexcept {
        return publishedHalfWidth;
    }

    float getPublishedHalfHeight() const noexcept {
        return publishedHalfHeight;
    }

    const Eigen::Vector2f& getPublishedXAxis() const noexcept {
        return xAxis;
    }

    Eigen::Vector2f getPublishedYAxis() const noexcept {
        return Eigen::Vector2f(-xAxis.y(), xAxis.x());
    }

    Edge getFaceEdge(int axis, bool positive,
                     Eigen::Vector2f* outUnitTangent = nullptr) const noexcept {
        if (axis == 0) {
            if (positive) {
                if (outUnitTangent != nullptr) {
                    *outUnitTangent = getPublishedYAxis();
                }
                return Edge(vertices[1], vertices[2], EDGE4);
            }
            if (outUnitTangent != nullptr) {
                *outUnitTangent = -getPublishedYAxis();
            }
            return Edge(vertices[3], vertices[0], EDGE2);
        }

        if (positive) {
            if (outUnitTangent != nullptr) {
                *outUnitTangent = -xAxis;
            }
            return Edge(vertices[2], vertices[3], EDGE3);
        }
        if (outUnitTangent != nullptr) {
            *outUnitTangent = xAxis;
        }
        return Edge(vertices[0], vertices[1], EDGE1);
    }

   private:
    float width;
    float height;
    float publishedHalfWidth;
    float publishedHalfHeight;
    std::array<Eigen::Vector2f, 4> vertices;
    Eigen::Vector2f xAxis;

    Eigen::Vector2f prepareShape(PreparedShape& shape) const noexcept final;
    void publishShape(const PreparedShape& shape) noexcept final;
    float computeTightExtent() const noexcept final;
};

template <>
struct ComponentTypeFor<BoxCollider> {
    static constexpr ComponentType value = ComponentType::COLLIDER;
};

void to_json(nlohmann::json& j, const BoxCollider& boxCollider);
void from_json(const nlohmann::json& j, BoxCollider& boxCollider);
