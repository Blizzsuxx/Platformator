#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string_view>

// Shared by the native runners and the grid correctness test. Coordinates are Platformator units.
// Motion is specified per step so both engines follow the same bounded, periodic paths.
namespace broad_workload {
inline constexpr std::string_view lanes = "broad_phase_dynamic";
inline constexpr std::string_view clusters = "broad_phase_clusters";
inline constexpr std::string_view clustersMixed = "broad_phase_clusters_mixed";
inline constexpr std::string_view sizes = "broad_phase_sizes";
inline constexpr std::string_view churn = "broad_phase_churn";
inline constexpr std::string_view dense = "broad_phase_dense";

inline bool matches(std::string_view name) {
    return name == lanes || name == clusters || name == clustersMixed || name == sizes ||
           name == churn || name == dense;
}

struct Body {
    float x, y, width, height, dx;
    bool circle;
    float dy = 0.0f;
};

struct Layout {
    size_t count = 0;
    size_t columns = 0;
    size_t replacements = 0;
    size_t halfPeriod = 0;
    float width = 0, height = 0;
    std::string_view name;

    Layout() = default;

    Layout(std::string_view scene, size_t n) : count(n), name(scene) {
        const bool denseTile = name == dense;
        const bool grouped = name == clusters || name == clustersMixed;
        const size_t cells = denseTile ? (n + 63) / 64 : (grouped ? (n + 15) / 16 : n);
        const float pitchX = denseTile ? 204.f : (grouped ? 384.f : 512.f);
        const float pitchY = denseTile ? 248.f : (grouped ? 160.f : 64.f);
        columns = std::max<size_t>(1, std::ceil(std::sqrt(cells * 16.0 / 9 * pitchY / pitchX)));
        width = columns * pitchX;
        height = ((cells + columns - 1) / columns) * pitchY;
        halfPeriod = (grouped || denseTile) ? 24 : 48;
        replacements = name == churn ? std::max<size_t>(1, n / 100) : 0;
    }

    Body body(size_t i, size_t step) const {
        if (name == dense) {
            // 8x8 lattice of 24-unit circles in seamless 204x248 tiles (automatic cell size
            // ceil(24 * 7.1) = 171 -> >32 members/cell Dense tier). Exact dyadic speeds keep
            // adjacent rows/columns separated (min center distance > 25.0 > 24.0) with 2D motion.
            constexpr float diameter = 24.f;
            constexpr float sx = 25.5f;
            constexpr float sy = 31.f;
            constexpr float pitchX = 204.f;
            constexpr float pitchY = 248.f;
            constexpr float rowSpeedsX[8] = {0.75f, -1.0f, 1.25f, -0.75f,
                                             1.0f,  -1.25f, 0.75f, -1.0f};
            constexpr float colSpeedsY[8] = {0.25f, -0.25f, 0.25f, -0.25f,
                                             0.25f, -0.25f, 0.25f, -0.25f};
            const size_t tile = i / 64;
            const size_t local = i % 64;
            const size_t col = local % 8;
            const size_t row = local / 8;
            const float cx = (tile % columns + 0.5f) * pitchX - width / 2;
            const float cy = (tile / columns + 0.5f) * pitchY - height / 2;
            const bool reverse = (step / halfPeriod) % 2;
            const float phase =
                (reverse ? -1.f : 1.f) * (float(step % halfPeriod) - halfPeriod / 2.f);
            const float vx = rowSpeedsX[row];
            const float vy = colSpeedsY[col];
            return {cx + (float(col) - 3.5f) * sx + vx * phase,
                    cy + (float(row) - 3.5f) * sy + vy * phase,
                    diameter,
                    diameter,
                    reverse ? -vx : vx,
                    true,
                    reverse ? -vy : vy};
        }
        const bool grouped = name == clusters || name == clustersMixed;
        const size_t tile = grouped ? i / 16 : i;
        const float cx = (tile % columns + 0.5f) * (grouped ? 384 : 512) - width / 2;
        const float cy = (tile / columns + 0.5f) * (grouped ? 160 : 64) - height / 2;
        const float sign = tile % 2 ? -1.f : 1.f;
        const bool reverse = (step / halfPeriod) % 2;
        const float phase = (reverse ? -1.f : 1.f) * (float(step % halfPeriod) - halfPeriod / 2.f);
        if (grouped) {
            // Stagger adjacent rows by 32 +/- 12. At closest approach the centers
            // are sqrt(20^2 + 25^2) apart, greater than the maximum 30-unit diameter.
            const size_t row = (i / 4) % 4;
            if (name == clustersMixed) {
                constexpr float diameters[] = {24.f, 30.f, 28.f, 26.f};
                constexpr float rowSpeeds[] = {0.25f, -0.75f, 0.25f, -0.50f};
                const float diameter = diameters[(i + tile + row) % 4];
                const float speed = sign * rowSpeeds[row];
                return {cx + 64 * (i % 4) + 32 * (row % 2) - 112 + speed * phase,
                        cy + row * 25 - 37.5f,
                        diameter,
                        diameter,
                        reverse ? -speed : speed,
                        true};
            }
            const float speed = sign * (row % 2 ? 4.5f : 3.5f);
            return {cx + 64 * (i % 4) + 32 * (row % 2) - 112 + speed * phase,
                    cy + row * 25 - 37.5f,
                    30,
                    30,
                    reverse ? -speed : speed,
                    true};
        }
        constexpr float widths[] = {240, 12, 32, 12, 64, 32, 12, 32};
        const float w = name == sizes ? widths[i % 8] : 32;
        return {cx + sign * 5 * phase, cy, w, 32, sign * (reverse ? -5.f : 5.f), false};
    }

    // Replace a rotating subset, keeping the trajectory of each occupied slot.
    size_t replacement(size_t step, size_t j) const {
        return (step * replacements + j) % count;
    }
};
}  // namespace broad_workload
