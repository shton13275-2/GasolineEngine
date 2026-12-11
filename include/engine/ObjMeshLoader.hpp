#pragma once

#include "engine/Mesh.hpp"

#include <filesystem>
#include <iosfwd>
#include <string>

namespace originalengine {

// Loads Wavefront OBJ positions, optional texture coordinates/normals, faces,
// and referenced MTL material metadata. File-backed paths resolve relative to
// the OBJ and MTL files respectively.
class ObjMeshLoader {
public:
    [[nodiscard]] static bool loadFromFile(
        const std::filesystem::path& path, Mesh& output, std::string* error = nullptr);

    [[nodiscard]] static bool loadFromStream(
        std::istream& input, Mesh& output, std::string* error = nullptr);

    // Stream callers can provide the directory used to resolve mtllib paths.
    [[nodiscard]] static bool loadFromStream(
        std::istream& input, Mesh& output,
        const std::filesystem::path& materialDirectory,
        std::string* error = nullptr);
};

} // namespace originalengine
