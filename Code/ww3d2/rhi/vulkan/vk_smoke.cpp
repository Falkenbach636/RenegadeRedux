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
** Volumetric smoke (rt_smoke.comp, RhiEnhancement::VOLUMETRIC_SMOKE / OPENW3D_SMOKE).
**
** The engine hands the alpha-blended particles of smoke and dust emitters of the world camera to
** AddVolumeParticles instead of drawing their sprites (pointgr.cpp asks WantsVolumeParticles first).
** At the end of the world pass (before the volumetric fog) they are written to this frame slot's
** particle buffer and rendered as a participating medium: a prepass lights each particle (sun shadow
** rays, plume self-shadowing, sky, lamps, flashes), then the main pass marches every pixel's view ray
** through the particles it meets and composites over the world image (RtOutput, copied to SceneColor).
*/

#include "vk_device.h"
#include "rt_smoke_comp.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

namespace {

const uint32_t SMOKE_MAX_PARTICLES = 1024;
const size_t SMOKE_HEADER = 64;			// info, ambient, shape, fire
const size_t SMOKE_PARTICLE = 80;		// rt_smoke.comp SmokeParticle

float Env_Float(const char *name, float value, float low, float high)
{
	const char *text = getenv(name);
	return text != nullptr ? std::min(std::max(float(atof(text)), low), high) : value;
}

}

bool Device::Create_Smoke_Pipeline(void)
{
	RtSmokePipeline = VK_NULL_HANDLE;
	if (RtLayout == VK_NULL_HANDLE) {
		return false;
	}
	const char *steps_text = getenv("OPENW3D_SMOKE_STEPS");
	const int32_t steps = steps_text != nullptr ? std::min(std::max(atoi(steps_text), 4), 96) : 32;
	const char *debug_text = getenv("OPENW3D_SMOKE_DEBUG");
	const int32_t data[3] = { steps, debug_text != nullptr ? atoi(debug_text) : 0, FireOn ? 1 : 0 };
	const VkSpecializationMapEntry entries[3] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 } };
	const VkSpecializationInfo spec = { 3, entries, sizeof(data), data };
	RtSmokePipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_smoke_comp_spv, sizeof(rt_smoke_comp_spv), &spec);
	if (RtSmokePipeline == VK_NULL_HANDLE) {
		Log("RT: volumetric smoke pipeline creation failed%c", 10);
		return false;
	}
	SmokeDensity = Env_Float("OPENW3D_SMOKE_DENSITY", SmokeDensity, 0.1f, 10.0f);
	SmokeAlbedo = Env_Float("OPENW3D_SMOKE_ALBEDO", SmokeAlbedo, 0.1f, 2.0f);
	SmokeSunG = Env_Float("OPENW3D_SMOKE_SUN_G", SmokeSunG, -0.9f, 0.95f);
	SmokeNoiseScale = Env_Float("OPENW3D_SMOKE_NOISE_SCALE", SmokeNoiseScale, 0.05f, 8.0f);
	SmokeCoverage = Env_Float("OPENW3D_SMOKE_COVERAGE", SmokeCoverage, 0.1f, 20.0f);
	SmokeErosion = Env_Float("OPENW3D_SMOKE_EROSION", SmokeErosion, 0.0f, 1.5f);
	SmokeContrast = Env_Float("OPENW3D_SMOKE_CONTRAST", SmokeContrast, 0.0f, 1.0f);
	Log("RT: volumetric smoke pipeline (%d steps, density %.2f, albedo %.2f)%c", steps, SmokeDensity, SmokeAlbedo, 10);
	return true;
}

void Device::Destroy_Smoke_Pipeline(void)
{
	if (RtSmokePipeline != VK_NULL_HANDLE) {
		vkDestroyPipeline(Dev, RtSmokePipeline, nullptr);
		RtSmokePipeline = VK_NULL_HANDLE;
	}
	RtSmokeParticles.clear();
}

bool Device::WantsVolumeParticles(const D3DMATRIX &view) const
{
	return SmokeOn && RtEnabled && RtSmokePipeline != VK_NULL_HANDLE && !RtWorldEnded && World_Redirect() && HaveWorldCamera &&
		SceneDepth.Image != VK_NULL_HANDLE && memcmp(&view, &WorldView, sizeof(D3DMATRIX)) == 0;
}

void Device::AddVolumeParticles(RhiBaseTexture * /*texture*/, UINT count, const RhiVolumeParticle *particles)
{
	for (UINT i = 0; i < count && RtSmokeParticles.size() < SMOKE_MAX_PARTICLES; ++i) {
		RtSmokeParticles.push_back(particles[i]);
	}
}

/*
** prepass (params.x = -count), then the march (params.x = count); params.zw = the buffer's address.
*/
void Device::Rt_Smoke_Pass(VkCommandBuffer cmd)
{
	if (FireOn) {
		Fire_Add_Dust();
	}
	if (RtSmokeParticles.empty() || RtSmokePipeline == VK_NULL_HANDLE) {
		RtSmokeParticles.clear();
		return;
	}
	RtFrameData &frame = RtFrames[FrameIndex];
	const size_t bytes = SMOKE_HEADER + SMOKE_MAX_PARTICLES * SMOKE_PARTICLE;
	if (frame.Smoke.Buffer == VK_NULL_HANDLE) {
		Rt_Create_Buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, frame.Smoke);
	}
	RtPassConstants constants;
	if (frame.Smoke.Mapped == nullptr || !Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		RtSmokeParticles.clear();
		return;
	}
	const uint32_t count = uint32_t(RtSmokeParticles.size());
	float *header = reinterpret_cast<float *>(frame.Smoke.Mapped);
	header[0] = Rt_Wave_Time();
	header[1] = SmokeDensity;
	header[2] = SmokeAlbedo;
	header[3] = SmokeSunG;
	const DWORD ambient = RtGlobalAmbient;
	header[4] = float((ambient >> 16) & 0xFF) / 255.0f;
	header[5] = float((ambient >> 8) & 0xFF) / 255.0f;
	header[6] = float(ambient & 0xFF) / 255.0f;
	header[7] = 0.0f;
	header[8] = SmokeNoiseScale;
	header[9] = SmokeCoverage;
	header[10] = SmokeErosion;
	header[11] = SmokeContrast;
	header[12] = FireTime;
	header[13] = FireShimmer;
	const uint32_t noise[2] = { uint32_t(FireNoise.Address), uint32_t(FireNoise.Address >> 32) };
	memcpy(header + 14, noise, sizeof(noise));
	float *out = reinterpret_cast<float *>(frame.Smoke.Mapped + SMOKE_HEADER);
	for (const RhiVolumeParticle &p : RtSmokeParticles) {
		memcpy(out + 0, p.Position, 12);
		out[3] = p.Radius;
		memcpy(out + 4, p.Color, 16);
		memset(out + 8, 0, 32);		// written by the prepass
		out[15] = p.Glow;			// kept by the prepass
		if (p.Fire > 0.5f && p.Fire < 3.5f) {
			FireParticles = count;
		}
		out[16] = p.Fire;
		out[17] = p.Seed;
		out[18] = p.Scale;
		out[19] = p.Clean;
		out += SMOKE_PARTICLE / sizeof(float);
	}
	vmaFlushAllocation(Allocator, frame.Smoke.Allocation, 0, VK_WHOLE_SIZE);
	static const bool log_smoke = getenv("OPENW3D_RT_LOG") != nullptr;
	if (log_smoke && (SmokeFrames % 30) == 0) {
		float alpha = 0.0f, radius = 0.0f, luma = 0.0f;
		for (const RhiVolumeParticle &p : RtSmokeParticles) {
			alpha += p.Color[3];
			radius += p.Radius;
			luma += 0.3f * p.Color[0] + 0.59f * p.Color[1] + 0.11f * p.Color[2];
		}
		const float n = float(count);
		Log("RT: volumetric smoke, %u particles (mean opacity %.2f, radius %.2f m, colour %.2f) at %.1f %.1f %.1f%c", count, alpha / n, radius / n, luma / n,
			RtSmokeParticles[0].Position[0], RtSmokeParticles[0].Position[1], RtSmokeParticles[0].Position[2], 10);
	}
	const bool half = FireOn && Fire_Fills_View(constants.eye);
	RtSmokeParticles.clear();

	Init_Layout(cmd, RtOutput);
	constants.eye[3] = Temporal_Active() ? float(RtFrameCounter & 1023) : 0.0f;
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	const uint32_t address[2] = { uint32_t(frame.Smoke.Address), uint32_t(frame.Smoke.Address >> 32) };
	memcpy(&constants.params[2], address, 8);
	constants.params[0] = -float(count);
	constants.params[1] = 0.0f;
	Rt_Dispatch(cmd, RtSmokePipeline, &constants, RtOutput, SceneColor, SceneColor);
	constants.params[0] = float(count);
	if (half && Rt_Ensure_Image(RtFogHalf)) {
		Init_Layout(cmd, RtFogHalf);
		constants.params[1] = 1.0f;
		Rt_Dispatch(cmd, RtSmokePipeline, &constants, RtFogHalf, SceneColor, SceneColor);
		constants.params[1] = 2.0f;
		Rt_Dispatch(cmd, RtSmokePipeline, &constants, RtOutput, SceneColor, RtFogHalf);
	} else {
		Rt_Dispatch(cmd, RtSmokePipeline, &constants, RtOutput, SceneColor, SceneColor);
	}
	Copy_Image(cmd, RtOutput, SceneColor);
	Barrier_All(cmd);
	++SmokeFrames;
}

} // namespace vkrhi
