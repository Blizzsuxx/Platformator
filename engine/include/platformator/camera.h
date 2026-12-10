#pragma once

#include <SDL3/SDL.h>

#include <json.hpp>

#include "platformator/gameobject.h"

class Sprite;
class SDLWindow;

namespace platformator_detail {
struct SpriteRenderView;
class SpriteRenderer;
}  // namespace platformator_detail

namespace platformator_editor_detail {
class EditorPreviewAccess;
}

class Camera : public Component {
   public:
    Camera();
    Camera(GameObject* gameObject);
    Camera(GameObject* gameObject, float x, float y, float w, float h);
    Camera(GameObject* gameObject, float w, float h);
    ~Camera() override = default;
    Component* clone() const override;

    void render(Sprite* sprite, SDL_Renderer* renderer, int outputWidth, int outputHeight);
    Eigen::Vector2f worldToScreenPoint(const Eigen::Vector2f& worldPoint, int outputWidth,
                                       int outputHeight) const;

    SDL_FRect getCamera() const;
    float getHeight() const;
    float getWidth() const;

    void setCamera(const SDL_FRect& camera);
    void setHeight(float height);
    void setWidth(float width);

   private:
    friend class SDLWindow;
    friend class platformator_detail::SpriteRenderer;
    friend class platformator_editor_detail::EditorPreviewAccess;

    float width;
    float height;

    enum class PositionSource { Immediate, Synchronized };

    platformator_detail::SpriteRenderView prepareRenderView(int outputWidth, int outputHeight,
                                                            bool cullingEligible,
                                                            PositionSource source) const;
    void renderWithView(Sprite* sprite, SDL_Renderer* renderer,
                        const platformator_detail::SpriteRenderView& view) const;
    SDL_FRect prepareSpriteDestination(Sprite* sprite,
                                       const platformator_detail::SpriteRenderView& view,
                                       PositionSource source) const;

    float getScaleX(int outputWidth) const;
    float getScaleY(int outputHeight) const;
};

template <>
struct ComponentTypeFor<Camera> {
    static constexpr ComponentType value = ComponentType::CAMERA;
};

void to_json(nlohmann::json& j, const Camera& camera);
void from_json(const nlohmann::json& j, Camera& camera);
