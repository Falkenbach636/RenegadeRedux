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
** Ray traced volumetric fog / light scattering (rt_volumetric.comp).
**
** Two runs of one compute pass over the world image, before the upscaler (the march at half resolution, then
** a depth-aware upsample that applies it): per pixel the view
** ray is marched through a thin medium derived from the level's fog; each sample gathers the sun (one
** shadow ray: light shafts) and one of the level's lights from the light grid (one shadow ray: halos
** around lamps), with a Henyey-Greenstein phase. The result (scene x transmittance + in-scatter) is
** written to RtOutput and copied over SceneColor. The march offset changes every frame only when a
** temporal upscaler runs (its accumulation averages the noise); without one it stays fixed.
**
** Uses the RT pass machinery of vk_raytrace.cpp: RtLayout (push descriptors, set 1 = materials /
** textures / lights / light grid), Rt_Constants, Rt_Dispatch.
*/

#include "vk_device.h"
#include "rt_volumetric_comp.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp


bool Device::Create_Volumetric_Pipeline(void)
{
	RtVolumetricPipeline = VK_NULL_HANDLE;
	if (RtLayout == VK_NULL_HANDLE) {
		return false;		// the RT pass layout is missing (no ray tracing)
	}
	auto env_float = [](const char *name, float value, float low, float high) {
		const char *text = getenv(name);
		return text != nullptr ? std::min(std::max(float(atof(text)), low), high) : value;
	};
	auto env_int = [](const char *name, int value, int low, int high) {
		const char *text = getenv(name);
		return text != nullptr ? std::min(std::max(atoi(text), low), high) : value;
	};
	// 1 low, 2 medium, 3 high (a sun and a lamp ray at every sample, four times the rays of medium).
	const int quality = env_int("OPENW3D_VOLUMETRIC_QUALITY", VolumetricFogQuality, 1, 3);
	// Fixed settings as specialization constants (rt_volumetric.comp ids 0..5).
	struct
	{
		int32_t steps;
		float sun_g;
		float light_g;
		float height_falloff;
		float sun_angle;
		int32_t rays;
	} data = {
		env_int("OPENW3D_VOLUMETRIC_STEPS", quality <= 1 ? 8 : 12, 4, 64),
		env_float("OPENW3D_VOLUMETRIC_SUN_G", 0.4f, -0.9f, 0.95f),
		env_float("OPENW3D_VOLUMETRIC_LIGHT_G", 0.2f, -0.9f, 0.95f),
		env_float("OPENW3D_VOLUMETRIC_HEIGHT_FALLOFF", 0.015f, 0.0f, 1.0f),
		RtSunAngle,
		env_int("OPENW3D_VOLUMETRIC_RAYS", quality <= 1 ? 2 : (quality == 2 ? 3 : 12), 1, 64),
	};
	const VkSpecializationMapEntry entries[6] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 }, { 3, 12, 4 }, { 4, 16, 4 }, { 5, 20, 4 } };
	const VkSpecializationInfo spec = { 6, entries, sizeof(data), &data };
	RtVolumetricPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_volumetric_comp_spv, sizeof(rt_volumetric_comp_spv), &spec);
	if (RtVolumetricPipeline == VK_NULL_HANDLE) {
		Log("RT: volumetric fog pipeline creation failed%c", 10);
		return false;
	}
	Log("RT: volumetric fog pipeline (quality %d: %d steps, %d x 2 rays, sun g %.2f, light g %.2f, height fall-off %.3f)%c", quality, data.steps,
		std::min(data.rays, data.steps), data.sun_g, data.light_g,
		data.height_falloff, 10);
	return true;
}

void Device::Destroy_Volumetric_Pipeline(void)
{
	if (RtVolumetricPipeline != VK_NULL_HANDLE) {
		vkDestroyPipeline(Dev, RtVolumetricPipeline, nullptr);
		RtVolumetricPipeline = VK_NULL_HANDLE;
	}
}

/*
** rt_volumetric   march + in-scatter + composite -> RtOutput, copied over the world image.
** params: x = extinction per metre, y = in-scatter strength, z = fog colour (raw D3DCOLOR bits),
**         w = max march distance (sky pixels march this far; surfaces beyond it are clamped).
*/
void Device::Rt_Volumetric_Pass(VkCommandBuffer cmd)
{
	if (!VolumetricOn || RtVolumetricPipeline == VK_NULL_HANDLE || VolumetricDensity <= 0.0f || VolumetricMaxDistance <= 0.0f) {
		return;
	}
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Ensure_Image(RtFogHalf) || !Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	Init_Layout(cmd, RtFogHalf);
	constants.eye[3] = Temporal_Active() ? float(RtFrameCounter & 1023) : 0.0f;	// march offset / shadow ray noise
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = VolumetricDensity;
	constants.params[1] = VolumetricStrength;
	memcpy(&constants.params[2], &VolumetricFogColor, 4);		// raw D3DCOLOR bits
	constants.params[3] = VolumetricMaxDistance;
	// The march at half resolution each way, then the upsample onto the world image.
	Rt_Dispatch(cmd, RtVolumetricPipeline, &constants, RtFogHalf, SceneColor, SceneColor);
	constants.sun[3] += 2.0f;
	Rt_Dispatch(cmd, RtVolumetricPipeline, &constants, RtOutput, SceneColor, RtFogHalf);
	Copy_Image(cmd, RtOutput, SceneColor);
	Barrier_All(cmd);
}

/*
** The medium from this frame's world fog (Renegade uses linear fog: start / end in metres). Thin: about
** 26% extinction at the fog's end, so the FFP fog still does most of the fading and the pass mostly adds
** light (shafts, lamp halos). Without fog: a faint untinted haze.
*/
void Device::Update_Volumetric_Medium(void)
{
	static const float haze = getenv("OPENW3D_VOLUMETRIC_DENSITY") ? float(atof(getenv("OPENW3D_VOLUMETRIC_DENSITY"))) : 0.003f;
	static const float scale = getenv("OPENW3D_VOLUMETRIC_SCALE") ? std::max(float(atof(getenv("OPENW3D_VOLUMETRIC_SCALE"))), 0.0f) : 2.0f;
	if (RtFogValid && RtFogEnd > RtFogStart && RtFogEnd > 1.0f) {
		VolumetricDensity = std::min(std::max(0.3f * scale / RtFogEnd, 0.0005f), 0.2f);
		VolumetricMaxDistance = std::min(RtFogEnd, 500.0f);
		VolumetricFogColor = RtFogColor;
	} else {
		VolumetricDensity = haze * scale;
		VolumetricMaxDistance = 250.0f;
		VolumetricFogColor = 0;
	}
}

} // namespace vkrhi
