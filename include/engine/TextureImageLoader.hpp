#pragma once

#include "engine/PpmImageLoader.hpp"

namespace originalengine {

// Shared CPU/GPU decoder. P3 PPM/PNM and BMP remain portable; PNG and JPEG
// use the installed Windows or Apple platform codec. Output is replaced only
// on success; PNG RGBA pixels are straight alpha.
class TextureImageLoader {
public:
    [[nodiscard]] static bool loadFromFile(
        const std::filesystem::path& path, RgbaImage& output, std::string* error = nullptr);
};

} // namespace originalengine
