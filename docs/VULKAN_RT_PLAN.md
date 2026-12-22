# Renegade → Vulkan + Ray Tracing + DLSS: assessment and roadmap

Based on a survey of `electronicarts/CnC_Renegade` @ `3e00c3a`, re-checked against
**OpenW3D @ `eecdc1af`**, which is the base for this work.

## 0. Status (2026-12-07)

- **OpenW3D builds** on Windows x64 with VS 2022 (MSVC 14.44), using CMake preset `win` with
  `-DW3D_TOOLS=OFF`. No vcpkg is needed for this preset (Bink/Miles stubs, the min DX9 SDK and GameSpy are
  fetched automatically). Outputs: `build/win/Release/renegade.exe`, `renegadeserver.exe`, tests.
- Two local fixes were needed because this VS install has no ATL/MFC components:
  - `Code/WWOnline/atlbase_compat.h`: use the built-in `CComPtr` fallback when `<atlbase.h>` is missing.
  - `Code/Launcher/launcher1.rc`: `afxres.h` → `winres.h`.
  Installing "C++ ATL" and "C++ MFC" in the VS Installer instead also works.
- **The renderer is now Direct3D 9** (`IDirect3DDevice9`), but still **fixed-function** and still behind
  `DX8Wrapper` (the class name was kept). Everything in sections 1–2 below still applies; just read "DX8" as
  "D3D9 fixed-function". OpenW3D also has a DXVK path for Linux (`cmake/dx9.cmake`), i.e. D3D9→Vulkan
  translation. That's useful as a reference, but not the native renderer we're after.
- **Runs (2026-12-08):** main menu and a Multiplayer Practice (skirmish) map load and render on the x64
  D3D9 build. Screenshot: `screenshots/phase0_d3d9_skirmish.jpg` (outside the repo).
  - Run folder `gamerun/` (outside the repo) is a copy of the Steam install's `Data/`, fonts and
    configs, plus our build's exe/DLLs. The Steam folder is never modified. Start with
    `gamerun/Start-OpenW3D.cmd` (passes `--ini openw3d.ini`; settings live in that INI, not the registry).
  - **No Steam needed:** neither the Steam `Game.exe`/`Renegade.exe` nor OpenW3D imports or calls the
    Steam API. Steam only delivers the data files.
  - INI set to `Windowed=1`, 1920×1080. In fullscreen the window minimises when it loses focus.
  - Menu mouse input is DirectInput (relative), so automation should use keyboard navigation
    (arrows/Enter/Esc).
- **Audio + video (2026-12-08):** working with the local preset `win-av` (`CMakeUserPresets.json`,
  gitignored): inherits `win`, FFmpeg + OpenAL on, Miles/Bink stubs off, tools off, vcpkg in classic mode
  (`VCPKG_MANIFEST_MODE=OFF`) so the manifest doesn't pull in Qt. Output: `build/win-av/Release/`.
  Verified: intro `.BIK` movies play via FFmpeg's Bink decoder, and the game has its own Windows audio session
  with signal during the movies and the menu music (measured with a peak meter, not by ear).
  - vcpkg lives at `../vcpkg` (next to this repo), on **current master**, not OpenW3D's pinned
    baseline: that baseline's MSYS2 packages now 404 on every mirror. So: **FFmpeg 9.1** (pin: 7.1) and
    **OpenAL Soft 1.25.2**. OpenW3D compiled against FFmpeg 9.1 with no changes (it only uses modern APIs).
  - The FFmpeg port refuses paths with spaces, and its configure script splits linker paths at spaces.
    So vcpkg runs through a junction **`D:\vcpkg-renegade` → `../vcpkg`**, with `--x-buildtrees-root` /
    `--x-packages-root` in a space-free temp dir. The preset's toolchain path uses the junction as well.
    Install command:
    `vcpkg install "ffmpeg[core,avcodec,avformat,swresample,swscale]" openal-soft --triplet x64-windows`
  - Runtime DLLs in `gamerun/`: `avcodec-63`, `avformat-63`, `avutil-61`, `swresample-7`,
    `swscale-10`, `OpenAL32`, `fmt`. The stub `mss32.dll`/`binkw32.dll` were removed.

## 1. What the code looks like

| Fact | Measured | Why it matters |
|---|---|---|
| Renderer | `Code/ww3d2/`: 235 files, ~117k lines | The whole engine, not just the API layer |
| API layer | `dx8wrapper.cpp/.h` (~4.5k lines), `dx8renderer.cpp` (2.1k), `dx8vertexbuffer`, `dx8indexbuffer`, `dx8caps`, `texture*.cpp` | The seam to cut along |
| Shader model | **No programmable shaders.** No `CreateVertexShader`/`CreatePixelShader` anywhere | Everything is fixed-function, so we write all shaders ourselves |
| Material state | `ShaderClass` (`shader.h`): a packed bitfield (depth, blend, fog, primary/secondary gradient, detail colour/alpha func, alpha test, cull) plus `VertexMaterialClass` | Good news: a small, enumerable state space that maps well to an "uber-shader + permutation key" |
| Fixed-function usage | 26 `D3DTOP_*` ops incl. `BUMPENVMAP`, `DOTPRODUCT3`, `MULTIPLYADD`; texgen (`TCI_CAMERASPACE*`), texture transforms, vertex fog, 8 lights | Must all be emulated in GLSL/HLSL |
| D3D outside ww3d2 | `wwphys/` (projectors/shadows, terrain patches, static anim), `Combat/backgroundmgr.cpp` (sky, 43 refs), `Combat/WeatherMgr.cpp`, `Commando/` UI, console and config dialogs | ~18 files to port by hand, besides the wrapper |
| Frame loop | `WW3D::Begin_Render` → `WW3D::Render(scene, cam)` → `Flush()` → `End_Render` (`ww3d.cpp:779-1003`), called from `Commando/gamemode.cpp`, `combatgmode.cpp` | One clear place for the RT and DLSS passes |
| Lighting | Baked vertex colours / pre-lit (`lightsolve.cpp`, Lightscape-generated) + few dynamic DX8 lights | RT has to replace or blend with baked lighting |
| Missing SDKs | EA tree: DirectX 8, Miles6, NvDXTLib, Lightscape, Umbra, GameSpy, SafeDisk. **OpenW3D: all solved** (stubs, SDL3/OpenAL/FFmpeg options, open GameSpy) | — |
| Toolchain | EA tree: VC6 `.dsw/.dsp`. **OpenW3D: CMake, C++20, x64, MSVC/MinGW/Linux** | — |

## 2. Target architecture

```
Game code (Combat / Commando / wwphys)
        │  (unchanged API: WW3D::Render, RenderObjClass, ShaderClass, TextureClass…)
        ▼
ww3d2 renderer  ──►  RHI (new, thin)  ──►  Vulkan backend (vk 1.3, dynamic rendering, VMA)
                                       └─►  DX8 backend (kept during migration for A/B comparison)
```

1. **RHI layer** replaces `DX8Wrapper` internals but keeps its public shape (`Set_Shader`, `Set_Texture`,
   `Set_Transform`, `Draw_Triangles`…). Callers mostly stay untouched; `Set_DX8_*` raw calls in
   wwphys/Combat get rewritten to RHI calls.
2. **Fixed-function emulation:** one uber-shader. `ShaderClass` bits + texture-stage ops + vertex-material
   flags → a 64-bit permutation key → cached `VkPipeline`. Push constants carry the matrices; a per-frame UBO
   holds lights and fog.
3. **Resources:** `VertexBufferClass`/`IndexBufferClass` → `VkBuffer` via VMA. Dynamic VB/IB → per-frame
   ring buffers. `TextureClass` → `VkImage` with BC1–3 DDS loading, replacing NvDXTLib.
4. **Ray tracing (hybrid, not full path tracing at first):**
   - BLAS per static mesh model (`MeshModelClass`), built at level load. Skinned meshes: a compute skinning
     pass writes deformed vertices, followed by a BLAS refit each frame. Skinning is CPU-side today and must
     move to GPU.
   - TLAS rebuilt each frame from the visible render objects.
   - Phase A: RT shadows (sun + dynamic lights) and RT ambient occlusion, layered on the existing baked vertex
     lighting. Looks like Renegade, only better.
   - Phase B: RT reflections (water, glass, vehicles; replaces `TCI_CAMERASPACEREFLECTIONVECTOR` env maps).
   - Phase C (optional): RT global illumination (ReSTIR GI) replacing baked lighting. This **requires a material
     pass** (albedo with baked lighting removed, roughness/metal), otherwise the result looks flat or wrong.
   - Alpha-tested foliage/fences use any-hit shaders or opacity micromaps.
5. **DLSS via NVIDIA Streamline:** needs jittered projection, **per-pixel motion vectors** (none exist
   today: store previous-frame world matrices per render object and previous bone transforms), depth,
   exposure, and a HUD-less colour buffer. That means splitting 2D/HUD (`render2d*.cpp`, wwui) into a pass
   after the upscale. DLSS Ray Reconstruction replaces our denoisers for RT effects. Add FSR as a fallback
   for non-NVIDIA cards, which uses the same inputs.

## 3. Roadmap

| Phase | Work | Rough effort (1 experienced dev) | Done when |
|---|---|---|---|
| 0. Build | ✅ OpenW3D x64 build boots and loads a skirmish map on D3D9, with audio (OpenAL) and video (FFmpeg) | done | Game boots, loads a map and plays on the original D3D9 renderer |
| 1. RHI | ✅ Interface + D3D9 backend done, engine fully on `RhiDevice`, pixel-identical on 5 maps (see `RHI_DESIGN.md`). The last D3DX math calls are replaced (bit-identical). Tools build with `W3D_TOOLS=ON` except the MFC ones (W3DView, WWConfig, LevelEdit, MixViewer, wdump, W3DShellExt), which need Visual Studio's MFC component to compile-check (not needed: decision 2026-12-09) | 3–5 weeks | No `IDirect3D*` use outside the D3D9 backend |
| 2. Vulkan raster | ✅ Native Vulkan 1.3 backend behind the RHI (`--rhi vulkan`): fixed-function uber-shader, passes the diff harness on all 5 maps (worst mean error 0.058/255, see `RHI_DESIGN.md`). Borderless fullscreen on the window's monitor, gamma ramp as a shader pass, signed bump formats; 0.4–1.5 ms of game work per frame at 720p with all RT and DLSS (presentation-bound at the display rate). Not done: exclusive fullscreen with mode changes. Planned scope: device/swapchain, buffers, textures, uber-shader for all `ShaderClass`/TSS combos, fog, lights, render targets, 2D/UI, Bink video | 2–4 months | Pixel-comparable to DX8 on all maps (screenshot diff harness) |
| 3. DLSS | ✅ Done: HUD separation (`SetRenderPhase`), render scale, Halton jitter, camera motion vectors, built-in TAAU fallback, **DLSS SR via Streamline 2.14 and FSR 3.1 via FidelityFX 2.4** (`--upscaler dlss|fsr`, see `RHI_DESIGN.md`). per-object motion vectors (rigid meshes) and per-vertex skin motion, reactive mask (DLSS, FSR, TAAU), camera-cut resets, Upscaler / Render scale in the Video options. DLSS Frame Generation dropped (decision 2026-12-08: not needed) | 4–6 weeks | DLSS SR selectable in options |
| 4. RT shadows + AO | ✅ Done (2026-12-08): BLAS/TLAS from the world pass's draws (static cached, skins per frame, prelit instances kept 600 frames), soft sun shadows that respect the baked lighting, ray traced AO, a-trous denoise + upscaler accumulation, any-hit alpha test, Video options and `--rt-shadows/--rt-ao`; 0.5–1 ms at 720p on an RTX 5080 (see `RHI_DESIGN.md`). DLSS Ray Reconstruction not used (needs G-buffer inputs the FFP does not have) | 2–3 months | Shadows/AO toggles, stable at 60+ fps with DLSS |
| 5. RT reflections | ✅ Done (2026-12-08): per-instance materials for hit shading, water and environment-mapped surfaces found from the draws, screen-space hit shading with material fallback, Fresnel blend, `--rt-reflections`; glossy floors/metal/glass from texture names (Phase 6 material pass) | 1–2 months | Reflections toggle |
| 6. RT GI (optional) | ✅ Without new art (2026-12-08): ray traced indirect light on dynamic objects, local light shadows from all of the level's static lights (light grid + ReSTIR-style reservoirs with temporal reuse), glossy material pass from texture names. Larger effort done (2026-12-09): ray traced relighting of prelit level geometry (sun, level lights, one bounce, exposure-matched to the bake) with surface detail generated from the textures. Open, needs art: real albedo/roughness maps, light conversion from Lightscape data | 3–6 months + art | |

Realistic total for phases 0–5: **~9–14 months for one strong graphics programmer**, less with OpenW3D
and a small team.

## 4. Risks

- **Multiplayer compatibility:** rendering changes don't touch netcode, but an x64/compiler port can change
  float behaviour. Keep a 32-bit build to play with 1.037/TT servers, or accept a separate player pool.
- **Old art under RT:** vertex-lit low-poly assets with baked lighting in textures look odd under physically
  based lighting. Phases A/B (additive RT) are safe; Phase C needs art work.
- **Licensing:** this code is GPLv3. Streamline/DLSS is under NVIDIA's proprietary licence. A private build is
  fine. **Get legal clarity before distributing binaries.** (FSR is MIT and has no such issue.)
- **Hardware:** RT needs `VK_KHR_ray_query` / `VK_KHR_acceleration_structure` (RTX 20+, RX 6000+, Arc).
  Keep the raster path as a fallback.

## 5. Immediate next steps

1. ~~Decide on the base~~ → OpenW3D. ~~Modern build~~ ✅
2. ~~Install the game and confirm a map plays~~ ✅
3. ~~Screenshot-diff harness~~ ✅
   - Start with `renegade.exe --capture-map <map.mix> --capture-out <dir>`. It loads the map as a
     practice game, steps time in fixed ticks and captures 8 views (4 overviews, 4 from the spawn point).
   - It writes TGAs and `capture.txt`, then leaves the game the normal way, with exit code 0.
   - `tests/render/rendiff.py` compares two capture folders.
   - Two runs are pixel-identical.
4. ~~Start Phase 1~~ ✅ RHI with D3D9 backend in place, verified pixel-exact (`docs/RHI_DESIGN.md`).
   ~~Next: the Vulkan backend (Phase 2)~~ ✅ (2026-12-08) Native Vulkan backend (`rhi/vulkan/`,
   `--rhi vulkan`) passes the screenshot harness on all 5 maps × 8 views against D3D9.
6. Phase 3 ✅ (core): world/HUD split, `--render-scale`, jitter, camera motion vectors, a built-in
   TAAU, and DLSS (Streamline) and FSR (FidelityFX) behind `--upscaler taau|dlss|fsr`. On C&C_Field
   at 0.5 scale, DLSS beats bilinear and TAAU against native. Per-object and per-vertex skin
   motion vectors, reactive masks and the Video-options entry are in too. Frame Generation was
   dropped (2026-12-08: not needed).
7. Phase 4 ✅ (2026-12-08): ray traced sun shadows and AO on top of the baked lighting, with the
   alpha test, a denoiser and Video options (`RHI_DESIGN.md`, "Ray tracing scene").
8. Phase 5 (2026-12-08): RT reflections. Per-instance materials (texture, UVs, vertex colours) for hit
   shading; water planes and multi-pass environment-mapped surfaces found from the draws; one mirror ray
   per reflective pixel, shaded from the screen where the hit is visible, else from its material; sky from
   the screen or the fog colour; Fresnel blend; Video option / `--rt-reflections` (`RHI_DESIGN.md`).
9. Phase 6 (started 2026-12-08), first step without art: ray traced indirect lighting replacing the FFP
   ambient term of dynamically lit objects (`RHI_DESIGN.md`, "Indirect lighting"). Still open: indirect
   light on prelit level geometry from dynamic objects and lights, ReSTIR for many lights, a material
   pass (albedo/roughness) and light conversion from W3D/Lightscape data.
   Second step (2026-12-08): local light shadows. The engine reports the sources behind its per-object
   directional lights (`SetLightSources`), and dynamic casters shadow the level's point/spot lights on
   prelit surfaces. Lights are picked per sample in proportion to their contribution (groundwork for
   ReSTIR).
   Third step (2026-12-08): scene lights and ReSTIR. All enabled static lights of the level go to the
   device (`SetSceneLights`), binned into a 4 m light grid (32 per cell); each pixel keeps a reservoir
   that is reused from the previous frame. Then the material pass: glossy reflections on metal, glass
   and polished floors, classified from texture names.
   Phase 1 and 2 leftovers closed the same day: D3DX math replaced (bit-identical), Vulkan gamma ramp,
   borderless fullscreen, bump formats, performance check (`RHI_DESIGN.md`, "Later additions").
   Fourth step (2026-12-09): level relighting. Prelit surfaces get ray traced light (sun, the level's
   lights with shadow rays, one bounce) that replaces the baked vertex light by luminance ratio, with
   the overall brightness matched to the bake; generated material maps (texture luminance as height)
   add surface relief to it. Option "Ray traced level lighting" / `--rt-relight` (`RHI_DESIGN.md`,
   "Level relighting").
5. Keep the work on a branch of a GitHub fork of OpenW3D, so upstream changes can be merged in regularly.

## 6. Higher-quality assets

Only self-made or openly licensed assets, or ones generated on the player's PC from their own game files
(HD textures, see `setup/hd`).
