#include "platformator/sprite.h"
#include "core/runtimeaccess.h"
#include "platformator/runtime.h"
#include "platformator/texturewrapper.h"
#include "rendering/sdlwindow.h"


Sprite::Sprite()
    : Component(ComponentType::SPRITE), region(), flip(SDL_FLIP_NONE), width(0.0f), height(0.0f)
{
}

Sprite::Sprite(GameObject *gameObject, TextureWrapper *textureWrapper, float width, float height)
    : Sprite(gameObject, textureWrapper, SDL_FLIP_NONE, width, height)
{
}

Sprite::Sprite(GameObject *gameObject, const char *filePath, float width, float height)
    : Sprite(gameObject, filePath, SDL_FLIP_NONE, width, height)
{
}

Sprite::Sprite(GameObject *gameObject, const char *filePath, SDL_FlipMode flip, float width, float height)
    : Sprite(gameObject,
             filePath != nullptr ? platformator::Runtime::current().loadTexture(filePath) : nullptr, flip, width,
             height)
{
}

Sprite::Sprite(GameObject *gameObject, TextureWrapper *textureWrapper, SDL_FlipMode flip, float width, float height)
    : Component(gameObject, SPRITE), region(), flip(flip), width(width), height(height)
{
    if (textureWrapper != nullptr && width == 0 && height == 0)
    {
        this->width = textureWrapper->getWidth();
        this->height = textureWrapper->getHeight();
    }
    setTextureWrapper(textureWrapper);
}

Component *Sprite::clone() const
{
    auto cloned = std::make_unique<Sprite>();
    cloned->setTextureRegion(region);
    cloned->setFlip(flip);
    cloned->setWidth(width);
    cloned->setHeight(height);
    cloned->setZOrder(zOrder);
    cloned->setColor(color);
    return cloned.release();
}

SDL_Texture *Sprite::getTexture() const
{
    const TextureWrapper *wrapper = region.getTextureWrapper();
    return wrapper != nullptr ? wrapper->getTexture() : nullptr;
}

SDL_FlipMode Sprite::getFlip() const
{
    return flip;
}

float Sprite::getWidth() const
{
    const GameObject *owner = getGameObject();
    return owner != nullptr ? width * owner->getScale().x() : width;
}

float Sprite::getWidthWithoutScale() const
{
    return width;
}

float Sprite::getHeight() const
{
    const GameObject *owner = getGameObject();
    return owner != nullptr ? height * owner->getScale().y() : height;
}

float Sprite::getHeightWithoutScale() const
{
    return height;
}

std::int32_t Sprite::getZOrder() const
{
    return zOrder;
}

SDL_Color Sprite::getColor() const
{
    return color;
}

std::uint8_t Sprite::getAlpha() const
{
    return color.a;
}

bool Sprite::hasSourceRect() const
{
    return region.hasSourceRect;
}

const SDL_FRect *Sprite::getSourceRect() const
{
    return region.hasSourceRect ? &region.sourceRect : nullptr;
}

TextureWrapper *Sprite::getTextureWrapper() const
{
    return region.getTextureWrapper();
}

const TextureRegion &Sprite::getTextureRegion() const
{
    return region;
}

void Sprite::setFlip(SDL_FlipMode flip)
{
    this->flip = flip;
}

void Sprite::setWidth(float width)
{
    if (this->width == width)
        return;
    this->width = width;
    invalidateVisibility();
}

void Sprite::setHeight(float height)
{
    if (this->height == height)
        return;
    this->height = height;
    invalidateVisibility();
}

void Sprite::setSourceRect(const SDL_FRect &sourceRect)
{
    region.setSourceRect(sourceRect);
}

void Sprite::clearSourceRect()
{
    region.clearSourceRect();
}

void Sprite::setZOrder(std::int32_t newZOrder)
{
    if (zOrder == newZOrder)
        return;
    zOrder = newZOrder;
    if (getIsRegisteredInWindow())
        platformator_detail::RuntimeAccess::window()->notifySpriteOrderChanged(*this);
}

void Sprite::setColor(const SDL_Color &newColor)
{
    color = newColor;
}

void Sprite::setColor(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a)
{
    color = SDL_Color{r, g, b, a};
}

void Sprite::setAlpha(std::uint8_t alpha)
{
    color.a = alpha;
}

void Sprite::setTextureWrapper(TextureWrapper *textureWrapper)
{
    const bool hadTexture = getTexture() != nullptr;
    region.setTextureWrapper(textureWrapper);
    if (hadTexture != (getTexture() != nullptr))
        invalidateVisibility();
}

void Sprite::setTextureRegion(const TextureRegion &newRegion)
{
    const bool hadTexture = getTexture() != nullptr;
    region = newRegion;
    if (hadTexture != (getTexture() != nullptr))
        invalidateVisibility();
}

void Sprite::invalidateVisibility() const noexcept
{
    if (getIsRegisteredInWindow())
        platformator_detail::RuntimeAccess::window()->invalidateSpriteVisibility();
}

bool Sprite::getIsRegisteredInWindow() const
{
    return windowIndex != INVALID_WINDOW_INDEX;
}

size_t Sprite::getWindowIndex() const
{
    return windowIndex == INVALID_WINDOW_INDEX ? SIZE_MAX : static_cast<size_t>(windowIndex);
}
