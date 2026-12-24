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

#include "rhi.h"

#include <cstdlib>
#include <cstring>

namespace {

float RenderScale = 1.0f;
bool Dlaa = false;
RhiUpscaler Upscaler = RhiUpscaler::NONE;

}

void Rhi_Set_Render_Scale(float scale)
{
	RenderScale = scale < 0.25f ? 0.25f : scale > 1.0f ? 1.0f : scale;
}

void Rhi_Set_Dlaa(bool dlaa)
{
	Dlaa = dlaa;
}

bool Rhi_Is_Dlaa_Name(const char *name)
{
	return name != nullptr && _stricmp(name, "dlaa") == 0;
}

float Rhi_Get_Render_Scale(void)
{
	if (Dlaa || Rhi_Is_Dlaa_Name(getenv("OPENW3D_UPSCALER"))) {
		return 1.0f;	// DLSS at full resolution runs as DLAA
	}
	const char *env = getenv("OPENW3D_RENDER_SCALE");
	if (env != nullptr && env[0] != 0) {
		const float scale = float(atof(env));
		if (scale > 0.0f) {
			return scale < 0.25f ? 0.25f : scale > 1.0f ? 1.0f : scale;
		}
	}
	return RenderScale;
}

bool Rhi_Parse_Upscaler(const char *name, RhiUpscaler &upscaler)
{
	if (name == nullptr) {
		return false;
	}
	if (_stricmp(name, "none") == 0 || _stricmp(name, "bilinear") == 0) {
		upscaler = RhiUpscaler::NONE;
		return true;
	}
	if (_stricmp(name, "taau") == 0 || _stricmp(name, "taa") == 0) {
		upscaler = RhiUpscaler::TAAU;
		return true;
	}
	if (_stricmp(name, "dlss") == 0 || Rhi_Is_Dlaa_Name(name)) {
		upscaler = RhiUpscaler::DLSS;
		return true;
	}
	if (_stricmp(name, "fsr") == 0) {
		upscaler = RhiUpscaler::FSR;
		return true;
	}
	return false;
}

static bool RayTracedShadows = false;
static bool RayTracedAO = false;
static bool RayTracedReflections = false;
static bool RayTracedGI = false;

void Rhi_Set_Ray_Traced_Shadows(bool on) { RayTracedShadows = on; }
bool Rhi_Get_Ray_Traced_Shadows(void) { return RayTracedShadows; }
void Rhi_Set_Ray_Traced_AO(bool on) { RayTracedAO = on; }
bool Rhi_Get_Ray_Traced_AO(void) { return RayTracedAO; }
void Rhi_Set_Ray_Traced_Reflections(bool on) { RayTracedReflections = on; }
bool Rhi_Get_Ray_Traced_Reflections(void) { return RayTracedReflections; }
void Rhi_Set_Ray_Traced_GI(bool on) { RayTracedGI = on; }
bool Rhi_Get_Ray_Traced_GI(void) { return RayTracedGI; }
static bool RayTracedRelight = false;
void Rhi_Set_Ray_Traced_Relight(bool on) { RayTracedRelight = on; }
bool Rhi_Get_Ray_Traced_Relight(void) { return RayTracedRelight; }
static bool Enhancements[int(RhiEnhancement::COUNT)] = {};
void Rhi_Set_Enhancement(RhiEnhancement which, bool on) { Enhancements[int(which)] = on; }
bool Rhi_Get_Enhancement(RhiEnhancement which) { return Enhancements[int(which)]; }
static int FogQuality = 2;
void Rhi_Set_Volumetric_Fog_Quality(int quality) { FogQuality = quality < 1 ? 1 : quality > 3 ? 3 : quality; }
int Rhi_Get_Volumetric_Fog_Quality(void) { return FogQuality; }

void Rhi_Set_Upscaler(RhiUpscaler upscaler)
{
	Upscaler = upscaler;
}

RhiUpscaler Rhi_Get_Upscaler(void)
{
	RhiUpscaler upscaler;
	if (Rhi_Parse_Upscaler(getenv("OPENW3D_UPSCALER"), upscaler)) {
		return upscaler;
	}
	return Upscaler;
}

#include "vulkan/vk_reflex.h"
void Rhi_Set_Reflex_Mode(int mode)
{
	vkrhi::Reflex_Set_Mode(mode >= 2 ? vkrhi::ReflexMode::Boost : mode == 1 ? vkrhi::ReflexMode::On : vkrhi::ReflexMode::Off);
}
void Rhi_Reflex_Simulation_Start(void) { vkrhi::Reflex_Simulation_Start(); }
void Rhi_Reflex_Simulation_End(void)
{
	vkrhi::Reflex_Simulation_End();
	vkrhi::Reflex_Render_Submit_Start();
}
