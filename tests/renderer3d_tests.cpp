#include "engine/Renderer3D.hpp"
#include "engine/Camera.hpp"
#include "engine/Transparency.hpp"

#include <memory>

#include <iostream>

int main() {
    const SDL_Point invalid = originalengine::Renderer3D::softwareRenderSize(0, 720);
    if (invalid.x != 0 || invalid.y != 0) {
        std::cerr << "Invalid output sizes must remain invalid.\n";
        return 1;
    }

    const SDL_Point native = originalengine::Renderer3D::softwareRenderSize(800, 450);
    if (native.x != 800 || native.y != 450) {
        std::cerr << "Sizes within the software budget must not be scaled.\n";
        return 1;
    }

    const SDL_Point scaled = originalengine::Renderer3D::softwareRenderSize(1920, 1080);
    if (scaled.x != 800 || scaled.y != 450) {
        std::cerr << "Large output must be scaled to the software pixel budget.\n";
        return 1;
    }

    const SDL_Point portrait = originalengine::Renderer3D::softwareRenderSize(1080, 1920);
    if (static_cast<std::size_t>(portrait.x) * static_cast<std::size_t>(portrait.y) >
        800U * 450U) {
        std::cerr << "Scaled output exceeded the software pixel budget.\n";
        return 1;
    }

    // Exercise the actual CPU rasterizer on a headless SDL software surface.
    using namespace originalengine;
    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surface(
        SDL_CreateSurface(320, 240, SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    if (!surface) { std::cerr << SDL_GetError() << '\n'; return 1; }
    const std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateSoftwareRenderer(surface.get()), SDL_DestroyRenderer);
    if (!renderer) { std::cerr << SDL_GetError() << '\n'; return 1; }
    Renderer3D cpu(renderer.get());
    Camera camera;
    const auto plane = [](float z, const std::array<float, 3>& ambient) {
        Mesh mesh;
        // Same projected footprint for different depths, outside the demo cube.
        mesh.vertices = {{0.47F*z, -0.10F*z, z},
                         {0.55F*z,  0.10F*z, z},
                         {0.63F*z, -0.10F*z, z}};
        mesh.triangles.push_back({{0, 1, 2}, 0});
        MeshMaterial material;
        material.ambient = ambient;
        material.diffuse = {0, 0, 0};
        mesh.materials.push_back(material);
        return mesh;
    };
    Mesh nearMesh = plane(2.0F, {1, 0, 0});
    Mesh farMesh = plane(3.0F, {0, 0, 1});
    SceneObject nearObject{"near"};
    SceneObject farObject{"far"};
    const SceneRenderItem nearItem{&nearMesh, &nearObject};
    const SceneRenderItem farItem{&farMesh, &farObject};
    using Pixel = std::array<Uint8, 4>;
    const auto read = [&](const std::vector<SceneRenderItem>& items, Pixel& pixel) {
        if (!cpu.render(320, 240, 1.0, camera, items)) return false;
        const SDL_Rect rect{293, 120, 1, 1};
        const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> sample(
            SDL_RenderReadPixels(renderer.get(), &rect), SDL_DestroySurface);
        return sample && SDL_ReadSurfacePixel(sample.get(), 0, 0,
            &pixel[0], &pixel[1], &pixel[2], &pixel[3]);
    };
    const auto close = [](const Pixel& a, const Pixel& b) {
        for (std::size_t i = 0; i < 3; ++i)
            if (std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])) > 2) return false;
        return true;
    };
    Pixel background{}, nearColor{}, farColor{}, actual{}, reversed{};
    if (!read({}, background) || !read({nearItem}, nearColor) ||
        !read({farItem}, farColor) || close(nearColor, background) ||
        close(farColor, background)) {
        std::cerr << "CPU transparency fixture could not render opaque reference pixels.\n";
        return 1;
    }
    nearMesh.materials[0].opacity = 0.0F;
    if (!read({nearItem, farItem}, actual) || !close(actual, farColor)) return 1;
    nearMesh.materials[0].opacity = 0.5F;
    Pixel expected = farColor;
    transparency::sourceOver(expected.data(), nearColor, 0.5F);
    if (!read({nearItem, farItem}, actual) || !close(actual, expected)) return 1;
    farMesh.materials[0].opacity = 0.5F;
    expected = background;
    transparency::sourceOver(expected.data(), farColor, 0.5F);
    transparency::sourceOver(expected.data(), nearColor, 0.5F);
    if (!read({nearItem, farItem}, actual) || !read({farItem, nearItem}, reversed) ||
        !close(actual, expected) || !close(actual, reversed)) {
        std::cerr << "Transparent triangles were not composited back-to-front.\n";
        return 1;
    }
    nearMesh.materials[0].opacity = 1.0F;
    if (!read({farItem, nearItem}, actual) || !close(actual, nearColor)) {
        std::cerr << "Transparent geometry behind opaque geometry must be occluded.\n";
        return 1;
    }

    std::cout << "Renderer size tests passed.\n";
    return 0;
}
