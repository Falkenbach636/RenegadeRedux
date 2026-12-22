/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <string>

// ----------------------------------------------------------------------------
//
// High resolution texture pack override.
//
// Replacement textures are plain DXT1/DXT5 .dds files (full mip chain) in an
// override folder, Data\HD\ by default, named after the original texture with a
// .dds extension (foo.tga or foo.dds -> Data\HD\foo.dds). When the pack is
// enabled, DDSFileClass reads the replacement from disk instead of the copy in
// the .mix archives; textures without a replacement load as before.
//
// Switches (the command line wins over the environment):
//   --hd-textures on|off          OPENW3D_HD_TEXTURES=1|0     (default: off)
//   --hd-textures-max <pixels>    OPENW3D_HD_TEXTURES_MAX=N   (largest mip 0 side used, default 2048;
//                                                              bigger replacements drop top mips)
//   --hd-textures-dir <path>      OPENW3D_HD_TEXTURES_DIR=... (override folder)
//
// ----------------------------------------------------------------------------

namespace HDTextures
{
	// Removes the --hd-textures* arguments from argv (so the regular parser never
	// sees them) and applies them. Returns the new argc; -1 on a malformed value.
	int Consume_Arguments(int argc, char* argv[]);

	void Set_Enabled(bool enabled);
	void Set_Default_Enabled(bool enabled);	// Video option: only turns it off, and only without an explicit switch
	bool Is_Enabled();

	// Largest top-level dimension an HD replacement may load at (power of two).
	unsigned Get_Max_Size();

	// If an HD replacement exists for this texture name (any extension, path is
	// ignored), returns true and stores the on-disk path of the .dds in path.
	bool Find(const char* texture_name, std::string* path = nullptr);

	// Generated material of a texture (hdtex/build_materials.py: <dir>\materials\materials.txt, the
	// averages of <stem>_mat.png). Independent of the HD switch: originals have entries too. Returns
	// false when there is no entry; values are 0..1 (roughness, metalness, ambient occlusion).
	bool Find_Material(const char* texture_name, float* roughness, float* metalness, float* ao);

	// Number of replacements found in the override folder.
	unsigned Get_Count();
}
