#include <iostream>
#include <limits>
#include <stdexcept>

#include "rendering/spriterendergeometry.h"

namespace {
using platformator_detail::isSpriteVisible;
using platformator_detail::SpriteRenderView;

constexpr SpriteRenderView view{0.0f, 0.0f, 1.0f, 1.0f, 320, 240, true};

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void checkAxisAlignedVisibility() {
    const auto visible = [](const SDL_FRect& rect) {
        return isSpriteVisible(rect, false, 0.0f, 1.0f, view);
    };

    require(visible({12.0f, 15.0f, 44.0f, 30.0f}), "Inside the viewport");
    require(visible({310.0f, 230.0f, 40.0f, 30.0f}), "Overlaps the bottom-right corner");
    require(visible({-10.0f, 40.0f, 10.0f, 20.0f}), "Touches the left edge");
    require(visible({-11.0f, 40.0f, 10.0f, 20.0f}), "At the left safety margin");
    require(!visible({-11.25f, 40.0f, 10.0f, 20.0f}), "Beyond the left safety margin");
    require(visible({321.0f, 40.0f, 10.0f, 20.0f}), "At the right safety margin");
    require(!visible({321.25f, 40.0f, 10.0f, 20.0f}), "Beyond the right safety margin");
    require(visible({40.0f, -21.0f, 10.0f, 20.0f}), "At the top safety margin");
    require(!visible({40.0f, -21.25f, 10.0f, 20.0f}), "Beyond the top safety margin");
    require(visible({40.0f, 241.0f, 10.0f, 20.0f}), "At the bottom safety margin");
    require(!visible({40.0f, 241.25f, 10.0f, 20.0f}), "Beyond the bottom safety margin");
}

void checkRotatedVisibility() {
    require(isSpriteVisible({-13.0f, 30.0f, 4.0f, 20.0f}, true, 1.0f, 0.0f, view),
            "A quarter-turn widens the bounds to the left margin");
    require(!isSpriteVisible({-13.25f, 30.0f, 4.0f, 20.0f}, true, 1.0f, 0.0f, view),
            "A quarter-turn beyond the left margin is culled");
    require(isSpriteVisible({30.0f, -13.0f, 20.0f, 4.0f}, true, -1.0f, 0.0f, view),
            "A negative quarter-turn extends vertical bounds to the top margin");
    require(!isSpriteVisible({30.0f, -13.25f, 20.0f, 4.0f}, true, -1.0f, 0.0f, view),
            "A negative quarter-turn beyond the top margin is culled");

    constexpr float diagonal = 0.70710678f;
    require(isSpriteVisible({-11.0f, 30.0f, 4.0f, 20.0f}, true, -diagonal, diagonal, view),
            "A diagonal sprite reaches the left margin");
    require(!isSpriteVisible({-12.0f, 30.0f, 4.0f, 20.0f}, true, diagonal, diagonal, view),
            "A diagonal sprite beyond the left margin is culled");
}

void checkUnculledInputs() {
    auto disabled = view;
    disabled.cullingEligible = false;
    const SDL_FRect offscreen{350.0f, 40.0f, 10.0f, 20.0f};
    require(isSpriteVisible(offscreen, false, 0.0f, 1.0f, disabled),
            "A view with culling disabled submits offscreen sprites");
    require(isSpriteVisible(offscreen, true, std::numeric_limits<float>::quiet_NaN(), 1.0f, view),
            "Invalid rotation is left to submission validation");
}
}  // namespace

int main() {
    try {
        checkAxisAlignedVisibility();
        checkRotatedVisibility();
        checkUnculledInputs();
        std::cout << "[PASS] render_culling_geometry_test\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "[FAIL] render_culling_geometry_test: " << exception.what() << '\n';
        return 1;
    }
}
