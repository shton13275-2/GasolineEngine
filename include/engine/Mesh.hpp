#pragma once

#include <array>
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

} // namespace originalengine
