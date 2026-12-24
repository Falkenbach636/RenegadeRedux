# Setup

`installer/build.py` makes `OpenW3D-Setup.exe`, which builds the game from the player's own C&C Renegade installation.

**The setup contains no game data.** The original files are copied from the player's installation, and everything made
from them (HD textures, material maps, a repaired monitor model) is generated on the player's PC.
`installer/tools/payload_check.py` runs at the end of every build and fails if any file in the setup matches a file of
a Renegade installation or of its archives.

- `VERSION`: the version number, the only place for it. The setup shows it, and so does the list of apps in Windows.
- `installer/`: Inno Setup script (`OpenW3D.iss`), its texts in English and German (`messages.iss`), default settings,
  notices, list of the original files to copy (`origfiles.txt`)
- `hd/`: `make_hd.py`, the HD texture generator (`python make_hd.py --game <game folder>`); `hd_recipe.json` holds only
  names and settings, no image data

## Update and uninstall

The setup recognises an installation by its uninstall entry in Windows or when its folder is chosen, and updates it.
- `build.py` writes three lists into the setup, and they are installed to `tools/`: `files.txt` (our program files, with
  the version in the first line), `origlist.txt` (copied Renegade files) and `hdlist.txt` (HD files). An update replaces and
  removes only files on the lists `files.txt` of the installed and of the new version. Version 0.1.0 had no list;
  `installer/files-0.1.0.txt` stands in for it.
- The old program files are moved to `_update_backup` and deleted when the new ones are in place. If the update is cancelled
  or fails, they are moved back; if the setup was killed, its next run does that.
- `openw3d.ini` is never replaced. New options therefore need a sensible default in the game's code. The only change ever made
  to it: an update of 0.1.0 removes the line `HudScale=100`, which that version had set for everyone.
- **HD textures:** `hd/hd_version.txt` holds a version number, a checksum of the generator, and the first version that a
  repair can bring up to date. The generator writes the version to `Data/HD/version.txt`; if it differs from that of the
  setup, the update repairs the textures or, if they are too old for that, makes them again. Raise it when a change to `hd/`
  makes the textures or material maps come out differently. `build.py` stops if `hd/` has changed and the checksum has not,
  and prints the new one.
- **Version 2** (setup 0.2.0) makes the smaller levels of textures with an alpha channel itself (`hd/hd_mips.py`). Version 1
  left that to texconv, which turned colours black wherever alpha was 0, also on solid surfaces.
  `python make_hd.py --repair <Data/HD folder>` repairs the textures in any folder in a few seconds.
- The uninstaller removes the files on the lists and what the game writes (logs, thumbnails), and keeps the rest, unless the
  player chooses to delete everything. It does not follow links that lead out of the folder.

Silent use is described at the top of `OpenW3D.iss`.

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
3. Run `installer/build.py`; its header lists the arguments. It ends with an error if your Windows user name is in one of the
   packaged files. Compilers and vcpkg leave such paths in programs and libraries; build them in a folder outside your profile.

NVIDIA's `nvngx_dlss.dll` and AMD's `amd_fidelityfx_*.dll` are never packaged. The setup downloads them from the vendors
if the player accepts their licences.
