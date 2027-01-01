#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace originalengine::texture_detail {

enum class CompressedFormat { png, jpeg };

struct Dimensions {
    std::uint32_t width{};
    std::uint32_t height{};
};

inline constexpr std::uint64_t maxFileBytes = 64ULL * 1024 * 1024;
inline constexpr std::uint64_t maxPixels = 16ULL * 1024 * 1024;
inline constexpr std::uint32_t maxDimension = 16384;

[[nodiscard]] inline bool validDimensions(std::uint64_t w, std::uint64_t h) noexcept {
    return w > 0 && h > 0 && w <= maxDimension && h <= maxDimension &&
           w * h <= maxPixels;
}

// Inspect only enough of the container header to bound allocations before
// calling the native decoder. The native decoder validates the image itself.
[[nodiscard]] inline bool compressedDimensions(std::span<const std::uint8_t> bytes,
    CompressedFormat format, Dimensions& out) noexcept {
    const auto be16 = [&](std::size_t i) {
        return (static_cast<std::uint32_t>(bytes[i]) << 8) | bytes[i+1];
    };
    const auto be32 = [&](std::size_t i) {
        return (be16(i) << 16) | be16(i+2);
    };
    Dimensions size{};
    if (format == CompressedFormat::png) {
        constexpr std::uint8_t sig[]{137, 80, 78, 71, 13, 10, 26, 10};
        if (bytes.size() < 33) return false;
        for (std::size_t i = 0; i < sizeof(sig); ++i)
            if (bytes[i] != sig[i]) return false;
        if (be32(8) != 13 || bytes[12] != 'I' || bytes[13] != 'H' ||
            bytes[14] != 'D' || bytes[15] != 'R') return false;
        size = {be32(16), be32(20)};
    } else {
        if (bytes.size() < 4 || bytes[0] != 0xff || bytes[1] != 0xd8) return false;
        std::size_t pos = 2;
        while (pos < bytes.size()) {
            if (bytes[pos++] != 0xff) return false;
            while (pos < bytes.size() && bytes[pos] == 0xff) ++pos;
            if (pos == bytes.size()) return false;
            const auto marker = bytes[pos++];
            if (marker == 0xda || marker == 0xd9 || marker == 0x00 ||
                marker == 0xd8 || (marker >= 0xd0 && marker <= 0xd7)) return false;
            if (marker == 0x01) continue;
            if (bytes.size() - pos < 2) return false;
            const auto length = be16(pos);
            if (length < 2 || length > bytes.size() - pos) return false;
            // Baseline, extended sequential and progressive 8-bit JPEG.
            if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
                if (length < 8 || bytes[pos+2] != 8) return false;
                size = {be16(pos+5), be16(pos+3)};
                break;
            }
            pos += length;
        }
    }
    if (!validDimensions(size.width, size.height)) return false;
    out = size;
    return true;
}

[[nodiscard]] inline std::uint8_t premultiply(std::uint8_t color, std::uint8_t alpha) noexcept {
    return static_cast<std::uint8_t>((static_cast<unsigned>(color) * alpha + 127U) / 255U);
}

[[nodiscard]] inline std::uint8_t unpremultiply(std::uint8_t color, std::uint8_t alpha) noexcept {
    if (alpha == 0) return 0;
    const unsigned result = (static_cast<unsigned>(color) * 255U + alpha / 2U) / alpha;
    return static_cast<std::uint8_t>(result > 255U ? 255U : result);
}

} // namespace originalengine::texture_detail
