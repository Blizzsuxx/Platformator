#include "presentation.h"

#include <platformator/camera.h>
#include <platformator/runtime.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace swarm {
namespace {
constexpr SDL_Color White{231, 245, 255, 255};
constexpr SDL_Color Muted{137, 172, 196, 255};
constexpr SDL_Color Dim{40, 63, 83, 255};
constexpr SDL_Color Panel{13, 25, 43, 248};
constexpr std::string_view Glyphs = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789./:-+!";
constexpr int HudLayer = 30;
constexpr int OverlayLayer = 40;
}  // namespace

Presentation::Presentation(platformator::Runtime& owner)
    : runtime(owner),
      atlas(Asset::retain(runtime.loadTexture("assets/atlas.png"))),
      camera(runtime.createGameObject()) {
    SDL_SetTextureScaleMode(atlas->getTexture(), SDL_SCALEMODE_NEAREST);
    camera->setName("Courier Camera")->addComponent<Camera>(ViewWidth, ViewHeight);
    buildArena();
    buildHud();
    buildOverlay();
}

Sprite* Presentation::sprite(Tile tile, const Vec& position, const Vec& size, int layer,
                             SDL_Color color, GameObject* parent, bool active) {
    GameObject* object = runtime.createGameObject();
    object->setActive(active);
    if (parent) {
        parent->addChild(object);
    }
    object->setLocalPosition(position)->addComponent<Sprite>(atlas.get(), size.x(), size.y());
    Sprite* image = object->getComponent<Sprite>();
    const int index = static_cast<int>(tile);
    if (tile == Tile::Pixel) {
        image->setSourceRect({16.0f, 16.0f, 1.0f, 1.0f});
    } else {
        image->setSourceRect({32.0f * (index % 8), 32.0f * (index / 8), 32.0f, 32.0f});
    }
    image->setZOrder(layer);
    image->setColor(color);
    return image;
}

void Presentation::Label::create(Presentation& view, const Vec& anchorPosition, float pixelSize,
                                 int capacity, int layer, SDL_Color color, bool center) {
    anchor = anchorPosition;
    pixel = pixelSize;
    centered = center;
    glyphs.reserve(capacity);
    for (int i = 0; i < capacity; ++i) {
        glyphs.push_back(view.sprite(Tile::Pixel, anchor, {5 * pixel, 7 * pixel}, layer, color,
                                     view.camera, false));
    }
}

void Presentation::Label::set(std::string_view text) {
    text = text.substr(0, glyphs.size());
    if (displayed == text) {
        return;
    }
    displayed = text;
    const float left =
        centered && !text.empty() ? anchor.x() - (6 * text.size() - 1) * pixel * 0.5f : anchor.x();
    for (std::size_t i = 0; i < glyphs.size(); ++i) {
        Sprite* glyph = glyphs[i];
        const auto index = i < text.size() ? Glyphs.find(text[i]) : std::string_view::npos;
        const bool hasGlyph = index != std::string_view::npos;
        if (hasGlyph) {
            glyph->setSourceRect({8.0f * (index % 32), 72.0f + 10.0f * (index / 32), 5.0f, 7.0f});
            glyph->getGameObject()->setLocalPosition({left + (6 * i + 2.5f) * pixel, anchor.y()});
        }
        glyph->getGameObject()->setActive(visible && hasGlyph);
    }
}

void Presentation::Label::setVisible(bool value) {
    visible = value;
    for (std::size_t i = 0; i < displayed.size(); ++i) {
        glyphs[i]->getGameObject()->setActive(visible &&
                                              Glyphs.find(displayed[i]) != std::string_view::npos);
    }
}

void Presentation::buildArena() {
    // Floor details are independent static sprites spread across the scrolling world.
    for (float x = 3.0f; x < ArenaWidth; x += 4.0f) {
        sprite(Tile::Pixel, {x, ArenaHeight / 2}, {0.045f, ArenaHeight}, -10, {22, 36, 57, 255});
    }
    for (float y = 4.0f; y < ArenaHeight; y += 4.0f) {
        sprite(Tile::Pixel, {ArenaWidth / 2, y}, {ArenaWidth, 0.045f}, -10, {22, 36, 57, 255});
    }

    constexpr SDL_Color rail{27, 56, 75, 255};
    for (float y : {8.0f, 24.0f, 40.0f}) {
        sprite(Tile::Pixel, {ArenaWidth / 2, y - 0.28f}, {ArenaWidth, 0.045f}, -9, rail);
        sprite(Tile::Pixel, {ArenaWidth / 2, y + 0.28f}, {ArenaWidth, 0.045f}, -9, rail);
        for (float x = 2.0f; x < ArenaWidth; x += 2.0f) {
            sprite(Tile::Pixel, {x, y}, {0.66f, 0.06f}, -9, rail);
        }
    }

    for (float y : {0.35f, ArenaHeight - 0.35f}) {
        sprite(Tile::Pixel, {ArenaWidth / 2, y}, {ArenaWidth, 0.15f}, -8, rail);
    }
    for (float x : {0.35f, ArenaWidth - 0.35f}) {
        sprite(Tile::Pixel, {x, ArenaHeight / 2}, {0.15f, ArenaHeight}, -8, rail);
    }

    std::mt19937 rng(0x51a2u);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    for (int i = 0; i < 1600; ++i) {
        const Vec position{unit(rng) * ArenaWidth, unit(rng) * ArenaHeight};
        const float size = i % 11 == 0 ? 0.29f : 0.085f + 0.10f * unit(rng);
        const SDL_Color color =
            i % 11 == 0 ? SDL_Color{49, 105, 119, 255} : SDL_Color{37, 62, 86, 255};
        sprite(Tile::Star, position, {size, size}, -7, color);
    }
}

void Presentation::buildHud() {
    auto hudPanel = [&](float x, float y, float w, float h, int layer, SDL_Color color) {
        return sprite(Tile::Pixel, {x, y}, {w, h}, layer, color, camera);
    };
    hudPanel(24, 1.38f, 48, 2.76f, HudLayer, Panel);
    hudPanel(24, 2.76f, 48, 0.055f, HudLayer + 1, Dim);
    hudPanel(24, 26.38f, 48, 1.24f, HudLayer, Panel);
    hudPanel(24, 25.76f, 48, 0.055f, HudLayer + 1, Dim);

    auto heading = [&](std::string_view text, float x) {
        Label label;
        label.create(*this, {x, 0.73f}, 0.076f, static_cast<int>(text.size()), HudLayer + 2, Muted);
        label.set(text);
    };
    heading("HULL", 1.1f);
    heading("CHARGE", 7.2f);
    heading("RELAYS", 19.2f);
    heading("DASH", 28.0f);
    heading("SCORE", 40.5f);

    for (int i = 0; i < MaxHull; ++i) {
        hullPips[i] = sprite(Tile::Ship, {1.53f + i * 0.92f, 1.84f}, {0.72f, 0.72f}, HudLayer + 2,
                             Mint, camera);
    }
    for (int i = 0; i < ChargeNeeded; ++i) {
        chargePips[i] = hudPanel(7.55f + i * 0.71f, 1.84f, 0.61f, 0.42f, HudLayer + 2, Dim);
    }
    for (int i = 0; i < RelayCount; ++i) {
        relayPips[i] = hudPanel(19.52f + i * 0.86f, 1.84f, 0.65f, 0.42f, HudLayer + 2, Dim);
    }

    hudPanel(30.27f, 1.84f, 4.54f, 0.25f, HudLayer + 1, Dim);
    dashFill = hudPanel(30.27f, 1.84f, 4.54f, 0.25f, HudLayer + 2, Mint);
    dashText.create(*this, {33.0f, 1.84f}, 0.073f, 8, HudLayer + 2, Muted);
    scoreText.create(*this, {40.5f, 1.84f}, 0.105f, 8, HudLayer + 2, White);
    statusText.create(*this, {1.1f, 26.38f}, 0.088f, 54, HudLayer + 2, White);
    droneText.create(*this, {39.5f, 26.38f}, 0.085f, 12, HudLayer + 2, Muted);

    arrow = sprite(Tile::Arrow, Vec::Zero(), {1.22f, 1.22f}, HudLayer - 1, Mint, camera, false);
}

void Presentation::buildOverlay() {
    auto panel = [&](float x, float y, float w, float h, int layer, SDL_Color color) {
        overlayPanels.push_back(sprite(Tile::Pixel, {x, y}, {w, h}, layer, color, camera));
    };
    panel(24, 14.25f, 48, 22.9f, OverlayLayer, {3, 9, 18, 174});
    panel(24, 14.1f, 38.0f, 17.1f, OverlayLayer + 1, Panel);
    panel(24, 5.56f, 38.0f, 0.09f, OverlayLayer + 2, Mint);
    panel(24, 22.65f, 38.0f, 0.09f, OverlayLayer + 2, Dim);
    panel(24, 12.34f, 31.0f, 0.065f, OverlayLayer + 2, Dim);
    panel(24, 18.86f, 24.0f, 1.96f, OverlayLayer + 2, {21, 58, 65, 255});

    auto mark = [&](Tile tile, float x, float w, SDL_Color color) {
        overlayPanels.push_back(sprite(tile, {x, 9.6f}, {w, w}, OverlayLayer + 2, color, camera));
    };
    mark(Tile::Charge, 9.6f, 0.81f, {255, 255, 255, 255});
    mark(Tile::Relay, 38.4f, 1.13f, Mint);

    eyebrow.create(*this, {24, 7.12f}, 0.107f, 34, OverlayLayer + 3, Mint, true);
    headline.create(*this, {24, 9.58f}, 0.275f, 15, OverlayLayer + 3, White, true);
    caption.create(*this, {24, 11.25f}, 0.11f, 42, OverlayLayer + 3, Muted, true);
    detailOne.create(*this, {24, 14.1f}, 0.102f, 45, OverlayLayer + 3, White, true);
    detailTwo.create(*this, {24, 15.7f}, 0.102f, 45, OverlayLayer + 3, White, true);
    prompt.create(*this, {24, 18.86f}, 0.14f, 24, OverlayLayer + 3, Mint, true);
    footer.create(*this, {24, 21.08f}, 0.085f, 45, OverlayLayer + 3, Muted, true);
}

void Presentation::follow(const Vec& position) {
    camera->setPosition(
        {std::clamp(position.x() - ViewWidth / 2, 0.0f, ArenaWidth - ViewWidth),
         std::clamp(position.y() - ViewHeight / 2, 0.0f, ArenaHeight - ViewHeight)});
}

void Presentation::showTarget(const Vec& target, bool ready, bool playing) {
    const Vec local = target - camera->getPosition();
    constexpr float left = 1.5f, right = ViewWidth - 1.5f, top = 4.1f, bottom = ViewHeight - 2.5f;
    const bool inView =
        local.x() >= left && local.x() <= right && local.y() >= top && local.y() <= bottom;
    GameObject* object = arrow->getGameObject();
    object->setActive(playing && !inView);
    if (!object->getActive()) {
        return;
    }

    const Vec center{(left + right) / 2, (top + bottom) / 2};
    const Vec delta = local - center;
    auto edgeScale = [](float offset, float halfSpan) {
        return offset == 0.0f ? std::numeric_limits<float>::infinity()
                              : halfSpan / std::abs(offset);
    };
    const float scale = std::min(edgeScale(delta.x(), (right - left) / 2),
                                 edgeScale(delta.y(), (bottom - top) / 2));
    object->setLocalPosition(center + delta * scale)->setRotation(std::atan2(delta.y(), delta.x()));
    arrow->setColor(ready ? Mint : Muted);
}

void Presentation::showHud(const Hud& hud) {
    for (int i = 0; i < MaxHull; ++i) {
        hullPips[i]->setAlpha(i < hud.hull ? 255 : 58);
    }
    for (int i = 0; i < ChargeNeeded; ++i) {
        chargePips[i]->setColor(i >= hud.charge ? Dim : hud.charge == ChargeNeeded ? Mint : Gold);
    }
    for (int i = 0; i < RelayCount; ++i) {
        relayPips[i]->setColor(i < hud.relays ? Mint : Dim);
    }

    dashFill->setWidth(std::max(0.06f, 4.54f * hud.dashReady));
    dashFill->getGameObject()->setLocalPosition({28.0f + dashFill->getWidth() / 2, 1.84f});
    dashText.set(hud.dashReady >= 1.0f ? "READY" : "COOLING");
    scoreText.set(std::to_string(hud.score));
    droneText.set("DRONES " + std::to_string(hud.drones));
    if (hud.relays == RelayCount) {
        statusText.set("ALL RELAYS ONLINE");
    } else if (hud.charge == ChargeNeeded) {
        statusText.set("FULL CHARGE / DOCK AT RELAY " + std::to_string(hud.relays + 1));
    } else {
        statusText.set("COLLECT GOLD SPARKS / DASH THROUGH DRONES");
    }
}

void Presentation::showMode(Mode mode, int score, int best, int relays) {
    const bool visible = mode != Mode::Playing;
    for (Sprite* panel : overlayPanels) {
        panel->getGameObject()->setActive(visible);
    }
    for (Label* label : {&eyebrow, &headline, &caption, &detailOne, &detailTwo, &prompt, &footer}) {
        label->setVisible(visible);
    }

    switch (mode) {
        case Mode::Title:
            eyebrow.set("ARCADE COURIER");
            headline.set("SWARM RELAY");
            caption.set("POWER FIVE RELAYS IN A DRONE STORM");
            detailOne.set("COLLECT 12 SPARKS AND DOCK AT THE BEACON");
            detailTwo.set("DASH THROUGH DRONES FOR BONUS CHARGE");
            prompt.set("ENTER TO LAUNCH");
            footer.set("WASD / ARROWS MOVE    SPACE DASH    P PAUSE");
            break;
        case Mode::Paused:
            eyebrow.set("SWARM RELAY");
            headline.set("PAUSED");
            caption.set(std::to_string(relays) + " / 5 RELAYS ONLINE");
            detailOne.set("WASD / ARROWS MOVE");
            detailTwo.set("SPACE DASH");
            prompt.set("P TO RESUME");
            footer.set("R RESTART");
            break;
        case Mode::Lost:
        case Mode::Won:
            eyebrow.set("SWARM RELAY");
            headline.set(mode == Mode::Won ? "CIRCUIT LIVE" : "SIGNAL LOST");
            caption.set(std::to_string(relays) + " / 5 RELAYS ONLINE");
            detailOne.set("SCORE " + std::to_string(score));
            detailTwo.set("SESSION BEST " + std::to_string(best));
            prompt.set("ENTER TO RELAUNCH");
            footer.set(mode == Mode::Won ? "THE FIELD IS BACK ONLINE"
                                         : "EACH DELIVERY REPAIRS ONE HULL");
            break;
        case Mode::Playing:
            break;
    }
}
}  // namespace swarm
