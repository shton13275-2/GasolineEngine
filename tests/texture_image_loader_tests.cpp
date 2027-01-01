#include "engine/TextureImageLoader.hpp"
#include "engine/TextureDecodeRules.hpp"
#include "texture_fixtures.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <system_error>

int main() {
    using namespace originalengine;
    using namespace originalengine::texture_detail;
    Dimensions dims{};
    if (!compressedDimensions(texture_fixtures::rgbaPng, CompressedFormat::png, dims) ||
        dims.width != 2 || dims.height != 2 ||
        !compressedDimensions(texture_fixtures::solidJpeg, CompressedFormat::jpeg, dims) ||
        dims.width != 4 || dims.height != 3) return 1;
    if (compressedDimensions(texture_fixtures::rgbaPng, CompressedFormat::jpeg, dims) ||
        compressedDimensions(std::span(texture_fixtures::solidJpeg).first(6),
                             CompressedFormat::jpeg, dims) ||
        validDimensions(16384, 16384) || validDimensions(0, 10)) return 1;
    if (premultiply(255, 0) != 0 || premultiply(255, 128) != 128 ||
        unpremultiply(128, 128) != 255 || unpremultiply(255, 0) != 0) return 1;

    const auto directory = std::filesystem::temp_directory_path() / "GasolineEngineTextureLoaderTests";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) return 1;
    struct Cleanup { std::filesystem::path path; ~Cleanup() {
        std::error_code ignored; std::filesystem::remove_all(path, ignored);
    }} cleanup{directory};
    if (!texture_fixtures::write(directory / "rgba.PNG", texture_fixtures::rgbaPng) ||
        !texture_fixtures::write(directory / "white.png", texture_fixtures::whiteOpaquePng) ||
        !texture_fixtures::write(directory / "solid.JPEG", texture_fixtures::solidJpeg) ||
        !texture_fixtures::write(directory / "solid.bmp", texture_fixtures::solidBmp) ||
        !texture_fixtures::write(directory / "wrong.jpg", texture_fixtures::rgbaPng)) return 1;
    RgbaImage image;
    std::string error;
    const auto load = [&](const char* name) {
        if (TextureImageLoader::loadFromFile(directory / name, image, &error)) return true;
        std::cerr << name << ": " << error << '\n'; return false;
    };
    if (!load("solid.bmp") || image.width != 2 || image.height != 2 ||
        image.hasTransparency || image.pixels[0] != 10 || image.pixels[1] != 30 ||
        image.pixels[2] != 80 || image.pixels[3] != 255) return 1;
#if defined(_WIN32) || defined(__APPLE__)
    if (!load("rgba.PNG") || image.width != 2 || image.height != 2 ||
        !image.hasTransparency || image.pixels[3] != 255 || image.pixels[7] != 128 ||
        image.pixels[11] != 0 || image.pixels[15] != 64 ||
        image.pixels[0] < 250 || image.pixels[5] < 250) return 1;
    if (!load("white.png") || image.hasTransparency || image.pixels[3] != 255) return 1;
    if (!load("solid.JPEG") || image.width != 4 || image.height != 3 ||
        image.hasTransparency) return 1;
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        if (std::abs(static_cast<int>(image.pixels[i]) - 80) > 5 ||
            std::abs(static_cast<int>(image.pixels[i+1]) - 140) > 5 ||
            std::abs(static_cast<int>(image.pixels[i+2]) - 200) > 5 ||
            image.pixels[i+3] != 255) return 1;
    }
#endif
    const auto preserved = image;
    if (TextureImageLoader::loadFromFile(directory / "wrong.jpg", image, &error) ||
        error.empty() || image.pixels != preserved.pixels ||
        image.width != preserved.width || image.height != preserved.height ||
        image.hasTransparency != preserved.hasTransparency) return 1;
    auto oversized = std::to_array(texture_fixtures::rgbaPng);
    oversized[16] = 0x7f; // reject huge width before invoking codec
    if (compressedDimensions(oversized, CompressedFormat::png, dims)) return 1;
    {
        std::ofstream out(directory / "large.png", std::ios::binary);
        out.write(reinterpret_cast<const char*>(oversized.data()),
                  static_cast<std::streamsize>(oversized.size()));
    }
    if (TextureImageLoader::loadFromFile(directory / "large.png", image, &error) ||
        error.empty() || image.pixels != preserved.pixels) return 1;
    std::cout << "Texture image loader tests passed.\n";
    return 0;
}
