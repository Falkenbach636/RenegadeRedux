# Render Hardware Interface (RHI): design for Phase 1

> **Vulkan only since 2026-12-16.** The Direct3D 9 backend (`rhi/d3d9/`), its fallback at start, the
> `W3D_BUILD_OPTION_VULKAN` option and the d3d9, d3dx9 and DxErr libraries are gone. Without a Vulkan 1.3 device
> the game shows an error and exits. D3D9's enums and plain structs remain as vocabulary (headers only).
> Mentions of the D3D9 backend and its baselines below are history. The last commit with it is `25d2ad3a`.
> The only surface code is Win32 (`vkCreateWin32SurfaceKHR`), so Linux and macOS have no renderer until a
> surface for them is added.

Goal: the engine (`ww3d2`, `wwphys`, `Combat`, `Commando`, `BinkMovie`) no longer touches a Direct3D
**device or GPU object**. Everything goes through an abstract `RhiDevice` with one backend per API:
`D3D9` first (behaviour-identical, proven by the capture harness), then `Vulkan`.

## Key decision: D3D9 enums stay the state vocabulary

OpenW3D already builds against freely available D3D9 *headers* (min-dx9-sdk on Windows, DXVK's
headers on Linux). The fixed-function state the engine sets (`D3DRS_*`, `D3DTSS_*`, `D3DTOP_*`,
`D3DTA_*`, `D3DBLEND_*`, `D3DCMP_*`, `D3DFVF_*`, `D3DLIGHT9`, `D3DMATERIAL9`, transform types) is
exactly what a Vulkan fixed-function emulator has to interpret. Renaming ~700 enum uses would add
churn and risk for no functional gain, so:

- **Kept:** D3D9 enums and plain structs as data (they're just numbers and PODs).
- **Removed from engine code:** `IDirect3D9`, `IDirect3DDevice9`, `IDirect3D{Texture,Surface,
  BaseTexture,VertexBuffer,IndexBuffer,SwapChain}9`, `DX8CALL`, `_Get_D3D_Device8()`, `_Get_D3D8()`,
  and D3DX functions. Those live only in `ww3d2/rhi/d3d9/`.

A cosmetic rename of the enums can be done later with a script if wanted.

## Where the seam is

`DX8Wrapper` already caches the complete fixed-function state per draw (256 render states,
texture-stage and sampler states for 2 stages, world/view/projection/texture transforms, 4 lights,
material, textures, VB/IB). That makes it the natural front end:

```
engine code ──► DX8Wrapper (state cache, redundancy filter, stats; API unchanged)
                    │
                    ▼
               RhiDevice (abstract)  ──►  D3D9Device  (1:1 passthrough)
                                     └──►  VulkanDevice (FFP emulation: state → pipeline key +
                                                         uniforms, uber-shader, Phase 2)
```

## Interface sketch

Resources are ref-counted (`Add_Ref`/`Release`) like the COM objects they replace, with similarly
named methods, so call sites migrate mechanically.

```cpp
struct RhiLockedRect { void *Bits; int Pitch; };

class RhiResource   { public: virtual void Add_Ref() = 0; virtual void Release() = 0; ... };
class RhiSurface    : RhiResource { Get_Desc(), Lock(rect, flags, out), Unlock() };
class RhiTexture    : RhiResource { Get_Level_Count(), Get_Level_Desc(l), Get_Surface_Level(l),
                                    Lock(l, rect, flags, out), Unlock(l), Set_LOD(), ... };
class RhiVertexBuffer : RhiResource { Lock(offset, size, flags) -> void*, Unlock(), Get_Desc() };
class RhiIndexBuffer  : RhiResource { same };
class RhiSwapChain    : RhiResource { Present(), Get_Back_Buffer() };   // tools / extra windows

class RhiDevice {
  // lifetime / presentation
  Init(window, width, height, windowed, ...), Reset(...), Shutdown(),
  Begin_Scene(), End_Scene(), Present(), Clear(...), Set_Viewport(...), Set_Gamma_Ramp(...),
  Capture_Back_Buffer(rgb_out, w, h)          // used by the comparison harness
  // resources
  Create_Texture(w, h, levels, usage, format, pool), Create_Surface(...), Create_Render_Target(...),
  Create_Depth_Stencil(...), Create_Vertex_Buffer(bytes, usage, fvf, pool),
  Create_Index_Buffer(bytes, usage, pool), Create_Additional_Swap_Chain(window),
  Update_Texture(src, dst), Update_Surface(...), Get_Render_Target_Data(...),
  Copy_Surface(dst, dst_rect, src, src_rect, filter)        // replaces D3DXLoadSurfaceFromSurface
  Save_Surface(surface, path)                                // replaces D3DXSaveSurfaceToFile
  Set_Render_Target(surface), Set_Depth_Stencil(surface), Get_Back_Buffer(), Get_Front_Buffer_Data()
  // fixed-function state (D3D9 vocabulary)
  Set_Render_State(D3DRENDERSTATETYPE, value), Set_Texture_Stage_State(stage, type, value),
  Set_Sampler_State(stage, type, value), Set_Transform(D3DTRANSFORMSTATETYPE, matrix),
  Set_Light(i, D3DLIGHT9), Light_Enable(i, on), Set_Material(D3DMATERIAL9), Set_Texture(stage, tex),
  Set_FVF(fvf), Set_Stream_Source(vb, stride), Set_Indices(ib),
  // draws
  Draw_Indexed_Primitive(type, base_vertex, min_index, num_vertices, start_index, prim_count),
  Draw_Primitive_UP(...)                       // if any immediate-mode paths remain
  // caps / info
  Get_Caps(D3DCAPS9&), Get_Adapter_Identifier(...), Enumerate_Adapters/Modes(...), Check_Format(...)
};
```

The D3D9 backend wraps each COM object in a tiny class. The Vulkan backend implements the same
contract; `D3DPOOL_MANAGED`/`SYSTEMMEM`/`DEFAULT` become host-visible staging + device-local images.

## Migration steps (each one must reproduce the D3D9 baselines pixel-exactly)

| Step | Change | Files |
|---|---|---|
| 1 | Add `rhi/rhi.h`, `rhi/d3d9/*`; `DX8Wrapper` owns an `RhiDevice*`; all `DX8CALL`s inside the wrapper go through it | dx8wrapper.*, new rhi files |
| 2 | Vertex/index buffers hold `RhiVertexBuffer*`/`RhiIndexBuffer*` | dx8vertexbuffer.*, dx8indexbuffer.*, sortingrenderer.cpp, dx8fvf.cpp |
| 3 | Textures/surfaces hold `RhiTexture*`/`RhiSurface*`; D3DX use replaced by `Copy_Surface`/`Save_Surface` | texture.*, surfaceclass.*, textureloader.*, missingtexture.*, ddsfile.*, ww3d.cpp, texproject.cpp, assetmgr.cpp, pscene_projectors.cpp |
| 4 | Caps/adapter enumeration via backend; remove `_Get_D3D_Device8`/`_Get_D3D8` | dx8caps.*, dx8wrapper.* |
| 5 | Video players upload frames through `RhiTexture` | BinkMovie/* |
| ✔ | `grep IDirect3D` only matches `ww3d2/rhi/d3d9/` | |

Tools (`Code/Tools`, W3DView etc.) keep working through the same `DX8Wrapper`. The two tool call
sites of `Create_Additional_Swap_Chain` move to `RhiSwapChain`.

## Status (2026-12-08)

Steps 1–4 landed together, because the types interlock (`SetTexture` takes a texture,
`GetBackBuffer` returns a surface, and so on), so a device-only step wasn't possible.

- `rhi/rhi.h`: the interface. It mirrors the used D3D9 COM subset, including the trailing
  `HANDLE *shared_handle` parameters, so call sites migrated by type rename alone.
- `rhi/d3d9/rhi_d3d9.cpp`: the D3D9 backend.
  - It loads `d3d9.dll` (DXVK's library on Linux); the library unloads when the interface is released.
  - Surfaces go through a registry, so each COM surface has one wrapper and pointer comparisons
    (render target vs. default target) behave as before.
  - Each wrapper holds one COM reference and counts engine references itself.
- Engine code (`ww3d2`, `wwphys`, `BinkMovie`, `Commando/WINMAIN.CPP`) no longer names any
  `IDirect3D*` type and no longer calls `Direct3DCreate9`.
  - The D3DX texture and surface functions are replaced by `RhiDevice` helpers.
  - The `Code/Tools` call sites were renamed too, but they aren't compiled in the `win-av` preset.
    A `W3D_TOOLS=ON` build (`build/win-tools`) compiles every non-MFC tool and the unit tests (all 6
    pass). The MFC tools (W3DView, WWConfig, LevelEdit, MixViewer, wdump, W3DShellExt) stop at
    `afxwin.h`: Visual Studio's "C++ MFC" component is not installed, so they are still unchecked.
- The last three D3DX *math* calls are gone too: `D3DXGetFVFVertexSize` (`dx8fvf.cpp`, now computed
  from the FVF bits) and the world × view multiply and vector transform in `sortingrenderer.cpp`.
  - A standalone check against `d3dx9.lib` (2 million random matrices and vectors) gives bit-identical
    results, so the sort order is unchanged. The FVF sizes match for every combination the engine can
    produce (`D3DFVF_XYZW`, which old D3DX reports as 0, now gives 16).
  - Only the D3D9 backend (`rhi_d3d9.cpp`) still calls D3DX (its texture and surface helpers).
- **Pitfall found:** `Wrap(Com->CreateX(..., &com), com, out)` reads `com` before the call runs,
  because MSVC evaluates arguments right to left. The D3D call must be its own statement first.

Result: all 5 maps × 8 views match the D3D9 baselines.
- 39 of 40 images are pixel-identical.
- The 40th differed only in the on-screen match clock (one second): `cGameData` counts it down
  with wall-clock frame time, which the capture mode didn't pin. Fixed in `TimeManager`: fixed-tick
  mode now also fixes the real frame time. The baselines were then re-recorded as
  `captures/baseline_d3d9_v2`.

Step 5 (video players) needed nothing extra: they use `TextureClass`/`RhiTexture` through the rename.

## Vulkan backend (Phase 2, 2026-12-08)

Always built (Vulkan is the only backend). It needs vcpkg `volk`,
`vulkan-memory-allocator` and `glslang`, whose `glslangValidator` compiles the shaders to SPIR-V headers at
build time. `--rhi vulkan` is still accepted (older shortcuts and the test scripts); any other value is refused.

Files in `rhi/vulkan/`:
- `vk_interface.cpp`: the adapter, display modes and caps.
  - It reports the caps, format tables and driver identity of a **reference D3D9 HAL**
    (`vk_reference_caps.inl`, generated by `tools/dump_d3d9_caps.cpp` on an RTX 5080). The engine then takes
    exactly the same code paths on both backends.
  - The adapter description is the plain device name. The game resets its video INI when that name changes.
- `vk_device.cpp`: the device, swapchain and frames.
  - Two frames in flight, each with an upload command buffer and a main command buffer.
  - The back buffer is an offscreen image, blitted to the swapchain on Present.
  - Readbacks (`GetRenderTargetData`, screenshots) use staging plus a flush.
  - Images stay in `GENERAL` layout and are ordered with full memory barriers. This is simple and correct,
    but not the fastest option.
  - `Set_Default_State` applies D3D9's documented default render, stage and sampler states. **Without it
    nothing renders**: the engine never sets `COLORWRITEENABLE`, so it stays at its default 0xF.
- `vk_resources.cpp`, `vk_format.cpp`: CPU-backed textures, surfaces and buffers in their D3D9 formats,
  uploaded lazily.
  - DXT textures go to the GPU as BC1–3; everything else is converted to B8G8R8A8.
  - Format conversion and filtering replace D3DX.
- `vk_draw.cpp` plus `shaders/ffp.{vert,frag}`: the fixed-function emulation.
  - For each draw, the vertex range in use, the indices and a constants block are copied into a per-frame
    ring buffer. This matches D3D9's semantics: what counts is the buffer contents at draw time.
  - Constants and the two texture stages are bound with push descriptors.
  - Pipelines are keyed on vertex layout, topology, blend state, write mask, fill mode and attachment formats.
    Depth, stencil, culling, depth bias and viewport are dynamic state.
  - The shaders implement:
    - transform, 4 lights (D3D9 lighting equations, material sources)
    - texture-coordinate generation and texture transforms (including projected)
    - every `D3DTOP`, including BUMPENVMAP and DOTPRODUCT3
    - specular add, fog and alpha test
  - Viewport Y is flipped and clip space is shifted by half a pixel, so rasterisation matches D3D9.
- Diagnostics:
  - `OPENW3D_VK_VALIDATION=1` turns on the Khronos validation layer.
  - `OPENW3D_VK_DEBUG_DRAW=1` disables culling and depth testing and paints every fragment magenta.
  - The log goes to `_vulkan.log` in the working directory.

**Fog finding:** the reference driver evaluates fixed-function "vertex" fog **per pixel**, on the
interpolated camera-space position, and uses range when `RANGEFOGENABLE` is set. Interpolating a per-vertex
factor fogged the middle of large water triangles too much (CC_Islands error 0.48 → 0.058 after the change).

Result: `--rhi vulkan` passes the harness against `baseline_d3d9_v2` on all 5 maps × 8 views.

| map | worst mean error (of 255) |
|---|---:|
| CC_City | 0.000 |
| CC_Under | 0.006 |
| CC_Field | 0.013 |
| CC_Volcano | 0.052 |
| CC_Islands | 0.058 |

D3D9 stays at 0.000. The remaining differences are rasteriser and filtering rounding along edges.

Later additions:
- **Fullscreen** is borderless: `DX8Wrapper::Set_Render_Device` sizes a `WS_POPUP` window (not topmost)
  to the monitor the window is on, or `OPENW3D_MONITOR=n` (n-th monitor). The display mode stays; the
  back buffer is scaled to the monitor at present. The window stays on screen when focus is lost, so
  `WW3D::Draws_When_Unfocused` keeps the game and its dialogs drawing, as in windowed mode.
- **Gamma ramp:** `gamma.comp` maps the back buffer through the ramp (64 points, interpolated) into an
  RGBA8 image that is presented instead. Identity ramps skip the pass. Unlike D3D9 it also works in a
  window. The game's defaults (gamma 0.9, contrast 1.3) brighten the image, as D3D9 fullscreen did.
  `OPENW3D_GAMMA=0` turns it off. Captures read the back buffer before the ramp, so baselines are unaffected.
- **Bump formats** upload as signed formats: V8U8 → R8G8_SNORM, Q8W8V8U8 as is, X8L8V8U8 and L6V5U5
  converted to R8G8B8A8_SNORM (luminance in 0..1). They were opaque white before.
- **Performance:** `OPENW3D_PERF_LOG=1` logs the frame interval and where `Present` waits;
  `OPENW3D_VSYNC=0/1` overrides the game's presentation interval. At 1280×720 on an RTX 5080 the game's
  own CPU and GPU work is about 0.4–1.5 ms per frame, with all RT features and DLSS on. The rest of the
  16.7 ms is spent blocked in `vkQueuePresentKHR`: the system holds windowed presentation to the
  display rate even in immediate mode. The GPU never stalls the CPU (fence wait ≈ 0). So the per-draw
  vertex copy (no static vertex-buffer caching) was left as is.

Known gaps:
- Exclusive fullscreen (display mode changes): borderless only.
- A texture that is re-locked several times in one frame shows its last contents to all of that frame's draws.

## Upscaling groundwork (Phase 3, 2026-12-08)

The pieces DLSS and FSR need, built into the RHI and the Vulkan backend. A built-in temporal upscaler
consumes them, both as the vendor-neutral fallback and to validate the inputs.

- **World / HUD separation.** `RhiDevice::SetRenderPhase(WORLD | DEFAULT)` brackets the 3D world:
  - `Combat/combat.cpp` sets WORLD around the background scene, the foreground scene and the dazzle layer.
  - The HUD and screen fades follow natively.
  - D3D9 ignores it.
- **Main camera.** `RhiDevice::SetWorldCamera(view, projection)` is called after the foreground scene
  (`DX8Wrapper::Set_World_Camera_From_Current`). These unjittered matrices feed the motion vectors.
- **Render scale** (`vk_scene.cpp`). In the world phase, back-buffer rendering goes to
  `SceneColor`/`SceneDepth` at `--render-scale <0.25..1>` (env `OPENW3D_RENDER_SCALE`).
  - Viewports and clear rects are scaled.
  - Entering the phase copies the back buffer into the scene targets.
  - Leaving it composes them back: a bilinear blit, or the temporal upscaler. Depth is copied back too.
  - Render-to-texture passes inside the world phase are not redirected.
- **Temporal upscaler** (`--upscaler none|taau|dlss|fsr`, env `OPENW3D_UPSCALER`; `vk_upscale.cpp`):
  - **Jitter:** Halton(2,3) in 8 phases, in render pixels. It is applied to world draws only, next to
    the D3D9 half-pixel shift.
  - **Texture LOD bias:** `log2(render scale)` for world draws.
  - **Camera motion vectors** (`shaders/motion.comp`): reconstructed from depth with the current
    inverse view-projection and the previous view-projection. They are in render pixels, point from the
    current to the previous position, and exclude the jitter, which is the DLSS/FSR convention.
  - **TAAU** (`shaders/taau.comp`):
    - 3×3 jittered samples, weighted by distance in output pixels.
    - History sampled with Catmull-Rom, reprojected with the motion vector of the nearest-depth
      neighbour.
    - The history is clamped to the neighbourhood's YCoCg variance box.
    - The history alpha holds the accumulated sample weight (cap 12).
  - `OPENW3D_TAAU_DEBUG=1` shows |motion| in red/green and rejected history in blue. With the capture's
    static cameras it is black: motion ≈ 0.02 px and the history is always kept.
- **Verified:**
  - The default path (`--upscaler none`, scale 1.0) still passes all 5 maps on Vulkan, and D3D9 stays
    at 0.000.
  - At render scale 0.5 the HUD stays native-sharp.
  - TAAU removes the stair-stepping of the bilinear path. It is softer than the aliased native image,
    as temporal AA is without sharpening.
- **DLSS and FSR** (`--upscaler dlss|fsr`; `vk_dlss.cpp`, `vk_fsr.cpp`). Both take the same inputs:
  jittered colour, depth and the camera motion vectors at render resolution, plus the output image
  (the RGBA16F history image). If an SDK is missing at run time, the built-in TAAU takes over.
  - **DLAA** is DLSS at a 100% render scale (Streamline's `eDLAA`, anti-aliasing only). On the
    Enhancements tab the render scale list names the quality modes for the chosen upscaler: with DLSS,
    "100% (DLAA)", "67% (Quality)" …; with FSR, "100% (Native AA)" …. `--upscaler dlaa` /
    `OPENW3D_UPSCALER=dlaa` select DLSS at 100%; an older config's `Upscaler=4` loads as DLSS at 100%.
  - **Build:** set `W3D_STREAMLINE_DIR` (NVIDIA Streamline 2.x) and/or `W3D_FIDELITYFX_DIR` (AMD
    FidelityFX SDK 2.x) in CMake. Only headers are used at build time; without them the files compile to
    stubs. The DLLs go next to `renegade.exe`:
    - DLSS: `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll`.
    - FSR: `amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`.
  - **DLSS through Streamline:**
    - `sl.interposer.dll` is loaded only after its NVIDIA signature is verified. `slInit` runs before
      instance creation, with OTA and downloaded plugins off (no network access) and frame-based tagging.
    - volk loads all of Vulkan through the interposer's `vkGetInstanceProcAddr`
      (`volkInitializeCustom`), so Streamline sees instance/device creation and every present.
    - `--render-scale` picks the mode (≥0.99 DLAA, ≥0.66 Quality, ≥0.58 Balanced, ≥0.49 Performance,
      else Ultra Performance), and DLSS's optimal render size sizes the scene targets.
    - Constants: D3D-layout matrices (row vectors, like Streamline), `clipToPrevClip` = our reprojection,
      motion vector scale `1/render size`, camera motion included, depth not inverted.
    - The jitter is passed as applied to the projection. On C&C_Field at 0.5 this measured 1.40 worst
      mean error against native, against 2.16 with the opposite sign. `OPENW3D_DLSS_JITTER_SIGN=-1`
      flips it.
  - **FSR through the FidelityFX API:**
    - `amd_fidelityfx_loader_vk.dll` is loaded after device creation. The upscaler context is sized for
      the output, with dynamic resolution and non-linear (sRGB) colour; the provider reported is 3.1.6.
    - Everything is passed in the "unordered access" state, which the FidelityFX Vulkan backend maps to
      `VK_IMAGE_LAYOUT_GENERAL`.
    - `OPENW3D_FSR_SHARPNESS=<0..1>` enables RCAS. `OPENW3D_FSR_DEBUG=1|2` turns on API checks or the
      debug view.
  - Both use `ceil(8 · (output/render)²)` Halton jitter phases.
  - **Measured** on C&C_Field at render scale 0.5, 1280×720, worst-view mean error against native
    D3D9 (lower is better), with object motion and camera-cut resets:

    | Upscaler | 3 frames after a cut | Converged (`--capture-preroll 30`) |
    |---|---:|---:|
    | Bilinear | 1.89 | 1.89 |
    | TAAU | 1.38 | 1.37 |
    | FSR 3.1.6 | 1.48 | 1.52 |
    | DLSS (Performance) | 1.40 | 1.30 |

    Before cut resets, TAAU measured 1.98: it blended in history from the previously captured view.
    Visually, DLSS keeps the most texture detail.
- **Per-object motion** (`RhiDevice::SetMotionObject(key, transform)`; `vk_upscale.cpp`):
  - `DX8MeshRendererClass` reports each mesh and its transform around its draws, and resets it after.
    That covers level geometry, vehicles, buildings and the first-person weapon. Skins get per-vertex
    motion instead (below).
  - The backend keeps last frame's transform per key, then sets
    `MotionDelta = inverse(T) · T_prev − I` for the draws. Objects not seen last frame count as not
    moving.
  - In the world pass, opaque depth-writing draws also write `world · MotionDelta`, the world-space
    displacement from now to last frame, to `ObjectMotion` (RGBA16F, render res, a = written). Static
    geometry writes 0, so it hides moving objects behind it.
  - `motion.comp` rebuilds the world position from depth (`inverse(VP)`, divided by w), adds the
    displacement, and projects with last frame's VP. Pixels nobody wrote (sky, water) keep pure camera
    motion.
  - Check: `OPENW3D_MOTION_TEST="x y z"` pretends every object was offset by that translation last
    frame. `OPENW3D_TAAU_DEBUG=2` shows signed motion (0.5 + px/32). With `0 0 0.1` every surface moves
    straight up the screen (x ≈ 0), about −2 px on far walls and −6 to −11 px on nearby ground (render
    pixels at 640×360).
  - Not covered: draws outside `DX8MeshRendererClass` (particles, lines, boxes), which are mostly
    blended anyway.
- **Per-vertex skin motion** (`RhiDevice::SetVertexMotion(first_vertex, count, xyz)`):
  - Skins are deformed on the CPU into world space (`DX8SkinFVFCategoryContainer::Render`). That code
    now keeps each mesh's deformed positions from the previous WW3D frame and builds a
    previous − current delta per vertex for the whole skin vertex buffer.
  - It hands the deltas to the RHI next to the dynamic VB (`DX8Wrapper::Set_Vertex_Motion`, keyed by the
    VB's first vertex) and clears them after the skin passes. Skins then get no object motion on top,
    since their vertices already contain the whole-body movement.
  - The Vulkan backend uploads the slice each draw covers to the ring and binds it as vertex binding 2
    (`in_vertex_motion`, location 8). Other draws read zeros from the default-attribute buffer.
    `ffp.vert` adds it to the object motion.
  - History is dropped when a mesh misses a frame or changes vertex count. A second render in the same
    frame reuses the same previous positions. Sorted (blended) skins are skipped.
  - Check: `OPENW3D_SKIN_MOTION_TEST="0 0 0.1"` (with `OPENW3D_TAAU_DEBUG=2`). Only the first-person
    hands (the skinned mesh in the capture views) change: about −16 px straight up, where the debug view
    saturates. The rigid weapon and the world are unchanged. `OPENW3D_SKIN_MOTION=0` turns the path off.
- **Reactive mask** (`Reactive`, RGBA8 with the mask in r, render res, third world-pass attachment;
  Streamline rejects R8):
  - Blended world draws raise it with a MAX blend: alpha blends write their alpha, additive blends
    their max(rgb), scaled by 0.9 (`OPENW3D_REACTIVE_SCALE`).
  - Opaque draws reset it to 0. Multiplicative blends (decals, shadows) leave it alone.
  - FSR gets it as `reactive`, DLSS as `kBufferTypeBiasCurrentColorHint`.
  - TAAU (binding 6) takes the 3×3 maximum around the pixel and scales the history weight by
    1 − 0.9 · mask. The scores are unchanged (the capture views have almost no effects).
- **Camera cuts:** more than 10 m or 60° of camera change in one frame resets the TAAU history and sends
  `reset` to DLSS/FSR.
- **Measuring temporal quality:** the capture harness renders only 3 frames per view after the camera
  jump. `--capture-preroll <frames>` renders more, to measure converged quality as well as the first
  frames after a cut.
- **Options menu:** the Video tab (`IDD_CONFIG_VIDEO`) has *Upscaler* (Off / TAAU / DLSS / FSR) and
  *Render scale* (100 / 67 / 58 / 50 / 33 %) drop-downs.
  - They are stored in the config's `[Options]` section as `Upscaler` and `RenderScalePercent`, and
    applied at the next start (`cUserOptions::Parse_Command_Line`). `--upscaler` and `--render-scale`
    still override them.
  - Check: with only `Upscaler=1`, `RenderScalePercent=50` in the config, the Field capture is
    pixel-identical to `--upscaler taau --render-scale 0.5`.
- **Left:**
  - A sharpening pass for TAAU.
  - (DLSS Frame Generation is not planned: dropped 2026-12-08.)
  - Switching the upscaler without a restart.

## Ray tracing scene (Phase 4, started 2026-12-08)

- **Device:** when the GPU has them (RTX 5080 here), the Vulkan device enables
  `VK_KHR_acceleration_structure`, `VK_KHR_ray_query`, `VK_KHR_deferred_host_operations` and buffer
  device addresses. `OPENW3D_RT=0` keeps them off.
- **Scene from the draws** (`vk_raytrace.cpp`): the engine has no scene description the RHI could use,
  so the backend collects one from the world pass itself.
  - Every opaque, depth-writing, transformed triangle-list draw (the draws that define the depth buffer)
    becomes a TLAS instance. Its BLAS holds exactly the vertices and indices that draw used, and the
    instance carries the draw's world transform.
  - BLASes of static draws are keyed by a hash of their vertices and indices (`Geometry_Key`, `vk_geometry.cpp`) and built once.
    Until 2026-12-24 the key was (vertex buffer, version, index buffer, version, draw range): the mesh renderer packs many meshes
    into shared buffers and locks them again whenever one joins, so every other mesh in the buffer became new geometry, was built
    again and stayed for 600 frames next to its older copies. M01's intro had 462 instances of 95 different ones, up to 18 at the
    same place, and every ray went through all of them (all passes together 14.8 ms instead of 2.6 ms at 2293x960 on an RTX 5080).
    Trees had the same fault (`Tree_Draw`). `OPENW3D_RT_DUMP_FRAME=n` lists the instances of a frame with their boxes.
    Environment-map passes are still matched to their surface by buffer and range (`ReflectKey`).
    Static level geometry draws the same ranges every frame, so after loading nothing is rebuilt.
    Entries unused for 600 frames are freed.
  - The TLAS is rebuilt every frame from that frame's instances (deduplicated, since multi-pass
    materials draw a mesh several times).
  - Builds and the TLAS run when the world pass ends (`Rt_End_World`), before the upscaler.
  - Dynamic vertex buffers (CPU-skinned characters) get a BLAS built for the frame that drew them
    (`PREFER_FAST_BUILD`), freed after it.
  - Prelit instances stay in the TLAS for 600 frames after they were last drawn, so level geometry
    outside the view (the roof overhead) still blocks the sun.
  - Draws made with another camera than the world camera (the first-person weapon) are left out.
  - Instances carry the surface's lighting class (`SetDrawLighting`, from the mesh's `PRELIT_MASK`):
    mask 1 = prelit/unknown, mask 2 = dynamically lit. Custom-index bit 2 marks dynamically lit draws
    whose D3D lights include the sun.
  - Alpha-tested draws (fences, foliage, grates) are traced with an any-hit alpha test (see below).
    Draws whose stage-0 coordinates are generated or transformed stay out.
  - The scene is only built when a ray-traced pass is enabled; normal play pays nothing.
- **Facing:** the raster culls by screen-space winding (D3D: clockwise = front), ray tracing by
  object-space winding. So `CULL_CCW` instances get `FLIP_FACING` (inverted again for mirrored world
  matrices), and `CULL_NONE` draws get `FACING_CULL_DISABLE`.
- **Check** (`OPENW3D_RT_DEBUG=1` colours, `=2` numbers, `=3` numbers without back-face culling;
  `rt_debug.comp`): trace a ray from the camera through every render pixel and compare the first hit
  with the rasterised depth (tolerance 2% + 5 cm).
  - Pixels that disagree, over the 8 capture views: Field 0.14%, City 0.01%, Islands 0.02%, Under 0.00%,
    Volcano 0.00%. The rest are the skinned hands and alpha-tested or dynamic meshes, which aren't in
    the scene yet.
  - Without `FLIP_FACING`, Field disagreed on 93% of pixels.
- **Camera fix found by the check:** the world camera used to be read *after* the combat scene
  rendered, so on some frames it was the first-person weapon's camera (eye at the origin).
  - On Volcano, 6 of the 8 views had a wrong camera, which also broke their motion vectors.
  - The camera is now reported right after `MainCamera->Apply()`, before the scene renders, and the view
    is taken from the wrapper state (the device sees it only at the next draw).
- **Sun shadows** (`OPENW3D_RT_SHADOWS=1` or the Video option, `rt_lighting.comp`, runs on the world image
  before the upscaler):
  - The sun comes from `PhysicsSceneClass::Get_Sun_Light_Vector` (the direction the light travels;
    the shader gets its negation) via `SetSunLight`, once per frame, next to the world camera.
  - Per pixel: the world position from depth, the normal from depth neighbours, then the shared surface
    lookup (below) gives the surface and its lighting class. Pixels it does not find (the first-person
    weapon, drawn with its own projection; alpha-tested surfaces) are left alone.
  - **Prelit surfaces:** their baked lighting already has the static shadows. Mode 2 (everything
    casts on everything) showed this: interiors went dark. So they get only shadows of dynamic
    casters, and only where no static geometry blocks the sun. Without that rule, a door indoors
    cast a sun shadow onto the floor under the roof.
  - **Dynamically lit surfaces:** test every caster, but only when their lights include the sun. The
    engine adds the sun to an object's lights when a ray from the object's centre reaches it; with RT
    shadows on (`DX8Wrapper::Has_Ray_Traced_Shadows`, `PhysClass::Update_Sun_Status`) also when a ray
    from any corner of its box (at 80%) does, so an object across a shadow edge keeps the sun and the
    ray traced shadow splits it per pixel instead of the whole model switching as it moves.
  - The darkening removes the sun's share of the draw's light: `S·N·L / (S·N·L + 1)`, where `S`
    (`RtMaterial::sun_ratio`, per instance) is the sun's diffuse over the ambient term plus half of
    the other lights' diffuse, at `min(2 × strength, 1)` (exact at the default). A shaded part then
    matches what the engine gives an object out of the sun. (Before 2026-12-09 it was
    `strength × N·L`, about half the sun's share: vehicles in a shadow kept a bright sunlit look and
    flipped to the darker one at the centre-ray boundary.) Prelit surfaces: `strength`
    (default 0.5, `OPENW3D_RT_SHADOW_STRENGTH`).
  - While RT shadows are on, the engine skips its projected shadow textures of dynamic objects
    (`HasRayTracedShadows`). Static projectors stay.
  - `OPENW3D_RT_SHADOW_DEBUG=1` shows the classification: red = dynamically lit, dark red = prelit,
    plus green = static geometry blocks the sun, plus blue = a dynamic caster does; magenta =
    dynamically lit without the sun; grey = facing away; black = not in the scene.
  - Soft shadows: rays sample the sun disc (`OPENW3D_RT_SUN_ANGLE`, angular radius, default 0.02 rad;
    `OPENW3D_RT_SHADOW_SAMPLES`, default 1).
  - Known approximations: the sun's real share of a pixel's colour is unknown, so emissive parts of
    sunlit dynamic objects (terminal screens) darken too. A later step could output the sun's
    contribution from the FFP shader and remove exactly that.
- **Local light shadows** (Phase 6, part of the sun shadow option; `OPENW3D_RT_LOCAL_SHADOWS` sets the
  strength, default 0.6, 0 = off):
  - **Where the lights come from:** the engine lights each dynamic object with up to four directional
    stand-ins for the point and spot lights near it (`LightEnvironmentClass`), so `SetLight` never
    carries positions. `DX8Wrapper::Set_Light_Environment` now also reports each slot's source with
    `SetLightSources`: position, unattenuated colour, linear fall-off range, spot cone.
    `LightEnvironmentClass::Get_Light_Source` keeps these alongside the directions.
  - `SetLight` reaches the device lazily, at draw time (`Apply_Render_State_Changes`), after
    `SetLightSources`. So a slot's source is only replaced by the next `SetLightSources`, never
    cleared by `SetLight`.
  - **Scene lights:** `Combat/combat.cpp` passes every enabled static light of the level
    (`PhysicsSceneClass::Get_Static_Light_Iterator`, skipping lights switched off by building power) to
    `DX8Wrapper::Set_Scene_Lights` → `RhiDevice::SetSceneLights`, next to the sun. Only when no scene list
    was given does the device fall back to `Rt_Gather_Lights` (the distinct sources of this frame's
    dynamically lit draws, at most 64).
  - **Light grid:** the lights (at most 2048) go into set 1, binding 2: a header (count, strength, cell
    size, temporal flag, grid origin and size, previous view-projection and eye) plus one `RtLight` each.
    `Rt_Build_Light_Grid` bins them into 4 m cells (coarser if the level would need more than 64³ cells)
    by sphere-box test, keeping the 32 strongest per cell; binding 3 holds the per-cell lists. The grid
    is rebuilt only when the light set changes (FNV hash).
  - **`rt_lighting.comp`, ReSTIR-style sampling:** each light's weight at a pixel is W3D's linear
    fall-off × spot cone × N·L × luminance. The pixel streams through its cell's lights and keeps one in
    proportion to its weight (a reservoir), then merges the previous frame's reservoir at the reprojected
    pixel (history capped at 20 samples, rejected when the view distance disagrees). One shadow ray goes
    towards the chosen light, stopping 0.3 m short of the lamp. The reservoirs (light, weight W, count M,
    view distance) live in two RGBA16F images that swap every frame (bindings 4 and 5).
  - **Prelit receivers:** the same rules as the sun. Only dynamic casters count, and only where static
    geometry does not already block the light (that shadow is baked in). The light's share of the
    pixel's lighting is `Σweights / (Σweights + 0.3)`, plus the sun's N·L for sunlit surfaces. The
    darkening adds to the sun shadow in the mask, capped at 0.95.
  - **Dynamically lit receivers get none** (mode 2 aside). Their lamps often sit against or inside them,
    and W3D objects are several meshes (one instance each) that would shadow each other. A wall
    terminal's backplate went dark from a light in its own frame.
  - **Result:** the player's body and soldiers now cast soft shadows from interior lights onto prelit
    floors. Closed doors darken the floor behind them where the bake let light through the doorway.
    The GPU cost was not measurable (~0.4 ms RT total at 720p, with and without).
  - Measured: a level has hundreds of static lights (425 in a logged run); a cell holds at most 32. GPU time for all
    RT work with shadows, AO and local lights at 720p: 0.36–0.47 ms.
  - `OPENW3D_RT_SHADOW_DEBUG=2` shows the exact result over the cell's lights: red = local light at the pixel,
    green = share removed by dynamic casters, blue = the part removed by the player's own body.
- **Ambient occlusion** (`OPENW3D_RT_AO=1` or a strength 0..1, default 0.6, or the Video option):
  cosine-weighted rays around the depth normal, `OPENW3D_RT_AO_SAMPLES` (default 4) per pixel, up to
  `OPENW3D_RT_AO_RADIUS` (default 2 m). A hit at distance t occludes by 1 - t / radius. Applied to every
  surface the primary ray finds, prelit or not: the baked lighting has no small-scale occlusion.
- **Passes** (`Rt_Lighting_Passes`, all at render resolution, before the upscaler):
  - `rt_lighting.comp` traces the rays and writes a mask: r = shadow darkening, g = AO factor,
    b = view distance, a = surface found.
  - `rt_denoise.comp`: `OPENW3D_RT_DENOISE` (default 3) a-trous passes, a 5x5 B3 kernel with steps
    1, 2, 4. Samples mix only when both were found and their view distances agree (relative tolerance
    growing with the step), so shadows and AO do not bleed across depth edges.
  - `rt_composite.comp`: colour × (1 − shadow) × AO, written over the world image.
  - The noise pattern changes every frame only while a temporal upscaler runs (TAAU, DLSS, FSR):
    their accumulation averages what the spatial filter leaves. Without one it stays fixed, so a still
    image does not flicker.
  - Fixed settings (sample counts, sun angle) are specialization constants of the lighting pipeline;
    the per-frame values fit the 128-byte push-constant minimum.
- **What each pixel shows** (`rt_surface.comp`, `vk_surface.cpp`): one ray from the eye per pixel, before the other passes, writes
  instance, triangle, barycentrics and distance to `RtSurface` (RGBA32UI, render resolution; `rt_surface(p)` in `rt_common.glsl`). All
  passes read it instead of each tracing that ray. `RtMaterial` carries the instance's transform for the normals. A pixel is "not found"
  where nothing in the scene matches its depth (2% + 5 cm); grass pixels name the ground below them.
  - The same pass lists the 8 x 8 tiles with work for the shadow / AO mask (surfaces that are not relit, leaves), indirect light (people,
    vehicles, the held weapon), reflections and water (`RtTiles`, `rt_tiles.glsl`: indirect dispatch arguments, tile positions). Those
    passes, their filters and what applies them run for their tiles only (`TILE_LIST`, specialization constant 10). The mask, reservoir and
    indirect light images are cleared to "nothing here" first (0.02 ms), as the filters look beyond their tiles.
  - With HDR the world image has storage usage (`SceneStorage`): passes that change a pixel by itself (relighting, mask, indirect light, lights,
    cloud shadows without rain) write it in place (`IN_PLACE`, constant 11); reflections and water write `RtOutput` and `rt_copy_tiles.comp`
    copies their tiles back. Without HDR, and in the debug views, they fill `RtOutput` and copy the whole image as before.
  - Set 1 holds the tiles (binding 5) and the surface image (6 to read, 7 to write).
- **Alpha test in ray queries** (`rt_common.glsl`): alpha-tested BLASes are built without
  `GEOMETRY_OPAQUE` and keep their uint32 indices and float2 UVs in a buffer. Each frame, the alpha-tested
  instances get a material table (set 1, binding 0: buffer addresses, texture slot, `ALPHAFUNC`,
  `ALPHAREF`) and their textures go into the texture array (set 1, binding 1; see materials below). Every ray-query loop
  (`RT_PROCEED`) confirms a candidate hit only if the texel at the interpolated UV passes the draw's
  alpha test. Other instances are `FORCE_OPAQUE`, so they cost nothing extra. Alpha-tested instances are
  not kept in the scene after they stop being drawn, because their texture may be gone. Needs
  `shaderSampledImageArrayNonUniformIndexing`, which every ray-query GPU has. The depth-match check on
  Field went from 0.14% to 0.07% of pixels.
- **Options:** Video tab checkboxes "Ray traced sun shadows" and "Ray traced ambient occlusion"
  (`[Options] RayTracedShadows / RayTracedAO`, applied at start-up, through
  `Rhi_Set_Ray_Traced_Shadows/AO`). Command line: `--rt-shadows on|off`, `--rt-ao on|off`. The
  environment variables override both.
- **Cost:** GPU timestamps around all RT work (BLAS/TLAS builds and passes), logged with
  `OPENW3D_RT_LOG=1`. With shadows and AO on, at 1280×720 on an RTX 5080: 0.5–1.05 ms per frame over the
  capture runs.
- **Validation:** with the Khronos layer (`OPENW3D_VK_VALIDATION=1`, layer from vcpkg's
  `vulkan-validationlayers` via `VK_ADD_LAYER_PATH`), RT plus TAAU or DLSS runs report no errors. The
  run found three older device-feature gaps, now enabled: `shaderDemoteToHelperInvocation` (glslang
  compiles `discard` as demote for Vulkan 1.3), `independentBlend` (motion and reactive attachments) and
  `privateData` (Streamline). What remains is a performance warning about unused fragment outputs when
  no motion target is attached.
  With DLSS, the layer also reports `VUID-vkCmdClearColorImage-image-00002` on images NGX creates
  internally (not ours: every image the backend creates is logged under `OPENW3D_VK_VALIDATION`, and
  none matches).
- **Materials for hit shading** (Phase 5): every BLAS keeps its positions, uint32 indices, stage 0 UVs
  (when the draw has plain texture coordinates) and diffuse vertex colours in one buffer. Every instance
  gets a 64-byte material (`RtMaterial`, mirrored in `rt_common.glsl`): those buffer addresses, a slot in a
  1024-entry texture array (slot 0 is white; textures beyond the limit fall back to it), alpha test, flags
  (UV, colour, dynamically lit) and its reflective kind. The custom index's bits 2-23 hold material + 1.
  Kept prelit instances now refer to textures. Images being destroyed post their view
  (`Destroy_Image_Deferred` → `RtDeadViews`), and the next frame clears it from the kept records before
  any descriptor is written.
- **Reflections** (`OPENW3D_RT_REFLECTIONS=1` or a strength 0..2, the Video option, `--rt-reflections`):
  - Reflective surfaces are found from the draws:
    - *Water*: an opaque prelit draw with animated texture coordinates whose world bounds are flat
      (height < 2% of the extent) and larger than 20 m (the Islands sea).
    - *Environment-mapped*: a blended, non-depth-writing pass with camera-space normal or reflection-vector
      texture coordinates on the same geometry and transform as an opaque draw earlier in the frame.
      With reflections on, that pass is not drawn: the traced reflection replaces it.
      The stock maps have no such pass: the one environment-mapped draw (C&C_Under) is an additive
      overlay with no opaque pass on its geometry, so it stays rasterised. The matching is there for
      multi-pass materials (mods).
  - `rt_reflect.comp` (after the lighting passes, before the upscaler) looks up the surface of each pixel in tiles with reflective ones,
    and on a reflective surface one mirror ray off the triangle's normal (water adds a light travelling
    ripple that fades with distance). The hit is shaded from the frame where it is visible on screen and
    its depth agrees (exact lighting and effects), else from its material (stage 0 texture at a
    distance-based mip × vertex colour for prelit surfaces, sun N·L for dynamically lit ones). Misses take
    the sky from the screen (the projected direction, or the nearest sky pixel above it), else the frame's
    fog colour.
  - Blend: water mixes towards the reflection by Schlick Fresnel (F0 0.02), between 15% and 85% of the
    strength, capped at 80% so the water keeps its colour. Environment-mapped surfaces add the reflection
    (30–60% by Fresnel), like the pass they replace.
  - `OPENW3D_RT_REFLECT_DEBUG=1`: blue = sky from the screen, cyan = fog colour, green = hit visible on
    screen, orange = material-shaded hit, red = nothing (pixel unchanged); non-reflective pixels are dimmed.
  - The pass only runs when the frame has a reflective instance. Islands at 1280×720: ~0.28 ms for all RT
    work with only reflections on.
- **Indirect lighting** (Phase 6, first step; `OPENW3D_RT_GI=1` or a strength 0..2, the Video option
  "Ray traced indirect lighting", `--rt-gi on|off`): replaces the fixed-function ambient term of
  dynamically lit surfaces (characters, vehicles, doors) with light gathered from the scene.
  - Found from the draws: lighting on, stage 0 texture × diffuse (MODULATE) or diffuse only, and no
    significant emissive (self-lit screens saturate, so their ambient share is unknown). The instance's
    material gets the FFP diffuse and ambient term (global ambient + lights' ambient, × material ambient;
    vertex-colour material sources are flagged). BLASes also keep vertex normals now.
  - Survey (`OPENW3D_RT_LOG=7/8` at the time): dynamic draws use global ambient ≈ (0.45, 0.45, 0.53) ×
    material ambient 1, no light ambient; prelit draws have lighting off and are texture × vertex colour.
  - `rt_gi.comp`: `OPENW3D_RT_GI_SAMPLES` (default 4) cosine rays around the interpolated vertex normal,
    up to `OPENW3D_RT_GI_RANGE` (30 m). Hit radiance: the frame's colour where the hit is visible on screen;
    else texture × vertex colour for prelit hits (their baked light); else texture × (ambient + sun N·L) for
    dynamic hits. Misses return the engine's global ambient (the sky stand-in), so in the open nothing
    changes except bounce light from the ground and walls, and enclosed places get darker. Output,
    demodulated by the texture so it can be filtered: diffuse × L − ambient term, plus the texture colour.
  - `rt_denoise.comp` in GI mode (specialization constant), then `rt_gi_apply.comp`:
    colour + texture × term × strength. `OPENW3D_RT_GI_DEBUG=1` shows the term (grey = no change).
  - Dynamic instances whose bounds (+0.25 m) contain the camera are flagged (`RT_MATERIAL_CONTAINS_EYE`) and
    never count as the surface a pixel shows, in this pass and in `rt_lighting.comp`: in first person the
    player's own body and held weapon sit there, and the first-person weapon's pixels can line up with them.
    (Until 2026-12-10 the margin was 1 m: in cutscene close-ups the camera came that near an actor, whose
    body and head then lost indirect light and shadows and flipped bright while the camera moved.)
  - Cost at 1280×720 (RTX 5080): about 0.4–0.45 ms per frame for all RT work with only indirect light on.
  - Known approximations: the FFP clamps lit colour before the texture, so where sun + ambient already
    saturate, the real ambient share is smaller than the term; AO also darkens these pixels.
  - Floor (2026-12-15): the result keeps at least 60% of the ambient term. Interiors pair dark textures
    with bright baked light, so the bounce (texture x baked light) is a small part of the old ambient:
    Captain Duncan in the M01 shed went almost black while the walls around him stayed lit.
- **Glossy materials** (Phase 6, part of the reflections option; `OPENW3D_RT_GLOSSY=0` turns it off):
  - The W3D files have no material roughness, so the surface class comes from the texture's file name
    (`RhiDevice::SetTextureName`, called from `TextureClass::Apply_New_Surface`). Rough words win first
    (rust, dirt, concrete, wood, grass, rock, decal, damage, brick, …); then glass (glass, window),
    metal (metal, metl, steel, chrome, plate), polished (tile, floor, flor, marble).
  - Opaque, non-alpha-tested draws with such a texture become `RT_REFLECT_GLOSSY` instances; the class goes
    into the material's `surface` field.
  - `rt_reflect.comp` jitters the mirror ray by a per-class roughness (metal 0.08, polished 0.03, glass 0,
    seeded per pixel and frame, so a temporal upscaler averages it) and blends by Schlick Fresnel:
    F0 metal 0.35 / glass 0.06 / polished 0.04, capped at 0.45 / 0.6 / 0.3, fading with distance.
    Metal tints the reflection by its own colour.
  - Result: faint reflections of walls and terminals on the tiled floors of the Field and City base
    interiors (2.5–6% of the pixels change in the spawn views). Cost: ~0.2–0.27 ms for all RT work with
    reflections on at 720p.
- **Level relighting** (Phase 6; Video option "Ray traced level lighting", `--rt-relight on|off`,
  registry `RayTracedRelight`, default off; `OPENW3D_RT_RELIGHT=0..1` sets the strength):
  - Receivers: prelit draws (lighting off, vertex colour) whose stage 0 is texture × diffuse or diffuse
    alone (`RT_MATERIAL_RELIGHT`). Their vertex colour is the baked light, in the units the engine lights
    dynamic objects with.
  - `rt_relight.comp` recomputes that light per pixel: the sun (`SetSunColor`, the scene sun's diffuse,
    from `Combat`) with one ray to the sun disc; one of the cell's level lights picked in proportion to
    what it sends, one shadow ray, weighted by 1 / its probability (stops 0.3 m short of the lamp); and
    `OPENW3D_RT_RELIGHT_SAMPLES` (4; 2 with a temporal upscaler) cosine bounce rays (hit = screen colour where visible, else
    texture × vertex colour or texture × (ambient + sun); miss = the global ambient). The GI denoiser
    filters it.
  - `rt_relight_apply.comp` scales the pixel by luminance(new × exposure) / luminance(baked), limited to
    0..4. Luminance only, so the bake's tints (green interiors) stay. The exposure is the screen's
    log-average baked / new light, summed with atomics (every 4th pixel) into a per-frame-slot buffer in GPU memory
    (set 1, binding 4; atomics on system memory cost 5 to 8 ms), copied and read back when the slot comes round and smoothed: the level keeps its overall
    brightness, and the ray traced light redistributes it (contact shadows under terminals, light pools
    under lamps, sun shadows from every caster).
  - With relighting on, `rt_lighting.comp` leaves relit pixels alone (the shadows are part of the new light).
  - The cell's lights are gone through once per pixel (`cell_lights`): the pick, and the unshadowed light with the smooth and the bumped normal.
  - **Generated material maps** (`OPENW3D_RT_RELIGHT_BUMP`, default 8, 0 off): the texture's luminance as
    a height map. Central differences at the pixel's mip level, tangents from the triangle's UVs, give a
    bumped normal; the factor (unshadowed direct light with the bumped normal over the smooth one, ambient
    included) is applied per pixel after the denoiser. Panel seams and floor markings get relief; above
    ~15 distant floors turn grainy.
  - Debug views (`OPENW3D_RT_RELIGHT_DEBUG`): 1 new light, 2 ratio, 3 baked light, 4 detail factor.
  - Cost: below the noise of the RT timer at 720p (RT total 0.4–1.9 ms per view either way). Regressions
    with it off are unchanged; the validation layer reports nothing new with it on.
  - Not done: converting Lightscape light data (the level's W3D lights are used as they are) and real
    roughness / albedo maps (the bake cannot be separated from the textures without new art).
- **Not done:** DLSS Ray Reconstruction. It wants albedo, normals and specular inputs that the
  fixed-function pipeline does not produce. The spatial filter plus the upscaler's accumulation is used
  instead.

## Rendering enhancements (2026-12-09)

Four Vulkan-only options, all off by default. Each has a checkbox on the Enhancements tab of the
configuration screen (see below), a registry value, and a command-line switch (`on|off`). They are read
when the device is created, so a change applies after a restart.

| Option | Registry | Command line | Environment |
|---|---|---|---|
| Bump maps | `BumpMaps` | `--bump-maps` | `OPENW3D_BUMP` (strength 0..4) |
| Smooth silhouettes | `SmoothSilhouettes` | `--smooth-silhouettes` | `OPENW3D_PN` (0/1) |
| Soft, lit particles | `SoftParticles` | `--soft-particles` | `OPENW3D_SOFT_PARTICLES`, `OPENW3D_PARTICLE_LIGHT=0`, `OPENW3D_SOFT_FADE` (m) |
| Volumetric fog | `VolumetricFog` | `--volumetric-fog` | `OPENW3D_VOLUMETRIC`, `_STRENGTH` (2), `_SCALE` (2), `_DENSITY`, `_STEPS` |
| Volumetric smoke | `VolumetricSmoke` (on) | `--volumetric-smoke` | `OPENW3D_SMOKE`, `_DENSITY` (3.5), `_STEPS` (32), see below |
| Grass | `Grass` (on) | `--grass` | `OPENW3D_GRASS`, `_DENSITY` (30 tufts per m²), `_DISTANCE` (110 m), `_HEIGHT` (1), `_LOG` |

- **Bump maps (generated normal maps):**
  - `Texture::Get_Normal_Map` builds a normal map from a texture the first time a lit, opaque draw
    uses it. It treats luminance as height on the first mip level at most 1024 wide and takes Sobel
    gradients. Gradients below 0.02–0.08 per texel fade out: compression noise, and the low-contrast
    mottling of paint, dirt and camouflage, which is colour, not shape. Seams, rivets and edges keep
    their relief. The slope scales with the width of the level used, so every resolution gets the same
    relief. (Until 2026-12-09 it scaled with the full width while measuring on the ≤1024 level, which
    doubled the relief of 2048 HD textures; with a coarse second scale mixed in, vehicles looked lumpy.
    Disk cache version 3.)
    Box-filtered mips follow; the result is stored as B8G8R8A8.
  - Skipped: glass (texture-name class), flat colours, textures under 16 texels, and render targets.
  - **Lit draws** (`ffp.frag`, binding 3): tangents come from screen derivatives (cotangent frame), so no
    tangent data is needed. The draw's lights are evaluated per pixel with the smooth and the bumped
    normal, and the colour is scaled by their ratio (0.5..1.6).
  - **Prelit level geometry:** handled by the relighting pass in a "detail only" mode. With relighting
    off, it casts no rays: the surface-detail factor comes from the sun and the cell's level lights,
    with texture-luminance bumps (`OPENW3D_RT_RELIGHT_BUMP`, 8 × strength). Bump maps on therefore
    turns on ray tracing.
  - **Result:** relief on panel seams, floor emblems, weapon scratches. In interiors 5–18% of pixels change.
- **Smooth silhouettes (PN triangles):**
  - **Which draws:** indexed triangle lists of dynamically lit meshes (`SetDrawLighting` DYNAMIC) with an
    XYZ + normal vertex format. These are soldiers, weapons and the parts of vehicles and defences.
  - **Tessellation:** `ffp_pn.tesc` sets per-edge levels from each edge's on-screen length (one segment
    per ~10 pixels, at most 8). Each level depends only on the edge's two end points, so neighbouring
    patches agree.
  - **Shape:** `ffp_pn.tese` evaluates the cubic patch in view space. All other outputs interpolate
    linearly; the lighting stays per vertex.
  - **Limited bow:** an edge's middle moves at most 2 cm. Without the limit the bow grows with the edge
    length: the metres-long barrel edges of a high-detail Mammoth model swelled into egg shapes (2026-12-16).
  - **Crack-free edges:** control points use a *welded* normal: the average of all normals at the same
    position in the vertex buffer (`Device::Get_Welded_Normals`, an open-addressing table, cached per
    buffer and version; skins are re-welded once per frame). Each normal is weighted by smoothness: 1
    when the members agree within 20°, 0 beyond 50°. Both sides of an edge share positions, welded
    normals and weights, so the curved edges meet without cracks. Hard corners keep straight edges, so
    boxy turrets and weapons keep their shape while arms, legs, boots and helmets round off.
  - **Notes:** the generated triangles keep D3D's winding with `cw` in the evaluation shader (with `ccw`
    the meshes were culled inside out). The ray-traced geometry stays the original mesh: the difference
    is centimetres and within the primary-hit tolerances.
- **Soft, lit particles:**
  - **Soft edges:** applies to blended world-pass draws that are depth tested, write no depth and have
    no depth bias (so decals are excluded). At the first such draw of a frame, the world depth is copied
    (`ParticleDepth`); rendering pauses for the copy. `ffp.frag` turns that depth into view distance with
    the projection (d = p22 + p32 / z) and fades over `OPENW3D_SOFT_FADE` metres (0.75): alpha for
    alpha-blended draws, colour for additive ones.
  - **Lighting** (alpha-blended, unlit, normal-less draws: smoke, dust): the `ffp_particle.vert` variant
    scales the colour by the light at the vertex, relative to an unshadowed sunlit spot, clamped
    0.25..1.5. The light is sky (global ambient) + the sun with one ray query + the level's lights from
    the light grid. The ray tests against this frame slot's TLAS from `FRAME_COUNT` frames ago; it is
    rebuilt only after the world pass, so particles after `Rt_End_World` are not lit. The descriptors
    are set 1 of `ParticlePipelineLayout`, written in `Rt_Begin_Frame`. Additive effects (fire, muzzle
    flashes) are emissive and stay as they are.
  - **Testing:** `OPENW3D_CAPTURE_EFFECTS=<explosion name>` (with `OPENW3D_CAPTURE_EFFECTS_FRAMES`, default
    45) sets off two explosions in front of the spawn views before time freezes
    (`OPENW3D_CAPTURE_EFFECTS_AT="x y"`: one on the ground there instead, with the player moved 10 m
    south of it, since particles are simulated where the camera is; use with `--capture-views`); the manifest lists all
    explosion names. `Explosion_Barrel_Toxic` at 30 frames leaves a green cloud. The particles are random
    per run, so comparisons are visual. With soft particles the hard line where the cloud cuts into the
    floor and wall is gone. `OPENW3D_PARTICLE_LOG=1` logs blended-draw counts by state.
- **Cost of the passes**: `OPENW3D_RT_PROFILE=1` logs the GPU time of each ray traced pass every 60 frames
  (`vk_profile.cpp`, "RT profile" in `_vulkan.log`); `=2` also the steps of the larger ones (rays, filter). To compare two builds,
  use captures (`OPENW3D_CAPTURE_SEQUENCE`, or views with a long preroll): the n-th line is then the same scene in both.
  Everything on, 3440x1440 with DLSS at 67 %, RTX 5080 (lowest of two alternating runs, 2026-12-24, before and after the shared surface, tiles and geometry keys above): M01 intro 14.8 -> 1.9 ms,
  C&C_Field 2.9 -> 1.8 ms, C&C_Under 3.1 -> 2.1 ms.
- **Fog quality** (`VolumetricFogQuality` 1 low, 2 medium (default), 3 high; `OPENW3D_VOLUMETRIC_QUALITY`): shadow rays are
  nearly all of the cost, so the march's samples share them (`OPENW3D_VOLUMETRIC_RAYS`): 2, 3 or 12 stretches with one ray to
  the sun and one to a lamp each, from a sample picked in proportion to what it scatters.
- **Volumetric fog** (`rt_volumetric.comp`, `vk_volumetric.cpp`; after reflections, at render resolution):
  - **March:** up to 16 jittered steps (spaced quadratically) to the surface, or the march distance for
    sky. Each step: one sun shadow ray (light shafts), and one light from the grid picked in proportion
    to its contribution with a shadow ray (lamp halos). Henyey-Greenstein phase (sun g 0.4, lights 0.2),
    mild height fall-off. The march stops when transmittance is below 0.03.
  - **Medium:** from the level's linear fog (`D3DRS_FOGSTART/END/COLOR` seen in the world pass):
    0.3 × scale (default 2) / fog end per metre, so the FFP fog still does most of the fading. Without
    fog, a faint 0.003/m haze.
  - **In-scatter:** ambient = the level's fog colour (what its FFP fog fades to; for levels without fog
    the pixel's own colour, so the haze only adds light), plus (sun + lamp) × strength (default 2) ×
    tint (halfway between white and the fog colour). Without the ambient term the first version only
    darkened night levels.
  - **Composite:** scene × transmittance + in-scatter.
  - **Result:** aerial perspective on Islands with forward-scattered light toward the sun, a night mist
    on Field. Indoors, little changes (short distances).

## More enhancements (2026-12-09, second set)

All off (or at the original value) by default, so the D3D9 baselines stay pixel-exact and the Vulkan
ones within tolerance.

| Option | Registry | Command line | Environment |
|---|---|---|---|
| Weapon lights | `DynamicLights` | `--dynamic-lights` | `OPENW3D_DYNAMIC_LIGHTS`, `_STRENGTH`, `OPENW3D_FLASH_SCALE` |
| Glowing surfaces | `EmissiveLights` | `--emissive-lights` | `OPENW3D_EMISSIVE_LIGHTS`, `OPENW3D_EMISSIVE_STRENGTH` |
| RT water | `Water` | `--water` | `OPENW3D_WATER`, `_WAVES` (1), `_CLARITY` (4 m) |
| HDR and bloom | `Hdr` | `--hdr` | `OPENW3D_HDR`, `OPENW3D_BLOOM` (2), `_THRESHOLD` (0.8), `OPENW3D_HDR_SHOULDER` (0.9), `_EXPOSURE` |
| Lit decals | `LitDecals` | `--lit-decals` | (both renderers) |
| Field of view | `FieldOfView` (0) | `--fov DEG` | (both renderers) |
| HUD scale | `HudScale` (0 = automatic) | `--hud-scale PCT\|auto` | (both renderers) |
| Frame limit | `MaxFps` (0) | `--max-fps FPS` | (both renderers) |

- **Configuration screen:** the Video tab no longer fit at 720p (the checkboxes added earlier were below
  the screen). It is back to its original layout; a fourth tab, **Enhancements**
  (`DlgConfigEnhancementsTabClass`, `IDD_CONFIG_ENHANCEMENTS`), holds the upscaler, render scale, FOV /
  HUD / max-FPS choices and 15 checkboxes in three columns (ray tracing, lighting, materials and
  effects). FOV, HUD scale and the frame limit apply at once; the rest after a restart. Menu shots:
  `--capture-menu-shot` with `OPENW3D_OPTIONS_TAB=<index>` opens the configuration screen on that tab.
- **Weapon lights** (`Combat/transientlights.cpp`, `rt_dynlight.comp`, `vk_dynlight.cpp`):
  - The game reports muzzle flashes (`WeaponClass::Do_Firing_Effects`, when the weapon has a flash
    model) and explosions (`ExplosionManager::Create_Explosion_At`). `TransientLights` keeps up to 48
    (`RT_MAX_DYNAMIC_LIGHTS`),
    with game-time lifetimes: muzzle flashes warm orange, 7 m, 0.07 s; explosions radius
    clamp(3 × damage radius, 8, 30) m, 0.35 s + 0.04 s per metre. Full strength for the first 20% of
    the life, then a quadratic fade.
  - **Explosion colour from the effect:** the explosion's model is searched for glowing (additive or
    screen) particle emitters; each adds its mean colour key times the mean colour of the texture cells
    its frame keys run through (`effectcolors.inc`, made by `hdtex/build_fx_colors.py`: brightness-weighted
    per cell, for 1-16 cells per side), weighted by brightness. The light takes that hue (15% warm white
    mixed in) at the default flash's brightness; cached per model. Examples: toxic barrel green, tank
    explosion warm white, ion strike cyan, grenade orange. Explosions with no glowing emitter keep the
    name rule (Tiberium / toxic green, ion cannon blue, else warm orange). `OPENW3D_FLASH_LOG=1` writes
    the colours to `_flashlights.log`.
  - **Beams** (`TransientLights::Add_Beam`, from `BeamEffectManagerClass::Create_Beam_Effect`): up to five
    lights every ~7 m along the beam (7 m, 1.4x the beam colour) and one at the hit (10 m, 3x), for the
    beam's lifetime (0.1-1.5 s). The Obelisk lights the ground red where it strikes.
  - **Storm lightning** (`LightningClass::Update`, `TransientLights::Add_Frame`): while a bolt flashes, a
    bluish light 250 m out where it comes from, reaching 600 m, following the sky's own flash phases
    (fainter for farther bolts). Its shadow rays give the level shadows from the bolt's side. Frame
    lights go first in the list, so a full list drops weapon lights before them.
  - They reach the renderer through `RhiDevice::SetDynamicLights` and are appended to the RT light
    buffer after the level's lights ("extra" lights: first index in the header, count in
    `previous_eye.w`; not in the light grid).
  - The pass (after reflections, before fog) reconstructs the primary surface (texture albedo, vertex
    normal; depth normal and colour as fallback), adds linear-fall-off N·L light with a shadow ray that
    stops short of the light. Particles (`ffp_particle.vert`) and the fog add the extra lights
    unshadowed.
- **Glowing surfaces** (emissive lights): candidates while recording draws: lit draws with emissive
  vertex colour or material emissive > 0.2, and unlit opaque draws of textures named like lamps or
  screens (`glow`, `neon`, `lamp`, `light`, `screen`, `monitor`, ...; not `lightning`, `highlight`,
  `dmg`, `off`, ...). The colour is the average of the texture's brightest quarter (a ~32 px mip). A
  light at the draw's bounds centre, radius 2.5–8 m by size. Per frame the 24 strongest within reach of
  the camera (luma × r² / d²) are kept, merged within 0.5 m, and added to the extra lights.
- **RT water** (`rt_water.comp`, `vk_water.cpp`; before reflections): water surfaces (texture class)
  get six dispersion waves (fading with distance), a reflection ray, a refraction ray (1/1.33) with
  Beer-Lambert absorption over `CLARITY` metres, foam where the bottom is within 0.6 m, and a shadowed
  sun glint. The reflection pass then skips water (`params.y = -1`).
- **Waterfalls** (part of `Water`; `vk_water.cpp` `Fall_*`, `ffp.frag` `Fall_Sheet`/`Fall_Mist`/`Fall_Foam`): blended, scrolling
  draws with a `wtrfall`/`waterfall` texture, and the steep parts (by vertex normal) of `creek` ones. The sorting renderer
  hands them over in changing pieces, so the triangles are collected by place and measured (flow axis, width, where the lines
  down the sheet meet the pool or ground). The sheet is streaks and clots at several sizes and speeds plus the game's picture
  drawn out along the fall; mist and pool foam are drawn after its last piece. `OPENW3D_FALLS=0` off, `OPENW3D_FALL_LOG=1`.
- **HDR and bloom** (`vk_hdr.cpp`, `hdr_bloom_down/up.comp`, `hdr_tonemap.comp`): the scene colour
  target becomes RGBA16F (the pipelines are keyed by colour format), so lighting passes can exceed 1.
  After `Rt_End_World`, before the upscaler: bloom (Karis-weighted 13-tap downsample over 6 levels,
  tent upsample) above the threshold, then a tone curve that is the identity below the shoulder and
  rolls off exponentially above it, so unlit content looks as before.
- **Lit decals** (`DecalMeshClass::Set_Lit_Decals`): decals were drawn with an emissive-1 material, so
  scorch marks and bullet holes were full-bright in dark rooms. Each decal vertex now carries the
  parent mesh's baked lighting at that point (barycentric blend of the DIG array of pass 0, else
  DCG), and the decal material takes its emissive colour from the vertex colour. Meshes without vertex
  lighting (lightmapped or dynamically lit) keep white, i.e. the original look.
- **Field of view** (`CCameraClass::Apply_Field_Of_View`): the original view is 4:3 stretched to the
  screen. With a FOV set (horizontal degrees at 4:3, 50–130), the vertical extent stays the 4:3 one
  and the horizontal one follows the screen's aspect (Hor+); zoom profiles scale along.
- **HUD scale** (`Render2DClass::Set_UI_Scale`, `Begin/End_UI_Scale`): the HUD lays itself out in
  pixels from `Get_Screen_Resolution`. While the HUD (and the radar's renderer setup) runs, that
  function returns the resolution divided by the scale, so the HUD draws larger; menus keep real
  pixels, so mouse hit-testing is unchanged. `auto` = screen height / 720 in quarter steps.
- **Frame pacing** (`TimeManager::Update_Frame_Time`): frame time came from the millisecond clock, so at
  high refresh rates it alternated between neighbouring values (6/7 ms at 144 Hz, ~8% judder). It now
  comes from `steady_clock`; the fraction of a millisecond carries over so the integer tick totals still
  follow real time. Fixed steps (captures), pause and single-step keep their exact values. The frame
  limiter sleeps, then yields until the deadline. Measured (vsync off, `--capture-play`): at a 45 fps
  cap the frame time is 22.2 ms with 0.02 ms deviation.
- **Validation:** with every option on and TAAU, no validation errors (one existing warning about
  unused fragment outputs). With DLSS, `VUID-vkCmdClearColorImage-image-00002` is reported for images
  the DLSS runtime creates itself; it appears with all new options off too.

## Third set (2026-12-09)

| Option | Registry | Command line | Environment |
|---|---|---|---|
| Motion blur | `MotionBlur` (0) | `--motion-blur` | `OPENW3D_MOTION_BLUR` (strength 0..2) |
| Depth of field | `DepthOfField` (0) | `--depth-of-field` | `OPENW3D_DOF` (strength 0..2), `OPENW3D_DOF_DEBUG` |
| Pipeline cache on disk | always on | | `OPENW3D_PIPELINE_CACHE=0` disables |
| Draw distance | `DrawDistance` (100) | `--draw-distance PCT` | `OPENW3D_DRAW_DISTANCE` (scale 1..3) |
| Max detail LOD | `MaxLodDetail` (0) | `--max-lod` | `OPENW3D_MAX_LOD` |
| NVIDIA Reflex | `Reflex` (0) | `--reflex off\|on\|boost` | `OPENW3D_REFLEX` (0/1/2) |
| Raw mouse input | `RawMouse` (0) | `--raw-mouse` | `OPENW3D_RAW_MOUSE` |
| Headphone 3D audio | `HeadphoneAudio` (0) | `--headphone-audio` | `OPENW3D_HRTF` |
| Room reverb | `Reverb` (0) | `--reverb` | `OPENW3D_REVERB`, `OPENW3D_REVERB_DEBUG` |
| Explosion debris | `Debris` (0) | `--debris` | `OPENW3D_DEBRIS` (2 = from every explosion) |
| Generated materials | (test only) | | `OPENW3D_RT_MATERIALS=1` |
| Texture loader threads | 1 (original) | | `OPENW3D_TEXTURE_THREADS=n` (0 = auto, 2..4) |
| Normal-map cache | always on | | `OPENW3D_NORMAL_CACHE=0` disables |

- **Pipeline cache** (`vk_draw.cpp`): graphics pipelines are built the first time each state
  combination is drawn. The driver's pipeline cache is now saved to
  `%LOCALAPPDATA%\OpenW3D\vk_pipeline_cache.bin` and loaded at start; the header (vendor, device,
  cache UUID) is checked so a GPU or driver change starts empty. The game can exit without destroying
  the device, so the cache is saved ~180 frames after the last new pipeline (and at shutdown), via a
  temporary file and an atomic rename. Measured: 18 pipelines took 12.9 ms the first run, 0.9 ms the
  second.
- **Motion blur and depth of field** (`vk_post.cpp`, `post_focus.comp`, `post_dof.comp`,
  `post_mblur.comp`, `post_common.glsl`): both off by default, read every frame (the options apply at
  once). They run on the finished world image at the output resolution: after the HDR resolve and the
  upscaler (whose history stays unblurred), before the HUD, which stays sharp.
  - Distance from depth uses the world projection (`_33 / _34`, `_43`): the game's projection is
    right-handed (`_34 = -1`). Pixels closer than 1.5 m (first-person weapon, own model) are never
    blurred or smeared, since they move with the camera.
  - Depth of field: autofocus on the screen centre (nine taps, weighted to the centre, eased with a
    0.25 s time constant, reset on camera cuts); far-field blur only, from 1.2 × focus + 1 m, full
    1.5 × focus + 10 m further, radius up to 0.8% of the screen height; a 24-tap disk where a sample
    counts only if its own blur reaches the pixel (sharp edges in front stay clean). Subtle on purpose.
  - Motion blur: half-frame exposure along the motion, 12 samples, capped at 5% of the screen width.
    With a temporal upscaler its motion vectors are used (camera and moving objects); without one,
    camera motion is reconstructed from depth and the previous frame's camera, so moving objects only
    blur with an upscaler on. Camera cuts (> 10 m or 60° in a frame) are not blurred.
  - Test hook: `OPENW3D_POST_FAKE_TURN=<degrees>` pretends the camera turned that far since the last
    frame (motion blur in still captures).

- **Draw distance** (`PhysicsSceneClass::Set_Draw_Distance_Scale`, `Set_Max_LOD_Detail`): the far clip
  was a fixed 300 m (`CCAMERA_FARZ`); the weather fog distances scale along so the fog still hides the
  clip. Pop-in came mostly from the LOD polygon budget (`Optimize_LODs`), which scales by the square of
  the distance scale; "Max detail LOD" lifts it entirely. Not changed: the precomputed vis data, baked
  for 300 m, so objects only ever visible from further away can still be culled on levels with vis.
- **NVIDIA Reflex** (`vk_reflex.cpp`, Streamline `sl.reflex` + `sl.pcl`, no frame generation):
  Streamline is loaded when DLSS or Reflex is wanted. The game loop calls `Rhi_Reflex_Simulation_Start`
  (Reflex sleeps here, before input is read) and `_End`; Present adds the submit / present markers.
  Turning it on needs a restart; on / boost / off switch live after that. `sl.reflex.dll` and
  `sl.pcl.dll` are copied into the game folder like the DLSS ones.
- **Mouse**: aim was already frame-rate independent (counts / frame time × frame time). Two real losses
  were fixed for everyone: the DirectInput buffer held 20 events, so a 1000 Hz mouse overflowed it
  (now 1024, overflow logged), and movement read on a zero-length frame was dropped (now carried to the
  next frame). Raw input (`WM_INPUT`, foreground only) is optional; it replaces the DirectInput mouse
  and needs a restart. Passive (capture) mode never uses it.
- **Headphone 3D audio and reverb** (OpenAL backend, `WWAudio/openal`): HRTF through `ALC_SOFT_HRTF`;
  reverb through EFX (EAX reverb, one effect slot, presets for outdoor / small room / large room /
  tunnel, 0.5 s cross-fades), sent from 3D sounds only (not UI, music or dialogue). The environment
  comes from `Update_Audio_Environment` in `Combat/combat.cpp` (4 Hz, camera position): an upward
  40 m ray (no hit: outdoor), then eight 30 m horizontal rays, with two agreeing samples before a
  change.
- **Generated materials** (`hdtex/build_materials.py`, `HDTextures::Find_Material`): roughness,
  metalness and cavity per texture (1333 textures) from name categories and image statistics, written
  to `Data/HD/materials`. With `OPENW3D_RT_MATERIALS=1` the RT reflection class and strength come from
  these values instead of the name guess. It is conservative (most floors become too rough to
  reflect), so it has no menu option yet; the per-pixel maps are not sampled yet.
- **Faster loading**: textures can decode on 2–4 threads (`TextureLoader`; the lock only covers the
  queues, device work stays on the main thread). Opt-in: with 4 threads, explosion test captures were
  no longer reproducible run to run (cause not found; the regression captures stay exact), and the
  gain could not be measured on a loaded CPU. Generated normal maps are cached on disk
  (`%LOCALAPPDATA%\OpenW3D\nrm`, keyed by a hash of the source pixels and settings) and
  computed on up to 4 threads; captures with the cache off, cold and warm are pixel-identical.
- **Explosion debris** (`Combat/debrismgr.cpp`): when a vehicle is destroyed, 4–8 metal pieces from
  the game's own vehicle-explosion models are thrown as client-side rigid bodies (never network
  objects, not saved), live 6–10 s and sink away; at most 32 at a time. The chunks skip the LOD budget (otherwise
  particle effects lost detail), and the hook runs after the explosion is fully built. With debris
  off nothing runs, so the game is unchanged.
- **Ragdolls**: studied, not built. A full ragdoll needs a physics library (e.g. Jolt) and bone
  control through `HTreeClass::Capture_Bone`; estimated weeks of work and high risk.

## In-game resolution, no movies CD (2026-12-09)

- **Resolution on the Video tab.** The read-only "Current Resolution" text is now a dropdown with every
  size the display reports (640x480 up to the desktop size, plus the current one). The choice is
  applied when the configuration screen closes, by `DlgConfigVideoTabClass::Apply_Pending_Resolution`
  at the top of the main loop (never inside dialog code), and saved to the `RenderDevice` settings.
  A selection is only applied if the player changed it on the tab.
  - The list (largest first, about 18 rows visible): the display's reported modes of standard shapes
    from 1280x720 up, plus common modern sizes (16:9 up to
    3840x2160, 16:10 up to 3840x2400, 21:9 2560x1080 to 5120x2160, 32:9 3840x1080 and 5120x1440),
    labelled with their aspect ratio and "native" for the monitor's size. Windowed: no larger than the
    monitor the game is on. Vulkan fullscreen: modern sizes above the monitor too (rendered larger and
    scaled down, i.e. supersampling). D3D9 fullscreen switches the real display mode, so only reported
    modes.
  - Display mode (Video tab, applied with the resolution when the screen closes; `DX8Wrapper::Set_Display_Mode`):
    Windowed (framed window, client area = resolution, centred), Borderless window (frameless, covers the
    monitor, desktop mode unchanged, back buffer scaled; D3D9 presents it as a window) and Fullscreen
    (D3D9 exclusive; Vulkan switches the monitor with `ChangeDisplaySettingsEx(CDS_FULLSCREEN)`, gives the
    desktop mode back and minimises on alt-tab, restores it at exit). Stored as `[RenderDevice]
    Windowed` + `Borderless` (default 1, so `Windowed=0` alone means borderless). The resolution list
    follows the selected mode: windowed up to the monitor, Vulkan borderless any size, D3D9 borderless
    only the monitor's shape, fullscreen only the display's own modes. Test hook:
    `OPENW3D_TEST_RESOLUTION=WxH:f|w|b[@level|@options]`.
  - "Lock mouse to window in menus" (`[Options] LockMouse`, default 1): off lets the cursor leave the
    window while a menu is open (the menu cursor follows the OS cursor; DirectInput switches to
    non-exclusive, raw input drops its clip). Gameplay always keeps the mouse captured.
  - Settings file: without `--ini` the game uses `openw3d.conf`, then `openw3d.ini`, next to the exe,
    so no start script is needed.
  - Vulkan present keeps the aspect ratio: a resolution of another shape than the monitor is
    letterboxed / pillarboxed with black instead of stretched.
  - `DX8Wrapper::Set_Device_Resolution` now resizes the window's client area in windowed mode. Fullscreen
    (borderless with Vulkan) keeps covering the monitor and scales the back buffer.
  - `Commando/resolutionchange.cpp`: `Screen_Resolution_Changed()` refreshes what caches the screen size
    at init (UI fonts and scale in `StyleMgrClass`, HUD weapon/info/target/powerup/objective boxes,
    sniper scope, radar, message and text windows, objectives viewer, radio commands, text display,
    MP HUD, score lists, game data text, bandwidth/diagnostic graphs, cursor). Gameplay state (messages,
    blips, objectives) is kept. `Screen_Resolution_Reopen_Menus()` re-creates the open menu chain (main
    menu, EVA encyclopedia or C&C reference, then Options, then Tech options), since dialogs are laid out
    in pixels; other open menus keep the old layout until they are closed. The console command
    `resolution +/-` uses the same refresh.
  - D3D9: `Reset_Device` now unbinds the render target and all texture stages first. The stage cache
    holds a reference, so a bound default-pool texture (text in a level) made `Reset` fail and the
    game then crashed on a null surface. The D3D9 backend logs the D3DPOOL_DEFAULT objects still alive
    if `Reset` ever fails again.
  - Test hook: `OPENW3D_TEST_RESOLUTION=WxH` (in the menu), `WxH@level` (once the level is loaded) or
    `WxH@options` (while the options screen of `OPENW3D_OPTIONS_TAB` is open).
- **No movies CD.** The campaign names its cutscenes `Data\Movies\R_Lxx.bik`, but the file factory
  already searches `Data\`, so it looked for `Data\Data\Movies\...`, never found the installed movies
  and asked for the "movies" CD between missions. `MovieGameModeClass::Find_Movie_File` tries the name
  as given, without `Data\` and in `Movies\`; a movie that is not installed (`R_L00.bik`, the
  tutorial's, is not part of the installed set) is skipped. The CD check (`cdverify.*`) is removed, also
  from the Movies menu, whose local-file check was inverted. Test hook: `OPENW3D_PLAY_MOVIE=<name>`
  plays that movie at startup, then goes to the main menu.

## Wide screens, language and options (2026-12-24)

- Menus are laid out in a centred 4:3 area (`StyleMgrClass::Get_Menu_Rect`): controls, texts, art and mouse
  share it. The backdrop's sides are the same art, mirrored at the edge and darker
  (`MenuBackDropClass::Render_Sides`).
- HUD: `Render2DClass::Get_HUD_Rect` is the whole screen up to 16:9 and its middle 16:9 on wider ones. Reticle,
  scope and damage arcs keep their shape. `HudScale` 0 (default) follows the screen height, 100% up to 720 rows.
- `FieldOfView` 0 (Auto) keeps the original vertical angle on every screen wider than 4:3 and shows more at the sides; 1
  ("Original") is the 4:3 picture stretched to the screen, as the 2002 game did. `OPENW3D_WIDE_FOV=0` forces that for the
  regression pictures.
- Movies keep their shape; mission movies with black bars in the file fill up to 16:9.
- Language (`Commando/language.cpp`): `--language` / `OPENW3D_LANGUAGE`, `[Options] Language=en|de|fr`, the language
  named in strings.tdb, the installed one, English. Only languages with at least 95% of the shown texts are offered;
  a missing or unusable translation shows the English text (`TDBObjClass::Has_Usable_Translation`). Texts OpenW3D
  added are translated in `wwtranslatedb/localtext.cpp`.
- Options marked `*` need a restart; leaving the options says so if one was changed (`Commando/optionnotes.cpp`).
  A new resolution or display mode returns to the old one after 15 seconds without an answer.
- `VolumetricFogQuality` 1-3 reaches the device with `Rhi_Set_Volumetric_Fog_Quality`.
- Test hook: `OPENW3D_CAPTURE_TOUR` (`Commando/menutour.cpp`) opens menus, clicks, changes resolution, HUD scale
  and language, and takes a picture after each step.

## Volumetric smoke (2026-12-09)

Smoke and dust drawn as a lit, ray-marched medium instead of flat sprites (Vulkan with ray tracing;
D3D9 keeps the sprites). Option "Volumetric smoke" on the Enhancements tab (`[Options] VolumetricSmoke`,
default on, applies after a restart), `--volumetric-smoke on|off`, `OPENW3D_SMOKE=0|1`.

- **Which particles.** `ParticleBufferClass::Render_Particles` decides once per buffer from its emitter's
  name (`Is_Smoke_Emitter_Name`: smoke, smk, damage, gas, puff, trail, dust, steam, smolder, ...;
  not rock, wood, glass, foliage, debris, mud, fire, ...), because chunks and leaves share the blend
  modes. `PointGroupClass::Submit_Volume_Particles` then takes alpha-blended (SRC_ALPHA / 1-SRC_ALPHA)
  and "screen" (ONE / 1-SRC_COLOR, colour = opacity) tri / quad points of the world camera, when
  `RhiDevice::WantsVolumeParticles(view)` says the backend renders them (smoke on, RT scene on, world
  pass, the view is the world camera's: the first-person weapon scene keeps sprites). Each particle
  goes to `RhiDevice::AddVolumeParticles` as a world-space sphere (radius 1.2 x size for triangles,
  0.55 x for quads), colour and opacity; its sprite is not drawn. The screen blend is, per channel,
  opacity c over white: such smoke becomes near-white (1 - (max(c) - c)) with opacity 0.55 x max(c) (the
  texels average about half), flagged `Glow` so the march keeps it at least as bright as unlit white
  (it only ever brightened the scene; lit like dark smoke, Volcano's steam vents went grey). Additive effects (fire, sparks,
  muzzle flashes) stay sprites.
- **Rendering** (`vk_smoke.cpp`, `rt_smoke.comp`; in `Rt_End_World` before the volumetric fog, at render
  resolution, at most 1024 particles a frame in a per-slot host buffer read by device address):
  - Prepass, one thread per particle: sun visibility (3 shadow rays around its centre), the other
    particles' optical depth towards the sun and above it (plume self-shadowing, softened), sky
    (global ambient), the level's lights from the light grid and dynamic lights. Light is relative to
    an unshadowed sunlit spot and its brightness only, as for the lit particles, so the authored colours
    stay; dynamic lights (blasts) add their colour.
  - March, per pixel: the view ray is tested against all particles (64-particle chunks in shared
    memory), the nearest 16 are kept, their union (cut at the scene depth) is marched in 32 jittered
    steps. Coverage = sum of opacity x (1-r^2)^2; extinction = sum of the particles' peak extinction
    (a ray through the centre as opaque as the sprite, x `OPENW3D_SMOKE_DENSITY`, 3.5) x a shape eroded
    by a rising world-space value-noise field (3 octaves, `_NOISE_SCALE` 1.1/m, `_COVERAGE` 1.5,
    `_EROSION` 1.0, `_CONTRAST` 0.9). Light per sample: the particles' prepass light, sun side of
    the puffs brighter, sky from above, a second density sample 1.5 m towards the sun for
    self-shadowed detail (softened for light-coloured smoke, a cheap multiple-scattering term),
    forward scattering (`_SUN_G` 0.35). Dark smoke colours are lifted a little
    (colour^0.6 x `_ALBEDO` 0.85) so the shading shows. Composite: scene x transmittance + in-scatter.
  - `OPENW3D_SMOKE_STEPS` (32), `OPENW3D_SMOKE_DEBUG` = 1 sun light, 2 sky + lamps, 3 noise.
    `OPENW3D_RT_LOG` logs the particle count, mean opacity, radius and colour every 30 frames.
  - Cost at 1280x720 with a wreck plume in view: about 0.1 ms GPU.
- **Test hook.** `OPENW3D_CAPTURE_EMITTER=<emitter>` (with `OPENW3D_CAPTURE_EFFECTS`) also places that
  emitter (e.g. `e_dsp_smokebig`, the burning wreck smoke of M01) where the effects go, started.

- **HD effects atlas** (both renderers, through the HD texture pack). All particle effects share
  `e_master01` (512x512). `hdtex/build_fx.py` writes a 2048x2048 `Data/HD/e_master01.dds`: Lanczos +
  unsharp upscale of every cell (no GAN noise on flares, sparks, arcs), and for the fire animation
  (4x4 frames 8-15), the explosion fireballs (8x8 frames 10, 11, 14, 15) and the smoke puffs (6, 7, 17,
  18) new fine structure: band-passed, domain-warped noise modulating brightness and breaking up the
  thin edges (flames stretched upward and scrolling across the animation frames), each cell's mean
  colour and opacity kept. Cell usage by blend mode came from the emitter definitions.

- **Electric arcs** (atlas cells 24-29, `e_electric*`, `e_v-arc*`): skeleton of each original bolt (Zhang-Suen
  thinning of its bright path), redrawn at 4x as a crisp jagged core with two glow layers in the
  original's core and halo colours, the cell's total light kept.
- **All other effect textures** (`build_fx.py` `FX_METHODS`, 71 textures found by `fx_inventory.py`: emitter
  textures and meshes drawn only additive or screen-blended, plus beams and lens flares): flares and
  star-shaped muzzle flashes rebuilt as starbursts; fireballs and flashes upscaled with fine flame
  structure in the mid-tones only (white core and soft halo kept, channel means kept); muzzle smoke by
  detail transfer; electric line textures redrawn; beams, glows, lens flares and running lights by a
  clean upscale. All BC3 with full mips. `build_pack.py` skips these so the GAN upscale doesn't overwrite them.
- **Energy effects stay sprites**: a particle buffer whose mean colour saturation is above 0.6 (the ion
  cannon's cyan glow, Tiberium mists) is not volumetric smoke: it is emissive, lit smoke turned it dark.

## Fire and explosions (2026-12-17)

The additive fireballs and flames of all warm-coloured emitters are volumes instead of flat pictures, explosions throw
sparks, chunks and a low ring of dust, and the air above fire shimmers. Follows HDR (and needs the ray traced scene of
the other passes); `OPENW3D_FIRE=0` turns all of it off, `OPENW3D_FIRE_SHIMMER` (1) scales the shimmer.

- **Which particles** (`ww3d2/fireparticles.cpp`): by emitter name (`Fire_Emitter_Kind`: Tiberium, ion cannon, lasers,
  electricity, sparks, water are never fire) and by the picture: cells of `e_master01`, 8x8 frames 9 to 11 and 13 to 15
  (fireballs), 4x4 frames 8 to 15 (flames). Only the world camera's; the first-person weapon's flash stays a sprite. The
  emitter keeps its timing, place and size; the particle's colour (white, yellow, brown, black) is its heat. Flame
  throwers are a "jet" (blue at the nozzle), muzzle flashes and exhausts fireballs without soot (`Clean`).
- **Rendering** (`fire.glsl` in `rt_smoke.comp`, specialization constant `FIRE`): marched together with the smoke, so each
  hides the other. Fireball: billowing noise that grows with the ball, hot creases between sooty billows, soot lit by the
  scene. Flames: rising noise in world space shared by one emitter's particles. A fresh ball has a yellow-white core that
  shrinks as it cools; soot comes first outside and on top. `fire_color` exceeds 1 only there, keeping red, green and blue in
  step: too much red alone is bleached to pink by the tone mapping. Close to the eye fire is thin and loses the white core, so
  an explosion in the face is not brighter than the sprites were. With `FIRE` the noise comes from a 32^3 table (`FireNoise`).
- **Cost:** when the fire covers more than 30 % of the picture (`Fire_Fills_View`; `OPENW3D_FIRE_HALF` = 0 never, 1
  always), one ray in four is marched into `RtFogHalf` and spread by depth. `OPENW3D_RT_LOG` logs "smoke and fire" times.
- **Smoke** next to it is lit by the fire; explosion smoke drawn with the screen blend is no longer held at full white;
  with `FIRE` lamps light smoke no brighter than lit particles (a white blot near lamps at night).
- **Blasts** (`Combat/blasteffects.cpp` -> `RhiDevice::AddBlast`, `vk_fire.cpp`): up to 1024 sparks and chunks simulated
  on the GPU (`rt_sparks.comp`, one short ray each, they bounce), drawn by `spark.vert` / `.frag`, which also mark the
  fire in the reactive mask. The dust is a low cloud of
  flat puffs under one noise field (kind 4 in `fire.glsl`), in the colour of the ground's surface type and lit like it.
- **Test hook:** `OPENW3D_CAPTURE_BLASTS="first period name,@model,..."` with `OPENW3D_CAPTURE_SEQUENCE`,
  `OPENW3D_CAPTURE_EFFECTS_AT` and `--capture-views` (the first view is the camera): one explosion (or placed emitter)
  after the other.

## Lightning, beams, ion cannon (2026-12-09)

- **Storm lightning** (`backgroundmgr.cpp`, both renderers): the bolt's random walk (a point per 2 m)
  gets three levels of midpoint displacement across it (fixed per bolt), and the main bolt is drawn a
  second time under itself, 5x wider, dimmer and bluish, along the coarse path (a wide line along the
  fine zig-zag fans out into spikes; no glow on the thin branches, where it shows as ribbons). HD
  `lightningbolt.dds` (`build_fx.py`): a white-hot core and a soft bluish falloff, 256x32. The
  previous pack's 256x4 upscale was never visible: the loader reshapes textures beyond 8:1 aspect (and
  an uncompressed HD DDS breaks the lightning too), so HD textures used to hide the sky lightning.
  Test hook: `OPENW3D_CAPTURE_LIGHTNING=<heading degrees>` holds a bolt that way and one opposite at
  their brightest.
- **Capture test hooks for menus and audio:** `OPENW3D_CAPTURE_SAVE=<file in Data/save>` loads a savegame as the
  Load Game menu does; `OPENW3D_CAPTURE_OPEN_MENU="frame enc|obj|map|veh|bld|chr"` opens an in-game menu (`veh`/`bld`/`chr`: that EVA Data Link tab, all entries revealed; `OPENW3D_CAPTURE_EVA_ENTRY=n` shows entry n);
  `OPENW3D_CAPTURE_MENU_KEY="frame vk"` posts WM_KEYDOWN/UP to the window. Sequence lines in capture.txt
  also report dialogs, the sound page, used 2D/3D handles and the OpenAL sources (`WWAudioClass::Debug_Describe`).
- **Menu diagnostics:** `_menu.log` next to the game (at most 4000 lines per run): menus opened and closed,
  Escape key messages (with the auto-repeat flag), mouse button changes while a menu is open, focus changes.
- **Layers, panels, glowing surfaces** (2026-12-16): `SurfaceLayerDraw` recognises a painted second pass by its vertex
  range (each pass has its own indices), so cliffs and ground with blended layers are relit like their neighbours. A small
  mesh with a self-lit panel keeps its painted light as a whole (`RtInstanceRecord::Object`). Emissive surfaces are
  tested with four jittered rays over their area (`surface_visible` in `rt_dynlight.comp`, half axes packed in
  `RtLight::spot`, `spot_cos` -3). The Hourglass power plant's light edge is only slightly softer with it: open.
- **Second round of play testing** (2026-12-16): volumetric fog marches at half resolution (`RtFogHalf`, depth-aware
  upsample), 12 steps, its rays ignore alpha-tested foliage (the M01 intro between pines cost 30 ms a frame).
  Ground detail (`Texture::Detail`, `OPENW3D_GROUND_DETAIL`, part of "Bump maps"): soil and rock repeat their own
  picture finer, concrete, brick and metal get procedural grain, and the world is filtered 16x anisotropic. Grass pixels
  find their ground with a ray straight down (`RT_PRIMARY`). The held weapon takes the hue of the light around it
  (`rt_gi.comp`). The ion cannon strike lights the area (`Add_Strike_Light`), its cyan clouds are drawn twice. Control
  panels aren't relit (`SelfLit`); Small huts have no reverb.
  NaN pixels are dropped in the denoiser, bloom and tone mapping. `hdtex/extra.py` makes the HD textures that
  `build_pack.py` skips by rule (odd sizes, names that sound like effects).
- **Rocks and cliffs** (2026-12-17, `vk_rocks.cpp`, `vk_rockmap.cpp`, `rock.glsl`, `ffp.frag` compiled with `ROCK`; part of "Bump
  maps", `OPENW3D_ROCKS=0` off, `OPENW3D_ROCK_DEPTH` scales it): pictures that show rock by their name (`Rock_Kind`) keep colour and large
  shapes, their smeared parts are sampled coarser, and the same picture plus a computed relief (2048 x 2048, R bedded, G massive, 11 m) is
  laid on in world space from the two best sides, with parallax within 30 m. Smooth normals welded over all rock meshes choose the
  sides (the level meshes come without any). The relief's normal goes out in `ObjectMotion` (rgb, a = 2 + sunlit; `motion.comp` treats
  a > 1.5 as static) for `rt_relight.comp` and `rt_dynlight.comp`. Where soil is blended over rock, the edge follows the relief.
  Rays see the flat triangles and the old picture.
- **First-person shadow** (2026-12-16): the player's hidden body is drawn once more with `RhiTraceMode::SHADOW_ONLY`
  (traced, not rasterised; instance mask 4), the weapon in hand is `VIEW_MODEL` (mask 8) and casts nothing. Rays from
  the eye use `RT_SEEN`, shadow and reflection rays `RT_CASTS` (`rt_common.glsl`).
- **Headlights by day:** `TransientLights::Get_Headlight_Need` (sun + ambient: full below 0.95, none above 1.2) scales
  the beams; the glow keeps 22 % (`VehicleDazzleClass::Set_Lamp_Brightness`).
- **Fixes after play testing** (2026-12-16): textures named water are never tessellated (Smooth silhouettes pulled the
  sea's open edge off the beach); pictures of rock and soil get 0.3 of the bump strength, sand and snow none
  (`Texture::BumpScale`); relighting rolls off below white; with it on, violet baked light on concrete is neutralised
  (`motion_misc.z`); glossy and environment reflections are weaker, blurred on metal and fade with distance;
  `BuildingGameObj::Add_Missing_Terminal_Screen` adds the Nod Refinery terminal's screen that ten shipped maps lack
  (not saved, not networked). Blended things in front (reactive mask, binding 7) and glowing textures are not relit;
  level layers over opaque ground (`OpaqueShapes`) don't count as transparent. The indirect bounce takes at most 35 %
  of a surface's light. Soft particles fade particles only: sorted meshes keep their lighting class
  (`SortingRendererClass::Set_Insert_Lighting`), halo textures are exempt. `hdtex/repair.py` finds and redoes HD textures the upscaler damaged.
  `OPENW3D_SECOND_INSTANCE=1` lets a test run start beside an open game.
- **Grass** (2026-12-16, `vk_grass.cpp`, `grass.vert/.frag`): blades on the prelit level geometry whose texture is in
  `GRASS_TYPES` (by file name; a new grass texture needs a line there). Tufts are planted once per draw, the first time
  it is drawn, thinned by the painted layer weights (vertex alpha), steepness and the texture's greenness, and not under
  floors or slabs (other level geometry up to 0.9 m above). `RhiDevice::OpaqueWorldDone` draws them between the opaque
  meshes and the transparent ones: one instance per tuft of 8 blades, three levels of detail, fewer and wider tufts with
  distance, wind in the vertex shader with motion vectors for the upscalers. Blades are not in the ray tracing scene
  and cast no shadows: their pixels store their height above the ground (`GrassHeight`), and the ray traced passes light
  them like the ground point below (`rt_grass_to_ground`). `RhiDevice::LevelChanged` (level unload) forgets everything. Purely visual: no effect on collision, visibility checks or the network.
- **Trees** (2026-12-17, with the `Grass` option; `OPENW3D_TREES=0` off, `OPENW3D_TREES_LOG`; `vk_trees.cpp`, `tree.vert/.frag`):
  alpha-tested leaf cards, found by texture name (`TREE_TYPES`), are drawn by `Tree_Draw_All` from a fuller mesh made once per draw
  (bent cards, turned and smaller copies inside the old outline; on tall bushes only above a soldier's head). The tree's sway is a shear matrix shared
  by leaves, trunk (`TreeSway`) and the ray traced scene; branch and leaf movement is in the vertex shader only. Leaf pixels store
  minus the sun's share of their light in `GrassHeight` (`rt_leaf`); `rt_lighting.comp` takes it away where the sun is blocked. Visual only.
- **Traces** (2026-12-24, with the `Bump maps` option; `OPENW3D_TRACES=0` off; `Combat/traces.cpp`, `vk_traces.cpp`,
  `vk_tracetextures.cpp`, `trace.vert/.frag`): tyre and tank tracks on soft ground (sand, dirt, mud, grass, snow; faint on flat "rock"
  gravel and "ice"; on hard ground only rubber when a wheel slides), footprints of soldiers on soft ground, scorch marks of explosions
  (with embers for 16 s), bullet holes by material (stone, metal, wood, soil; glass, tiberium, doors and lifts keep the old decals).
  `RhiDevice::AddTrace` takes a piece between two cross-sections (a track's last piece grows with the wheel); after the opaque world
  and the grass, `trace.vert` draws a thin box per mark and `trace.frag` finds the surface in it from the depth buffer and multiplies
  the picture (2 x source x destination) before the relighting, so marks take the light, shadow and fog of what is under them and
  cross mesh borders. Not on things that move: draws of dynamic objects that have moved (and skins) write 0.75 into the object
  motion's alpha (`vs_flags.w`). Pictures made at start (4 x 4 tiles of 256: normal, colour factor, cover). Rings of 1024 track
  pieces, 256 footprints, 64 scorch marks, 384 holes: the oldest fades and makes room. Grass is pressed flat under tracks
  (`grass.vert` binding 2: 512 x 512 texels of 0.5 m repeating every 256 m; rises again over two minutes). Test hook
  `OPENW3D_TRACE_TEST` (see `traces.cpp`). Visual only: nothing saved or sent.
- **Tiberium** (2026-12-16, with the `Grass` option; `vk_grass.cpp` `Tib_*`, `tiberium.vert/.frag`, `tibmist.vert/.frag`,
  `crystal.glsl`, `cracks.glsl`, `ffp.frag` `Cracked_Soil` / `Crystal_Mesh`): ground whose texture is `l03_tibgrnd` becomes dry,
  cracked soil made of the picture around the field (`Tib_Find_Soils`: the layer under its blended rim or the level ground beside its
  open edges; fallback neutral brown), a little darker, with crystal rosettes of up to 1 m (`Tib_Rebuild`: a jittered 1.9 m grid,
  none under roads and floors, thinner towards the edge), pools of light round their feet, the cracks there wide, deep and lit from inside, thin mist and sparkles.
  All pieces of ground seen are kept; a new one rebuilds the clusters and `TibMap` (256 x 256 cells, wrapping: each cell's cluster
  and how much the ground there belongs to the field), which the ground shader reads, so light and crystals always agree. The nearest
  64 clusters are emissive lights. `ShardDistance` shrinks above 160000 triangles. The level's own crystal meshes (`l03_tibcrys`,
  `tiber_02`, `tiber_03`) get the same faceted shading. `l01-tibgrnd` (the meteorite on Complex) grows crystals but stays rock; liquid
  tiberium (`l01-tib-water1`, `shp_tib-spill`) is untouched. Visual only.
- **Headlights** (2026-12-16): the shipped `dazzle.ini` has `REN_HEADLIGHT` / `REN_BRAKELIGHT` black, i.e. off;
  `dazzle.cpp` gives them colours. Vehicles with the engine on also cast one ray traced beam from between their
  HEADLIGHT bones (`VehicleGameObj::Update_Headlight_Beam`, `TransientLights::Add_Headlight`; needs the "Weapon
  lights" option), strong at night, faint by day; at most the 10 nearest. Dazzles shine along their bone's z axis.
- **Soft particles and dazzles:** soft particles used to fade out every light glow (dazzle, lens flare, sun glare),
  because those draws look like particles. Draws with depth function ALWAYS are now left alone.
- **Cabin drivers** (2026-12-16): a model with a `V_DRIVERSEAT` mesh has see-through windows. Its occupants are shown,
  and a cosmetic soldier sits at the wheel while it drives with nobody inside (missions, cutscenes):
  `PhysicalGameObj::Update_Cabin_Driver`. The pose `S_A_HUMAN.H_A_V10A` never shipped; `drivepose.py` writes it.
- **Loading textures** without a thumbnail show plain grey instead of the "missing texture" image.
- Test hook `OPENW3D_CAPTURE_VEHICLE_ENTER=1`: the player gets into the test vehicle at frame 60.
- **32-bit indices** (2026-12-16): triangle indices (`TriIndex`), index and vertex buffer counts, draw
  parameters and the transparency sorter are 32 bit; index buffers are `D3DFMT_INDEX32`. Before, a mesh with
  more than 65535 indices or vertices overran its buffer and crashed. Tested with a 72123-vertex mesh on
  Vulkan. Bone links stay 16 bit (file format).
- **Find hook:** `OPENW3D_CAPTURE_FIND=<part of a preset name>` logs the matching game objects
  (`found <preset> at x y z`) and adds close-ups of the first four (`find<N>_a/_b`), with generated
  views or a views file. `OPENW3D_CAPTURE_FIND_MOVE="x y z"` moves the first one found there first
  (e.g. a mission character into a building it only walks into later).
- **Test vehicle hook:** `OPENW3D_CAPTURE_VEHICLE="<preset> [metres per frame] [turret degrees per frame]"` spawns a
  real vehicle game object in front of the camera (same placement as `OPENW3D_CAPTURE_MODELS`, which may be unset).
  In sequence mode it slides forward and aims its turret round with `Set_Targeting`, for checking tread scrolling
  and turret/barrel bones of replaced vehicle models. The manifest lists its tread meshes and whether they scroll.
- **Audio file log:** `OPENW3D_AUDIO_LOG=1` appends each sound file to `_audio.log` the first time it
  loads, with the file or archive it came from.
- **Capture test hook** `OPENW3D_CAPTURE_MODELS=<model>[,...]`: bare models in a row in front of the
  camera (`_DIST`, `_SPACING`, `_YAW`); `OPENW3D_CAPTURE_MODELS_AT="x y deg"` moves the player there first.
- **Sounds after a menu** (2026-12-10): a menu pauses the level's sounds (handles freed) and resumes them;
  resume now allocates a handle only for sounds that had one when paused. Before, every inaudible
  (distance-culled) sound got one, all 16 2D and 3D OpenAL sources were taken by silent sounds, and no
  new sound played until one freed up.
- **Capture test hooks** `OPENW3D_CAPTURE_CAMPAIGN=<difficulty>` starts the campaign as the difficulty menu does
  (movies skipped; the first mission's intro cutscene runs), and `OPENW3D_CAPTURE_SEQUENCE="start count step"`
  captures seq_000.tga… with the game's own camera while game time runs.
- **Capture test hook** `OPENW3D_CAPTURE_DOLLY="dx dy dz"`: the camera moves that many metres per frame
  through the preroll and the captured frame (arriving at the view), for testing a moving camera.
- **Capture test hook** `OPENW3D_CAPTURE_OBJECT=<preset>[,<preset>…]`: game objects (e.g. `GDI_Medium_Tank`,
  `GDI_Humm-vee_destroyed`, with their own lighting) 9 m apart along x from the effects spot.
- **Weapon beams** (Obelisk of Light, laser rifles, PIC, railgun; `bullet.cpp` `BeamLineClass`): three
  passes, a 3x wide soft glow in the beam colour, the authored strands, a 0.3x white-hot core
  (straight beams only). The glow and core use a 64x8 cross-section made at run time, so they are the
  same with or without HD textures. Test hook: `OPENW3D_CAPTURE_BEAM=<ammo>` (e.g. `Ammo_Obelisk`) fires
  that ammo's beam from 20 m west and 15 m up to the effects spot.
- **Ion cannon strike** (`xg_ionc_part1`, `XG_AG_IonC_P1`): HD `19_bmflare1/2` (starbursts: resampled
  in polar coordinates, rays sharpened along the angle, thin rays added) and `19_bmflare3` (the beam
  streak: the source's profiles with a crisp core), colour by luminance from the originals. Test hook:
  `OPENW3D_CAPTURE_EMITTER_ANIM=<anim>@<frame>` holds the test emitter's model at that animation frame
  (e.g. `XG_AG_IonC_P1` with `XG_IONC_PART1.XG_IONC_PART1@250`).

## Sky and weather

`vk_weather.cpp` (backend), `Combat/skyweather.cpp` (the game's side: `RhiDevice::SetWeather` once per frame). Only looks:
nothing is saved, sent or used by the game.

- **Clouds** (Volumetric Fog option, `OPENW3D_CLOUDS=0`): of the engine's two scrolling "CloudLayer.tga" draws the first is
  left out, the second shaded by `sky_clouds.glsl` (`fall[0].x` = 7): nine steps through a layer 420 m up, each with a look
  towards the sun, in the level's sky colours, cover and gloominess. Gloomy levels are drawn fully overcast, with banks,
  dark bellies and lighter gaps. The sun's disc (`fall[0].x` = 8) and its dazzle dim behind clouds (`GetSunThroughClouds`).
- **One cloud field** (`clouds.glsl`, over a 512 x 512 noise picture made at start) serves the sky, the shadows and that CPU
  test: change all three together. It drifts with the level's wind.
- **`rt_weather.comp`** runs after the lighting passes and before water and reflections, so it does not depend on which of them
  are on. Cloud shadows take away the sun's share of a pixel's light where a ray reaches the sun (`OPENW3D_CLOUD_SHADOWS`, 0.62).
- **Wet ground** (Water option, `OPENW3D_WET=0`): follows the rain's density; soaks in seconds, puddles need about half a
  minute, both dry in a minute or two. Puddles are hollows of a noise on level ground, not in grass: the ground below is
  smoothed, they mirror by viewing angle (at most 60 %) and show rings. Snow and ash wet nothing.
- **Shelter**: a 128 x 128 map of 0.75 m cells around the camera holds what rain hits, from the game's own collision rays (up
  to about 230 a frame). The ray tracing scene forgets roofs that were not drawn for a while; it is only asked further away.
- Its own pipeline layout: set 0 bindings 0-4, 6, 7 as the other passes (4: cloud noise) and 8 (storage buffer); set 1 shared.
- Tests: `OPENW3D_CAPTURE_RAIN=<density>`, `OPENW3D_CAPTURE_CLOUDS="cover gloom"`, `OPENW3D_WEATHER_LOG=1` (`_weather.log`),
  `OPENW3D_WEATHER_DEBUG=1` (red cloud shadow, green wet, blue puddle).

## Verification

`tests/render/rendiff.py` against `captures/baseline_d3d9_v2/<map>` (5 maps × 8 views).
- They were recorded with the match clock pinned.
- A second run is pixel-identical on all 40 images, so the capture is deterministic.
- They replace `baseline_d3d9`, which was recorded from the renderer before the RHI change. It
  differs from v2 only in the clock text. Every step must
yield **0.000 mean error** on D3D9. Vulkan (Phase 2) will be judged by the same harness with
tolerances.
