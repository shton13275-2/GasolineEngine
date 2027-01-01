# SDL GPU backend integration notes

This document describes the implementation on `ios/initial-support`, not an unimplemented integration plan.

## Current implementation

- `GpuRenderer` is declared in `include/engine/GpuRenderer.hpp` and implemented in `src/engine/GpuRenderer.cpp`.
- `src/main.cpp` owns CPU/GPU backend transitions. Before GPU initialization it destroys the active `SDL_Renderer`; if GPU initialization fails, it releases the partial GPU renderer and attempts to recreate the CPU renderer.
- `GpuRenderer::initialize` creates an SDL_GPU device requesting `SDL_GPU_SHADERFORMAT_MSL`, claims the window, creates graphics pipelines and a depth attachment, uploads mesh vertex/index buffers, and creates the texture/sampler.
- Mesh upload converts loaded OBJ triangles to indexed GPU geometry and uses visible scene-object transforms.
- UV presence is carried as a dedicated vertex attribute; negative and out-of-range OBJ UV values remain valid inputs to the repeat-addressed sampler.
- A triangle is textured only if all three corners have UV coordinates. The production path uses the shared `gpu_detail::triangleHasCompleteTexCoords` rule in `include/engine/GpuGeometryRules.hpp`; otherwise all three vertices use the untextured vertex-color path. This keeps the varying constant across the primitive.
- Per-object constants include model, MVP, inverse-transpose normal matrix, and camera position. OBJ vertex normals are used when valid; missing normals use generated flat face normals.
- The mesh pass uses depth testing/writes and a depth-stencil texture. The depth texture is recreated when swapchain dimensions change. Initialization probes `D32_FLOAT`, `D32_FLOAT_S8_UINT`, `D24_UNORM`, `D24_UNORM_S8_UINT`, then `D16_UNORM`, selecting the first format accepted by `SDL_GPUTextureSupportsFormat` for depth-stencil target usage.
- The GPU fragment shader samples the P3 PPM-derived RGBA texture and applies metallic-roughness Cook-Torrance PBR (GGX normal distribution, Smith-Schlick geometry, and Schlick Fresnel) to directional and distance-attenuated point lighting from the emissive rotating cube. A 1024×1024 directional shadow map modulates directional lighting with a 3×3 PCF comparison.
- A GPU overlay pass draws touch-control guides, movement knob, FPS text, and CPU backend switch control. It does not use the CPU `SDL_Renderer` while the window is claimed by SDL_GPU.
- The backend-switch touch hit region is computed from the same shared pixel rectangle constants used by CPU and GPU overlay drawing (`touch_overlay::containsBackendButton`).
- The texture path requests a full mip chain when the device reports support for the required RGBA8 sampler + color-target usage. Otherwise it retains a single-level texture.
- The scene color target prefers sampleable `R16G16B16A16_FLOAT` when the device reports color-target and sampler support; otherwise it uses the swapchain format. The final composite applies ACES-fitted tone mapping. 4x MSAA is enabled only when the selected scene color and depth formats support it; the multisample target resolves into a single-sample intermediate, otherwise the scene uses a single-sample target.
- A single-sample camera-depth prepass writes normalized depth into the same selected depth-color format. The fullscreen composite evaluates an eight-neighbor depth-neighborhood SSAO approximation and an experimental floor-only SSR ray march (up to 255 pixel-grid DDA iterations and perspective-correct depth intervals), then applies the existing 9-tap screen-space bloom and tone map. The touch/FPS overlay is drawn last with a single-sample pipeline. SSR remains limited by screen edges and disocclusions. A later user-reported iPhone test (2026-11-08) showed slight improvement after a revised attempt, but the visible reflection range became smaller and reflections disappeared more easily. The exact tested IPA commit SHA was not recorded, so this observation does not validate the current branch HEAD or prove that the latest depth-format fallback was tested.
- The depth prepass and directional shadow map prefer `R32_FLOAT`. When the renderer falls back to `R8G8B8A8_UNORM`, normalized depth is packed into RGB at 24-bit precision and decoded by the SSAO, SSR, and shadow-sampling paths. The once-per-second `ssr.log` frame record now reports the selected depth-color format/encoding, depth-stencil format, scene-color format, and MSAA sample count; this identifies the selected format but does not validate its visual result.
- Before texture allocation/upload, `RgbaImage::hasValidRgba8Data()` checks nonzero dimensions, exact tightly packed RGBA8 byte count, and the SDL_GPU transfer-buffer size limit.

## Backend switching and failure behavior

1. CPU-to-GPU switching stops CPU rendering, destroys the active `SDL_Renderer`, then initializes `GpuRenderer` and claims the window.
2. If GPU initialization fails, partial GPU resources are released and `SDL_CreateRenderer` is attempted to restore CPU rendering.
3. GPU-to-CPU switching destroys `GpuRenderer`, which releases the window and GPU resources, then creates a new `SDL_Renderer`.
4. If a GPU frame fails, `src/main.cpp` records the error, destroys `GpuRenderer` (releasing its window claim), switches out of GPU mode, and attempts to recreate `SDL_Renderer`. If CPU renderer recreation succeeds, the same main-loop iteration continues through the CPU render path. The application exits only if CPU renderer recreation also fails.

Keyboard input **G** requests a backend switch. The touch interface also has a top-right switch hit region.

## Shader and platform constraints

- Runtime mesh and overlay shader sources are embedded as MSL strings in `src/engine/GpuRenderer.cpp`.
- `shaders/Metal/Basic3D.*.metal` are bundled source assets; the current `GpuRenderer` creates runtime shaders from embedded strings rather than loading those files.
- GPU device creation explicitly requests MSL. A successful Windows compile does not establish Windows GPU runtime compatibility.
- The iOS workflow builds an arm64 iOS Device app bundle and packages it as an unsigned IPA. CI build/package success does not prove Metal shader compilation or rendering on a physical iPhone.

## Tests and remaining verification

- `scene_render_items` verifies shared CPU/GPU render-item mesh/object/texture/index bindings, backend participation flags, and material values/defaults.
- `gpu_geometry_rules` tests all eight boolean combinations for UV presence across the three triangle corners. It verifies the shared policy predicate used by `buildGpuGeometry`; it does not execute SDL_GPU geometry upload or a shader.
- `touch_overlay_hit_test` verifies that normalized touch coordinates are tested against the same backend-switch rectangle drawn by both renderers, including landscape/portrait dimensions and exclusive right/bottom edges.
- `ppm_image_loader` tests decoded RGBA8 data validation, including incorrect byte counts and dimensions exceeding the supported upload size.
- GPU frame-failure CPU fallback uses `runGpuFrameWithCpuFallback` from `include/engine/GpuFrameRecovery.hpp`. `gpu_frame_recovery` tests GPU success, successful CPU fallback, fatal CPU fallback, and callback ordering. It does not inject an SDL_GPU failure or verify real SDL window-claim/resource transitions.
- `backend_switch_input` tests clearing active touch state and suppressing held keyboard movement until release during backend transitions.
- `primitive_meshes` tests the procedural cube's vertex/triangle structure, UVs, normals, and index bounds.
- `gpu_render_diagnostics` tests the human-readable labels for selected depth-color encoding, all depth-attachment fallback formats, scene-color format (including the SDR-linear sRGB formats and `R10G10B10A2_UNORM` HDR10 format), and MSAA sample count. It also tests depth-format selection priority and the no-supported-format result.
- The OBJ loader reads MTL metadata, assigns a material index per triangle, and resolves `map_Kd` relative to its MTL file. Both renderers apply per-triangle `Kd`; CPU shading additionally uses `Ka` for ambient color and `Ks`/`Ns` for a Phong-style specular approximation. The GPU shader uses `Ka` as ambient color, `Ks` as specular F0, and maps `Ns` to GGX roughness with `sqrt(2 / (Ns + 2))`. CPU and GPU select P3 PPM/BMP/PNG/JPEG textures per triangle when a map is assigned; no-map triangles retain the shared base texture. GPU draw ranges split at contiguous material boundaries and bind independently owned texture/sampler resources. Scalar MTL opacity and PNG texel alpha are supported; separate alpha maps remain unsupported.
- GPU map_Kd texture loading uses the shared texture decoder; Windows and Apple support PNG/JPEG in addition to P3 PPM and BMP (see below). The demo fallback remains P3 PPM.
- GPU wireframe rendering is implemented with a separate `SDL_GPU_FILLMODE_LINE` pipeline and retains depth testing. A shared CPU/GPU renderer interface is not implemented.
- The iOS workflow now extracts and compiles all eight embedded MSL sources with Xcode's Metal command-line compiler and links a temporary Metal library. This catches source compilation errors but does not verify SDL_GPU runtime pipeline creation or device behavior.
- Physical iPhone verification of runtime Metal pipeline creation, texture sampling, PBR/shadow/SSAO/SSR output, touch interaction, and repeated backend switching remains outstanding.
- Long-running GPU resource lifecycle and leak testing remains outstanding.

## Verification guidance

- The Windows workflow configures and builds the project, runs the application smoke test, and executes CTest. It does not establish that the MSL GPU backend runs on Windows.
- The iOS workflow configures an iOS Device arm64 target, builds the unsigned app, packages an IPA, and checks archive contents. It does not run the app on a physical device.
- Keep CI build success, IPA packaging success, physical-device startup, and successful Metal rendering as separate verification results.
- The standalone `--gpu-smoke-test` path checks SDL_GPU device/window/swapchain submission only; it is not a mesh-rendering test and is not part of the current build workflow.


## GPU frame recovery control-flow test

- `include/engine/GpuFrameRecovery.hpp` contains the shared `runGpuFrameWithCpuFallback` control flow used by the production main loop and its unit test.
- On GPU success, the helper returns `GpuRendered` without invoking release or CPU creation callbacks.
- On GPU failure, it invokes GPU release first, then CPU renderer creation, returning `CpuFallbackReady` or `Fatal`.
- `gpu_frame_recovery` tests all three result paths and the callback ordering.
- This is a deterministic control-flow test. It does not inject an SDL_GPU failure, validate SDL window-claim release/reclaim, or establish physical-device Metal recovery.


## Input state during backend transitions

- `src/main.cpp` resets active movement/look touch state and pending look deltas whenever a CPU/GPU switch is requested, so the new renderer does not inherit an active joystick gesture.
- Keyboard movement keys held during the transition are ignored until all movement keys (W/A/S/D/Q/E/Shift) are released. New keyboard movement is accepted after that release boundary.
- `backend_switch_input` tests the shared reset and keyboard-gating logic. It does not replace physical iPhone touch testing.


## GPU rotating cube

- The application creates a procedural cube mesh with 24 face-local vertices and 12 triangles. Each face has its own outward normal and full UV square, allowing the existing GPU P3 checker texture and lighting shader to shade all six sides.
- GPU mode initializes its mesh buffers from this cube and submits a dedicated scene object whose X/Y/Z rotation is updated from the shared elapsed-time clock each frame.
- The existing Space animation pause control freezes that clock. CPU mesh instances and the CPU software-rendered demo remain unchanged.
- `primitive_meshes` checks the generated mesh structure; it does not execute the GPU pipeline or validate the visual result on Metal.


### Physical-device SSR verification — 2026-11-04

- The user confirmed that the supplied iPhone screenshot was captured with an IPA containing commit `2e2c73a` (the floor-only SSR receiver mask correction).
- The screenshot still shows a repeated/combed cyan reflection image below the cube, with strong horizontal/vertical banding and dark rectangular patches on the floor. The reflection remains visibly incorrect; do not describe SSR as fixed.
- This physical result demonstrates that restricting the reflective receiver to the known floor plane did not resolve the artifact. The earlier hypothesis that cube faces were being selected as reflection receivers is insufficient as the sole explanation.
- Keep the issue open. Next investigation should validate the camera-depth prepass encoding/format and sampling, screen-UV to clip/NDC conventions, inverse view-projection reconstruction, and the ray-depth intersection comparison against the exact projection/depth convention. Add temporary debug views for raw depth, reconstructed world position, ray UV, and hit mask before further tuning.
- The later source change that increases the SSR march density (32 to 64 steps, spacing 0.075 to 0.035) is a separate source-level change; this screenshot does not verify that later change unless the tested IPA is confirmed to contain it.
- CI/IPA packaging does not compile embedded MSL at runtime or validate the rendered image. Record physical-device validation separately from CI success.


### SSR depth precision fallback — 2026-11-04

- `createShadowMap()` prefers `R32_FLOAT`; when that format is unavailable, it uses `R8G8B8A8_UNORM` for both the camera-depth prepass and directional shadow map.
- The RGBA8 fallback now packs normalized depth into RGB at 24-bit precision rather than writing depth only to the 8-bit red channel. The packed-format flag is passed through the relevant GPU uniforms/varyings.
- The composite shader decodes packed depth for the SSR receiver depth, each ray-march sample, binary-refinement samples, and SSAO neighbors. The mesh fragment shader decodes the packed directional shadow-map samples. R32_FLOAT remains unmodified.
- The change addresses a confirmed precision weakness in the RGBA8 fallback, but the selected format on the target iPhone is not yet known. Embedded MSL runtime compilation and the visual reflection result still require physical-device verification.


## Embedded Metal source compilation in CI

The iOS job extracts the eight raw MSL strings embedded in `src/engine/GpuRenderer.cpp` with `scripts/extract_msl_shaders.py`, compiles each source to Metal IR with `xcrun -sdk iphoneos metal -c`, and links the outputs into a temporary `.metallib`. The application continues to pass embedded MSL strings to SDL_GPU at runtime; the temporary library is only a CI validation artifact and is not bundled into the IPA. Apple's command-line workflow for compiling MSL to IR and linking a Metal library is documented in [Building a shader library by precompiling source files](https://developer.apple.com/documentation/metal/building-a-shader-library-by-precompiling-source-files). This CI step validates shader source compilation, not runtime pipeline creation, device-specific format support, or the rendered result.


## SSR runtime isolation toggle

- `GpuRenderer::renderFrame` accepts an `ssrEnabled` flag (defaulting to enabled for existing callers). The value is passed through `CompositeConstants.depthFlags.y`.
- When the flag is disabled, the fullscreen MSL composite skips the SSR receiver reconstruction and ray-march. SSAO still uses the same camera-depth prepass, and bloom/tone mapping still run.
- In GPU mode, the overlay presents an `SSR` button immediately left of the CPU backend switch. A tap toggles the flag; the button uses the normal blue color when enabled and a muted color when disabled. The main loop also maps keyboard **T** to the same toggle.
- `touch_overlay_hit_test` covers the SSR button center, exclusive right edge, separation from the backend button, and portrait layout.
- Use the toggle to compare the exact same camera/scene with SSR on and off. If the repeated floor pattern disappears only when SSR is off, that isolates the artifact to the SSR contribution; it does not by itself identify the faulty SSR sub-operation. This comparison still requires a new IPA and physical iPhone test.


## Overlay Metal shader compile correction

The iOS shader compile job found that the embedded `overlayVertexSource` concatenated `#include <metal_stdlib>` and `using namespace metal;` on one line. The source now separates them with a newline, restoring the Metal namespace directive required for unqualified math functions such as `cos`, `sin`, and `max`. Confirm the fix with a new iOS Actions run; do not treat the source edit alone as a successful Metal compile.

## SSR diagnostic log

The application creates `ssr.log` beside `startup.log` in the directory returned by `SDL_GetPrefPath("com.gasolineengine", "GasolineEngine")`. This uses the same platform-specific writable preference directory on iOS and desktop; it does not write into the read-only iOS app bundle. The file is recreated at launch. SSR toggle changes are recorded immediately, and while the GPU renderer is active a compact frame-state record is appended at most once per second with SSR enabled state, pixel dimensions, smoothed FPS, camera position, and GPU driver. GPU frame errors are recorded as well.

The first implementation recorded only CPU-visible state; that description is superseded by the SSR per-pixel GPU diagnostics section below. The current composite writes a second RGBA8 color target with depth validity in R, the floor receiver mask in G, ray-march depth lookup count normalized to 255 in B, and accepted hits in A. About once per second, the renderer downloads this target into a GPU download transfer buffer and maps it only after the associated fence signals. The CPU then appends aggregate depth-valid, reflective-receiver, ray-march-pixel, ray-march-step, average-step, and hit-pixel counts to `ssr.log`. These are image-derived classifications rather than fragment-stage atomic counters; the 8-bit step channel is quantized, and the counts do not validate the sampled hit color or visual reflection quality.

If a swapchain resize requires replacing the diagnostic targets while a readback fence is pending, a failed `SDL_WaitForGPUFences` is now captured in the diagnostic/frame error state and aborts that GPU frame. The existing application recovery path then releases the GPU renderer and attempts CPU renderer recreation. This avoids silently discarding a failed fence wait and continuing target replacement. The SDL_GPU fence failure path has not been runtime-injected by the current tests.


## SSR per-pixel GPU diagnostics — 2026-11-04

- The fullscreen composite now writes two color attachments: the regular swapchain image and a same-resolution R8G8B8A8_UNORM diagnostics target.
- The diagnostics fragment output encodes valid camera-depth samples in R, floor receiver mask in G, ray-march depth lookup count divided by 255 in B, and accepted ray hits in A.
- At most once per second, the app records a texture download into an SDL GPU download transfer buffer. It submits the command buffer with a GPU fence and maps the transfer buffer only on a later frame after SDL_QueryGPUFence reports completion.
- The CPU aggregates total pixels, valid-depth pixels, reflective receiver pixels, pixels that performed ray marching, reconstructed ray-step totals/average, and accepted hit pixels. These aggregate values are appended to ssr.log.
- The overlay pipeline declares the same two render-pass attachments and masks writes to the diagnostics attachment.
- This adds an extra full-resolution RGBA8 render target and periodic GPU-to-CPU transfer. It is asynchronous and not performed every frame, but its memory/bandwidth cost and Metal runtime compatibility still need physical-device verification. The 8-bit normalized step channel is quantized; these are classification counters derived from the per-pixel image, not GPU atomic counters.
- Diagnostic texture/transfer-buffer allocation failures cause initialization/frame failure. If a runtime readback map or copy-pass creation fails while rendering continues, the main loop consumes the stored error and appends it once to `ssr.log` as `gpu_diagnostics_error=...`; it is not reported as a successful diagnostic sample.
- CI MSL compilation and IPA packaging do not establish the correctness of the readback or the SSR image on an iPhone.


## SSR diagnostic log analysis and receiver-only tracing — 2026-11-04

- The iPhone diagnostic log confirmed that SSR toggling controls the composite path: with SSR off, reflective receiver, ray-march, and hit counts were all zero; with SSR on, the depth prepass and SSR diagnostics were active while the reported frame rate remained around 60 FPS.
- Across the submitted SSR-on samples, ray_march_pixels exactly matched depth_valid_pixels. Source inspection found why: the shader reconstructed every valid depth pixel and ran the ray loop even when the pixel's floor receiver mask was zero. The final reflection weight hid non-floor contributions, but those unnecessary traces polluted hit counters and wasted GPU work.
- Updated the shader to enter the ray-march path only when surfaceMask > 0.001. The aggregate ray-march and hit counters now describe floor receiver candidates rather than all visible geometry.
- This correction removes unnecessary traces and makes the diagnostics semantically useful. It is not a confirmed fix for the repeated/combed reflection artifact. A new IPA and fresh iPhone log/image are still required; the previous log was generated before this correction.

## SSR debug views — 2026-11-04

- The GPU fullscreen composite accepts a debug-view index in CompositeConstants.depthFlags.z. Mode 0 is the normal composite; modes 1–4 show raw camera depth, the reconstructed floor receiver mask, the ray-hit/receiver mask, and the sampled hit UV respectively.
- In GPU mode, a DBG button to the left of SSR cycles through the five modes. Desktop keyboard V performs the same cycle. The normal SSR enable/disable control remains separate.
- The ray-march block is now gated by surfaceMask > 0.001, so non-floor geometry no longer performs SSR traces or contributes to the hit diagnostics.
- The debug modes are temporary diagnostic output paths, not a final renderer feature. Compare the raw-depth and receiver-mask views first; then inspect hit mask and hit UV if those are spatially coherent. The debug modes that depend on the receiver reconstruction should be tested with SSR enabled.
- The new touch hit region and MSL runtime behavior still require CI and physical iPhone verification.

## SSR world-space thickness and refined hit validation — 2026-11-07

- Replaced fixed projected-depth crossing thresholds in the SSR ray marcher with a world-space separation test. At each projected ray sample, the shader reconstructs the scene point from the camera-depth texture and compares camera-to-ray-point distance with camera-to-scene-point distance.
- The crossing condition is now a front-to-back transition across a 0.002 world-unit minimum separation. The existing four binary-refinement iterations narrow the 0.035 world-unit march interval to approximately 0.0022 world units along the ray.
- After refinement, the high endpoint is projected and sampled again. The candidate is accepted only when its reconstructed scene separation is within the 0.002–0.08 world-unit interval. This maximum thickness rejects hits too far behind the visible depth surface.
- The hit UV and hit distance now come from the same refined endpoint. Distance fade therefore uses the refined ray distance instead of the coarse march endpoint.
- The background sentinel is explicitly -1.0 in the world-space delta domain; it no longer mixes projected NDC depth with world-distance deltas.
- This corrects inconsistent units in the intersection test and a mismatch between refined UV and distance fade. The thresholds are initial values for the current demo scene and have not been visually tuned on the target device. Do not claim the comb-like SSR artifact is fixed until a new IPA is tested on an iPhone.
- The Windows C++ tests do not execute this MSL fragment logic. The iOS Metal source compilation job can verify shader compilation, but runtime pipeline creation and reflection quality still require physical-device verification.


## GPU format information in SSR logs

The once-per-second `frame` record in `ssr.log` includes `depth_color_format`, `depth_stencil_format`, `scene_color_format`, and `msaa`. The depth-color label distinguishes native `R32_FLOAT` from `R8G8B8A8_UNORM_PACKED24`; the latter means normalized depth is encoded into the RGB channels of the RGBA8 fallback. These fields report the formats selected by the renderer, not whether the resulting SSR image is visually correct.


## Depth attachment format selection

The renderer probes these SDL 3.2.10 depth-stencil target formats in order and selects the first one reported by `SDL_GPUTextureSupportsFormat`:

1. `D32_FLOAT`
2. `D32_FLOAT_S8_UINT`
3. `D24_UNORM`
4. `D24_UNORM_S8_UINT`
5. `D16_UNORM` (last-resort, lower precision)

This covers the depth-only and depth/stencil alternatives documented by SDL. The selected value is exposed in the existing `depth_stencil_format` SSR log field. The unit test exercises the pure selection policy; it does not query a physical GPU or prove that a particular device selects a specific format.


## Latest reported physical-device SSR result — 2026-11-08

The user reported a slight visual improvement after a revised SSR attempt, but also reported that the visible reflection range narrowed and reflections disappeared more easily. The reflection was not reported as completely absent. The exact IPA commit SHA was not recorded, so this is historical device feedback rather than validation of the current branch HEAD. Keep the issue open. For the next comparison, record the IPA commit SHA, hold the camera/scene constant, capture `ssr.log`, and compare DBG modes 1–4 with SSR enabled and disabled. Do not infer a shader root cause from this report alone.


## OBJ/MTL metadata ingestion

- `Mesh` stores parsed `MeshMaterial` metadata and each `MeshTriangle` stores a material index (or `MeshTriangle::noMaterial`).
- `ObjMeshLoader` reads `mtllib` and `usemtl`. File-backed MTL library paths resolve relative to the OBJ file. The existing stream overload resolves libraries from the current working directory; callers requiring deterministic resolution can use the overload with an explicit material directory.
- Supported MTL directives are `newmtl`, `Ka`, `Kd`, `Ks`, `Ns`, `d`, `Tr`, and plain-path `map_Kd`. Quoted paths containing spaces are accepted; `map_Kd` options are explicitly rejected in this stage. Other MTL directives are ignored. An undefined `usemtl` name is retained as a default-valued placeholder material.
- A missing or malformed referenced MTL file fails the OBJ load transactionally; the existing output Mesh is not replaced.
- Rendering applies each triangle's MTL `Kd` diffuse color as a base-color multiplier in both CPU and GPU paths. Components are clamped to [0, 1], and unassigned/invalid material indices use white. `Ka`, `Ks`, `Ns`, opacity, and per-material `map_Kd` texture binding remain metadata only. GPU drawing continues to use its existing shared P3 PPM texture.
- Regression coverage includes material-property parsing, `Tr` opacity conversion, quoted relative texture paths, face-to-material mapping, unresolved names, the no-material sentinel, and malformed MTL failure atomicity.


## OBJ/MTL diffuse-color rendering

- `diffuseColorForTriangle` is the shared policy used by both renderers. It returns the triangle's `Kd` value, clamps finite components to [0, 1], and uses white when there is no valid material assignment.
- CPU rendering multiplies its existing per-instance base color by this value before the current lighting and optional shared texture sampling.
- GPU geometry conversion writes the same value to each duplicated vertex of the source triangle. The existing fragment shader multiplies the P3 PPM sample or untextured vertex color by the vertex color, so no additional GPU draw calls, bindings, or texture lifetime paths are introduced.
- `obj_mesh_loader` regression tests cover parsed `Kd`, unresolved/unassigned material fallback, and clamping.
- `Ka`, `Ks`, `Ns`, opacity, and per-material `map_Kd` texture resources remain future work. The current GPU path still binds one shared P3 PPM texture.


## OBJ/MTL ambient and specular properties

- The common mesh helper returns finite, bounded per-triangle `Ka`, `Ks`, and `Ns` values. Triangles with no valid material assignment keep the renderer's existing default path.
- CPU uses a Phong-style specular highlight driven by `Ks` and `Ns`, plus `Ka` as an ambient-color term. This is constrained by the existing SDL_RenderGeometry vertex-color modulation path; material-specific texture sampling is not part of this stage.
- GPU vertex upload adds constant-per-triangle ambient/specular/shininess attributes. MSL feeds `Ks` into the Cook–Torrance Fresnel F0 and converts `Ns` into GGX perceptual roughness using `sqrt(2 / (Ns + 2))`. That conversion is an approximation between Phong exponent and GGX roughness.
- This stage does not apply MTL opacity or bind each `map_Kd`; GPU still samples its shared P3 PPM texture. Runtime Metal pipeline creation and rendered appearance still require physical-device verification.


## OBJ/MTL per-material diffuse textures — 2026-12-11

- The CPU renderer selects `MeshMaterial::diffuseTexturePath` per triangle through the shared `diffuseTexturePathForTriangle` helper. P3 PPM and BMP reuse the current CPU decoding paths/cache; failed mapped textures log and fall back to the instance base texture.
- GPU geometry preserves triangle order and records contiguous index spans for each material assignment. The depth prepass and shadow pass use the full mesh range; the lit scene pass iterates those spans and binds the selected material texture/sampler.
- GPU map images support ASCII P3 PPM and BMP. BMP is converted using SDL3 `SDL_LoadBMP`/`SDL_ConvertSurface` to tightly packed RGBA8. Repeated normalized paths reuse one uploaded GPU resource. Each texture has its own sampler so the mip-level limit corresponds to that image.
- The shared base P3 PPM texture remains texture index 0. MTL textures use indices beginning at 1. A GPU initialization error identifies an image that cannot be loaded; a missing or unsupported material texture is not silently replaced with a different material.
- Each material sampler and texture is released before destroying the SDL_GPU device. PNG/JPEG, MTL opacity, Metal runtime pipeline behavior, and physical iPhone appearance remain unverified or unsupported as appropriate.
- The `obj_mesh_loader` CTest now also checks per-triangle texture-path selection and the no-map/unassigned fallback. It does not instantiate SDL_GPU or validate Metal sampling visually.


## iOS asset packaging for OBJ/MTL references — 2026-12-11

- The iOS app target recursively packages all regular files under `assets/`, retaining each file's relative directory path.
- OBJ `mtllib` and MTL `map_Kd` references can therefore point to files within the packaged asset tree without adding each material file to a fixed CMake source list.
- The IPA workflow verifies every source asset exists in the app bundle before archiving it.
- This is a packaging check only; it does not execute the PPM/BMP decoders or validate Metal texture sampling on-device.


## SSR pixel-grid traversal redesign — 2027-01-01

- Replaces the 96-step geometric world-space march with screen-space grid DDA. Each nonempty visited depth texel is sampled once; the traversal advances both axes on corner ties, stops at the viewport, and has a 255-iteration cap. Positive clip W is view depth in the current projection; inverse W and distance/W are interpolated in screen space. Near/far clipping is applied before perspective division. The ray starts 0.02 world units along the actual reflected direction, skips the source texel, and ends at 12 world units; distance fade reaches zero at the same endpoint.
- The camera-depth prepass marks the existing demo floor mesh (GPU mesh index 2) on the visible texel: negative depth for R32_FLOAT, alpha zero for packed RGBA8. The directional shadow pass does not set the marker. SSR and SSAO decode the original unsigned depth; SSR excludes marked receiver texels from hits. The single demo-floor normal is transformed by its model normal matrix. This removes the fixed world-Y receiver band but is not a general multiple-reflective-material system.
- The hit test compares the camera-depth sample against the perspective-correct ray interval inside that texel, in linear view-Z units. It does not treat a discontinuity between two texels as a crossing, or require all four surrounding texels to have continuous depth. A 0.02 view-unit behind-surface tolerance fades from 0.002; scene color is sampled at the accepted texel center. These are initial parameters, not device-tuned values.
- DBG modes 0–4 retain normal/depth/receiver/hit/UV output; modes 5 and 6 show depth lookup count (0–255) and final reflection weight normalized by 0.22. The diagnostic blue byte now contains the exact count and the log labels samples trace=dda255. The 255-iteration cap can truncate long projected rays, and real GPU cost, thin geometry, edge coverage and visual artifacts still require physical iPhone validation. SSR cannot reflect off-screen or hidden geometry. No temporal accumulation or arbitrary-material normal buffer is added.
- The CPU-only ssr_dda_reference CTest checks grid traversal, ties, viewport and budget, perspective interpolation, projection inversion, local interval acceptance and diagnostic quantization; it is a numerical reference, not execution of MSL. Existing CI separately compiles embedded MSL and builds the Windows and iOS targets. Do not report physical-device visual success from compilation.


## MTL scalar transparency — 2027-01-01

- `opacityForTriangle` bounds finite values to [0,1], uses opaque for missing/invalid materials, and consumes the loader's existing d/Tr conversion. Zero is excluded from color, camera depth, and light depth drawing. Opaque ranges retain contiguous material batching.
- CPU collects translucent triangles globally after near-plane clipping, sorts by original camera-space centroid Z (stable far-to-near), tests against opaque mesh/cube/grid depth, and blends straight RGBA without depth writes. Half-open edges prevent the common double-alpha seam on triangulated quads.
- GPU keeps individual translucent index ranges and local centroids; model-view transformation gives the per-instance depth key. The opaque HDR scene, camera-depth receiver mask, shadow map, SSR and SSAO stay unchanged for opaque surfaces. The camera-depth attachment is stored for a later single-sample depth-tested/no-write transparency pass on the composited swapchain; MSL supplies scalar alpha and applies the existing tone-map curve. UI draws after transparency; transparency is omitted in SSR diagnostic views. New pipelines are released on shutdown.
- This is conventional sorted transparency, not OIT. Intersecting and cyclic surfaces are approximate. Transparent surfaces are double-sided and receive existing lighting but do not cast shadows or contribute to SSR, SSAO or bloom. The post-composite GPU pass is single-sample; edges may differ from MSAA opaque geometry. CPU wireframe shows nonzero opacity as diagnostic lines. No texture alpha maps/refraction.
- Regression coverage: `obj_mesh_loader` tests parsed Tr, bounds, missing assignments, source-over and shared edges; `renderer_software_size` additionally uses an SDL software surface for zero/half/full opacity, opaque occlusion and scene-order independence. Existing SSR DDA tests and embedded MSL CI compilation remain in place. Runtime Metal and iPhone visual checks are still required.


## Shared PNG/JPEG texture decoding — 2027-01-01

- `TextureImageLoader` is the shared entry point for CPU cache, GPU material images and demo base image. The existing P3 PPM loader is bounded before allocation and now serves both backends; SDL BMP uses bounded file/header dimensions and checked surface conversion. Windows uses explicitly selected built-in WIC PNG/JPEG decoder CLSIDs, per-thread COM balancing, checked frame metadata, format conversion to straight RGBA and checked CopyPixels. Apple uses ImageIO container type and metadata, complete-image status, CoreGraphics sRGB RGBA bitmap, then unpremultiplies; low-alpha RGB may be rounded.
- Licensing/security: no new downloaded decoder or bundled native library. Windows SDK/OS WIC and Apple SDK/OS ImageIO/CoreGraphics/CoreFoundation are linked under their platform terms; existing SDL3 zlib license unchanged. We did not adopt SDL_image 3.2.6 WIC wrapper because its implementation uses premultiplied RGBA and does not check CopyPixels success. SDL_image 3.4.10 requires SDL3 3.4.0, above this project's pinned 3.2.10. Native OS updates supply codec security fixes; this is not an isolated decoder sandbox. Keep OS updated and use trusted assets.
- References: [Microsoft WIC decoder APIs](https://learn.microsoft.com/en-us/windows/win32/api/wincodec/nf-wincodec-iwicimagingfactory-createdecoder), [Apple ImageIO metadata API](https://developer.apple.com/documentation/imageio/cgimagesourcecopypropertiesatindex(_:_:_:)), [SDL_image 3.2.6 WIC source](https://github.com/libsdl-org/SDL_image/blob/d78dd65454f442bfdbc373201165f1ef579484ab/src/IMG_WIC.c), [SDL_image 3.4.10 CMake](https://github.com/libsdl-org/SDL_image/blob/release-3.4.10/CMakeLists.txt).
- Limits: 64 MiB file, 16384 per axis, 16 Mi pixels; extension/header match and decoder metadata-size equality before RGBA allocation. Invalid or oversized images produce an error without replacing output. Only PNG and 8-bit sequential/progressive JPEG are selected; no EXIF orientation transformation, separate alpha maps or animated playback. PNG/JPEG unavailable on non-Windows/non-Apple targets; existing PPM/BMP remain available.
- PNG alpha is combined with scalar MTL opacity. Complete-UV triangles with any partial/zero PNG alpha are sorted individually and excluded from opaque depth/color, light depth and SSR; fully opaque PNGs remain batched. Incomplete UV triangles ignore texture alpha. CPU uses straight source-over without depth writes. GPU texture upload premultiplies RGB only for alpha-bearing images; the existing GPU mip generation/filtering preserves premultiplied RGBA, with shader unpremultiply before lighting and straight-alpha blend. No change to mip capability fallback or SSR DDA. Texel-alpha zero discards fragment; GPU uses the existing post-composite single-sample pass and alpha-bearing triangles never become opaque SSR receivers/hits.
- Regression tests: `texture_image_loader` verifies real PNG RGBA data, uppercase extensions, JPEG RGB/opaque alpha, BMP, signature mismatch, bounded headers and atomic failures, plus premultiply/unpremultiply. `renderer_software_size` exercises actual CPU rasterizer with PNG opacity 0/128/255 and d=0.5 multiplication. CI compiles Metal and links native dependencies on each platform; iPhone pixel orientation, colors, alpha, mip edges and Metal runtime remain device-verification items.
