/*
** Command & Conquer Renegade(tm)
** Copyright 2026 OpenW3D Contributors.
**
** This program is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 3 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

/*
** Fire as volumes (OpenW3D, see docs/RHI_DESIGN.md "Fire and explosions"): the additive fireball and flame
** particles of warm-coloured emitters go to the backend, which ray-marches them (rt_smoke.comp, fire.glsl),
** instead of being drawn as flat pictures. The emitters keep their timing, size and place: a particle's
** authored colour (white, yellow, brown, black) is taken as its heat.
*/

#include "pointgr.h"
#include "dx8wrapper.h"
#include "texture.h"
#include "rhi/rhi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

/*
** 0: not fire (Tiberium, ion cannon, lasers, electricity); 1: may be fire, by its picture (Submit_Fire_Particles);
** 2: also an explosion's, so that its smoke is lit by the fireball;
** 3: a flame thrower; 4: a muzzle flash or an exhaust.
*/
int PointGroupClass::Fire_Emitter_Kind(const char *name)
{
	if (name == nullptr) {
		return 0;
	}
	char lower[128];
	size_t n = 0;
	for (; name[n] != 0 && n + 1 < sizeof(lower); ++n) {
		lower[n] = char((name[n] >= 'A' && name[n] <= 'Z') ? name[n] - 'A' + 'a' : name[n]);
	}
	lower[n] = 0;
	auto has = [&lower](std::initializer_list<const char *> words) {
		for (const char *word : words) {
			if (strstr(lower, word) != nullptr) {
				return true;
			}
		}
		return false;
	};
	if (has({ "tib", "grn", "_ion", "elec", "laz", "_ob", "chg", "spark", "spk", "water", "splash", "mist", "steam", "eff", "bio", "tox", "core" })) {
		return 0;
	}
	if (has({ "flamethrower", "flametank" })) {
		return 3;
	}
	if (has({ "_mz", "rocketf", "rkfl", "xe_1b_flame", "xe_2g_flame", "c130fire" })) {
		return 4;
	}
	return has({ "tshell", "fiery", "_19_", "exp", "brl", "c4_", "xe_", "xe5", "newsmk" }) ? 2 : 1;
}

bool PointGroupClass::Submit_Fire_Particles(const Matrix4 &view, const Vector3 *loc, const Vector4 *diffuse,
	const float *size, const unsigned char *frame)
{
	if (FireCandidate == 0 || PointMode == SCREENSPACE || Texture == nullptr || PointCount <= 0 ||
		Shader.Get_Src_Blend_Func() != ShaderClass::SRCBLEND_ONE || Shader.Get_Alpha_Test() != ShaderClass::ALPHATEST_DISABLE) {
		return false;
	}
	const bool additive = Shader.Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ONE;
	if (!additive && Shader.Get_Dst_Blend_Func() != ShaderClass::DSTBLEND_ONE_MINUS_SRC_COLOR) {
		return false;
	}
	// The pictures of e_master01: fireballs in the 8x8 cells 10, 11, 13 to 15, flames in the 4x4 cells 8 to 15.
	const unsigned int first_frame = frame != nullptr ? frame[0] : DefaultPointFrame;
	const bool flame = FrameRowColumnCountLog2 == 2 && (first_frame & 15) >= 8;
	const bool ball = FrameRowColumnCountLog2 == 3 && (first_frame & 63) >= 9 && (first_frame & 63) <= 15 && (first_frame & 63) != 12;
	const bool jet = ball && FireCandidate == 3;
	if (!flame && !(ball && (additive || VolumeCandidate == false))) {
		return false;
	}
	RhiDevice *device = DX8Wrapper::_Get_D3D_Device8();
	const Matrix4 d3d_view = view.Transpose();
	if (device == nullptr || !device->WantsFireParticles(*reinterpret_cast<const D3DMATRIX *>(&d3d_view)) ||
		strstr(Texture->Get_Texture_Name(), "master01") == nullptr && strstr(Texture->Get_Texture_Name(), "MASTER01") == nullptr &&
		strstr(Texture->Get_Texture_Name(), "Master01") == nullptr) {
		return false;
	}
	Matrix4 inverse_view(true);
	const bool camera_space = !Get_Flag(TRANSFORM);
	if (camera_space) {
		inverse_view = view.Inverse();
	}
	// What the pictures fill of their cell: a triangle of size s shows the cell 3.46 s wide, a quad s wide.
	const float radius_scale = (PointMode == QUADS ? 1.0f : 3.46f) * (flame ? 0.31f : jet ? 0.30f : 0.235f);
	const unsigned int *indices = APT != nullptr ? APT->Get_Array() : nullptr;
	const unsigned int group = (unsigned int)((reinterpret_cast<uintptr_t>(this) >> 4) * 2654435761u >> 12) & 1023u;

	static std::vector<RhiVolumeParticle> particles;
	particles.clear();
	for (int i = 0; i < PointCount; ++i) {
		const Vector4 color = diffuse ? diffuse[i] : Vector4(DefaultPointColor.X, DefaultPointColor.Y, DefaultPointColor.Z, DefaultPointAlpha);
		const float point_size = size ? size[i] : DefaultPointSize;
		// Brightness of the (orange) picture under this colour.
		float heat = std::min(std::max(color.X, std::max(0.75f * color.Y, 0.4f * color.Z)), 1.0f);
		if (ball && FireCandidate < 3) {
			heat = std::pow(heat, 0.36f);		// added up, the sprites stayed bright long after their colour had halved
		}
		if (heat <= 0.012f || point_size <= 0.0f) {
			continue;
		}
		Vector3 world = loc[i];
		if (camera_space) {
			const Vector4 w = inverse_view * Vector4(loc[i].X, loc[i].Y, loc[i].Z, 1.0f);
			world.Set(w.X, w.Y, w.Z);
		}
		RhiVolumeParticle p = {};
		p.Position[0] = world.X;
		p.Position[1] = world.Y;
		p.Position[2] = world.Z;
		p.Radius = point_size * radius_scale;
		p.Color[0] = jet ? color.X : 1.0f;
		p.Color[1] = jet ? color.Y : 1.0f;
		p.Color[2] = jet ? color.Z : 1.0f;
		p.Color[3] = heat;
		p.Fire = flame ? 2.0f : jet ? 3.0f : 1.0f;
		const unsigned int index = indices != nullptr ? indices[i] : (unsigned int)(i);
		p.Seed = float(flame || jet ? group : (group + index * 37u) & 1023u);
		p.Scale = std::max(FireScale, point_size) * radius_scale;
		p.Clean = FireCandidate == 4 ? 1.0f : 0.0f;
		particles.push_back(p);
	}
	if (!particles.empty()) {
		device->AddVolumeParticles(Texture->Peek_DX8_Texture(), UINT(particles.size()), &particles[0]);
	}
	return true;
}
