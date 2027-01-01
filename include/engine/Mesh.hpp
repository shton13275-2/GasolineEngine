#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace originalengine {

struct MeshVertex {
    float x{0.0F};
    float y{0.0F};
    float z{0.0F};
    float u{0.0F};
    float v{0.0F};
    float nx{0.0F};
    float ny{0.0F};
    float nz{0.0F};
    bool hasTexCoord{false};
    bool hasNormal{false};
};

// Parsed Wavefront material metadata. This is data only; renderers decide
// when and how to apply it.
struct MeshMaterial {
    std::string name;
    std::array<float, 3> ambient{0.0F, 0.0F, 0.0F};
    std::array<float, 3> diffuse{1.0F, 1.0F, 1.0F};
    std::array<float, 3> specular{0.0F, 0.0F, 0.0F};
    float shininess{0.0F};
    float opacity{1.0F};
    std::filesystem::path diffuseTexturePath;
};

struct MeshTriangle {
    static constexpr std::size_t noMaterial = std::numeric_limits<std::size_t>::max();

    std::array<std::size_t, 3> indices{};
    std::size_t materialIndex{noMaterial};
};

// Indexed triangle mesh. OBJ vertices may be duplicated when a position has
// different UV or normal indices on different face corners. Triangles may
// reference one material from the materials collection.
struct Mesh {
    std::vector<MeshVertex> vertices;
    std::vector<MeshTriangle> triangles;
    std::vector<MeshMaterial> materials;

    [[nodiscard]] bool empty() const noexcept {
        return vertices.empty() || triangles.empty();
    }
};

// Returns a triangle's MTL Kd value. Unassigned or invalid material indices
// preserve the renderers' existing base color through a white multiplier.
[[nodiscard]] inline std::array<float, 3> diffuseColorForTriangle(
    const Mesh& mesh, const MeshTriangle& triangle) noexcept {
    if (triangle.materialIndex >= mesh.materials.size()) {
        return {1.0F, 1.0F, 1.0F};
    }

    const auto sanitize = [](float component) noexcept {
        return std::isfinite(component)
            ? std::clamp(component, 0.0F, 1.0F)
            : 1.0F;
    };
    const auto& diffuse = mesh.materials[triangle.materialIndex].diffuse;
    return {sanitize(diffuse[0]), sanitize(diffuse[1]), sanitize(diffuse[2])};
}

// MTL d is opacity (Tr is converted by the loader). Missing or invalid
// material assignments retain the existing opaque rendering behavior.
[[nodiscard]] inline float opacityForTriangle(
    const Mesh& mesh, const MeshTriangle& triangle) noexcept {
    if (triangle.materialIndex >= mesh.materials.size()) return 1.0F;
    const float opacity = mesh.materials[triangle.materialIndex].opacity;
    return std::isfinite(opacity) ? std::clamp(opacity, 0.0F, 1.0F) : 1.0F;
}

// Returns the diffuse texture assigned to a triangle, or nullptr when the
// triangle has no valid material assignment or that material has no map_Kd.
[[nodiscard]] inline const std::filesystem::path* diffuseTexturePathForTriangle(
    const Mesh& mesh, const MeshTriangle& triangle) noexcept {
    if (triangle.materialIndex >= mesh.materials.size()) return nullptr;
    const auto& path = mesh.materials[triangle.materialIndex].diffuseTexturePath;
    return path.empty() ? nullptr : &path;
}

struct MeshTriangleMaterialShading {
    bool hasMaterial{false};
    std::array<float, 3> ambient{0.0F, 0.0F, 0.0F};
    std::array<float, 3> specular{0.0F, 0.0F, 0.0F};
    float shininess{0.0F};
};

// Returns finite, bounded MTL shading inputs for one triangle. Missing
// material assignments preserve the renderers' existing default path.
[[nodiscard]] inline MeshTriangleMaterialShading materialShadingForTriangle(
    const Mesh& mesh, const MeshTriangle& triangle) noexcept {
    if (triangle.materialIndex >= mesh.materials.size()) {
        return {};
    }

    const auto sanitizeColor = [](float component) noexcept {
        return std::isfinite(component)
            ? std::clamp(component, 0.0F, 1.0F)
            : 0.0F;
    };
    const auto& material = mesh.materials[triangle.materialIndex];
    MeshTriangleMaterialShading result;
    result.hasMaterial = true;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        result.ambient[channel] = sanitizeColor(material.ambient[channel]);
        result.specular[channel] = sanitizeColor(material.specular[channel]);
    }
    result.shininess = std::isfinite(material.shininess)
        ? std::clamp(material.shininess, 0.0F, 1000.0F)
        : 0.0F;
    return result;
}

// MTL Ns is a Phong exponent; this maps it monotonically to the GPU's GGX
// perceptual roughness. It is an approximation, not an exact BRDF conversion.
[[nodiscard]] inline float roughnessFromMtlShininess(float shininess) noexcept {
    const float safeShininess = std::isfinite(shininess)
        ? std::clamp(shininess, 0.0F, 1000.0F)
        : 0.0F;
    return std::clamp(
        std::sqrt(2.0F / (safeShininess + 2.0F)), 0.045F, 1.0F);
}

} // namespace originalengine
