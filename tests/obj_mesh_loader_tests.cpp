#include "engine/ObjMeshLoader.hpp"
#include "engine/Transparency.hpp"
#include <limits>

#include <array>
#include <filesystem>
#include <fstream>
#include <system_error>

#include <cmath>
#include <iostream>
#include <sstream>
#include <string>

int main() {
    originalengine::Mesh mesh;
    std::string error;
    std::istringstream obj(
        "# tiny quad\n"
        "o TestQuad\n"
        "v 0 0 0\n"
        "v 1 0 0\n"
        "v 1 1 0\n"
        "v 0 1 0\n"
        "vt 0 0\n"
        "vt 1 0\n"
        "vt 1 1\n"
        "vt 0 1\n"
        "vn 0 0 1\n"
        "f 1/1/1 2/2/1 3/3/1 4/4/1\n");

    if (!originalengine::ObjMeshLoader::loadFromStream(obj, mesh, &error)) {
        std::cerr << "OBJ load failed: " << error << '\n';
        return 1;
    }
    if (mesh.vertices.size() != 4 || mesh.triangles.size() != 2 ||
        mesh.triangles[0].indices != std::array<std::size_t, 3>{0, 1, 2} ||
        mesh.triangles[1].indices != std::array<std::size_t, 3>{0, 2, 3}) {
        std::cerr << "Quad was not parsed and triangulated correctly.\n";
        return 1;
    }
    for (const auto& vertex : mesh.vertices) {
        if (!vertex.hasTexCoord || !vertex.hasNormal ||
            std::abs(vertex.nz - 1.0F) > 1.0e-6F) {
            std::cerr << "Texture coordinates or normals were not preserved.\n";
            return 1;
        }
    }
    if (std::abs(mesh.vertices[2].u - 1.0F) > 1.0e-6F ||
        std::abs(mesh.vertices[2].v - 1.0F) > 1.0e-6F) {
        std::cerr << "UV values were not parsed correctly.\n";
        return 1;
    }

    std::istringstream negativeIndices(
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "vt -0.25 -0.75\nvn 0 1 0\nf -3/-1/-1 -2/-1/-1 -1/-1/-1\n");
    originalengine::Mesh negativeMesh;
    if (!originalengine::ObjMeshLoader::loadFromStream(negativeIndices, negativeMesh, &error) ||
        negativeMesh.triangles.size() != 1 ||
        negativeMesh.triangles[0].indices != std::array<std::size_t, 3>{0, 1, 2} ||
        !negativeMesh.vertices[0].hasTexCoord || !negativeMesh.vertices[0].hasNormal ||
        std::abs(negativeMesh.vertices[0].u + 0.25F) > 1.0e-6F ||
        std::abs(negativeMesh.vertices[0].v + 0.75F) > 1.0e-6F) {
        std::cerr << "Negative OBJ indices or UV coordinates were not handled correctly: " << error << '\n';
        return 1;
    }

    std::istringstream splitAttributes(
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "vt 0 0\nvt 1 0\nvt 0 1\nvt 0.5 0.5\n"
        "f 1/1 2/2 3/3\nf 1/4 3/3 2/2\n");
    originalengine::Mesh splitMesh;
    if (!originalengine::ObjMeshLoader::loadFromStream(splitAttributes, splitMesh, &error) ||
        splitMesh.vertices.size() != 4) {
        std::cerr << "Shared positions with different UVs should split vertices.\n";
        return 1;
    }

    originalengine::Mesh preserved = mesh;
    std::istringstream malformedTrailingSlash(
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1/ 2/ 3/\n");
    if (originalengine::ObjMeshLoader::loadFromStream(malformedTrailingSlash, mesh, &error) ||
        mesh.vertices.size() != preserved.vertices.size() ||
        mesh.triangles.size() != preserved.triangles.size()) {
        std::cerr << "OBJ face vertices with a trailing slash but no UV index must be rejected "
                     "without replacing the output mesh.\n";
        return 1;
    }

    std::istringstream invalid("v 0 0 0\nf 1 2 3\n");
    if (originalengine::ObjMeshLoader::loadFromStream(invalid, mesh, &error) ||
        mesh.vertices.size() != preserved.vertices.size() ||
        mesh.triangles.size() != preserved.triangles.size()) {
        std::cerr << "Invalid input should fail without replacing the output mesh.\n";
        return 1;
    }


    if (mesh.triangles[0].materialIndex != originalengine::MeshTriangle::noMaterial) {
        std::cerr << "Triangles without usemtl must keep the no-material sentinel.\n";
        return 1;
    }

    const std::filesystem::path materialTestDirectory =
        std::filesystem::temp_directory_path() / "GasolineEngineObjMtlTests";
    std::error_code filesystemError;
    std::filesystem::remove_all(materialTestDirectory, filesystemError);
    filesystemError.clear();
    std::filesystem::create_directories(materialTestDirectory / "textures", filesystemError);
    if (filesystemError) {
        std::cerr << "Could not create temporary OBJ/MTL test directory: "
                  << filesystemError.message() << '\n';
        return 1;
    }
    {
        std::ofstream mtl(materialTestDirectory / "materials.mtl");
        mtl << "newmtl Painted Metal\n"
               "Ka 0.1 0.2 0.3\n"
               "Kd 0.4 0.5 0.6\n"
               "Ks 0.7 0.8 0.9\n"
               "Ns 32\n"
               "Tr 0.25\n"
               "map_Kd \"textures/painted metal.ppm\"\n";
    }
    {
        std::ofstream objFile(materialTestDirectory / "model.obj");
        objFile << "mtllib materials.mtl\n"
                   "v 0 0 0\n"
                   "v 1 0 0\n"
                   "v 1 1 0\n"
                   "v 0 1 0\n"
                   "usemtl Painted Metal\n"
                   "f 1 2 3\n"
                   "usemtl Missing Material\n"
                   "f 1 3 4\n";
    }

    originalengine::Mesh materialMesh;
    if (!originalengine::ObjMeshLoader::loadFromFile(
            materialTestDirectory / "model.obj", materialMesh, &error)) {
        std::cerr << "OBJ/MTL load failed: " << error << '\n';
        return 1;
    }
    if (materialMesh.materials.size() != 2 ||
        materialMesh.materials[0].name != "Painted Metal" ||
        materialMesh.materials[1].name != "Missing Material" ||
        materialMesh.triangles.size() != 2 ||
        materialMesh.triangles[0].materialIndex != 0 ||
        materialMesh.triangles[1].materialIndex != 1) {
        std::cerr << "MTL definitions or per-triangle usemtl assignments were not preserved.\n";
        return 1;
    }
    const auto& parsedMaterial = materialMesh.materials[0];
    const auto expectedTexturePath =
        (materialTestDirectory / "textures" / "painted metal.ppm").lexically_normal();
    if (std::abs(parsedMaterial.ambient[0] - 0.1F) > 1.0e-6F ||
        std::abs(parsedMaterial.diffuse[1] - 0.5F) > 1.0e-6F ||
        std::abs(parsedMaterial.specular[2] - 0.9F) > 1.0e-6F ||
        std::abs(parsedMaterial.shininess - 32.0F) > 1.0e-6F ||
        std::abs(parsedMaterial.opacity - 0.75F) > 1.0e-6F ||
        parsedMaterial.diffuseTexturePath != expectedTexturePath) {
        std::cerr << "MTL color, shininess, transparency, or relative map_Kd path is incorrect.\n";
        return 1;
    }
    const auto* mappedTexturePath = originalengine::diffuseTexturePathForTriangle(
        materialMesh, materialMesh.triangles[0]);
    const auto* unresolvedTexturePath = originalengine::diffuseTexturePathForTriangle(
        materialMesh, materialMesh.triangles[1]);
    const auto* unassignedTexturePath = originalengine::diffuseTexturePathForTriangle(
        mesh, mesh.triangles[0]);
    if (mappedTexturePath == nullptr || *mappedTexturePath != expectedTexturePath ||
        unresolvedTexturePath != nullptr || unassignedTexturePath != nullptr) {
        std::cerr << "Per-triangle map_Kd selection or fallback is incorrect.\n";
        return 1;
    }

    const auto parsedDiffuse = originalengine::diffuseColorForTriangle(
        materialMesh, materialMesh.triangles[0]);
    const auto unresolvedDiffuse = originalengine::diffuseColorForTriangle(
        materialMesh, materialMesh.triangles[1]);
    const auto unassignedDiffuse = originalengine::diffuseColorForTriangle(
        mesh, mesh.triangles[0]);
    if (std::abs(parsedDiffuse[0] - 0.4F) > 1.0e-6F ||
        std::abs(parsedDiffuse[1] - 0.5F) > 1.0e-6F ||
        std::abs(parsedDiffuse[2] - 0.6F) > 1.0e-6F ||
        unresolvedDiffuse != std::array<float, 3>{1.0F, 1.0F, 1.0F} ||
        unassignedDiffuse != std::array<float, 3>{1.0F, 1.0F, 1.0F}) {
        std::cerr << "Per-triangle Kd selection or white fallback is incorrect.\n";
        return 1;
    }

    originalengine::Mesh clampedMaterialMesh;
    originalengine::MeshTriangle clampedTriangle;
    clampedTriangle.materialIndex = 0;
    clampedMaterialMesh.materials.emplace_back();
    clampedMaterialMesh.materials[0].diffuse = {-0.25F, 0.35F, 1.4F};
    const auto clampedDiffuse = originalengine::diffuseColorForTriangle(
        clampedMaterialMesh, clampedTriangle);
    if (clampedDiffuse != std::array<float, 3>{0.0F, 0.35F, 1.0F}) {
        std::cerr << "MTL Kd values were not clamped to the renderer's supported range.\n";
        return 1;
    }

    if (std::abs(originalengine::opacityForTriangle(materialMesh, materialMesh.triangles[0]) -
                0.75F) > 1.0e-6F ||
        originalengine::opacityForTriangle(materialMesh, materialMesh.triangles[1]) != 1.0F ||
        originalengine::opacityForTriangle(mesh, mesh.triangles[0]) != 1.0F) {
        std::cerr << "Parsed Tr or opaque material fallback was incorrect.\n";
        return 1;
    }
    for (const auto& [input, expected] : std::array<std::array<float, 2>, 5>{{
        {{-1.0F, 0.0F}}, {{0.0F, 0.0F}}, {{0.5F, 0.5F}}, {{2.0F, 1.0F}},
        {{std::numeric_limits<float>::quiet_NaN(), 1.0F}}
    }}) {
        clampedMaterialMesh.materials[0].opacity = input;
        if (originalengine::opacityForTriangle(clampedMaterialMesh, clampedTriangle) != expected) {
            std::cerr << "Material opacity was not safely bounded.\n";
            return 1;
        }
    }
    using originalengine::transparency::sourceOver;
    std::array<std::uint8_t, 4> pixel{0, 0, 255, 255};
    sourceOver(pixel.data(), {255, 0, 0, 255}, 0.5F);
    if (pixel != std::array<std::uint8_t, 4>{128, 0, 128, 255}) return 1;
    sourceOver(pixel.data(), {0, 255, 0, 255}, 0.0F);
    if (pixel != std::array<std::uint8_t, 4>{128, 0, 128, 255}) return 1;
    std::array<std::uint8_t, 4> clear{};
    sourceOver(clear.data(), {255, 0, 0, 255}, 0.5F);
    if (clear != std::array<std::uint8_t, 4>{255, 0, 0, 128}) return 1;
    sourceOver(clear.data(), {0, 0, 255, 255}, 0.5F);
    if (clear[0] < 84 || clear[0] > 86 || clear[2] < 169 || clear[2] > 171 ||
        clear[3] != 192) return 1;
    using originalengine::transparency::coversEdge;
    if (coversEdge(0, 0, 2, 2, 1, 1, 1) ==
        coversEdge(2, 2, 0, 0, 1, 1, 1) ||
        coversEdge(0, 0, 2, 2, 1, 1, 1) != coversEdge(2, 2, 0, 0, 1, 1, -1)) {
        std::cerr << "Shared transparent edges must be owned by one triangle.\n";
        return 1;
    }

    const auto parsedShading = originalengine::materialShadingForTriangle(
        materialMesh, materialMesh.triangles[0]);
    const float expectedRoughness = std::sqrt(2.0F / 34.0F);
    if (!parsedShading.hasMaterial ||
        parsedShading.ambient != std::array<float, 3>{0.1F, 0.2F, 0.3F} ||
        parsedShading.specular != std::array<float, 3>{0.7F, 0.8F, 0.9F} ||
        std::abs(parsedShading.shininess - 32.0F) > 1.0e-6F ||
        std::abs(originalengine::roughnessFromMtlShininess(parsedShading.shininess) -
                 expectedRoughness) > 1.0e-6F) {
        std::cerr << "MTL Ka/Ks/Ns values or the Ns-to-roughness mapping are incorrect.\n";
        return 1;
    }
    const auto unassignedShading = originalengine::materialShadingForTriangle(
        mesh, mesh.triangles[0]);
    if (unassignedShading.hasMaterial) {
        std::cerr << "Unassigned triangles must retain the renderer's default material path.\n";
        return 1;
    }

    clampedMaterialMesh.materials[0].ambient = {-0.25F, 0.35F, 1.4F};
    clampedMaterialMesh.materials[0].specular = {1.2F, -0.2F, 0.45F};
    clampedMaterialMesh.materials[0].shininess = 1500.0F;
    const auto clampedShading = originalengine::materialShadingForTriangle(
        clampedMaterialMesh, clampedTriangle);
    if (clampedShading.ambient != std::array<float, 3>{0.0F, 0.35F, 1.0F} ||
        clampedShading.specular != std::array<float, 3>{1.0F, 0.0F, 0.45F} ||
        clampedShading.shininess != 1000.0F ||
        originalengine::roughnessFromMtlShininess(1500.0F) < 0.045F) {
        std::cerr << "MTL Ka/Ks/Ns values were not bounded for renderer use.\n";
        return 1;
    }

    const originalengine::Mesh preservedMaterialMesh = materialMesh;
    {
        std::ofstream badMtl(materialTestDirectory / "broken.mtl");
        badMtl << "newmtl Broken\nKd 0.2 0.3\n";
    }
    {
        std::ofstream badObj(materialTestDirectory / "broken.obj");
        badObj << "mtllib broken.mtl\n"
                  "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
                  "usemtl Broken\nf 1 2 3\n";
    }
    if (originalengine::ObjMeshLoader::loadFromFile(
            materialTestDirectory / "broken.obj", materialMesh, &error) ||
        materialMesh.vertices.size() != preservedMaterialMesh.vertices.size() ||
        materialMesh.triangles.size() != preservedMaterialMesh.triangles.size() ||
        materialMesh.materials.size() != preservedMaterialMesh.materials.size() ||
        materialMesh.materials[0].name != preservedMaterialMesh.materials[0].name) {
        std::cerr << "Malformed MTL data must fail without replacing the output mesh.\n";
        return 1;
    }
    std::filesystem::remove_all(materialTestDirectory, filesystemError);

    std::cout << "OBJ mesh loader tests passed.\n";
    return 0;
}
