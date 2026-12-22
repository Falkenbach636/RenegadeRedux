# Renegade Redux

A modified version of the Command & Conquer: Renegade engine with a new Vulkan renderer, ray traced lighting and many visual upgrades. It is based on [OpenW3D](https://github.com/w3dhub/OpenW3D), which continues the [source code released by Electronic Arts](https://github.com/electronicarts/CnC_Renegade).

**This is a modified version. It is not made, endorsed or supported by Electronic Arts, and it is not an official OpenW3D release.**

**You need your own copy of C&C Renegade.** This repository and the setup contain no game data. The setup copies what it needs from your installation, which stays untouched.

## Install

1. Install C&C Renegade, for example from the [C&C Ultimate Collection on Steam](https://store.steampowered.com/bundle/39394/Command__Conquer_The_Ultimate_Collection/).
2. Download `OpenW3D-Setup.exe` from the Releases page and run it.
3. Choose your Renegade folder and a new, empty target folder.
4. Optional: let the setup make the HD textures. They are created on your PC from your own game files, which takes a while.

Tested with the Steam version (1.037). Other versions may work; the setup warns you about them.

### Requirements

- 64-bit Windows
- A graphics card with Vulkan 1.3. Ray traced lighting also needs hardware ray tracing (Vulkan ray query).
- About 4.5 GB of free disk space with HD textures

NVIDIA DLSS and AMD FSR are optional. They are not part of this repository or the setup: if you choose them, the setup shows the vendor's licence and downloads the files from NVIDIA or AMD. Otherwise the game uses its own upscaler.

## What is new

- Vulkan renderer, 64-bit, replacing Direct3D
- Ray traced shadows, ambient occlusion, reflections and indirect light, and relighting of the original levels
- HDR and bloom, temporal upscaling, volumetric fog and smoke
- Grass, fuller trees with wind, tiberium crystals on cracked ground, rock relief
- Water, waterfalls, moving clouds, rain with puddles
- Volumetric explosions and fire, vehicle headlights
- HD textures and material maps made from your own game files

Every upgrade can be switched off under Options > Configuration > Enhancements.

## Known issues

- A hard light edge remains on a wall in the GDI Power Plant on C&C_Hourglass.
- Some tiberium fields end in a straight line of light (C&C_Canyon, mission 1).
- The new effects have had little testing in multiplayer.

## Build

Tested with Visual Studio 2022 (x64) and [vcpkg](https://vcpkg.io). The dependencies are listed in [vcpkg.json](vcpkg.json).

```
cmake --preset win -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DW3D_TOOLS=OFF -DW3D_BUILD_OPTION_FFMPEG=ON -DW3D_BUILD_OPTION_OPENAL=ON -DW3D_BUILD_OPTION_MILES=OFF
cmake --build --preset win
```

Optional: `-DW3D_STREAMLINE_DIR=<Streamline SDK>` for DLSS and Reflex, `-DW3D_FIDELITYFX_DIR=<FidelityFX SDK>` for FSR.

- The renderer's design: [docs/RHI_DESIGN.md](docs/RHI_DESIGN.md)
- The setup and the HD texture generator: [setup/](setup/)
- Tests: [tests/README.md](tests/README.md)

## Credits

- Westwood Studios and Electronic Arts: C&C Renegade and its source code
- The [OpenW3D](https://github.com/w3dhub/OpenW3D) contributors and W3D Hub: the project this version builds on
- Real-ESRGAN, FFmpeg, OpenAL Soft, {fmt}, volk, Vulkan Memory Allocator and the other libraries used

Large parts of the new code were written with the help of an AI assistant (Claude).

## License

GPL v3 with additional terms from Electronic Arts, see [LICENSE.md](LICENSE.md). All trademarks belong to their respective owners.
