#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace originalengine::transparency {

// Camera space uses positive Z forward. Keep nonfinite keys sortable.
[[nodiscard]] inline float sortDepth(float z) noexcept {
    return std::isfinite(z) ? z : 0.0F;
}

// Straight-alpha source-over, including the transparent CPU background.
inline void sourceOver(std::uint8_t* destination,
                       const std::array<std::uint8_t, 4>& source,
                       float opacity) noexcept {
    const float a = opacity * static_cast<float>(source[3]) / 255.0F;
    const float oldAlpha = static_cast<float>(destination[3]) / 255.0F;
    const float retained = oldAlpha * (1.0F - a);
    const float outAlpha = a + retained;
    if (a <= 0.0F) return;
    for (int i = 0; i < 3; ++i) {
        destination[i] = static_cast<std::uint8_t>(std::lround(
            std::clamp((source[i] * a + destination[i] * retained) / outAlpha,
                       0.0F, 255.0F)));
    }
    destination[3] = static_cast<std::uint8_t>(std::lround(outAlpha * 255.0F));
}

// Half-open edge ownership: opposite directions of a shared edge cannot
// both cover a pixel exactly on that edge. Screen Y increases downward.
[[nodiscard]] inline bool coversEdge(float ax, float ay, float bx, float by,
                                     float px, float py, float orientation) noexcept {
    if (orientation < 0.0F) {
        std::swap(ax, bx);
        std::swap(ay, by);
    }
    const float edge = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    return edge > 0.0F || (edge == 0.0F &&
        (by < ay || (by == ay && bx > ax)));
}

} // namespace originalengine::transparency
