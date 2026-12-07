#pragma once

#include <array>
#include <cmath>
#include <new>

#include <json.hpp>

#include "platformator/collider.h"

class BoxCollider : public Collider
{
  public:

    BoxCollider(GameObject *gameObject, float width, float height);
    BoxCollider();
    ~BoxCollider();
    Component *clone() const override;

    float getWidth() const;
    float getHeight() const;
    float getWidthWithoutScale() const;
    float getHeightWithoutScale() const;

    void setWidth(float width);
    void setHeight(float height);

    const std::array<Eigen::Vector2f, 4> &getVertices() const;
    std::array<Eigen::Vector2f, 2> getAxes() const noexcept
    {
        return {xAxis, getPublishedYAxis()};
    }
    float getPublishedHalfWidth() const noexcept
    {
        return publishedHalfWidth;
    }
    float getPublishedHalfHeight() const noexcept
    {
        return publishedHalfHeight;
    }
    const Eigen::Vector2f &getPublishedXAxis() const noexcept
    {
        return xAxis;
    }
    Eigen::Vector2f getPublishedYAxis() const noexcept
    {
        return Eigen::Vector2f(-xAxis.y(), xAxis.x());
    }
    Edge getFaceEdge(int axis, bool positive, Eigen::Vector2f *outUnitTangent = nullptr) const noexcept
    {
        if (axis == 0)
        {
            if (positive)
            {
                if (outUnitTangent != nullptr)
                    *outUnitTangent = getPublishedYAxis();
                return Edge(vertices[1], vertices[2], EDGE4);
            }
            if (outUnitTangent != nullptr)
                *outUnitTangent = -getPublishedYAxis();
            return Edge(vertices[3], vertices[0], EDGE2);
        }

        if (positive)
        {
            if (outUnitTangent != nullptr)
                *outUnitTangent = -xAxis;
            return Edge(vertices[2], vertices[3], EDGE3);
        }
        if (outUnitTangent != nullptr)
            *outUnitTangent = xAxis;
        return Edge(vertices[0], vertices[1], EDGE1);
    }
    Edge getSupportEdge(const Eigen::Vector2f &normal, Eigen::Vector2f *outUnitTangent = nullptr) const noexcept
    {
        const float projX = normal.dot(xAxis);
        const float projY = normal.dot(getPublishedYAxis());
        if (std::abs(projX) > std::abs(projY))
        {
            return getFaceEdge(0, projX > 0.0f, outUnitTangent);
        }
        return getFaceEdge(1, projY > 0.0f, outUnitTangent);
    }

  private:
    struct RotatedFrame
    {
        float halfWidth;
        float halfHeight;
        float c;
        float s;
        float hxX;
        float hxY;
        float hyX;
        float hyY;
        float extentX;
        float extentY;
    };

    float width;
    float height;
    float publishedHalfWidth;
    float publishedHalfHeight;
    std::array<Eigen::Vector2f, 4> vertices;
    Eigen::Vector2f xAxis;

    RotatedFrame computeRotatedFrame(const GameObject &object) const noexcept;
    GridCellRange updateColliderGeometry(const Eigen::Vector2f &position, float cellSize) final;
    float computeTightExtent() const noexcept final;
};

template <> struct ComponentTypeFor<BoxCollider>
{
    static constexpr ComponentType value = ComponentType::COLLIDER;
};

void to_json(nlohmann::json &j, const BoxCollider &boxCollider);
void from_json(const nlohmann::json &j, BoxCollider &boxCollider);
