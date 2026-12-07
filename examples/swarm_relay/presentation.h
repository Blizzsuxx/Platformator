#pragma once

#include <platformator/sprite.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace platformator {
class Runtime;
}

namespace swarm {
using Vec = Eigen::Vector2f;

inline constexpr float ArenaWidth = 78.0f;
inline constexpr float ArenaHeight = 48.0f;
inline constexpr float ViewWidth = 48.0f;
inline constexpr float ViewHeight = 27.0f;
inline constexpr int ChargeNeeded = 12;
inline constexpr int MaxHull = 3;
inline constexpr int RelayCount = 5;
inline constexpr std::array<int, RelayCount> WaveSizes{128, 224, 336, 480, 640};
inline constexpr SDL_Color Mint{94, 246, 205, 255};
inline constexpr SDL_Color Gold{255, 195, 91, 255};
inline constexpr SDL_Color Coral{255, 108, 130, 255};

enum class Tile { Pixel, Ship, Drifter, Seeker, Charge, Relay, Arrow, Particle, Ring, Star };
enum class Mode { Title, Playing, Paused, Lost, Won };

struct Hud {
    int hull = MaxHull;
    int charge = 0;
    int relays = 0;
    int drones = 0;
    int score = 0;
    float dashReady = 1.0f;
};

class Presentation {
   public:
    explicit Presentation(platformator::Runtime& runtime);

    Sprite* sprite(Tile tile, const Vec& position, const Vec& size, int layer,
                   SDL_Color color = {255, 255, 255, 255}, GameObject* parent = nullptr,
                   bool active = true);
    void follow(const Vec& position);
    void showTarget(const Vec& target, bool ready, bool playing);
    void showHud(const Hud& hud);
    void showMode(Mode mode, int score = 0, int best = 0, int relays = 0);

   private:
    class Label {
       public:
        void create(Presentation& view, const Vec& anchorPosition, float pixelSize, int capacity,
                    int layer, SDL_Color color, bool centered = false);
        void set(std::string_view text);
        void setVisible(bool visible);

       private:
        std::vector<Sprite*> glyphs;
        std::string displayed;
        Vec anchor = Vec::Zero();
        float pixel = 0.1f;
        bool centered = false;
        bool visible = true;
    };

    void buildArena();
    void buildHud();
    void buildOverlay();

    platformator::Runtime& runtime;
    Asset::Reference<TextureWrapper> atlas;
    GameObject* camera;
    Sprite* arrow = nullptr;
    Sprite* dashFill = nullptr;
    std::array<Sprite*, MaxHull> hullPips{};
    std::array<Sprite*, ChargeNeeded> chargePips{};
    std::array<Sprite*, RelayCount> relayPips{};
    Label dashText, scoreText, droneText, statusText;
    Label eyebrow, headline, caption, detailOne, detailTwo, prompt, footer;
    std::vector<Sprite*> overlayPanels;
};
}  // namespace swarm
