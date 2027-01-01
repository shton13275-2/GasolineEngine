#include "engine/Transparency.hpp"
#include "engine/GpuRenderer.hpp"
#include "engine/GpuGeometryRules.hpp"
#include "engine/TouchOverlay.hpp"
#include "engine/PpmImageLoader.hpp"

#include <algorithm>
#include <cctype>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace originalengine {
namespace {

struct GpuVertex {
    float position[3];
    float normal[3];
    float color[3];
    float uv[2];
    float hasTexCoord;
    float ambient[3];
    float specular[3];
    float shininess;
    float hasMaterial;
};

struct GeometryMaterialRange {
    Uint32 firstIndex{0};
    Uint32 indexCount{0};
    std::size_t materialIndex{MeshTriangle::noMaterial};
    float opacity{1.0F};
    Vec3 centroid{};
};

using Matrix4 = std::array<float, 16>;

struct ObjectConstants {
    Matrix4 mvp{};
    Matrix4 model{};
    Matrix4 normalMatrix{};
    float cameraPosition[4]{};
    float materialFlags[4]{};
    float pointLightPositionRange[4]{};
    float pointLightColorIntensity[4]{};
    Matrix4 shadowMvp{};
    float depthFlags[4]{};
};

struct CompositeConstants {
    Matrix4 inverseViewProjection{};
    Matrix4 viewProjection{};
    float cameraPosition[4]{};
    float depthFlags[4]{};
    float projectionDepth[4]{};
    float floorNormal[4]{};
};

constexpr char vertexSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;

struct VertexInput {
    float3 position [[attribute(0)]];
    float3 normal [[attribute(1)]];
    float3 color [[attribute(2)]];
    float2 uv [[attribute(3)]];
    float hasTexCoord [[attribute(4)]];
    float3 materialAmbient [[attribute(5)]];
    float3 materialSpecular [[attribute(6)]];
    float materialShininess [[attribute(7)]];
    float hasMtlMaterial [[attribute(8)]];
};

struct VertexOutput {
    float4 position [[position]];
    float3 normal;
    float3 color;
    float3 materialAmbient;
    float3 materialSpecular;
    float materialShininess;
    float hasMtlMaterial;
    float2 uv;
    float hasTexCoord;
    float3 viewDirection;
    float3 worldPosition;
    float4 pointLightPositionRange;
    float4 pointLightColorIntensity;
    float isFloor;
    float isEmissive;
    float materialMetallic;
    float materialRoughness;
    float4 lightSpacePosition;
    float shadowDepthPacked;
    float materialOpacity [[flat]];
};

struct CameraConstants {
    float4x4 mvp;
    float4x4 model;
    float4x4 normalMatrix;
    float4 cameraPosition;
    float4 materialFlags;
    float4 pointLightPositionRange;
    float4 pointLightColorIntensity;
    float4x4 shadowMvp;
    float4 depthFlags;
};

vertex VertexOutput main_vertex(
    VertexInput input [[stage_in]],
    constant CameraConstants& camera [[buffer(0)]])
{
    VertexOutput output;
    const float4 worldPosition = camera.model * float4(input.position, 1.0);
    output.position = camera.mvp * float4(input.position, 1.0);
    output.normal = normalize((camera.normalMatrix * float4(input.normal, 0.0)).xyz);
    output.color = input.color;
    output.materialAmbient = input.materialAmbient;
    output.materialSpecular = input.materialSpecular;
    output.materialShininess = input.materialShininess;
    output.hasMtlMaterial = input.hasMtlMaterial;
    output.uv = input.uv;
    output.hasTexCoord = input.hasTexCoord;
    output.viewDirection = normalize(camera.cameraPosition.xyz - worldPosition.xyz);
    output.worldPosition = worldPosition.xyz;
    output.pointLightPositionRange = camera.pointLightPositionRange;
    output.pointLightColorIntensity = camera.pointLightColorIntensity;
    output.isFloor = camera.materialFlags.x;
    output.isEmissive = camera.materialFlags.y;
    output.materialMetallic = camera.materialFlags.z;
    output.materialRoughness = camera.materialFlags.w;
    output.lightSpacePosition = camera.shadowMvp * worldPosition;
    output.shadowDepthPacked = camera.depthFlags.x;
    output.materialOpacity = camera.depthFlags.y;
    return output;
}
)metal";

constexpr char fragmentSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;

struct VertexOutput {
    float4 position [[position]];
    float3 normal;
    float3 color;
    float3 materialAmbient;
    float3 materialSpecular;
    float materialShininess;
    float hasMtlMaterial;
    float2 uv;
    float hasTexCoord;
    float3 viewDirection;
    float3 worldPosition;
    float4 pointLightPositionRange;
    float4 pointLightColorIntensity;
    float isFloor;
    float isEmissive;
    float materialMetallic;
    float materialRoughness;
    float4 lightSpacePosition;
    float shadowDepthPacked;
    float materialOpacity [[flat]];
};

struct CameraConstants {
    float4x4 mvp;
    float4x4 model;
    float4x4 normalMatrix;
    float4 cameraPosition;
    float4 materialFlags;
    float4 pointLightPositionRange;
    float4 pointLightColorIntensity;
};

fragment float4 main_fragment(
    VertexOutput input [[stage_in]],
    texture2d<float> baseColorTexture [[texture(0)]],
    sampler baseColorSampler [[sampler(0)]],
    texture2d<float> shadowMap [[texture(1)]],
    sampler shadowSampler [[sampler(1)]])
{
    const float3 sampledColor = input.hasTexCoord < 0.5
        ? input.color
        : baseColorTexture.sample(baseColorSampler, input.uv).rgb * input.color;
    const float3 normal = normalize(input.normal);
    const bool floorSurface = input.isFloor > 0.5;
    const float3 cyanTint = floorSurface
        ? float3(0.025, 0.20, 0.32)
        : float3(0.12, 0.78, 1.0);
    const float3 albedo = sampledColor * cyanTint;
    const float metallic = clamp(input.materialMetallic, 0.0, 1.0);
    const bool hasMtlMaterial = input.hasMtlMaterial > 0.5;
    const float roughness = hasMtlMaterial
        ? clamp(sqrt(2.0 / (max(input.materialShininess, 0.0) + 2.0)), 0.045, 1.0)
        : clamp(input.materialRoughness, 0.045, 1.0);
    const float alpha = roughness * roughness;
    const float alphaSquared = alpha * alpha;
    const float3 viewDirection = normalize(input.viewDirection);
    const float3 materialF0 = hasMtlMaterial
        ? clamp(input.materialSpecular, float3(0.0), float3(1.0))
        : float3(0.04);
    const float3 f0 = mix(materialF0, albedo, metallic);

    // Cook-Torrance BRDF with GGX normal distribution, Smith-Schlick
    // geometry, and Schlick Fresnel. Kept in one forward pass for mobile GPUs.
    const float3 directionalLight = normalize(float3(-0.35, 0.8, -0.45));
    const float3 directionalHalf = normalize(viewDirection + directionalLight);
    const float nDotV = max(dot(normal, viewDirection), 0.001);
    const float nDotL = max(dot(normal, directionalLight), 0.0);
    const float nDotH = max(dot(normal, directionalHalf), 0.0);
    const float vDotH = max(dot(viewDirection, directionalHalf), 0.0);
    const float denominator = nDotH * nDotH * (alphaSquared - 1.0) + 1.0;
    const float distribution = alphaSquared /
        max(3.14159265 * denominator * denominator, 0.001);
    const float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    const float geometryV = nDotV / (nDotV * (1.0 - k) + k);
    const float geometryL = nDotL / (nDotL * (1.0 - k) + k);
    const float3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vDotH, 5.0);
    const float3 specular = distribution * geometryV * geometryL * fresnel /
        max(4.0 * nDotV * max(nDotL, 0.001), 0.001);
    const float3 diffuseWeight = (1.0 - fresnel) * (1.0 - metallic);
    const float3 directionalBrdf =
        diffuseWeight * albedo / 3.14159265 + specular;
    float shadowVisibility = 1.0;
    if (input.lightSpacePosition.w > 0.0001) {
        const float3 ndc = input.lightSpacePosition.xyz / input.lightSpacePosition.w;
        const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (all(uv >= float2(0.0)) && all(uv <= float2(1.0)) && ndc.z >= 0.0 && ndc.z <= 1.0) {
            const float2 texel = 1.0 / float2(shadowMap.get_width(), shadowMap.get_height());
            float occlusion = 0.0;
            for (int y=-1; y<=1; ++y) for (int x=-1; x<=1; ++x) {
                const float4 storedSample = shadowMap.sample(
                    shadowSampler, uv + float2(float(x),float(y))*texel);
                const float stored = input.shadowDepthPacked > 0.5
                    ? dot(storedSample, float4(1.0, 1.0 / 255.0, 1.0 / 65025.0, 0.0))
                    : storedSample.r;
                occlusion += ndc.z - 0.0025 > stored ? 1.0 : 0.0;
            }
            shadowVisibility = 1.0 - (occlusion / 9.0) * 0.72;
        }
    }
    const float3 directionalContribution = directionalBrdf * nDotL * float3(1.15,1.15,1.15) * shadowVisibility;

    const float3 toPointLight = input.pointLightPositionRange.xyz - input.worldPosition;
    const float lightDistance = length(toPointLight);
    const float3 pointDirection = lightDistance > 0.0001
        ? toPointLight / lightDistance : normal;
    const float lightRange = max(input.pointLightPositionRange.w, 0.001);
    const float rangeFade = max(1.0 - lightDistance / lightRange, 0.0);
    const float attenuation = rangeFade * rangeFade /
        (1.0 + 0.18 * lightDistance * lightDistance);
    const float pointNdotL = max(dot(normal, pointDirection), 0.0);
    const float3 pointHalf = normalize(pointDirection + viewDirection);
    const float pointNdotH = max(dot(normal, pointHalf), 0.0);
    const float pointVdotH = max(dot(viewDirection, pointHalf), 0.0);
    const float pointDenominator =
        pointNdotH * pointNdotH * (alphaSquared - 1.0) + 1.0;
    const float pointDistribution = alphaSquared /
        max(3.14159265 * pointDenominator * pointDenominator, 0.001);
    const float pointGeometryL =
        pointNdotL / (pointNdotL * (1.0 - k) + k);
    const float3 pointFresnel = f0 + (1.0 - f0) * pow(1.0 - pointVdotH, 5.0);
    const float3 pointSpecular =
        pointDistribution * geometryV * pointGeometryL * pointFresnel /
        max(4.0 * nDotV * max(pointNdotL, 0.001), 0.001);
    const float3 pointDiffuseWeight = (1.0 - pointFresnel) * (1.0 - metallic);
    const float3 pointBrdf =
        pointDiffuseWeight * albedo / 3.14159265 + pointSpecular;
    const float3 pointRadiance = input.pointLightColorIntensity.rgb *
        input.pointLightColorIntensity.w * attenuation;
    const float3 pointContribution = pointBrdf * pointNdotL * pointRadiance;

    const bool emissiveSurface = input.isEmissive > 0.5;
    const float3 emission = emissiveSurface
        ? albedo * 1.35
        : (floorSurface ? albedo * 0.035 : float3(0.0));
    const float ambientStrength = floorSurface ? 0.16 : (emissiveSurface ? 0.08 : 0.12);
    const float3 ambient = hasMtlMaterial
        ? clamp(input.materialAmbient, float3(0.0), float3(1.0)) * ambientStrength
        : albedo * ambientStrength * (1.0 - metallic);

    float3 color = ambient + directionalContribution + pointContribution + emission;
    // Transparent geometry is drawn after the opaque HDR composite. Map its
    // lighting using the same curve; do not feed its color to SSR or SSAO.
    if (input.materialOpacity < 1.0) {
        const float3 numerator = color * (2.51 * color + 0.03);
        const float3 denominator = color * (2.43 * color + 0.59) + 0.14;
        color = clamp(numerator / max(denominator, 0.0001), 0.0, 1.0);
    }
    return float4(color, input.materialOpacity);
}
)metal";


struct OverlayConstants {
    float center[2];
    float radius[2];
    float color[4];
    float viewport[2];
    Uint32 shape;
    Uint32 padding;
};


constexpr char shadowVertexSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct ShadowInput { float3 position [[attribute(0)]]; };
struct ShadowOutput { float4 position [[position]]; float depthPacked; float receiver; };
struct ShadowConstants { float4x4 mvp; float4x4 model; float4 depthFlags; };
vertex ShadowOutput shadow_vertex(ShadowInput in [[stage_in]], constant ShadowConstants& c [[buffer(0)]]) {
    ShadowOutput output;
    output.position = c.mvp * float4(in.position, 1.0);
    output.depthPacked = c.depthFlags.x;
    output.receiver = c.depthFlags.y;
    return output;
}
)metal";
constexpr char shadowFragmentSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct ShadowOutput { float4 position [[position]]; float depthPacked; float receiver; };
float4 packDepth24(float depth) {
    const float safeDepth = clamp(depth, 0.0, 1.0 - 1.0 / 16581375.0);
    float3 encoded = fract(safeDepth * float3(1.0, 255.0, 65025.0));
    encoded -= encoded.yzz * float3(1.0 / 255.0, 1.0 / 255.0, 0.0);
    return float4(encoded, 1.0);
}
fragment float4 shadow_fragment(ShadowOutput input [[stage_in]]) {
    // Only the camera pass sets receiver. Shadow-map depth stays unsigned.
    if (input.depthPacked > 0.5) {
        float4 packed = packDepth24(input.position.z);
        packed.a = input.receiver > 0.5 ? 0.0 : 1.0;
        return packed;
    }
    return float4(input.receiver > 0.5 ? -input.position.z : input.position.z,
                  0.0, 0.0, 1.0);
}
)metal";

constexpr char bloomVertexSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct BloomVertexOutput {
    float4 position [[position]];
    float2 uv;
};
vertex BloomVertexOutput bloom_vertex(uint vertexId [[vertex_id]])
{
    const float2 positions[3] = {
        float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0)
    };
    BloomVertexOutput output;
    const float2 position = positions[vertexId];
    output.position = float4(position, 0.0, 1.0);
    output.uv = float2(position.x * 0.5 + 0.5, 0.5 - position.y * 0.5);
    return output;
}
)metal";

constexpr char bloomFragmentSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct BloomVertexOutput {
    float4 position [[position]];
    float2 uv;
};
struct CompositeConstants {
    float4x4 inverseViewProjection;
    float4x4 viewProjection;
    float4 cameraPosition;
    float4 depthFlags;
    float4 projectionDepth;
    float4 floorNormal;
};

float3 reconstructWorldPosition(float2 uv, float depth, constant CompositeConstants& c)
{
    const float2 ndcXY = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 world = c.inverseViewProjection * float4(ndcXY, depth, 1.0);
    return world.xyz / max(abs(world.w), 0.00001) * (world.w < 0.0 ? -1.0 : 1.0);
}

// R32 stores receiver identity in the sign; packed depth uses the alpha
// channel. The shadow pass never sets that identity. Nearest sampling keeps
// both the depth and the receiver bit from the same texel.
float cameraDepth(float4 sample, bool packed) {
    return packed ? dot(sample.rgb, float3(1.0, 1.0 / 255.0, 1.0 / 65025.0))
                  : abs(sample.r);
}
bool cameraReceiver(float4 sample, bool packed) {
    return packed ? sample.a < 0.5 : sample.r < 0.0;
}

struct BloomFragmentOutput {
    float4 color [[color(0)]];
    float4 diagnostics [[color(1)]];
};

fragment BloomFragmentOutput bloom_fragment(
    BloomVertexOutput input [[stage_in]],
    texture2d<float> sceneTexture [[texture(0)]],
    sampler sceneSampler [[sampler(0)]],
    texture2d<float> depthTexture [[texture(1)]],
    sampler depthSampler [[sampler(1)]],
    constant CompositeConstants& constants [[buffer(0)]])
{
    const float2 texel = 1.0 / float2(sceneTexture.get_width(), sceneTexture.get_height());
    const float2 uv = input.uv;
    const float4 centerDepthSample = depthTexture.sample(depthSampler, uv);
    const bool packed = constants.depthFlags.x > 0.5;
    const float centerDepth = cameraDepth(centerDepthSample, packed);
    float3 base = sceneTexture.sample(sceneSampler, uv).rgb;
    float3 reflectionColor = float3(0.0);
    float reflectionWeight = 0.0;
    float diagnosticReceiverMask = 0.0;
    float diagnosticRayMarchSteps = 0.0;
    float diagnosticRayHit = 0.0;
    float2 diagnosticHitUV = float2(0.0);

    // The prepass marks the actual visible floor geometry, not a world-Y band.
    // Trace on the original reflection line; skip only a short distance and
    // the source texel, without translating the line along the normal.
    if (constants.depthFlags.y > 0.5 && centerDepth < 1.0 &&
        cameraReceiver(centerDepthSample, packed)) {
        diagnosticReceiverMask = 1.0;
        const float3 worldPosition = reconstructWorldPosition(uv, centerDepth, constants);
        const float3 normal = normalize(constants.floorNormal.xyz);
        const float3 incident = normalize(worldPosition - constants.cameraPosition.xyz);
        const float3 direction = reflect(incident, normal);
        const float startDistance = 0.02;
        const float maxDistance = 12.0;
        const float4 startClip = constants.viewProjection *
            float4(worldPosition + direction * startDistance, 1.0);
        const float4 fullEndClip = constants.viewProjection *
            float4(worldPosition + direction * maxDistance, 1.0);

        // Clip the endpoint against the camera's homogeneous near/far planes
        // before dividing by w. The start is already inside the depth range.
        if (startClip.w > 0.00001 && startClip.z >= 0.0 &&
            startClip.z <= startClip.w && dot(incident, normal) < 0.0) {
            float endFraction = 1.0;
            if (fullEndClip.z < 0.0)
                endFraction = min(endFraction, startClip.z /
                    (startClip.z - fullEndClip.z));
            const float startFar = startClip.w - startClip.z;
            const float endFar = fullEndClip.w - fullEndClip.z;
            if (endFar < 0.0)
                endFraction = min(endFraction, startFar / (startFar - endFar));
            const float4 endClip = mix(startClip, fullEndClip, endFraction);
            if (endClip.w > 0.00001 && endFraction > 0.0) {
                const float endDistance = mix(startDistance, maxDistance, endFraction);
                const float2 dimensions = float2(depthTexture.get_width(), depthTexture.get_height());
                const float2 startPixel = float2(startClip.x / startClip.w * 0.5 + 0.5,
                    0.5 - startClip.y / startClip.w * 0.5) * dimensions;
                const float2 endPixel = float2(endClip.x / endClip.w * 0.5 + 0.5,
                    0.5 - endClip.y / endClip.w * 0.5) * dimensions;
                const float2 delta = endPixel - startPixel;
                const float2 invW = 1.0 / float2(startClip.w, endClip.w);
                const float2 ndcDepth = float2(startClip.z, endClip.z) * invW;
                const float2 distanceOverW = float2(startDistance, endDistance) * invW;
                int2 cell = int2(floor(startPixel));
                const int2 sourceCell = int2(floor(uv * dimensions));
                const int2 cellStep = int2(delta.x > 0.0 ? 1 : -1,
                                           delta.y > 0.0 ? 1 : -1);
                const float2 boundary = float2(cell) +
                    float2(delta.x > 0.0 ? 1.0 : 0.0, delta.y > 0.0 ? 1.0 : 0.0);
                const float2 stride = float2(abs(delta.x) > 0.000001 ? 1.0 / abs(delta.x) : 1e20,
                                             abs(delta.y) > 0.000001 ? 1.0 / abs(delta.y) : 1e20);
                float2 next = float2(abs(delta.x) > 0.000001 ? (boundary.x - startPixel.x) / delta.x : 1e20,
                                     abs(delta.y) > 0.000001 ? (boundary.y - startPixel.y) / delta.y : 1e20);
                float entry = 0.0;
                // Exact grid traversal, one depth lookup per nonempty cell.
                // 255 bounds mobile work and fits the diagnostic byte exactly.
                for (uint step = 0; step < 255; ++step) {
                    if (any(cell < int2(0)) || any(cell >= int2(dimensions))) break;
                    const float exit = min(1.0, min(next.x, next.y));
                    if (exit > entry && any(cell != sourceCell)) {
                        diagnosticRayMarchSteps += 1.0;
                        const float2 cellUV = (float2(cell) + 0.5) / dimensions;
                        const float4 depthSample = depthTexture.sample(depthSampler, cellUV);
                        const float depth = cameraDepth(depthSample, packed);
                        if (depth < 1.0 && !cameraReceiver(depthSample, packed)) {
                            // clip.w is positive view Z for this projection.
                            // Interpolate 1/w in screen space, not world distance.
                            const float z0 = 1.0 / mix(invW.x, invW.y, entry);
                            const float z1 = 1.0 / mix(invW.x, invW.y, exit);
                            const float sceneZ = constants.projectionDepth.y /
                                (depth - constants.projectionDepth.x);
                            const float behind = max(0.0, min(z0, z1) - sceneZ);
                            const float thickness = 0.02;
                            // Test only the ray segment inside this texel. A
                            // jump from background to foreground is not itself
                            // an intersection. Small depth error fades smoothly.
                            if (max(z0, z1) >= sceneZ && behind < thickness) {
                                const float depthSpan = ndcDepth.y - ndcDepth.x;
                                const float hitT = abs(depthSpan) > 0.0000001
                                    ? clamp((depth - ndcDepth.x) / depthSpan, entry, exit)
                                    : entry;
                                const float hitDistance = mix(distanceOverW.x, distanceOverW.y, hitT) /
                                    mix(invW.x, invW.y, hitT);
                                const float2 hitUV = cellUV;
                                const float edge = min(min(hitUV.x, 1.0 - hitUV.x),
                                                       min(hitUV.y, 1.0 - hitUV.y));
                                const float confidence = 1.0 - smoothstep(0.002, thickness, behind);
                                const float weight = confidence *
                                    smoothstep(0.0, 0.04, edge) *
                                    (1.0 - smoothstep(maxDistance * 0.75, maxDistance, hitDistance));
                                if (weight > 0.0) {
                                    diagnosticRayHit = 1.0;
                                    diagnosticHitUV = hitUV;
                                    reflectionColor = sceneTexture.sample(sceneSampler, hitUV).rgb;
                                    reflectionWeight = weight * 0.22;
                                    break;
                                }
                            }
                        }
                    }
                    if (exit >= 1.0) break;
                    // Advance both axes at an exact corner; never sample a
                    // zero-length cell or repeat a depth lookup.
                    const bool advanceX = next.x <= next.y;
                    const bool advanceY = next.y <= next.x;
                    if (advanceX) { cell.x += cellStep.x; next.x += stride.x; }
                    if (advanceY) { cell.y += cellStep.y; next.y += stride.y; }
                    entry = exit;
                }
            }
        }
    }

    base = mix(base, reflectionColor, reflectionWeight);

    // Preserve the existing depth-neighborhood ambient-occlusion approximation.
    const float2 aoOffsets[8] = {
        float2(1.5, 0.0), float2(-1.5, 0.0),
        float2(0.0, 1.5), float2(0.0, -1.5),
        float2(2.5, 2.5), float2(-2.5, 2.5),
        float2(2.5, -2.5), float2(-2.5, -2.5)
    };
    float occlusion = 0.0;
    if (centerDepth < 0.999) {
        for (uint index = 0; index < 8; ++index) {
            const float4 neighborDepthSample = depthTexture.sample(
                depthSampler, uv + aoOffsets[index] * texel);
            const float neighborDepth = cameraDepth(neighborDepthSample, packed);
            occlusion += smoothstep(0.0015, 0.012, centerDepth - neighborDepth);
        }
    }
    const float ambientVisibility = clamp(1.0 - (occlusion / 8.0) * 0.58, 0.58, 1.0);
    base *= ambientVisibility;

    // Existing 9-tap bloom, evaluated after reflection and SSAO.
    const float2 offsets[9] = {
        float2(0.0, 0.0),
        float2(1.5, 0.0), float2(-1.5, 0.0),
        float2(0.0, 1.5), float2(0.0, -1.5),
        float2(3.0, 0.0), float2(-3.0, 0.0),
        float2(0.0, 3.0), float2(0.0, -3.0)
    };
    const float weights[9] = {
        0.16, 0.12, 0.12, 0.12, 0.12, 0.05, 0.05, 0.05, 0.05
    };
    float3 glow = float3(0.0);
    for (uint index = 0; index < 9; ++index) {
        const float3 sampleColor = sceneTexture.sample(sceneSampler, uv + offsets[index] * texel).rgb;
        const float brightness = max(sampleColor.r, max(sampleColor.g, sampleColor.b));
        glow += sampleColor * smoothstep(0.82, 1.20, brightness) * weights[index];
    }
    const float3 hdrColor = base + glow * 0.55;
    const float3 numerator = hdrColor * (2.51 * hdrColor + 0.03);
    const float3 denominator = hdrColor * (2.43 * hdrColor + 0.59) + 0.14;
    const float3 mapped = clamp(numerator / max(denominator, 0.0001), 0.0, 1.0);
    float3 finalColor = mapped;
    const uint debugView = uint(constants.depthFlags.z + 0.5);
    if (debugView == 1) {
        finalColor = centerDepth < 1.0
            ? float3(centerDepth) : float3(0.0);
    } else if (debugView == 2) {
        finalColor = float3(diagnosticReceiverMask,
                            1.0 - diagnosticReceiverMask, 0.0);
    } else if (debugView == 3) {
        finalColor = float3(diagnosticRayHit,
                            diagnosticReceiverMask, 0.0);
    } else if (debugView == 4) {
        finalColor = diagnosticRayHit > 0.5
            ? float3(diagnosticHitUV, 1.0) : float3(0.0);
    } else if (debugView == 5) {
        finalColor = float3(diagnosticRayMarchSteps / 255.0);
    } else if (debugView == 6) {
        finalColor = float3(reflectionWeight / 0.22);
    }
    BloomFragmentOutput output;
    output.color = float4(finalColor, 1.0);
    output.diagnostics = float4(
        centerDepth < 1.0 ? 1.0 : 0.0,
        diagnosticReceiverMask,
        diagnosticRayMarchSteps / 255.0,
        diagnosticRayHit);
    return output;
}
)metal";

constexpr char overlayVertexSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct OverlayConstants {
    float2 center;
    float2 radius;
    float4 color;
    float2 viewport;
    uint shape;
    uint padding;
};
struct OverlayOutput {
    float4 position [[position]];
    float4 color;
};
vertex OverlayOutput overlay_vertex(
    uint vertexId [[vertex_id]],
    constant OverlayConstants& constants [[buffer(0)]])
{
    OverlayOutput output;
    float2 local;
    if (constants.shape == 0) {
        const uint segment = vertexId / 6;
        const uint corner = vertexId % 6;
        const float angles[4] = {
            float(segment) / 32.0 * 6.28318530718,
            float(segment) / 32.0 * 6.28318530718,
            float(segment + 1) / 32.0 * 6.28318530718,
            float(segment) / 32.0 * 6.28318530718
        };
        const float angle0 = angles[0];
        const float angle1 = angles[2];
        const float2 outer0 = float2(cos(angle0), sin(angle0));
        const float thickness = max(1.0 / max(constants.radius.x, constants.radius.y), 0.001);
        const float innerScale = 1.0 - thickness;
        const float2 inner0 = outer0 * innerScale;
        const float2 outer1 = float2(cos(angle1), sin(angle1));
        const float2 inner1 = outer1 * innerScale;
        if (corner == 0 || corner == 3) local = outer0;
        else if (corner == 1) local = inner0;
        else if (corner == 2 || corner == 4) local = inner1;
        else local = outer1;
    } else {
        const float2 quad[6] = {
            float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
            float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)
        };
        local = quad[vertexId];
    }
    const float2 pixel = constants.center + local * constants.radius;
    output.position = float4(
        pixel.x / constants.viewport.x * 2.0 - 1.0,
        1.0 - pixel.y / constants.viewport.y * 2.0, 0.0, 1.0);
    output.color = constants.color;
    return output;
}
)metal";

constexpr char overlayFragmentSource[] = R"metal(
#include <metal_stdlib>
using namespace metal;
struct OverlayOutput {
    float4 position [[position]];
    float4 color;
};
fragment float4 overlay_fragment(OverlayOutput input [[stage_in]])
{
    return input.color;
}
)metal";

Matrix4 identityMatrix() {
    Matrix4 result{};
    result[0] = 1.0F;
    result[5] = 1.0F;
    result[10] = 1.0F;
    result[15] = 1.0F;
    return result;
}

Matrix4 multiply(const Matrix4& a, const Matrix4& b) {
    Matrix4 result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            for (int k = 0; k < 4; ++k) {
                result[static_cast<std::size_t>(column * 4 + row)] +=
                    a[static_cast<std::size_t>(k * 4 + row)] *
                    b[static_cast<std::size_t>(column * 4 + k)];
            }
        }
    }
    return result;
}

Matrix4 inverseMatrix(const Matrix4& matrix) {
    float augmented[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            augmented[row][column] = matrix[static_cast<std::size_t>(column * 4 + row)];
        }
        augmented[row][row + 4] = 1.0F;
    }
    for (int pivot = 0; pivot < 4; ++pivot) {
        int best = pivot;
        for (int row = pivot + 1; row < 4; ++row) {
            if (std::abs(augmented[row][pivot]) > std::abs(augmented[best][pivot])) best = row;
        }
        if (std::abs(augmented[best][pivot]) < 1.0e-8F) return identityMatrix();
        if (best != pivot) {
            for (int column = 0; column < 8; ++column) std::swap(augmented[pivot][column], augmented[best][column]);
        }
        const float divisor = augmented[pivot][pivot];
        for (int column = 0; column < 8; ++column) augmented[pivot][column] /= divisor;
        for (int row = 0; row < 4; ++row) {
            if (row == pivot) continue;
            const float factor = augmented[row][pivot];
            for (int column = 0; column < 8; ++column) augmented[row][column] -= factor * augmented[pivot][column];
        }
    }
    Matrix4 result{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            result[static_cast<std::size_t>(column * 4 + row)] = augmented[row][column + 4];
        }
    }
    return result;
}

Matrix4 translationMatrix(const Vec3& position) {
    Matrix4 result = identityMatrix();
    result[12] = position.x;
    result[13] = position.y;
    result[14] = position.z;
    return result;
}

Matrix4 scaleMatrix(const Vec3& scale) {
    Matrix4 result{};
    result[0] = scale.x;
    result[5] = scale.y;
    result[10] = scale.z;
    result[15] = 1.0F;
    return result;
}

Matrix4 rotationX(float angle) {
    Matrix4 result = identityMatrix();
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    result[5] = c;
    result[9] = -s;
    result[6] = s;
    result[10] = c;
    return result;
}

Matrix4 rotationY(float angle) {
    Matrix4 result = identityMatrix();
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    result[0] = c;
    result[8] = s;
    result[2] = -s;
    result[10] = c;
    return result;
}

Matrix4 rotationZ(float angle) {
    Matrix4 result = identityMatrix();
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    result[0] = c;
    result[4] = -s;
    result[1] = s;
    result[5] = c;
    return result;
}

Matrix4 modelMatrix(const Transform& transform) {
    const Matrix4 rotations = multiply(
        rotationZ(transform.rotation.z),
        multiply(rotationY(transform.rotation.y), rotationX(transform.rotation.x)));
    return multiply(translationMatrix(transform.position),
                    multiply(rotations, scaleMatrix(transform.scale)));
}

Matrix4 normalMatrix(const Transform& transform) {
    const Matrix4 model = modelMatrix(transform);
    const float a00 = model[0], a01 = model[4], a02 = model[8];
    const float a10 = model[1], a11 = model[5], a12 = model[9];
    const float a20 = model[2], a21 = model[6], a22 = model[10];
    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a12 * a20 - a10 * a22;
    const float c02 = a10 * a21 - a11 * a20;
    const float c10 = a02 * a21 - a01 * a22;
    const float c11 = a00 * a22 - a02 * a20;
    const float c12 = a01 * a20 - a00 * a21;
    const float c20 = a01 * a12 - a02 * a11;
    const float c21 = a02 * a10 - a00 * a12;
    const float c22 = a00 * a11 - a01 * a10;
    const float determinant = a00 * c00 + a01 * c01 + a02 * c02;

    Matrix4 result = identityMatrix();
    if (std::abs(determinant) <= 1.0e-8F) {
        return result;
    }
    const float inverseDeterminant = 1.0F / determinant;
    result[0] = c00 * inverseDeterminant;
    result[4] = c01 * inverseDeterminant;
    result[8] = c02 * inverseDeterminant;
    result[1] = c10 * inverseDeterminant;
    result[5] = c11 * inverseDeterminant;
    result[9] = c12 * inverseDeterminant;
    result[2] = c20 * inverseDeterminant;
    result[6] = c21 * inverseDeterminant;
    result[10] = c22 * inverseDeterminant;
    return result;
}

Matrix4 shadowViewProjection() {
    const Vec3 eye{-4.5F,8.0F,-5.0F}, target{0.0F,0.0F,0.0F};
    const auto norm=[](Vec3 v){const float n=std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);return n>1e-5F?Vec3{v.x/n,v.y/n,v.z/n}:Vec3{};};
    const auto dot=[](Vec3 a,Vec3 b){return a.x*b.x+a.y*b.y+a.z*b.z;};
    const Vec3 f=norm({target.x-eye.x,target.y-eye.y,target.z-eye.z}),r=norm({f.z,0.0F,-f.x});
    const Vec3 u=norm({f.y*r.z-f.z*r.y,f.z*r.x-f.x*r.z,f.x*r.y-f.y*r.x});
    Matrix4 v=identityMatrix();v[0]=r.x;v[4]=r.y;v[8]=r.z;v[1]=u.x;v[5]=u.y;v[9]=u.z;
    v[2]=f.x;v[6]=f.y;v[10]=f.z;v[12]=-dot(r,eye);v[13]=-dot(u,eye);v[14]=-dot(f,eye);
    constexpr float e=8.0F,n=0.1F,z=30.0F;Matrix4 p=identityMatrix();
    p[0]=1.0F/e;p[5]=1.0F/e;p[10]=1.0F/(z-n);p[14]=-n/(z-n);return multiply(p,v);
}

Matrix4 viewMatrix(const Camera& camera) {
    const float yaw = camera.yaw();
    const float pitch = camera.pitch();
    const float sinYaw = std::sin(yaw);
    const float cosYaw = std::cos(yaw);
    const float sinPitch = std::sin(pitch);
    const float cosPitch = std::cos(pitch);

    const Vec3 right{cosYaw, 0.0F, -sinYaw};
    const Vec3 up{-sinYaw * sinPitch, cosPitch, -cosYaw * sinPitch};
    const Vec3 forward{sinYaw * cosPitch, sinPitch, cosYaw * cosPitch};
    const Vec3 position{camera.x(), camera.y(), camera.z()};

    Matrix4 result = identityMatrix();
    result[0] = right.x;   result[4] = right.y;   result[8] = right.z;
    result[1] = up.x;      result[5] = up.y;      result[9] = up.z;
    result[2] = forward.x; result[6] = forward.y; result[10] = forward.z;
    result[12] = -(right.x * position.x + right.y * position.y + right.z * position.z);
    result[13] = -(up.x * position.x + up.y * position.y + up.z * position.z);
    result[14] = -(forward.x * position.x + forward.y * position.y + forward.z * position.z);
    return result;
}

Matrix4 projectionMatrix(float aspectRatio) {
    constexpr float nearPlane = 0.1F;
    constexpr float farPlane = 100.0F;
    // Match Renderer3D's CPU projection: min(width, height) * 0.42 * 2.4.
    // SDL_GPU uses normalized device coordinates, so this is the equivalent
    // vertical focal length for the same screen-space cube size.
    constexpr float focalLength = 2.016F;

    Matrix4 result{};
    result[0] = focalLength / std::max(aspectRatio, 0.001F);
    result[5] = focalLength;
    result[10] = farPlane / (farPlane - nearPlane);
    result[11] = 1.0F;
    result[14] = -(nearPlane * farPlane) / (farPlane - nearPlane);
    return result;
}

bool buildGpuGeometry(const Mesh& mesh, std::vector<GpuVertex>& vertices,
                      std::vector<std::uint32_t>& indices,
                      std::vector<GeometryMaterialRange>& materialRanges,
                      std::string& error) {
    if (mesh.empty()) {
        error = "Cannot upload an empty mesh";
        return false;
    }

    vertices.clear();
    indices.clear();
    materialRanges.clear();
    if (mesh.triangles.size() > std::numeric_limits<std::uint32_t>::max() / 3U) {
        error = "Mesh has too many triangle indices for SDL_GPU";
        return false;
    }
    vertices.reserve(mesh.triangles.size() * 3U);
    indices.reserve(mesh.triangles.size() * 3U);

    for (const MeshTriangle& triangle : mesh.triangles) {
        const std::size_t ia = triangle.indices[0];
        const std::size_t ib = triangle.indices[1];
        const std::size_t ic = triangle.indices[2];
        if (ia >= mesh.vertices.size() || ib >= mesh.vertices.size() ||
            ic >= mesh.vertices.size()) {
            error = "Mesh triangle contains an out-of-range vertex index";
            return false;
        }

        const MeshVertex& a = mesh.vertices[ia];
        const MeshVertex& b = mesh.vertices[ib];
        const MeshVertex& c = mesh.vertices[ic];
        const float abx = b.x - a.x;
        const float aby = b.y - a.y;
        const float abz = b.z - a.z;
        const float acx = c.x - a.x;
        const float acy = c.y - a.y;
        const float acz = c.z - a.z;
        const float nx = aby * acz - abz * acy;
        const float ny = abz * acx - abx * acz;
        const float nz = abx * acy - aby * acx;
        const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (length <= 1.0e-7F) {
            continue;
        }

        const float faceNormal[3]{nx / length, ny / length, nz / length};
        // A varying is interpolated across a primitive. Keep UV presence constant
        // for all three duplicated vertices so mixed OBJ corners cannot create
        // partially textured fragments within one triangle.
        const bool triangleHasTexCoords = gpu_detail::triangleHasCompleteTexCoords(
            a.hasTexCoord, b.hasTexCoord, c.hasTexCoord);
        const auto materialDiffuse = diffuseColorForTriangle(mesh, triangle);
        const auto materialShading = materialShadingForTriangle(mesh, triangle);
        const Uint32 triangleFirstIndex = static_cast<Uint32>(indices.size());
        const MeshVertex* corners[3]{&a, &b, &c};
        for (const MeshVertex* corner : corners) {
            GpuVertex vertex{};
            vertex.position[0] = corner->x;
            vertex.position[1] = corner->y;
            vertex.position[2] = corner->z;
            float selectedNormal[3]{faceNormal[0], faceNormal[1], faceNormal[2]};
            if (corner->hasNormal) {
                const float normalLength = std::sqrt(
                    corner->nx * corner->nx + corner->ny * corner->ny + corner->nz * corner->nz);
                if (normalLength > 1.0e-7F) {
                    selectedNormal[0] = corner->nx / normalLength;
                    selectedNormal[1] = corner->ny / normalLength;
                    selectedNormal[2] = corner->nz / normalLength;
                }
            }
            std::copy(std::begin(selectedNormal), std::end(selectedNormal),
                      std::begin(vertex.normal));
            vertex.color[0] = materialDiffuse[0];
            vertex.color[1] = materialDiffuse[1];
            vertex.color[2] = materialDiffuse[2];
            std::copy(materialShading.ambient.begin(), materialShading.ambient.end(),
                      std::begin(vertex.ambient));
            std::copy(materialShading.specular.begin(), materialShading.specular.end(),
                      std::begin(vertex.specular));
            vertex.shininess = materialShading.shininess;
            vertex.hasMaterial = materialShading.hasMaterial ? 1.0F : 0.0F;
            vertex.uv[0] = triangleHasTexCoords ? corner->u : 0.0F;
            vertex.uv[1] = triangleHasTexCoords ? 1.0F - corner->v : 0.0F;
            vertex.hasTexCoord = triangleHasTexCoords ? 1.0F : 0.0F;
            const auto index = static_cast<std::uint32_t>(vertices.size());
            vertices.push_back(vertex);
            indices.push_back(index);
        }

        const std::size_t assignedMaterial =
            triangle.materialIndex < mesh.materials.size()
                ? triangle.materialIndex : MeshTriangle::noMaterial;
        const float opacity = opacityForTriangle(mesh, triangle);
        if (opacity >= 1.0F && !materialRanges.empty() &&
            materialRanges.back().materialIndex == assignedMaterial &&
            materialRanges.back().firstIndex + materialRanges.back().indexCount ==
                triangleFirstIndex) {
            materialRanges.back().indexCount += 3U;
        } else {
            materialRanges.push_back({triangleFirstIndex, 3U, assignedMaterial, opacity,
                {(a.x + b.x + c.x) / 3.0F, (a.y + b.y + c.y) / 3.0F,
                 (a.z + b.z + c.z) / 3.0F}});
        }
    }

    if (indices.empty()) {
        error = "Mesh contains no non-degenerate triangles";
        return false;
    }
    if (vertices.size() > std::numeric_limits<Uint32>::max() / sizeof(GpuVertex) ||
        indices.size() > std::numeric_limits<Uint32>::max() / sizeof(std::uint32_t)) {
        error = "Mesh GPU buffers exceed SDL_GPU buffer size limits";
        return false;
    }
    return true;
}

bool uploadBuffer(SDL_GPUDevice* device, SDL_GPUBuffer* destination,
                  const void* data, Uint32 size, std::string& error) {
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = size;
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
    if (transfer == nullptr) {
        error = std::string("SDL_CreateGPUTransferBuffer failed: ") + SDL_GetError();
        return false;
    }

    void* mapped = SDL_MapGPUTransferBuffer(device, transfer, false);
    if (mapped == nullptr) {
        error = std::string("SDL_MapGPUTransferBuffer failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        return false;
    }
    std::memcpy(mapped, data, size);
    SDL_UnmapGPUTransferBuffer(device, transfer);

    SDL_GPUCommandBuffer* commandBuffer = SDL_AcquireGPUCommandBuffer(device);
    if (commandBuffer == nullptr) {
        error = std::string("SDL_AcquireGPUCommandBuffer failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        return false;
    }
    SDL_GPUCopyPass* copyPass = SDL_BeginGPUCopyPass(commandBuffer);
    if (copyPass == nullptr) {
        error = std::string("SDL_BeginGPUCopyPass failed: ") + SDL_GetError();
        (void)SDL_CancelGPUCommandBuffer(commandBuffer);
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        return false;
    }

    SDL_GPUTransferBufferLocation source{};
    source.transfer_buffer = transfer;
    SDL_GPUBufferRegion target{};
    target.buffer = destination;
    target.size = size;
    SDL_UploadToGPUBuffer(copyPass, &source, &target, false);
    SDL_EndGPUCopyPass(copyPass);

    if (!SDL_SubmitGPUCommandBuffer(commandBuffer)) {
        error = std::string("SDL_SubmitGPUCommandBuffer failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        return false;
    }
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    return true;
}

bool loadGpuTextureImage(
    const std::filesystem::path& path, RgbaImage& output, std::string& error) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    if (extension == ".ppm" || extension == ".pnm") {
        return PpmImageLoader::loadFromFile(path, output, &error);
    }
    if (extension != ".bmp") {
        error = "Unsupported map_Kd image format (GPU supports P3 PPM and BMP): " +
                path.string();
        return false;
    }

    SDL_Surface* loaded = SDL_LoadBMP(path.string().c_str());
    if (loaded == nullptr) {
        error = "SDL_LoadBMP failed for " + path.string() + ": " + SDL_GetError();
        return false;
    }
    SDL_Surface* converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (converted == nullptr) {
        error = "SDL_ConvertSurface failed for " + path.string() + ": " + SDL_GetError();
        return false;
    }
    if (converted->w <= 0 || converted->h <= 0 ||
        converted->w > 16384 || converted->h > 16384 ||
        converted->pitch < converted->w * 4) {
        SDL_DestroySurface(converted);
        error = "BMP dimensions or row pitch are outside the supported range: " + path.string();
        return false;
    }
    const std::uint64_t pixelCount =
        static_cast<std::uint64_t>(converted->w) *
        static_cast<std::uint64_t>(converted->h);
    if (pixelCount > 16ULL * 1024ULL * 1024ULL ||
        pixelCount > std::numeric_limits<std::uint32_t>::max() / 4U) {
        SDL_DestroySurface(converted);
        error = "BMP image is too large for a GPU texture upload: " + path.string();
        return false;
    }

    RgbaImage decoded;
    decoded.width = static_cast<Uint32>(converted->w);
    decoded.height = static_cast<Uint32>(converted->h);
    decoded.pixels.resize(static_cast<std::size_t>(pixelCount) * 4U);
    const auto* source = static_cast<const Uint8*>(converted->pixels);
    for (int y = 0; y < converted->h; ++y) {
        const auto* sourceRow = source + static_cast<std::size_t>(y) *
            static_cast<std::size_t>(converted->pitch);
        auto* destinationRow = decoded.pixels.data() + static_cast<std::size_t>(y) *
            static_cast<std::size_t>(converted->w) * 4U;
        std::copy_n(sourceRow, static_cast<std::size_t>(converted->w) * 4U,
                    destinationRow);
    }
    SDL_DestroySurface(converted);
    if (!decoded.hasValidRgba8Data()) {
        error = "Decoded BMP does not contain valid RGBA8 data: " + path.string();
        return false;
    }
    output = std::move(decoded);
    error.clear();
    return true;
}

bool createGpuTextureResource(
    SDL_GPUDevice* device, const RgbaImage& image,
    SDL_GPUTexture*& outputTexture, SDL_GPUSampler*& outputSampler,
    std::string& error) {
    outputTexture = nullptr;
    outputSampler = nullptr;
    if (device == nullptr || !image.hasValidRgba8Data()) {
        error = "Cannot upload an invalid RGBA8 image to SDL_GPU";
        return false;
    }

    SDL_GPUTextureCreateInfo textureInfo{};
    textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
    textureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    textureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    textureInfo.width = image.width;
    textureInfo.height = image.height;
    textureInfo.layer_count_or_depth = 1;
    textureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;

    Uint32 mipLevels = 1;
    for (Uint32 dimension = std::max(image.width, image.height);
         dimension > 1; dimension /= 2) ++mipLevels;
    const SDL_GPUTextureUsageFlags mipmapUsage =
        SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    const bool supportsMipmaps = SDL_GPUTextureSupportsFormat(
        device, textureInfo.format, textureInfo.type, mipmapUsage);
    textureInfo.usage = supportsMipmaps ? mipmapUsage : SDL_GPU_TEXTUREUSAGE_SAMPLER;
    textureInfo.num_levels = supportsMipmaps ? mipLevels : 1U;

    SDL_GPUTexture* texture = SDL_CreateGPUTexture(device, &textureInfo);
    if (texture == nullptr) {
        error = std::string("SDL_CreateGPUTexture(map_Kd) failed: ") + SDL_GetError();
        return false;
    }
    const auto releaseTexture = [&]() { SDL_ReleaseGPUTexture(device, texture); };

    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = static_cast<Uint32>(image.pixels.size());
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
    if (transfer == nullptr) {
        error = std::string("SDL_CreateGPUTransferBuffer(map_Kd) failed: ") + SDL_GetError();
        releaseTexture();
        return false;
    }
    void* mapped = SDL_MapGPUTransferBuffer(device, transfer, false);
    if (mapped == nullptr) {
        error = std::string("SDL_MapGPUTransferBuffer(map_Kd) failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        releaseTexture();
        return false;
    }
    std::memcpy(mapped, image.pixels.data(), image.pixels.size());
    SDL_UnmapGPUTransferBuffer(device, transfer);

    SDL_GPUCommandBuffer* commandBuffer = SDL_AcquireGPUCommandBuffer(device);
    if (commandBuffer == nullptr) {
        error = std::string("SDL_AcquireGPUCommandBuffer(map_Kd) failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        releaseTexture();
        return false;
    }
    SDL_GPUCopyPass* copyPass = SDL_BeginGPUCopyPass(commandBuffer);
    if (copyPass == nullptr) {
        error = std::string("SDL_BeginGPUCopyPass(map_Kd) failed: ") + SDL_GetError();
        (void)SDL_CancelGPUCommandBuffer(commandBuffer);
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        releaseTexture();
        return false;
    }
    SDL_GPUTextureTransferInfo source{};
    source.transfer_buffer = transfer;
    source.pixels_per_row = image.width;
    source.rows_per_layer = image.height;
    SDL_GPUTextureRegion destination{};
    destination.texture = texture;
    destination.w = image.width;
    destination.h = image.height;
    destination.d = 1;
    SDL_UploadToGPUTexture(copyPass, &source, &destination, false);
    SDL_EndGPUCopyPass(copyPass);
    if (supportsMipmaps) SDL_GenerateMipmapsForGPUTexture(commandBuffer, texture);
    if (!SDL_SubmitGPUCommandBuffer(commandBuffer)) {
        error = std::string("SDL_SubmitGPUCommandBuffer(map_Kd) failed: ") + SDL_GetError();
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        releaseTexture();
        return false;
    }
    SDL_ReleaseGPUTransferBuffer(device, transfer);

    SDL_GPUSamplerCreateInfo samplerInfo{};
    samplerInfo.min_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
    samplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    samplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    samplerInfo.max_lod = static_cast<float>(textureInfo.num_levels - 1U);
    SDL_GPUSampler* sampler = SDL_CreateGPUSampler(device, &samplerInfo);
    if (sampler == nullptr) {
        error = std::string("SDL_CreateGPUSampler(map_Kd) failed: ") + SDL_GetError();
        releaseTexture();
        return false;
    }
    outputTexture = texture;
    outputSampler = sampler;
    error.clear();
    return true;
}

} // namespace

GpuRenderer::~GpuRenderer() {
    shutdown();
}

void GpuRenderer::setError(const char* operation) {
    lastError_ = std::string(operation) + " failed: " + SDL_GetError();
}

bool GpuRenderer::initialize(SDL_Window* window, const std::vector<const Mesh*>& meshes, const RgbaImage& texture) {
    shutdown();
    lastError_.clear();
    driverName_.clear();
    if (window == nullptr) {
        lastError_ = "Cannot initialize GPU renderer without a window";
        return false;
    }
    if (meshes.empty()) {
        lastError_ = "Cannot initialize GPU renderer without any meshes";
        return false;
    }

    if (!texture.hasValidRgba8Data()) {
        lastError_ =
            "GPU texture must contain exactly width * height * 4 RGBA8 bytes "
            "within SDL_GPU transfer buffer size limits";
        return false;
    }

    std::unordered_map<std::string, Uint32> materialTextureIndices;
    std::vector<RgbaImage> materialTextureImages;
    for (const Mesh* mesh : meshes) {
        if (mesh == nullptr) {
            lastError_ = "GPU mesh list contains a null mesh";
            return false;
        }
        for (const MeshTriangle& triangle : mesh->triangles) {
            const std::filesystem::path* texturePath =
                diffuseTexturePathForTriangle(*mesh, triangle);
            if (texturePath == nullptr) continue;
            const std::string key = texturePath->lexically_normal().string();
            if (materialTextureIndices.contains(key)) continue;
            if (materialTextureImages.size() >=
                static_cast<std::size_t>(std::numeric_limits<Uint32>::max() - 1U)) {
                lastError_ = "Mesh references too many distinct map_Kd textures";
                return false;
            }
            RgbaImage image;
            std::string imageError;
            if (!loadGpuTextureImage(*texturePath, image, imageError)) {
                lastError_ = "Could not load MTL map_Kd texture '" + key + "': " + imageError;
                return false;
            }
            const Uint32 index = static_cast<Uint32>(materialTextureImages.size()) + 1U;
            materialTextureIndices.emplace(key, index);
            materialTextureImages.push_back(std::move(image));
        }
    }

    std::vector<GpuVertex> vertices;
    std::vector<std::uint32_t> indices;
    meshRanges_.clear();
    for (const Mesh* mesh : meshes) {
        std::vector<GpuVertex> meshVertices;
        std::vector<std::uint32_t> meshIndices;
        std::vector<GeometryMaterialRange> geometryRanges;
        if (!buildGpuGeometry(*mesh, meshVertices, meshIndices, geometryRanges, lastError_)) {
            return false;
        }
        if (vertices.size() > std::numeric_limits<Uint32>::max() / sizeof(GpuVertex) -
                meshVertices.size() ||
            indices.size() > std::numeric_limits<Uint32>::max() / sizeof(std::uint32_t) -
                meshIndices.size()) {
            lastError_ = "Combined GPU mesh buffers exceed SDL_GPU buffer size limits";
            return false;
        }
        const Uint32 firstIndex = static_cast<Uint32>(indices.size());
        const auto baseVertex = static_cast<std::uint32_t>(vertices.size());
        for (const std::uint32_t index : meshIndices) {
            if (index > std::numeric_limits<std::uint32_t>::max() - baseVertex) {
                lastError_ = "Combined GPU mesh vertex index overflow";
                return false;
            }
            indices.push_back(index + baseVertex);
        }
        vertices.insert(vertices.end(), meshVertices.begin(), meshVertices.end());

        MeshRange meshRange;
        meshRange.firstIndex = firstIndex;
        meshRange.indexCount = static_cast<Uint32>(meshIndices.size());
        for (const GeometryMaterialRange& sourceRange : geometryRanges) {
            Uint32 textureIndex = 0;
            if (sourceRange.materialIndex < mesh->materials.size()) {
                const auto& path = mesh->materials[sourceRange.materialIndex].diffuseTexturePath;
                if (!path.empty()) {
                    const std::string key = path.lexically_normal().string();
                    const auto found = materialTextureIndices.find(key);
                    if (found == materialTextureIndices.end()) {
                        lastError_ = "Internal map_Kd texture assignment was not resolved: " + key;
                        return false;
                    }
                    textureIndex = found->second;
                }
            }
            meshRange.materialRanges.push_back({
                firstIndex + sourceRange.firstIndex, sourceRange.indexCount, textureIndex,
                sourceRange.opacity, sourceRange.centroid
            });
        }
        meshRanges_.push_back(std::move(meshRange));
    }

    device_ = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
    if (device_ == nullptr) {
        setError("SDL_CreateGPUDevice");
        return false;
    }
    if (!SDL_ClaimWindowForGPUDevice(device_, window)) {
        setError("SDL_ClaimWindowForGPUDevice");
        shutdown();
        return false;
    }
    window_ = window;
    const char* driver = SDL_GetGPUDeviceDriver(device_);
    driverName_ = driver != nullptr ? driver : "Unknown";

    depthFormat_ = gpu_render_diagnostics::selectDepthStencilFormat(
        [this](SDL_GPUTextureFormat format) {
            return SDL_GPUTextureSupportsFormat(
                device_, format, SDL_GPU_TEXTURETYPE_2D,
                SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
        });
    if (depthFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID) {
        lastError_ = "GPU device does not support a usable depth-stencil texture format";
        shutdown();
        return false;
    }
    if (!SDL_GPUTextureSupportsFormat(device_, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
        lastError_ = "GPU device does not support the RGBA8 SSR diagnostics target";
        shutdown();
        return false;
    }
    const SDL_GPUTextureFormat swapchainFormat = SDL_GetGPUSwapchainTextureFormat(device_, window_);
    sceneColorFormat_ = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;    const SDL_GPUTextureUsageFlags hdrUsage =
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (!SDL_GPUTextureSupportsFormat(device_, sceneColorFormat_,
            SDL_GPU_TEXTURETYPE_2D, hdrUsage)) {
        // Some devices cannot sample a floating-point render target. Keep the
        // original swapchain-format path rather than failing GPU initialization.
        sceneColorFormat_ = swapchainFormat;
    }
    sampleCount_ = SDL_GPU_SAMPLECOUNT_1;
    if (SDL_GPUTextureSupportsFormat(device_, sceneColorFormat_, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) &&
        SDL_GPUTextureSupportsSampleCount(device_, sceneColorFormat_, SDL_GPU_SAMPLECOUNT_4) &&
        SDL_GPUTextureSupportsSampleCount(device_, depthFormat_, SDL_GPU_SAMPLECOUNT_4)) {
        sampleCount_ = SDL_GPU_SAMPLECOUNT_4;
    }

    SDL_GPUBufferCreateInfo vertexBufferInfo{};
    vertexBufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vertexBufferInfo.size = static_cast<Uint32>(vertices.size() * sizeof(GpuVertex));
    vertexBuffer_ = SDL_CreateGPUBuffer(device_, &vertexBufferInfo);
    if (vertexBuffer_ == nullptr) {
        setError("SDL_CreateGPUBuffer(vertex)");
        shutdown();
        return false;
    }
    if (!uploadBuffer(device_, vertexBuffer_, vertices.data(), vertexBufferInfo.size, lastError_)) {
        shutdown();
        return false;
    }

    SDL_GPUBufferCreateInfo indexBufferInfo{};
    indexBufferInfo.usage = SDL_GPU_BUFFERUSAGE_INDEX;
    indexBufferInfo.size = static_cast<Uint32>(indices.size() * sizeof(std::uint32_t));
    indexBuffer_ = SDL_CreateGPUBuffer(device_, &indexBufferInfo);
    if (indexBuffer_ == nullptr) {
        setError("SDL_CreateGPUBuffer(index)");
        shutdown();
        return false;
    }
    if (!uploadBuffer(device_, indexBuffer_, indices.data(), indexBufferInfo.size, lastError_)) {
        shutdown();
        return false;
    }

    if (!createGpuTextureResource(
            device_, texture, colorTexture_, colorSampler_, lastError_)) {
        shutdown();
        return false;
    }
    materialTextures_.reserve(materialTextureImages.size());
    for (const RgbaImage& image : materialTextureImages) {
        SDL_GPUTexture* materialTexture = nullptr;
        SDL_GPUSampler* materialSampler = nullptr;
        if (!createGpuTextureResource(
                device_, image, materialTexture, materialSampler, lastError_)) {
            shutdown();
            return false;
        }
        materialTextures_.push_back({materialTexture, materialSampler});
    }

    SDL_GPUShaderCreateInfo vertexInfo{};
    vertexInfo.code_size = std::strlen(vertexSource);
    vertexInfo.code = reinterpret_cast<const Uint8*>(vertexSource);
    vertexInfo.entrypoint = "main_vertex";
    vertexInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    vertexInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    vertexInfo.num_uniform_buffers = 1;
    SDL_GPUShader* vertexShader = SDL_CreateGPUShader(device_, &vertexInfo);
    if (vertexShader == nullptr) {
        setError("SDL_CreateGPUShader(vertex)");
        shutdown();
        return false;
    }

    SDL_GPUShaderCreateInfo fragmentInfo{};
    fragmentInfo.code_size = std::strlen(fragmentSource);
    fragmentInfo.code = reinterpret_cast<const Uint8*>(fragmentSource);
    fragmentInfo.entrypoint = "main_fragment";
    fragmentInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    fragmentInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fragmentInfo.num_samplers = 2;
    SDL_GPUShader* fragmentShader = SDL_CreateGPUShader(device_, &fragmentInfo);
    if (fragmentShader == nullptr) {
        setError("SDL_CreateGPUShader(fragment)");
        SDL_ReleaseGPUShader(device_, vertexShader);
        shutdown();
        return false;
    }

    SDL_GPUVertexBufferDescription vertexBufferDescription{};
    vertexBufferDescription.slot = 0;
    vertexBufferDescription.pitch = static_cast<Uint32>(sizeof(GpuVertex));
    vertexBufferDescription.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

    const SDL_GPUVertexAttribute attributes[]{
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(GpuVertex, position))},
        {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(GpuVertex, normal))},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(GpuVertex, color))},
        {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(GpuVertex, uv))},
        {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, static_cast<Uint32>(offsetof(GpuVertex, hasTexCoord))}
    };
    const SDL_GPUVertexAttribute materialAttributes[]{
        attributes[0], attributes[1], attributes[2], attributes[3], attributes[4],
        {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(GpuVertex, ambient))},
        {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, static_cast<Uint32>(offsetof(GpuVertex, specular))},
        {7, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, static_cast<Uint32>(offsetof(GpuVertex, shininess))},
        {8, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, static_cast<Uint32>(offsetof(GpuVertex, hasMaterial))}
    };

    SDL_GPUColorTargetDescription colorTarget{};
    colorTarget.format = sceneColorFormat_;

    SDL_GPUGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.vertex_shader = vertexShader;
    pipelineInfo.fragment_shader = fragmentShader;
    pipelineInfo.vertex_input_state.vertex_buffer_descriptions = &vertexBufferDescription;
    pipelineInfo.vertex_input_state.num_vertex_buffers = 1;
    pipelineInfo.vertex_input_state.vertex_attributes = materialAttributes;
    pipelineInfo.vertex_input_state.num_vertex_attributes = 9;
    pipelineInfo.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pipelineInfo.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pipelineInfo.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    pipelineInfo.multisample_state.sample_count = sampleCount_;
    pipelineInfo.depth_stencil_state.enable_depth_test = true;
    pipelineInfo.depth_stencil_state.enable_depth_write = true;
    pipelineInfo.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pipelineInfo.target_info.color_target_descriptions = &colorTarget;
    pipelineInfo.target_info.num_color_targets = 1;
    pipelineInfo.target_info.has_depth_stencil_target = true;
    pipelineInfo.target_info.depth_stencil_format = depthFormat_;

    pipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipelineInfo);
    if (pipeline_ != nullptr) {
        pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_LINE;
        wireframePipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipelineInfo);
    }
    if (pipeline_ != nullptr && wireframePipeline_ != nullptr) {
        SDL_GPUColorTargetDescription transparentTarget{};
        transparentTarget.format = swapchainFormat;
        auto& blend = transparentTarget.blend_state;
        blend.enable_blend = true;
        blend.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        blend.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        blend.color_blend_op = SDL_GPU_BLENDOP_ADD;
        blend.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        blend.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        pipelineInfo.target_info.color_target_descriptions = &transparentTarget;
        pipelineInfo.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        pipelineInfo.depth_stencil_state.enable_depth_write = false;
        pipelineInfo.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
        pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        transparentPipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipelineInfo);
        if (transparentPipeline_ != nullptr) {
            pipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_LINE;
            transparentWireframePipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &pipelineInfo);
        }
    }
    SDL_ReleaseGPUShader(device_, fragmentShader);
    SDL_ReleaseGPUShader(device_, vertexShader);
    if (pipeline_ == nullptr || wireframePipeline_ == nullptr ||
        transparentPipeline_ == nullptr || transparentWireframePipeline_ == nullptr) {
        setError("SDL_CreateGPUGraphicsPipeline");
        shutdown();
        return false;
    }

    if (!createShadowMap()) { shutdown(); return false; }
    if (shadowMappingEnabled_) {
        SDL_GPUShaderCreateInfo sv{}; sv.code_size=std::strlen(shadowVertexSource);
        sv.code=reinterpret_cast<const Uint8*>(shadowVertexSource); sv.entrypoint="shadow_vertex";
        sv.format=SDL_GPU_SHADERFORMAT_MSL; sv.stage=SDL_GPU_SHADERSTAGE_VERTEX; sv.num_uniform_buffers=1;
        SDL_GPUShader* vs=SDL_CreateGPUShader(device_,&sv);
        SDL_GPUShaderCreateInfo sf{}; sf.code_size=std::strlen(shadowFragmentSource);
        sf.code=reinterpret_cast<const Uint8*>(shadowFragmentSource); sf.entrypoint="shadow_fragment";
        sf.format=SDL_GPU_SHADERFORMAT_MSL; sf.stage=SDL_GPU_SHADERSTAGE_FRAGMENT;
        SDL_GPUShader* fs=vs?SDL_CreateGPUShader(device_,&sf):nullptr;
        if(!vs||!fs){if(vs)SDL_ReleaseGPUShader(device_,vs);if(fs)SDL_ReleaseGPUShader(device_,fs);setError("SDL_CreateGPUShader(shadow)");shutdown();return false;}
        SDL_GPUColorTargetDescription ct{};ct.format=shadowColorFormat_;
        SDL_GPUGraphicsPipelineCreateInfo pi{};pi.vertex_shader=vs;pi.fragment_shader=fs;
        pi.vertex_input_state.vertex_buffer_descriptions=&vertexBufferDescription;pi.vertex_input_state.num_vertex_buffers=1;
        pi.vertex_input_state.vertex_attributes=attributes;pi.vertex_input_state.num_vertex_attributes=5;
        pi.primitive_type=SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;pi.rasterizer_state.fill_mode=SDL_GPU_FILLMODE_FILL;
        pi.rasterizer_state.cull_mode=SDL_GPU_CULLMODE_NONE;pi.rasterizer_state.front_face=SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        pi.multisample_state.sample_count=SDL_GPU_SAMPLECOUNT_1;pi.depth_stencil_state.enable_depth_test=true;
        pi.depth_stencil_state.enable_depth_write=true;pi.depth_stencil_state.compare_op=SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        pi.target_info.color_target_descriptions=&ct;pi.target_info.num_color_targets=1;
        pi.target_info.has_depth_stencil_target=true;pi.target_info.depth_stencil_format=depthFormat_;
        shadowPipeline_=SDL_CreateGPUGraphicsPipeline(device_,&pi);SDL_ReleaseGPUShader(device_,fs);SDL_ReleaseGPUShader(device_,vs);
        if(!shadowPipeline_){setError("SDL_CreateGPUGraphicsPipeline(shadow)");shutdown();return false;}
    }

    SDL_GPUShaderCreateInfo overlayVertexInfo{};
    overlayVertexInfo.code_size = std::strlen(overlayVertexSource);
    overlayVertexInfo.code = reinterpret_cast<const Uint8*>(overlayVertexSource);
    overlayVertexInfo.entrypoint = "overlay_vertex";
    overlayVertexInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    overlayVertexInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    overlayVertexInfo.num_uniform_buffers = 1;
    SDL_GPUShader* overlayVertexShader = SDL_CreateGPUShader(device_, &overlayVertexInfo);
    if (overlayVertexShader == nullptr) {
        setError("SDL_CreateGPUShader(overlay vertex)");
        shutdown();
        return false;
    }

    SDL_GPUShaderCreateInfo overlayFragmentInfo{};
    overlayFragmentInfo.code_size = std::strlen(overlayFragmentSource);
    overlayFragmentInfo.code = reinterpret_cast<const Uint8*>(overlayFragmentSource);
    overlayFragmentInfo.entrypoint = "overlay_fragment";
    overlayFragmentInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    overlayFragmentInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    SDL_GPUShader* overlayFragmentShader = SDL_CreateGPUShader(device_, &overlayFragmentInfo);
    if (overlayFragmentShader == nullptr) {
        setError("SDL_CreateGPUShader(overlay fragment)");
        SDL_ReleaseGPUShader(device_, overlayVertexShader);
        shutdown();
        return false;
    }

    SDL_GPUColorTargetDescription overlayColorTargets[2]{};
    overlayColorTargets[0].format = SDL_GetGPUSwapchainTextureFormat(device_, window_);
    overlayColorTargets[0].blend_state.enable_blend = true;
    overlayColorTargets[0].blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    overlayColorTargets[0].blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    overlayColorTargets[0].blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    overlayColorTargets[0].blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    overlayColorTargets[0].blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    overlayColorTargets[0].blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    overlayColorTargets[1].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    overlayColorTargets[1].blend_state.enable_color_write_mask = true;
    overlayColorTargets[1].blend_state.color_write_mask = 0;
    SDL_GPUGraphicsPipelineCreateInfo overlayPipelineInfo{};
    overlayPipelineInfo.vertex_shader = overlayVertexShader;
    overlayPipelineInfo.fragment_shader = overlayFragmentShader;
    overlayPipelineInfo.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    overlayPipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    overlayPipelineInfo.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    overlayPipelineInfo.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    overlayPipelineInfo.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    overlayPipelineInfo.depth_stencil_state.enable_depth_test = false;
    overlayPipelineInfo.depth_stencil_state.enable_depth_write = false;
    overlayPipelineInfo.target_info.color_target_descriptions = overlayColorTargets;
    overlayPipelineInfo.target_info.num_color_targets = 2;
    overlayPipelineInfo.target_info.has_depth_stencil_target = false;
    overlayPipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &overlayPipelineInfo);
    SDL_ReleaseGPUShader(device_, overlayFragmentShader);
    SDL_ReleaseGPUShader(device_, overlayVertexShader);
    if (overlayPipeline_ == nullptr) {
        setError("SDL_CreateGPUGraphicsPipeline(overlay)");
        shutdown();
        return false;
    }
    SDL_GPUShaderCreateInfo bloomVertexInfo{};
    bloomVertexInfo.code_size = std::strlen(bloomVertexSource);
    bloomVertexInfo.code = reinterpret_cast<const Uint8*>(bloomVertexSource);
    bloomVertexInfo.entrypoint = "bloom_vertex";
    bloomVertexInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    bloomVertexInfo.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    SDL_GPUShader* bloomVertexShader = SDL_CreateGPUShader(device_, &bloomVertexInfo);
    if (bloomVertexShader == nullptr) {
        setError("SDL_CreateGPUShader(bloom vertex)");
        shutdown();
        return false;
    }

    SDL_GPUShaderCreateInfo bloomFragmentInfo{};
    bloomFragmentInfo.code_size = std::strlen(bloomFragmentSource);
    bloomFragmentInfo.code = reinterpret_cast<const Uint8*>(bloomFragmentSource);
    bloomFragmentInfo.entrypoint = "bloom_fragment";
    bloomFragmentInfo.format = SDL_GPU_SHADERFORMAT_MSL;
    bloomFragmentInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    bloomFragmentInfo.num_samplers = 2;
    bloomFragmentInfo.num_uniform_buffers = 1;
    SDL_GPUShader* bloomFragmentShader = SDL_CreateGPUShader(device_, &bloomFragmentInfo);
    if (bloomFragmentShader == nullptr) {
        setError("SDL_CreateGPUShader(bloom fragment)");
        SDL_ReleaseGPUShader(device_, bloomVertexShader);
        shutdown();
        return false;
    }

    SDL_GPUColorTargetDescription bloomColorTargets[2]{};
    bloomColorTargets[0].format = SDL_GetGPUSwapchainTextureFormat(device_, window_);
    bloomColorTargets[1].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo bloomPipelineInfo{};
    bloomPipelineInfo.vertex_shader = bloomVertexShader;
    bloomPipelineInfo.fragment_shader = bloomFragmentShader;
    bloomPipelineInfo.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    bloomPipelineInfo.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    bloomPipelineInfo.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    bloomPipelineInfo.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    bloomPipelineInfo.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    bloomPipelineInfo.depth_stencil_state.enable_depth_test = false;
    bloomPipelineInfo.depth_stencil_state.enable_depth_write = false;
    bloomPipelineInfo.target_info.color_target_descriptions = bloomColorTargets;
    bloomPipelineInfo.target_info.num_color_targets = 2;
    bloomPipeline_ = SDL_CreateGPUGraphicsPipeline(device_, &bloomPipelineInfo);
    SDL_ReleaseGPUShader(device_, bloomFragmentShader);
    SDL_ReleaseGPUShader(device_, bloomVertexShader);
    if (bloomPipeline_ == nullptr) {
        setError("SDL_CreateGPUGraphicsPipeline(bloom)");
        shutdown();
        return false;
    }

    SDL_GPUSamplerCreateInfo bloomSamplerInfo{};
    bloomSamplerInfo.min_filter = SDL_GPU_FILTER_LINEAR;
    bloomSamplerInfo.mag_filter = SDL_GPU_FILTER_LINEAR;
    bloomSamplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    bloomSamplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    bloomSamplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    bloomSamplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    bloomSampler_ = SDL_CreateGPUSampler(device_, &bloomSamplerInfo);
    if (bloomSampler_ == nullptr) {
        setError("SDL_CreateGPUSampler(bloom)");
        shutdown();
        return false;
    }
    return true;
}

bool GpuRenderer::createShadowMap() {
    const SDL_GPUTextureUsageFlags usage =
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;

    // Prefer single-channel precision, but do not make GPU activation depend
    // on R32_FLOAT render-target support. RGBA8 is the portable fallback.
    shadowColorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    constexpr SDL_GPUTextureFormat candidates[]{
        SDL_GPU_TEXTUREFORMAT_R32_FLOAT,
        SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM
    };
    for (const SDL_GPUTextureFormat format : candidates) {
        if (SDL_GPUTextureSupportsFormat(
                device_, format, SDL_GPU_TEXTURETYPE_2D, usage)) {
            shadowColorFormat_ = format;
            shadowDepthPacked_ = format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            break;
        }
    }
    if (shadowColorFormat_ == SDL_GPU_TEXTUREFORMAT_INVALID) {
        lastError_ = "GPU does not support a sampleable shadow color target";
        return false;
    }

    SDL_GPUTextureCreateInfo colorInfo{};
    colorInfo.type = SDL_GPU_TEXTURETYPE_2D;
    colorInfo.format = shadowColorFormat_;
    colorInfo.usage = usage;
    colorInfo.width = shadowMapSize_;
    colorInfo.height = shadowMapSize_;
    colorInfo.layer_count_or_depth = 1;
    colorInfo.num_levels = 1;
    colorInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    shadowColorTexture_ = SDL_CreateGPUTexture(device_, &colorInfo);

    SDL_GPUTextureCreateInfo depthInfo{};
    depthInfo.type = SDL_GPU_TEXTURETYPE_2D;
    depthInfo.format = depthFormat_;
    depthInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depthInfo.width = shadowMapSize_;
    depthInfo.height = shadowMapSize_;
    depthInfo.layer_count_or_depth = 1;
    depthInfo.num_levels = 1;
    depthInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    shadowDepthTexture_ = SDL_CreateGPUTexture(device_, &depthInfo);
    if (shadowColorTexture_ == nullptr || shadowDepthTexture_ == nullptr) {
        setError("SDL_CreateGPUTexture(shadow)");
        return false;
    }

    SDL_GPUSamplerCreateInfo samplerInfo{};
    samplerInfo.min_filter = SDL_GPU_FILTER_NEAREST;
    samplerInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
    samplerInfo.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    samplerInfo.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    samplerInfo.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    shadowSampler_ = SDL_CreateGPUSampler(device_, &samplerInfo);
    if (shadowSampler_ == nullptr) {
        setError("SDL_CreateGPUSampler(shadow)");
        return false;
    }

    shadowMappingEnabled_ = true;
    return true;
}

bool GpuRenderer::createDepthTexture(Uint32 width, Uint32 height) {
    if (depthTexture_ != nullptr && sceneColorTexture_ != nullptr &&
        ssrDiagnosticsTexture_ != nullptr && ssrDiagnosticsTransferBuffer_ != nullptr &&
        depthWidth_ == width && depthHeight_ == height &&
        (sampleCount_ == SDL_GPU_SAMPLECOUNT_1 || multisampleColorTexture_ != nullptr)) {
        return true;
    }
    if (ssrDiagnosticsFence_ != nullptr) {
        SDL_GPUFence* pendingFence = ssrDiagnosticsFence_;
        if (SDL_WaitForGPUFences(device_, true, &pendingFence, 1)) {
            processSsrDiagnosticsReadback();
        } else {
            const std::string waitError = SDL_GetError();
            ssrDiagnosticsError_ =
                "SDL_WaitForGPUFences(SSR diagnostics resize) failed: " + waitError;
            lastError_ = ssrDiagnosticsError_;
            return false;
        }
    }
    if (ssrDiagnosticsTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, ssrDiagnosticsTexture_);
        ssrDiagnosticsTexture_ = nullptr;
    }
    if (ssrDiagnosticsTransferBuffer_ != nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, ssrDiagnosticsTransferBuffer_);
        ssrDiagnosticsTransferBuffer_ = nullptr;
    }
    if (depthTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, depthTexture_);
        depthTexture_ = nullptr;
    }
    if (ssaoDepthTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, ssaoDepthTexture_);
        ssaoDepthTexture_ = nullptr;
    }
    if (ssaoDepthAttachmentTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, ssaoDepthAttachmentTexture_);
        ssaoDepthAttachmentTexture_ = nullptr;
    }
    if (sceneColorTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, sceneColorTexture_);
        sceneColorTexture_ = nullptr;
    }
    if (multisampleColorTexture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, multisampleColorTexture_);
        multisampleColorTexture_ = nullptr;
    }

    SDL_GPUTextureCreateInfo textureInfo{};
    textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
    textureInfo.format = depthFormat_;
    textureInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    textureInfo.width = width;
    textureInfo.height = height;
    textureInfo.layer_count_or_depth = 1;
    textureInfo.num_levels = 1;
    textureInfo.sample_count = sampleCount_;
    depthTexture_ = SDL_CreateGPUTexture(device_, &textureInfo);
    if (depthTexture_ == nullptr) {
        depthWidth_ = 0;
        depthHeight_ = 0;
        setError("SDL_CreateGPUTexture(depth)");
        return false;
    }

    SDL_GPUTextureCreateInfo sceneColorInfo{};
    sceneColorInfo.type = SDL_GPU_TEXTURETYPE_2D;
    sceneColorInfo.format = sceneColorFormat_;
    sceneColorInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    sceneColorInfo.width = width;
    sceneColorInfo.height = height;
    sceneColorInfo.layer_count_or_depth = 1;
    sceneColorInfo.num_levels = 1;    sceneColorInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (!SDL_GPUTextureSupportsFormat(device_, sceneColorInfo.format,
            SDL_GPU_TEXTURETYPE_2D, sceneColorInfo.usage)) {        SDL_ReleaseGPUTexture(device_, depthTexture_);
        depthTexture_ = nullptr;
        depthWidth_ = 0;
        depthHeight_ = 0;
        lastError_ = "GPU swapchain format cannot be used for sampled scene color";
        return false;
    }
    sceneColorTexture_ = SDL_CreateGPUTexture(device_, &sceneColorInfo);
    if (sceneColorTexture_ == nullptr) {
        SDL_ReleaseGPUTexture(device_, depthTexture_);
        depthTexture_ = nullptr;
        depthWidth_ = 0;
        depthHeight_ = 0;
        setError("SDL_CreateGPUTexture(scene color)");
        return false;
    }

    SDL_GPUTextureCreateInfo ssaoColorInfo{};
    ssaoColorInfo.type = SDL_GPU_TEXTURETYPE_2D;
    ssaoColorInfo.format = shadowColorFormat_;
    ssaoColorInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ssaoColorInfo.width = width;
    ssaoColorInfo.height = height;
    ssaoColorInfo.layer_count_or_depth = 1;
    ssaoColorInfo.num_levels = 1;
    ssaoColorInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ssaoDepthTexture_ = SDL_CreateGPUTexture(device_, &ssaoColorInfo);
    if (ssaoDepthTexture_ == nullptr) {
        setError("SDL_CreateGPUTexture(SSAO depth color)");
        return false;
    }

    SDL_GPUTextureCreateInfo ssaoAttachmentInfo{};
    ssaoAttachmentInfo.type = SDL_GPU_TEXTURETYPE_2D;
    ssaoAttachmentInfo.format = depthFormat_;
    ssaoAttachmentInfo.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    ssaoAttachmentInfo.width = width;
    ssaoAttachmentInfo.height = height;
    ssaoAttachmentInfo.layer_count_or_depth = 1;
    ssaoAttachmentInfo.num_levels = 1;
    ssaoAttachmentInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ssaoDepthAttachmentTexture_ = SDL_CreateGPUTexture(device_, &ssaoAttachmentInfo);
    if (ssaoDepthAttachmentTexture_ == nullptr) {
        setError("SDL_CreateGPUTexture(SSAO depth attachment)");
        return false;
    }

    const std::uint64_t diagnosticByteCount =
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4U;
    if (diagnosticByteCount == 0 ||
        diagnosticByteCount > std::numeric_limits<Uint32>::max()) {
        lastError_ = "SSR diagnostics readback exceeds SDL_GPU transfer-buffer limits";
        return false;
    }
    SDL_GPUTextureCreateInfo diagnosticsInfo{};
    diagnosticsInfo.type = SDL_GPU_TEXTURETYPE_2D;
    diagnosticsInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    diagnosticsInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    diagnosticsInfo.width = width;
    diagnosticsInfo.height = height;
    diagnosticsInfo.layer_count_or_depth = 1;
    diagnosticsInfo.num_levels = 1;
    diagnosticsInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ssrDiagnosticsTexture_ = SDL_CreateGPUTexture(device_, &diagnosticsInfo);
    if (ssrDiagnosticsTexture_ == nullptr) {
        setError("SDL_CreateGPUTexture(SSR diagnostics)");
        return false;
    }
    SDL_GPUTransferBufferCreateInfo diagnosticsTransferInfo{};
    diagnosticsTransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    diagnosticsTransferInfo.size = static_cast<Uint32>(diagnosticByteCount);
    ssrDiagnosticsTransferBuffer_ =
        SDL_CreateGPUTransferBuffer(device_, &diagnosticsTransferInfo);
    if (ssrDiagnosticsTransferBuffer_ == nullptr) {
        setError("SDL_CreateGPUTransferBuffer(SSR diagnostics)");
        return false;
    }
    ssrDiagnosticsWidth_ = width;
    ssrDiagnosticsHeight_ = height;

    if (sampleCount_ != SDL_GPU_SAMPLECOUNT_1) {
        SDL_GPUTextureCreateInfo colorInfo{};
        colorInfo.type = SDL_GPU_TEXTURETYPE_2D;
        colorInfo.format = sceneColorFormat_;
        colorInfo.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        colorInfo.width = width;
        colorInfo.height = height;
        colorInfo.layer_count_or_depth = 1;
        colorInfo.num_levels = 1;
        colorInfo.sample_count = sampleCount_;
        multisampleColorTexture_ = SDL_CreateGPUTexture(device_, &colorInfo);
        if (multisampleColorTexture_ == nullptr) {
            SDL_ReleaseGPUTexture(device_, sceneColorTexture_);
            sceneColorTexture_ = nullptr;
            SDL_ReleaseGPUTexture(device_, depthTexture_);
            depthTexture_ = nullptr;
            depthWidth_ = 0;
            depthHeight_ = 0;
            setError("SDL_CreateGPUTexture(multisample color)");
            return false;
        }
    }
    depthWidth_ = width;
    depthHeight_ = height;
    return true;
}

void GpuRenderer::processSsrDiagnosticsReadback() {
    if (device_ == nullptr || ssrDiagnosticsFence_ == nullptr ||
        !SDL_QueryGPUFence(device_, ssrDiagnosticsFence_)) {
        return;
    }

    void* mapped = SDL_MapGPUTransferBuffer(device_, ssrDiagnosticsTransferBuffer_, false);
    if (mapped != nullptr) {
        const auto* pixels = static_cast<const Uint8*>(mapped);
        SsrGpuDiagnostics result{};
        result.sampleSerial = ssrGpuDiagnostics_.sampleSerial + 1U;
        result.totalPixels = static_cast<std::uint64_t>(ssrDiagnosticsWidth_) *
                             static_cast<std::uint64_t>(ssrDiagnosticsHeight_);
        for (std::uint64_t index = 0; index < result.totalPixels; ++index) {
            const Uint8* pixel = pixels + index * 4U;
            if (pixel[0] >= 128U) ++result.depthValidPixels;
            if (pixel[1] >= 128U) ++result.reflectivePixels;
            if (pixel[3] >= 128U) ++result.rayHitPixels;
            const auto steps = static_cast<std::uint64_t>(pixel[2]);
            if (steps > 0U) {
                ++result.rayMarchPixels;
                result.rayMarchSteps += steps;
            }
        }
        result.averageRayMarchSteps = result.rayMarchPixels > 0U
            ? static_cast<float>(result.rayMarchSteps) /
              static_cast<float>(result.rayMarchPixels)
            : 0.0F;
        ssrGpuDiagnostics_ = result;
        SDL_UnmapGPUTransferBuffer(device_, ssrDiagnosticsTransferBuffer_);
    } else {
        ssrDiagnosticsError_ = std::string("SDL_MapGPUTransferBuffer(SSR diagnostics) failed: ") +
                               SDL_GetError();
    }

    SDL_ReleaseGPUFence(device_, ssrDiagnosticsFence_);
    ssrDiagnosticsFence_ = nullptr;
}

bool GpuRenderer::renderFrame(
    const Camera& camera, const std::vector<SceneRenderItem>& renderItems,
    bool showTouchControls, bool movementActive, float movementX, float movementY,
    float framesPerSecond, bool wireframe, bool ssrEnabled, Uint32 ssrDebugView) {
    processSsrDiagnosticsReadback();
    if (device_ == nullptr || window_ == nullptr || pipeline_ == nullptr ||
        wireframePipeline_ == nullptr || transparentPipeline_ == nullptr ||
        transparentWireframePipeline_ == nullptr || bloomPipeline_ == nullptr ||
        bloomSampler_ == nullptr ||
        vertexBuffer_ == nullptr || indexBuffer_ == nullptr || meshRanges_.empty()) {
        lastError_ = "GPU renderer is not initialized";
        return false;
    }

    SDL_GPUCommandBuffer* commandBuffer = SDL_AcquireGPUCommandBuffer(device_);
    if (commandBuffer == nullptr) {
        setError("SDL_AcquireGPUCommandBuffer");
        return false;
    }

    SDL_GPUTexture* swapchainTexture = nullptr;
    Uint32 width = 0;
    Uint32 height = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(
            commandBuffer, window_, &swapchainTexture, &width, &height)) {
        setError("SDL_WaitAndAcquireGPUSwapchainTexture");
        (void)SDL_CancelGPUCommandBuffer(commandBuffer);
        return false;
    }
    if (swapchainTexture == nullptr || width == 0 || height == 0) {
        if (!SDL_SubmitGPUCommandBuffer(commandBuffer)) {
            setError("SDL_SubmitGPUCommandBuffer");
            return false;
        }
        return true;
    }
    if (!createDepthTexture(width, height)) {
        (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
        return false;
    }

    const SDL_GPUBufferBinding vertexBinding{vertexBuffer_, 0};
    const SDL_GPUBufferBinding indexBinding{indexBuffer_, 0};
    const Matrix4 view = viewMatrix(camera);
    const Matrix4 projection = projectionMatrix(
        static_cast<float>(width) / static_cast<float>(height));
    const Matrix4 viewProjection = multiply(projection, view);

    // Render a single-sample camera-depth prepass for the SSAO composite.
    SDL_GPUColorTargetInfo ssaoColorTarget{};
    ssaoColorTarget.texture = ssaoDepthTexture_;
    ssaoColorTarget.clear_color = SDL_FColor{1.0F, 1.0F, 1.0F, 1.0F};
    ssaoColorTarget.load_op = SDL_GPU_LOADOP_CLEAR;
    ssaoColorTarget.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPUDepthStencilTargetInfo ssaoDepthTarget{};
    ssaoDepthTarget.texture = ssaoDepthAttachmentTexture_;
    ssaoDepthTarget.clear_depth = 1.0F;
    ssaoDepthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
    ssaoDepthTarget.store_op = SDL_GPU_STOREOP_STORE;
    ssaoDepthTarget.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    ssaoDepthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* ssaoPass = SDL_BeginGPURenderPass(
        commandBuffer, &ssaoColorTarget, 1, &ssaoDepthTarget);
    if (ssaoPass == nullptr) {
        setError("SDL_BeginGPURenderPass(SSAO depth)");
        (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
        return false;
    }
    SDL_BindGPUGraphicsPipeline(ssaoPass, shadowPipeline_);
    SDL_BindGPUVertexBuffers(ssaoPass, 0, &vertexBinding, 1);
    SDL_BindGPUIndexBuffer(ssaoPass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
    for (const SceneRenderItem& item : renderItems) {
        const SceneObject* object = item.object;
        if (!item.renderOnGpu || object == nullptr || !object->visible ||
            item.gpuMeshIndex >= meshRanges_.size()) continue;
        const Matrix4 model = modelMatrix(object->transform);
        struct DepthConstants { Matrix4 mvp; Matrix4 model; float depthFlags[4]; } constants{};
        constants.model = model;
        constants.depthFlags[0] = shadowDepthPacked_ ? 1.0F : 0.0F;
        constants.depthFlags[1] = item.gpuMeshIndex == 2U ? 1.0F : 0.0F;
        constants.mvp = multiply(viewProjection, model);
        SDL_PushGPUVertexUniformData(commandBuffer, 0, &constants,
            static_cast<Uint32>(sizeof(constants)));
        const MeshRange& range = meshRanges_[item.gpuMeshIndex];
        for (const auto& material : range.materialRanges) {
            if (material.opacity >= 1.0F)
                SDL_DrawGPUIndexedPrimitives(ssaoPass, material.indexCount, 1, material.firstIndex, 0, 0);
        }
    }
    SDL_EndGPURenderPass(ssaoPass);

    const Matrix4 lightVP = shadowViewProjection();
    if (shadowMappingEnabled_) {
        SDL_GPUColorTargetInfo shadowColorTarget{};
        shadowColorTarget.texture = shadowColorTexture_;
        shadowColorTarget.clear_color = SDL_FColor{1.0F, 1.0F, 1.0F, 1.0F};
        shadowColorTarget.load_op = SDL_GPU_LOADOP_CLEAR;
        shadowColorTarget.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo shadowDepthTarget{};
        shadowDepthTarget.texture = shadowDepthTexture_;
        shadowDepthTarget.clear_depth = 1.0F;
        shadowDepthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
        shadowDepthTarget.store_op = SDL_GPU_STOREOP_DONT_CARE;
        shadowDepthTarget.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        shadowDepthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        SDL_GPURenderPass* shadowPass = SDL_BeginGPURenderPass(
            commandBuffer, &shadowColorTarget, 1, &shadowDepthTarget);
        if (shadowPass == nullptr) {
            setError("SDL_BeginGPURenderPass(shadow)");
            (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
            return false;
        }
        SDL_BindGPUGraphicsPipeline(shadowPass, shadowPipeline_);
        SDL_BindGPUVertexBuffers(shadowPass, 0, &vertexBinding, 1);
        SDL_BindGPUIndexBuffer(shadowPass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        for (const SceneRenderItem& item : renderItems) {
            const SceneObject* object = item.object;
            if (!item.renderOnGpu || object == nullptr || !object->visible ||
                item.gpuMeshIndex >= meshRanges_.size()) continue;
            const Matrix4 model = modelMatrix(object->transform);
            struct ShadowConstants { Matrix4 mvp; Matrix4 model; float depthFlags[4]; } constants{};
            constants.model = model;
            constants.depthFlags[0] = shadowDepthPacked_ ? 1.0F : 0.0F;
            constants.mvp = multiply(lightVP, model);
            SDL_PushGPUVertexUniformData(commandBuffer, 0, &constants,
                static_cast<Uint32>(sizeof(constants)));
            const MeshRange& range = meshRanges_[item.gpuMeshIndex];
            for (const auto& material : range.materialRanges) {
                if (material.opacity >= 1.0F)
                    SDL_DrawGPUIndexedPrimitives(shadowPass, material.indexCount, 1, material.firstIndex, 0, 0);
            }
        }
        SDL_EndGPURenderPass(shadowPass);
    }

    SDL_GPUColorTargetInfo colorTarget{};
    colorTarget.texture = sampleCount_ == SDL_GPU_SAMPLECOUNT_1
        ? sceneColorTexture_ : multisampleColorTexture_;
    colorTarget.clear_color = SDL_FColor{0.02F, 0.11F, 0.19F, 1.0F};
    colorTarget.load_op = SDL_GPU_LOADOP_CLEAR;
    colorTarget.store_op = sampleCount_ == SDL_GPU_SAMPLECOUNT_1
        ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_RESOLVE;
    colorTarget.resolve_texture = sampleCount_ == SDL_GPU_SAMPLECOUNT_1
        ? nullptr : sceneColorTexture_;
    SDL_GPUDepthStencilTargetInfo depthTarget{};
    depthTarget.texture = depthTexture_;
    depthTarget.clear_depth = 1.0F;
    depthTarget.load_op = SDL_GPU_LOADOP_CLEAR;
    depthTarget.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depthTarget.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depthTarget.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commandBuffer, &colorTarget, 1, &depthTarget);
    if (pass == nullptr) {
        setError("SDL_BeginGPURenderPass(scene)");
        (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
        return false;
    }
    SDL_BindGPUGraphicsPipeline(pass, wireframe ? wireframePipeline_ : pipeline_);
    SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
    SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
    if (shadowMappingEnabled_) {
        const SDL_GPUTextureSamplerBinding shadowBinding{shadowColorTexture_, shadowSampler_};
        SDL_BindGPUFragmentSamplers(pass, 1, &shadowBinding, 1);
    }

    Vec3 pointLightPosition{0.0F, 0.0F, 4.2F};
    for (const SceneRenderItem& instance : renderItems) {
        if (instance.renderOnGpu && instance.object != nullptr && instance.gpuMeshIndex == 1U) {
            pointLightPosition = instance.object->transform.position;
            break;
        }
    }

    struct TransparentDraw {
        const MaterialDrawRange* material;
        ObjectConstants constants;
        float depth;
    };
    std::vector<TransparentDraw> transparentDraws;
    const auto drawMaterial = [&](SDL_GPURenderPass* target,
                                  const MaterialDrawRange& material) {
        SDL_GPUTexture* selectedTexture = colorTexture_;
        SDL_GPUSampler* selectedSampler = colorSampler_;
        if (material.textureIndex > 0U) {
            const std::size_t resourceIndex = static_cast<std::size_t>(material.textureIndex - 1U);
            if (resourceIndex >= materialTextures_.size()) {
                lastError_ = "GPU material texture index is outside the uploaded resource table";
                return false;
            }
            selectedTexture = materialTextures_[resourceIndex].texture;
            selectedSampler = materialTextures_[resourceIndex].sampler;
        }
        const SDL_GPUTextureSamplerBinding binding{selectedTexture, selectedSampler};
        SDL_BindGPUFragmentSamplers(target, 0, &binding, 1);
        SDL_DrawGPUIndexedPrimitives(target, material.indexCount, 1, material.firstIndex, 0, 0);
        return true;
    };
    SDL_BindGPUGraphicsPipeline(pass, wireframe ? wireframePipeline_ : pipeline_);
    for (const SceneRenderItem& instance : renderItems) {
        const SceneObject* object = instance.object;
        if (!instance.renderOnGpu || object == nullptr || !object->visible || instance.gpuMeshIndex >= meshRanges_.size()) {
            continue;
        }
        const Matrix4 model = modelMatrix(object->transform);
        ObjectConstants constants{};
        constants.model = model;
        constants.mvp = multiply(viewProjection, model);
        constants.normalMatrix = normalMatrix(object->transform);
        constants.cameraPosition[0] = camera.x();
        constants.cameraPosition[1] = camera.y();
        constants.cameraPosition[2] = camera.z();
        constants.cameraPosition[3] = 1.0F;
        constants.materialFlags[0] = instance.gpuMeshIndex == 2U ? 1.0F : 0.0F;
        constants.materialFlags[1] = instance.gpuMeshIndex == 1U ? 1.0F : 0.0F;
        constants.materialFlags[2] = std::clamp(instance.metallic, 0.0F, 1.0F);
        constants.materialFlags[3] = std::clamp(instance.roughness, 0.045F, 1.0F);
        constants.pointLightPositionRange[0] = pointLightPosition.x;
        constants.pointLightPositionRange[1] = pointLightPosition.y;
        constants.pointLightPositionRange[2] = pointLightPosition.z;
        constants.pointLightPositionRange[3] = 8.0F;
        constants.pointLightColorIntensity[0] = 0.02F;
        constants.pointLightColorIntensity[1] = 0.72F;
        constants.pointLightColorIntensity[2] = 1.0F;
        constants.pointLightColorIntensity[3] = 3.2F;
        constants.shadowMvp = multiply(lightVP, model);
        constants.depthFlags[0] = shadowDepthPacked_ ? 1.0F : 0.0F;
        constants.depthFlags[1] = 1.0F;
        SDL_PushGPUVertexUniformData(commandBuffer, 0, &constants,
                                     static_cast<Uint32>(sizeof(constants)));
        const MeshRange& range = meshRanges_[instance.gpuMeshIndex];
        const Matrix4 modelView = multiply(view, model);
        for (const MaterialDrawRange& materialRange : range.materialRanges) {
            if (materialRange.opacity <= 0.0F) continue;
            if (materialRange.opacity < 1.0F) {
                if (ssrDebugView == 0U) {
                    ObjectConstants transparentConstants = constants;
                    transparentConstants.depthFlags[1] = materialRange.opacity;
                    const Vec3& c = materialRange.centroid;
                    const float depth = transparency::sortDepth(
                        modelView[2] * c.x + modelView[6] * c.y +
                        modelView[10] * c.z + modelView[14]);
                    transparentDraws.push_back({&materialRange, transparentConstants, depth});
                }
                continue;
            }
            if (!drawMaterial(pass, materialRange)) {
                SDL_EndGPURenderPass(pass);
                (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
                return false;
            }
        }
    }

    SDL_EndGPURenderPass(pass);

    SDL_GPUColorTargetInfo compositeTargets[2]{};
    compositeTargets[0].texture = swapchainTexture;
    compositeTargets[0].clear_color = SDL_FColor{0.02F, 0.11F, 0.19F, 1.0F};
    compositeTargets[0].load_op = SDL_GPU_LOADOP_CLEAR;
    compositeTargets[0].store_op = SDL_GPU_STOREOP_STORE;
    compositeTargets[1].texture = ssrDiagnosticsTexture_;
    compositeTargets[1].clear_color = SDL_FColor{0.0F, 0.0F, 0.0F, 0.0F};
    compositeTargets[1].load_op = SDL_GPU_LOADOP_CLEAR;
    compositeTargets[1].store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* compositePass = SDL_BeginGPURenderPass(
        commandBuffer, compositeTargets, 2, nullptr);
    if (compositePass == nullptr) {
        setError("SDL_BeginGPURenderPass(bloom composite)");
        (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
        return false;
    }
    SDL_BindGPUGraphicsPipeline(compositePass, bloomPipeline_);
    const SDL_GPUTextureSamplerBinding sceneBinding{sceneColorTexture_, bloomSampler_};
    const SDL_GPUTextureSamplerBinding ssaoBinding{ssaoDepthTexture_, shadowSampler_};
    SDL_BindGPUFragmentSamplers(compositePass, 0, &sceneBinding, 1);
    SDL_BindGPUFragmentSamplers(compositePass, 1, &ssaoBinding, 1);
    CompositeConstants compositeConstants{};
    compositeConstants.viewProjection = viewProjection;
    compositeConstants.inverseViewProjection = inverseMatrix(viewProjection);
    compositeConstants.cameraPosition[0] = camera.x();
    compositeConstants.cameraPosition[1] = camera.y();
    compositeConstants.cameraPosition[2] = camera.z();
    compositeConstants.cameraPosition[3] = 1.0F;
    compositeConstants.depthFlags[0] = shadowDepthPacked_ ? 1.0F : 0.0F;
    compositeConstants.depthFlags[1] = ssrEnabled ? 1.0F : 0.0F;
    compositeConstants.depthFlags[2] = static_cast<float>(ssrDebugView);
    compositeConstants.projectionDepth[0] = projection[10];
    compositeConstants.projectionDepth[1] = projection[14];
    compositeConstants.floorNormal[1] = 1.0F;
    for (const SceneRenderItem& item : renderItems) {
        if (!item.renderOnGpu || item.object == nullptr || !item.object->visible ||
            item.gpuMeshIndex != 2U) continue;
        const Matrix4 normalTransform = normalMatrix(item.object->transform);
        compositeConstants.floorNormal[0] = normalTransform[4];
        compositeConstants.floorNormal[1] = normalTransform[5];
        compositeConstants.floorNormal[2] = normalTransform[6];
        break;
    }
    SDL_PushGPUFragmentUniformData(commandBuffer, 0, &compositeConstants,
        static_cast<Uint32>(sizeof(compositeConstants)));
    SDL_DrawGPUPrimitives(compositePass, 3, 1, 0, 0);
    if (transparentDraws.empty() && showTouchControls && overlayPipeline_ != nullptr) {
        drawOverlay(commandBuffer, compositePass, width, height, movementActive, movementX, movementY,
                    framesPerSecond, ssrEnabled, ssrDebugView);
    }
    SDL_EndGPURenderPass(compositePass);

    if (!transparentDraws.empty()) {
        std::stable_sort(transparentDraws.begin(), transparentDraws.end(),
            [](const TransparentDraw& a, const TransparentDraw& b) { return a.depth > b.depth; });
        SDL_GPUColorTargetInfo transparentColor{};
        transparentColor.texture = swapchainTexture;
        transparentColor.load_op = SDL_GPU_LOADOP_LOAD;
        transparentColor.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo transparentDepth{};
        transparentDepth.texture = ssaoDepthAttachmentTexture_;
        transparentDepth.load_op = SDL_GPU_LOADOP_LOAD;
        transparentDepth.store_op = SDL_GPU_STOREOP_DONT_CARE;
        transparentDepth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        transparentDepth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        SDL_GPURenderPass* transparentPass = SDL_BeginGPURenderPass(
            commandBuffer, &transparentColor, 1, &transparentDepth);
        if (transparentPass == nullptr) {
            setError("SDL_BeginGPURenderPass(transparent)");
            (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
            return false;
        }
        SDL_BindGPUGraphicsPipeline(transparentPass,
            wireframe ? transparentWireframePipeline_ : transparentPipeline_);
        SDL_BindGPUVertexBuffers(transparentPass, 0, &vertexBinding, 1);
        SDL_BindGPUIndexBuffer(transparentPass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        if (shadowMappingEnabled_) {
            const SDL_GPUTextureSamplerBinding shadowBinding{shadowColorTexture_, shadowSampler_};
            SDL_BindGPUFragmentSamplers(transparentPass, 1, &shadowBinding, 1);
        }
        for (const TransparentDraw& draw : transparentDraws) {
            SDL_PushGPUVertexUniformData(commandBuffer, 0, &draw.constants,
                                         static_cast<Uint32>(sizeof(draw.constants)));
            if (!drawMaterial(transparentPass, *draw.material)) {
                SDL_EndGPURenderPass(transparentPass);
                (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
                return false;
            }
        }
        SDL_EndGPURenderPass(transparentPass);

        if (showTouchControls && overlayPipeline_ != nullptr) {
            compositeTargets[0].load_op = SDL_GPU_LOADOP_LOAD;
            compositeTargets[1].load_op = SDL_GPU_LOADOP_LOAD;
            SDL_GPURenderPass* overlayPass = SDL_BeginGPURenderPass(
                commandBuffer, compositeTargets, 2, nullptr);
            if (overlayPass == nullptr) {
                setError("SDL_BeginGPURenderPass(overlay after transparency)");
                (void)SDL_SubmitGPUCommandBuffer(commandBuffer);
                return false;
            }
            drawOverlay(commandBuffer, overlayPass, width, height, movementActive,
                        movementX, movementY, framesPerSecond, ssrEnabled, ssrDebugView);
            SDL_EndGPURenderPass(overlayPass);
        }
    }

    const Uint64 diagnosticTicks = SDL_GetTicks();
    const bool requestDiagnostics =
        ssrDiagnosticsFence_ == nullptr &&
        diagnosticTicks - lastSsrDiagnosticsReadbackTicks_ >= 1000U;
    if (requestDiagnostics) {
        SDL_GPUCopyPass* diagnosticsCopyPass = SDL_BeginGPUCopyPass(commandBuffer);
        if (diagnosticsCopyPass != nullptr) {
            SDL_GPUTextureRegion sourceRegion{};
            sourceRegion.texture = ssrDiagnosticsTexture_;
            sourceRegion.w = ssrDiagnosticsWidth_;
            sourceRegion.h = ssrDiagnosticsHeight_;
            sourceRegion.d = 1;
            SDL_GPUTextureTransferInfo destinationInfo{};
            destinationInfo.transfer_buffer = ssrDiagnosticsTransferBuffer_;
            destinationInfo.pixels_per_row = ssrDiagnosticsWidth_;
            destinationInfo.rows_per_layer = ssrDiagnosticsHeight_;
            SDL_DownloadFromGPUTexture(diagnosticsCopyPass, &sourceRegion, &destinationInfo);
            SDL_EndGPUCopyPass(diagnosticsCopyPass);
            ssrDiagnosticsFence_ =
                SDL_SubmitGPUCommandBufferAndAcquireFence(commandBuffer);
            if (ssrDiagnosticsFence_ == nullptr) {
                setError("SDL_SubmitGPUCommandBufferAndAcquireFence(SSR diagnostics)");
                return false;
            }
            lastSsrDiagnosticsReadbackTicks_ = diagnosticTicks;
            return true;
        }
        ssrDiagnosticsError_ = std::string("SDL_BeginGPUCopyPass(SSR diagnostics) failed: ") +
                               SDL_GetError();
    }

    if (!SDL_SubmitGPUCommandBuffer(commandBuffer)) {
        setError("SDL_SubmitGPUCommandBuffer");
        return false;
    }
    return true;
}


void GpuRenderer::drawOverlayRect(
    SDL_GPUCommandBuffer* commandBuffer, SDL_GPURenderPass* pass,
    float x, float y, float rectWidth, float rectHeight,
    Uint32 viewportWidth, Uint32 viewportHeight, const float color[4]) {
    OverlayConstants constants{};
    constants.center[0] = x + rectWidth * 0.5F;
    constants.center[1] = y + rectHeight * 0.5F;
    constants.radius[0] = rectWidth * 0.5F;
    constants.radius[1] = rectHeight * 0.5F;
    std::copy_n(color, 4, constants.color);
    constants.viewport[0] = static_cast<float>(viewportWidth);
    constants.viewport[1] = static_cast<float>(viewportHeight);
    constants.shape = 1;
    SDL_PushGPUVertexUniformData(commandBuffer, 0, &constants,
                                 static_cast<Uint32>(sizeof(constants)));
    SDL_DrawGPUPrimitives(pass, 6, 1, 0, 0);
}

void GpuRenderer::drawOverlayCircle(
    SDL_GPUCommandBuffer* commandBuffer, SDL_GPURenderPass* pass,
    float x, float y, float radiusX, float radiusY,
    Uint32 viewportWidth, Uint32 viewportHeight, const float color[4]) {
    OverlayConstants constants{};
    constants.center[0] = x;
    constants.center[1] = y;
    constants.radius[0] = radiusX;
    constants.radius[1] = radiusY;
    std::copy_n(color, 4, constants.color);
    constants.viewport[0] = static_cast<float>(viewportWidth);
    constants.viewport[1] = static_cast<float>(viewportHeight);
    constants.shape = 0;
    SDL_PushGPUVertexUniformData(commandBuffer, 0, &constants,
                                 static_cast<Uint32>(sizeof(constants)));
    SDL_DrawGPUPrimitives(pass, 32U * 6U, 1, 0, 0);
}

void GpuRenderer::drawOverlayText(
    SDL_GPUCommandBuffer* commandBuffer, SDL_GPURenderPass* pass,
    float x, float y, const char* text, Uint32 viewportWidth,
    Uint32 viewportHeight, const float color[4]) {
    using namespace touch_overlay;
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        const std::string_view pattern = glyph(*cursor);
        int row = 0;
        int column = 0;
        for (const char pixel : pattern) {
            if (pixel == '/') { ++row; column = 0; continue; }
            if (pixel == '1') {
                drawOverlayRect(commandBuffer, pass,
                    x + static_cast<float>(column) * fontPixelSize,
                    y + static_cast<float>(row) * fontPixelSize,
                    fontPixelSize, fontPixelSize, viewportWidth, viewportHeight, color);
            }
            ++column;
        }
        x += fontAdvance;
    }
}

void GpuRenderer::drawOverlay(
    SDL_GPUCommandBuffer* commandBuffer, SDL_GPURenderPass* pass,
    Uint32 width, Uint32 height, bool movementActive, float movementX, float movementY,
    float framesPerSecond, bool ssrEnabled, Uint32 ssrDebugView) {
    SDL_BindGPUGraphicsPipeline(pass, overlayPipeline_);
    using namespace touch_overlay;
    const float dimension = static_cast<float>(std::min(width, height));
    const float joystickX = static_cast<float>(width) * movementCenterX;
    const float joystickY = static_cast<float>(height) * controlCenterY;
    const float joystickRadius = dimension * movementRadius;
    const float lookX = static_cast<float>(width) * lookCenterX;
    const float lookY = static_cast<float>(height) * controlCenterY;
    const float lookRadiusValue = dimension * lookRadius;
    const auto ring = normalized(ringColor);
    const auto guide = normalized(guideColor);
    const auto knob = normalized(knobColor);
    const auto button = normalized(buttonColor);
    const auto ssrButton = normalized(ssrEnabled ? buttonColor : ssrDisabledButtonColor);
    const auto debugButton = normalized(ssrDebugView == 0 ? ssrDisabledButtonColor : buttonColor);
    const auto text = normalized(textColor);

    drawOverlayCircle(commandBuffer, pass, joystickX, joystickY,
                      joystickRadius, joystickRadius, width, height, ring.data());
    drawOverlayCircle(commandBuffer, pass, joystickX, joystickY,
                      joystickRadius * movementInnerRadius, joystickRadius * movementInnerRadius,
                      width, height, ring.data());
    drawOverlayCircle(commandBuffer, pass, joystickX, joystickY,
                      joystickRadius * knobRadius, joystickRadius * knobRadius,
                      width, height, ring.data());
    drawOverlayRect(commandBuffer, pass, joystickX - joystickRadius * movementGuideRadius,
                    joystickY - 0.5F, joystickRadius * movementGuideRadius * 2.0F, 1.0F,
                    width, height, guide.data());
    drawOverlayRect(commandBuffer, pass, joystickX - 0.5F,
                    joystickY - joystickRadius * movementGuideRadius, 1.0F,
                    joystickRadius * movementGuideRadius * 2.0F, width, height, guide.data());
    const float knobX = movementActive
        ? joystickX + std::clamp(movementX * static_cast<float>(width) - joystickX,
                                 -joystickRadius * movementGuideRadius, joystickRadius * movementGuideRadius)
        : joystickX;
    const float knobY = movementActive
        ? joystickY + std::clamp(movementY * static_cast<float>(height) - joystickY,
                                 -joystickRadius * movementGuideRadius, joystickRadius * movementGuideRadius)
        : joystickY;
    drawOverlayCircle(commandBuffer, pass, knobX, knobY,
                      joystickRadius * knobRadius, joystickRadius * knobRadius,
                      width, height, knob.data());

    drawOverlayCircle(commandBuffer, pass, lookX, lookY, lookRadiusValue, lookRadiusValue,
                      width, height, ring.data());
    drawOverlayCircle(commandBuffer, pass, lookX, lookY,
                      lookRadiusValue * lookInnerRadius, lookRadiusValue * lookInnerRadius,
                      width, height, ring.data());
    drawOverlayRect(commandBuffer, pass, lookX - lookRadiusValue * lookGuideRadius,
                    lookY - 0.5F, lookRadiusValue * lookGuideRadius * 2.0F, 1.0F,
                    width, height, guide.data());
    drawOverlayRect(commandBuffer, pass, lookX - 0.5F,
                    lookY - lookRadiusValue * lookGuideRadius, 1.0F,
                    lookRadiusValue * lookGuideRadius * 2.0F, width, height, guide.data());

    char fpsText[24]{};
    std::snprintf(fpsText, sizeof(fpsText), "FPS:%d",
                  std::max(0, static_cast<int>(std::round(framesPerSecond))));
    drawOverlayText(commandBuffer, pass, fpsX, fpsY, fpsText, width, height, text.data());

    const float buttonX = static_cast<float>(width) - backendButtonRight - backendButtonWidth;
    const float ssrButtonX = static_cast<float>(width) - ssrButtonRight - ssrButtonWidth;
    const float debugButtonX = static_cast<float>(width) - ssrDebugButtonRight - ssrDebugButtonWidth;
    drawOverlayRect(commandBuffer, pass, debugButtonX, backendButtonY,
                    ssrDebugButtonWidth, backendButtonHeight, width, height, debugButton.data());
    drawOverlayText(commandBuffer, pass, debugButtonX + 17.0F,
                    backendButtonY + (backendButtonHeight - fontHeight) * 0.5F,
                    "DBG", width, height, text.data());

    drawOverlayRect(commandBuffer, pass, ssrButtonX, backendButtonY,
                    ssrButtonWidth, backendButtonHeight, width, height, ssrButton.data());
    drawOverlayText(commandBuffer, pass, ssrButtonX + 18.0F,
                    backendButtonY + (backendButtonHeight - fontHeight) * 0.5F,
                    "SSR", width, height, text.data());

    drawOverlayRect(commandBuffer, pass, buttonX, backendButtonY,
                    backendButtonWidth, backendButtonHeight, width, height, button.data());
    drawOverlayText(commandBuffer, pass, buttonX + 33.0F,
                    backendButtonY + (backendButtonHeight - fontHeight) * 0.5F,
                    "CPU", width, height, text.data());
}

void GpuRenderer::shutdown() noexcept {
    if (device_ != nullptr) {
        if (ssrDiagnosticsFence_ != nullptr) {
            SDL_GPUFence* pendingFence = ssrDiagnosticsFence_;
            (void)SDL_WaitForGPUFences(device_, true, &pendingFence, 1);
            SDL_ReleaseGPUFence(device_, ssrDiagnosticsFence_);
            ssrDiagnosticsFence_ = nullptr;
        }
        if (ssrDiagnosticsTransferBuffer_ != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, ssrDiagnosticsTransferBuffer_);
            ssrDiagnosticsTransferBuffer_ = nullptr;
        }
        if (ssrDiagnosticsTexture_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, ssrDiagnosticsTexture_);
            ssrDiagnosticsTexture_ = nullptr;
        }
        ssrDiagnosticsWidth_ = 0;
        ssrDiagnosticsHeight_ = 0;
        if(shadowSampler_){SDL_ReleaseGPUSampler(device_,shadowSampler_);shadowSampler_=nullptr;}
        if(ssaoDepthTexture_){SDL_ReleaseGPUTexture(device_,ssaoDepthTexture_);ssaoDepthTexture_=nullptr;}
        if(ssaoDepthAttachmentTexture_){SDL_ReleaseGPUTexture(device_,ssaoDepthAttachmentTexture_);ssaoDepthAttachmentTexture_=nullptr;}
        if(shadowColorTexture_){SDL_ReleaseGPUTexture(device_,shadowColorTexture_);shadowColorTexture_=nullptr;}
        if(shadowDepthTexture_){SDL_ReleaseGPUTexture(device_,shadowDepthTexture_);shadowDepthTexture_=nullptr;}
        if(shadowPipeline_){SDL_ReleaseGPUGraphicsPipeline(device_,shadowPipeline_);shadowPipeline_=nullptr;}
        if (sceneColorTexture_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, sceneColorTexture_);
            sceneColorTexture_ = nullptr;
        }
        if (depthTexture_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, depthTexture_);
            depthTexture_ = nullptr;
        }
        if (multisampleColorTexture_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, multisampleColorTexture_);
            multisampleColorTexture_ = nullptr;
        }
        if (bloomSampler_ != nullptr) {
            SDL_ReleaseGPUSampler(device_, bloomSampler_);
            bloomSampler_ = nullptr;
        }
        if (colorSampler_ != nullptr) {
            SDL_ReleaseGPUSampler(device_, colorSampler_);
            colorSampler_ = nullptr;
        }
        if (colorTexture_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, colorTexture_);
            colorTexture_ = nullptr;
        }
        for (MaterialTextureResource& resource : materialTextures_) {
            if (resource.sampler != nullptr) {
                SDL_ReleaseGPUSampler(device_, resource.sampler);
                resource.sampler = nullptr;
            }
            if (resource.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, resource.texture);
                resource.texture = nullptr;
            }
        }
        materialTextures_.clear();
        depthWidth_ = 0;
        depthHeight_ = 0;
        if (bloomPipeline_ != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(device_, bloomPipeline_);
            bloomPipeline_ = nullptr;
        }
        if (overlayPipeline_ != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(device_, overlayPipeline_);
            overlayPipeline_ = nullptr;
        }
        if (transparentWireframePipeline_ != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(device_, transparentWireframePipeline_);
            transparentWireframePipeline_ = nullptr;
        }
        if (transparentPipeline_ != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(device_, transparentPipeline_);
            transparentPipeline_ = nullptr;
        }
        if (wireframePipeline_ != nullptr) {            SDL_ReleaseGPUGraphicsPipeline(device_, wireframePipeline_);
            wireframePipeline_ = nullptr;
        }
        if (pipeline_ != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_);
            pipeline_ = nullptr;        }
        if (vertexBuffer_ != nullptr) {
            SDL_ReleaseGPUBuffer(device_, vertexBuffer_);
            vertexBuffer_ = nullptr;
        }
        if (indexBuffer_ != nullptr) {
            SDL_ReleaseGPUBuffer(device_, indexBuffer_);
            indexBuffer_ = nullptr;
        }
        if (window_ != nullptr) {
            SDL_ReleaseWindowFromGPUDevice(device_, window_);
            window_ = nullptr;
        }
        SDL_DestroyGPUDevice(device_);
        device_ = nullptr;
    }
    depthFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    sceneColorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    sampleCount_ = SDL_GPU_SAMPLECOUNT_1;
    shadowMappingEnabled_ = false;
    shadowDepthPacked_ = false;
    shadowColorFormat_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    ssrDiagnosticsWidth_ = 0;
    ssrDiagnosticsHeight_ = 0;
    ssrDiagnosticsError_.clear();
    meshRanges_.clear();
}

} // namespace originalengine
