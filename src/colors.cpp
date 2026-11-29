#include "colors.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr std::uint32_t kMask = (1u << 24) - 1u;

std::uint32_t bitReverse24(std::uint32_t value) {
    value = ((value & 0x555555u) << 1) | ((value >> 1) & 0x555555u);
    value = ((value & 0x333333u) << 2) | ((value >> 2) & 0x333333u);
    value = ((value & 0x0F0F0Fu) << 4) | ((value >> 4) & 0x0F0F0Fu);
    value = ((value & 0x0000FFu) << 16) | (value & 0x00FF00u) |
            ((value >> 16) & 0x0000FFu);
    return value & kMask;
}

double hueChannel(double m1, double m2, double hue) {
    hue -= std::floor(hue);
    if (hue < 1.0 / 6.0) {
        return m1 + (m2 - m1) * hue * 6.0;
    }
    if (hue < 0.5) {
        return m2;
    }
    if (hue < 2.0 / 3.0) {
        return m1 + (m2 - m1) * (2.0 / 3.0 - hue) * 6.0;
    }
    return m1;
}

std::uint8_t toByte(double value) {
    return static_cast<std::uint8_t>(
        std::clamp(std::lround(value * 255.0), 0L, 255L));
}

}  // namespace

Rgba generatedColor(std::uint32_t seed, std::uint32_t index) {
    constexpr double kGoldenRatio = 0.6180339887498949;
    const std::uint32_t ordinal = std::max(1u, index);
    const std::uint32_t n = ordinal + seed;
    const std::uint32_t mixed =
        (0x9E3779u * ((n - 1u) & kMask) + 0xEBCA6Bu) & kMask;
    const std::uint32_t entropy = bitReverse24(mixed);

    const double hue = std::fmod(static_cast<double>(n) * kGoldenRatio, 1.0);
    const double saturation =
        0.40 + static_cast<double>((entropy >> 7) & 0x7Fu) / 127.0 * 0.25;
    const double lightness =
        0.45 + static_cast<double>(entropy & 0x7Fu) / 127.0 * 0.25;
    const double m2 = lightness <= 0.5
                          ? lightness * (1.0 + saturation)
                          : lightness + saturation - lightness * saturation;
    const double m1 = 2.0 * lightness - m2;

    return {toByte(hueChannel(m1, m2, hue + 1.0 / 3.0)),
            toByte(hueChannel(m1, m2, hue)),
            toByte(hueChannel(m1, m2, hue - 1.0 / 3.0)), 255};
}
