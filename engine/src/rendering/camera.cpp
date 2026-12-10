#include "platformator/camera.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "benchmark/workprobe.h"
#include "core/constants.h"
#include "platformator/sprite.h"
#include "rendering/spriterendergeometry.h"

namespace {
float sanitizeCameraDimension(float value, const char* name) {
    if (!std::isfinite(value)) {
        throw std::invalid_argument(std::string("Camera ") + name + " must be finite");
    }
    return std::max(1.0f, value);
}
}  // namespace

Camera::Camera() : Component(ComponentType::CAMERA), width(SCREEN_WIDTH), height(SCREEN_HEIGHT) {}

Camera::Camera(GameObject* gameObject)
    : Component(gameObject, CAMERA), width(SCREEN_WIDTH), height(SCREEN_HEIGHT) {}

Camera::Camera(GameObject* gameObject, float x, float y, float w, float h)
    : Component(gameObject, CAMERA),
      width(sanitizeCameraDimension(w, "width")),
      height(sanitizeCameraDimension(h, "height")) {
    if (gameObject != nullptr) {
        gameObject->setPosition(Eigen::Vector2f(x, y));
    }
}

Camera::Camera(GameObject* gameObject, float w, float h)
    : Component(gameObject, CAMERA),
      width(sanitizeCameraDimension(w, "width")),
      height(sanitizeCameraDimension(h, "height")) {}

Component* Camera::clone() const {
    auto cloned = std::make_unique<Camera>();
    cloned->setWidth(width);
    cloned->setHeight(height);
    return cloned.release();
}

void Camera::render(Sprite* sprite, SDL_Renderer* renderer, int outputWidth, int outputHeight) {
    if (sprite == nullptr || renderer == nullptr || sprite->getGameObject() == nullptr) {
        return;
    }
    const auto view = prepareRenderView(outputWidth, outputHeight, false, PositionSource::Immediate);
    renderWithView(sprite, renderer, view);
}

platformator_detail::SpriteRenderView Camera::prepareRenderView(int outputWidth, int outputHeight,
                                                                bool cullingEligible,
                                                                PositionSource source) const {
    const GameObject* owner = getGameObject();
    Eigen::Vector2f cameraPosition = Eigen::Vector2f::Zero();
    if (owner != nullptr) {
        cameraPosition = source == PositionSource::Immediate ? owner->immediateWorldPosition
                                                              : owner->worldPosition;
    }
    const float scaleX = getScaleX(outputWidth);
    const float scaleY = getScaleY(outputHeight);
    platformator_detail::SpriteRenderView view{
        cameraPosition.x(), cameraPosition.y(), scaleX, scaleY, outputWidth, outputHeight, false};
    const bool validMapping = outputWidth > 0 && outputHeight > 0 && std::isfinite(view.cameraX) &&
                              std::isfinite(view.cameraY) && std::isfinite(scaleX) &&
                              scaleX > 0.0f && std::isfinite(scaleY) && scaleY > 0.0f;
    view.cullingEligible = cullingEligible && validMapping;
    PLATFORMATOR_RENDER_VIEW_PREPARED();
    return view;
}

void Camera::renderWithView(Sprite* sprite, SDL_Renderer* renderer,
                            const platformator_detail::SpriteRenderView& view) const {
    if (sprite == nullptr || renderer == nullptr || sprite->getGameObject() == nullptr) {
        return;
    }
    const SDL_FRect renderQuad = prepareSpriteDestination(sprite, view, PositionSource::Immediate);
    const float angleDegrees = sprite->getGameObject()->getRotationInDegrees();

    PLATFORMATOR_RENDER_SUBMISSION(sprite);
    platformator_detail::submitSpriteRender(renderer, sprite->getTexture(), sprite->getSourceRect(),
                                            renderQuad, angleDegrees, sprite->getFlip(),
                                            sprite->getColor());
}

SDL_FRect Camera::prepareSpriteDestination(
    Sprite* sprite, const platformator_detail::SpriteRenderView& view, PositionSource source) const {
    const float renderW = sprite->getWidth();
    const float renderH = sprite->getHeight();
    const auto* object = sprite->getGameObject();
    const auto& spritePosition = source == PositionSource::Immediate
                                     ? object->immediateWorldPosition
                                     : object->worldPosition;
    return platformator_detail::makeSpriteRenderDestination(spritePosition.x(), spritePosition.y(),
                                                            renderW, renderH, view);
}

Eigen::Vector2f Camera::worldToScreenPoint(const Eigen::Vector2f& worldPoint, int outputWidth,
                                           int outputHeight) const {
    const GameObject* owner = getGameObject();
    const Eigen::Vector2f cameraPosition =
        owner != nullptr ? owner->getPosition() : Eigen::Vector2f::Zero();
    return Eigen::Vector2f((worldPoint.x() - cameraPosition.x()) * getScaleX(outputWidth),
                           (worldPoint.y() - cameraPosition.y()) * getScaleY(outputHeight));
}

// Getters
SDL_FRect Camera::getCamera() const {
    const GameObject* owner = getGameObject();
    const float x = owner != nullptr ? owner->getX() : 0.0f;
    const float y = owner != nullptr ? owner->getY() : 0.0f;
    SDL_FRect cameraRect = {x, y, width, height};
    return cameraRect;
}

// Setters
void Camera::setCamera(const SDL_FRect& camera) {
    const float sanitizedW = sanitizeCameraDimension(camera.w, "width");
    const float sanitizedH = sanitizeCameraDimension(camera.h, "height");
    if (GameObject* owner = getGameObject()) {
        owner->setPosition({camera.x, camera.y});
    }
    width = sanitizedW;
    height = sanitizedH;
}

float Camera::getWidth() const {
    return width;
}

float Camera::getHeight() const {
    return height;
}

void Camera::setWidth(float width) {
    this->width = sanitizeCameraDimension(width, "width");
}

void Camera::setHeight(float height) {
    this->height = sanitizeCameraDimension(height, "height");
}

float Camera::getScaleX(int outputWidth) const {
    return static_cast<float>(outputWidth) / width;
}

float Camera::getScaleY(int outputHeight) const {
    return static_cast<float>(outputHeight) / height;
}
