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

The setup is in English and German. It starts in the language of Windows, and you can choose the other one.

### Update

Download the new `OpenW3D-Setup.exe` and run it. It finds your installation and offers to update it. If it does not, choose your game folder as the target folder. Close the game first.

An update replaces only the program files. These stay as they are:

- settings, key bindings, savegames and screenshots (one exception when you update version 0.1.0: a HUD scale of 100 % becomes automatic)
- the copied Renegade files and everything you added to the folder yourself
- the HD textures (they are made again only if a new version makes better ones)
- the DLSS and FSR files you have already downloaded

If you cancel an update, you still have the version you had before.

### Uninstall

Use the list of apps in Windows. The uninstaller asks whether to keep your savegames and settings. If you keep them, you can later install into the same folder and use them again. If you have several installations, the list shows the newest one; start `unins000.exe` in the folder of another one to remove that.

### Requirements

- 64-bit Windows
- A graphics card with Vulkan 1.3. Ray traced lighting also needs hardware ray tracing (Vulkan ray query).
- About 4.5 GB of free disk space with HD textures

One player reports it running with Proton on Linux; not tested by us.

NVIDIA DLSS and AMD FSR are optional. They are not part of this repository or the setup: if you choose them, the setup shows the vendor's licence and downloads the files from NVIDIA or AMD. Otherwise the game uses its own upscaler.

## New in version 0.2.1
- Fixed: a crash on 4K screens as soon as Options or Load Game was opened, and a crash at the start on screens with more than about 3000 lines.
- Fixed: values set by hand in `openw3d.ini`, such as a frame limit of 90, were replaced when the Enhancements tab was opened and closed.
- Fixed: walls of the previous level stayed in the ray traced lighting for some seconds after a level change.
- Fixed: a small memory leak with every movie.
- If the graphics driver is reset, the game now shows a message and quits instead of running on with a frozen picture.
- Damaged picture files (TGA) and archives (MIX) are refused instead of crashing the game.
- More reliable ray tracing when the graphics memory is full.

## New in version 0.2.0

- Ray traced lighting and volumetric fog are much faster. On an RTX 5080 at 2560 x 1440 with DLSS, the intro of mission 1 now runs at about 160 instead of 64 fps with everything on; places that were fast before gain less. The volumetric fog has quality levels.
- Vehicles leave tyre and track marks on soft ground, soldiers leave footprints, explosions leave scorch marks, and bullet holes depend on the material.
- The picture has the right proportions on every screen shape. Until now, 16:9 showed the 4:3 picture stretched by a third. If you prefer the old picture, set the FOV to "Original".
- Menus and HUD are undistorted on screens from 4:3 to 32:9.
- The HUD now scales with your screen; you can set 100 % again under Options > Configuration > Enhancements.
- You can choose English, German or French for the game's texts on the Video tab of the options. It applies at once. The voices stay in the language of your own Renegade installation.
- Options that need a restart are marked with a *, and the game reminds you when you changed one.
- Texture filter and lighting mode can be changed in the game (Performance tab, Expert mode).
- The weapon in your hands keeps its size with a large FOV; before, the arms floated in the picture.
- Floors and roads are sharper at a distance.
- New installations start in the resolution of your monitor. Version 0.1.0 started at 800 x 600: if you never changed that, choose your resolution under Options > Configuration > Video.
- Fixed: multiplayer clients crashed as soon as two or more players or vehicles were in view.
- Fixed: black patches on some surfaces at a distance with HD textures; the update repairs existing HD textures in a few seconds.
- Also fixed: a crash when quitting from the Configuration screen, a misplaced ammunition counter and a stretched reticle on wide screens, a HUD scale that only applied in part, and several smaller faults.
- The setup can update an existing installation and keeps your settings, savegames and HD textures.
- The setup is available in German.
- The uninstaller can keep your savegames and settings.

## What Renegade Redux adds

- Vulkan renderer, 64-bit, replacing Direct3D
- Ray traced shadows, ambient occlusion, reflections and indirect light, and relighting of the original levels
- HDR and bloom, temporal upscaling, volumetric fog and smoke
- Grass, fuller trees with wind, tiberium crystals on cracked ground, rock relief
- Water, waterfalls, moving clouds, rain with puddles
- Volumetric explosions and fire, vehicle headlights
- HD textures and material maps made from your own game files

Every upgrade can be switched off under Options > Configuration > Enhancements.

## If the game runs too slowly

All of this is under Options > Configuration > Enhancements. Most changes there need a restart of the game; the options with a * say so.

1. **Upscaler and render scale:** a lower render scale helps most when the graphics card is the limit, above all at high resolutions. DLSS and FSR need the files that the setup can download.
2. **Ray tracing:** switch off the parts one by one, or all of them.
3. **Volumetric fog:** choose a lower quality or switch it off.
4. **HD textures** need more graphics memory.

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
