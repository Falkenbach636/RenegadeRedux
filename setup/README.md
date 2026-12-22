# Setup

`installer/build.py` makes `OpenW3D-Setup.exe`, which builds the game from the player's own C&C Renegade installation.

**The setup contains no game data.** The original files are copied from the player's installation, and everything made
from them (HD textures, material maps, a repaired monitor model) is generated on the player's PC.
`installer/tools/payload_check.py` runs at the end of every build and fails if any file in the setup matches a file of
a Renegade installation or of its archives.

- `installer/`: Inno Setup script, default settings, notices, list of the original files to copy
- `hd/`: `make_hd.py`, the HD texture generator (`python make_hd.py --game <game folder>`); `hd_recipe.json` holds only
  names and settings, no image data

## Building the setup

1. Build the game (see the main README) with `-DW3D_STREAMLINE_DIR` and `-DW3D_FIDELITYFX_DIR` set, so that DLSS,
   Reflex and FSR can be used when a player chooses them.
2. Get the tools. They are not in this repository:
   - `hd/realesrgan/`: `realesrgan-ncnn-vulkan.exe`, `vcomp140.dll` and `models/realesrgan-x4plus.*` from
     [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN/releases) (ncnn Vulkan build, 20220424)
   - `hd/texconv/texconv.exe` from [DirectXTex](https://github.com/microsoft/DirectXTex/releases)
   - a downloads folder with `is6/` ([Inno Setup 6](https://jrsoftware.org/isinfo.php)), `py/`
     ([Python](https://www.python.org/downloads/windows/) 3.15.3 embeddable package, x64) and `wheels/` (NumPy 2.5.5 and
     Pillow 13.0.0 for cp315 win_amd64 from [PyPI](https://pypi.org))
3. Run `installer/build.py`; its header lists the arguments.

NVIDIA's `nvngx_dlss.dll` and AMD's `amd_fidelityfx_*.dll` are never packaged. The setup downloads them from the vendors
if the player accepts their licences.
