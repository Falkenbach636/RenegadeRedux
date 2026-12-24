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
** Vulkan backend: temporal upscaling of the world pass.
**
** Inputs, the same ones DLSS/FSR consume:
**   - jittered scene colour and depth at the render resolution (vk_scene.cpp),
**   - the sub-pixel jitter (Halton 2,3, 8 phases), applied to world draws in vk_draw.cpp,
**   - camera motion vectors, reconstructed from depth with the current and previous main camera
**     (shaders/motion.comp). Moving objects have no per-object motion yet.
** The built-in TAAU (shaders/taau.comp) turns them into the back-buffer image.
*/

#include "vk_device.h"
#include "vk_dlss.h"
#include "vk_fsr.h"

#include "motion_comp.h"
#include "taau_comp.h"
#include "gamma_comp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

namespace {

struct UpscaleConstants
{
	D3DMATRIX reproject;
	float render[4];	// width, height, jitter x, jitter y
	float misc[4];		// output width, output height, blend, reset
	D3DMATRIX previous_vp;	// motion.comp: previous view-projection
	D3DMATRIX inverse_vp;	// motion.comp: inverse current view-projection
};
static_assert(sizeof(UpscaleConstants) == 224, "push constant layout");

} // namespace

// Shared with vk_post.cpp.

D3DMATRIX Multiply(const D3DMATRIX &a, const D3DMATRIX &b)
{
	D3DMATRIX r;
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
		}
	}
	return r;
}

// General 4x4 inverse (Gauss-Jordan with partial pivoting, in double precision).
bool Invert(const D3DMATRIX &in, D3DMATRIX &out)
{
	double a[4][8];
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			a[i][j] = in.m[i][j];
			a[i][j + 4] = i == j ? 1.0 : 0.0;
		}
	}
	for (int column = 0; column < 4; ++column) {
		int pivot = column;
		for (int row = column + 1; row < 4; ++row) {
			if (std::fabs(a[row][column]) > std::fabs(a[pivot][column])) {
				pivot = row;
			}
		}
		if (std::fabs(a[pivot][column]) < 1e-30) {
			return false;
		}
		if (pivot != column) {
			for (int j = 0; j < 8; ++j) {
				std::swap(a[pivot][j], a[column][j]);
			}
		}
		const double scale = 1.0 / a[column][column];
		for (int j = 0; j < 8; ++j) {
			a[column][j] *= scale;
		}
		for (int row = 0; row < 4; ++row) {
			if (row != column) {
				const double factor = a[row][column];
				for (int j = 0; j < 8; ++j) {
					a[row][j] -= factor * a[column][j];
				}
			}
		}
	}
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			out.m[i][j] = float(a[i][j + 4]);
		}
	}
	return true;
}

namespace {

float Halton(uint32_t index, uint32_t base)
{
	float result = 0.0f;
	float fraction = 1.0f / float(base);
	while (index > 0) {
		result += fraction * float(index % base);
		index /= base;
		fraction /= float(base);
	}
	return result;
}

VkPipeline Create_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr)
{
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = size;
	module_info.pCode = code;
	VkShaderModule module = VK_NULL_HANDLE;
	if (vkCreateShaderModule(device, &module_info, nullptr, &module) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", specialization };
	info.layout = layout;
	VkPipeline pipeline = VK_NULL_HANDLE;
	vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
	vkDestroyShaderModule(device, module, nullptr);
	return pipeline;
}

bool Ensure_Image(Device *device, GpuImage &image, VkFormat format, unsigned width, unsigned height, VkImageUsageFlags usage)
{
	if (image.Image != VK_NULL_HANDLE && image.Width == width && image.Height == height && image.Format == format) {
		return true;
	}
	device->Destroy_Image_Deferred(image);
	return device->Create_Image(image, format, width, height, 1, usage);
}

} // namespace

// For vk_raytrace.cpp
bool Rt_Invert(const D3DMATRIX &in, D3DMATRIX &out) { return Invert(in, out); }
VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization)
{
	return Create_Compute_Pipeline(device, layout, code, size, specialization);
}

bool Device::Temporal_Active(void) const
{
	const RhiUpscaler upscaler = Rhi_Get_Upscaler();
	return (upscaler == RhiUpscaler::TAAU || upscaler == RhiUpscaler::DLSS || upscaler == RhiUpscaler::FSR) && SceneDepth.Image != VK_NULL_HANDLE &&
		TaauPipeline != VK_NULL_HANDLE;
}

bool Device::Create_Upscale_Resources(void)
{
	VkDescriptorSetLayoutBinding bindings[7] = {};
	const VkDescriptorType types[7] = {
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,	// 0 scene colour
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,	// 1 scene depth
		VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,			// 2 motion vectors (write)
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,	// 3 motion vectors (read)
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,	// 4 history (read)
		VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,			// 5 history (write)
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,	// 6 reactive mask (read)
	};
	for (uint32_t i = 0; i < 7; ++i) {
		bindings[i] = { i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
	}
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 7;
	set_info.pBindings = bindings;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &ComputeSetLayout) != VK_SUCCESS) {
		return false;
	}
	VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(UpscaleConstants) };
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &ComputeSetLayout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &range;
	if (vkCreatePipelineLayout(Dev, &layout_info, nullptr, &ComputeLayout) != VK_SUCCESS) {
		return false;
	}
	MotionPipeline = Create_Compute_Pipeline(Dev, ComputeLayout, motion_comp_spv, sizeof(motion_comp_spv));
	TaauPipeline = Create_Compute_Pipeline(Dev, ComputeLayout, taau_comp_spv, sizeof(taau_comp_spv));
	GammaPipeline = Create_Compute_Pipeline(Dev, ComputeLayout, gamma_comp_spv, sizeof(gamma_comp_spv));

	VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.maxLod = 0.0f;
	vkCreateSampler(Dev, &sampler, nullptr, &PointClamp);
	sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
	vkCreateSampler(Dev, &sampler, nullptr, &LinearClamp);
	if (MotionPipeline == VK_NULL_HANDLE || TaauPipeline == VK_NULL_HANDLE) {
		Log("Temporal upscaler pipelines could not be created%c", 10);
	}
	return true;
}

void Device::Destroy_Upscale_Resources(void)
{
	Destroy_Image_Deferred(MotionVectors);
	Destroy_Image_Deferred(History[0]);
	Destroy_Image_Deferred(History[1]);
	if (MotionPipeline) vkDestroyPipeline(Dev, MotionPipeline, nullptr);
	if (TaauPipeline) vkDestroyPipeline(Dev, TaauPipeline, nullptr);
	if (GammaPipeline) vkDestroyPipeline(Dev, GammaPipeline, nullptr);
	Destroy_Image_Deferred(GammaOutput);
	GammaPipeline = VK_NULL_HANDLE;
	if (PointClamp) vkDestroySampler(Dev, PointClamp, nullptr);
	if (LinearClamp) vkDestroySampler(Dev, LinearClamp, nullptr);
	if (ComputeLayout) vkDestroyPipelineLayout(Dev, ComputeLayout, nullptr);
	if (ComputeSetLayout) vkDestroyDescriptorSetLayout(Dev, ComputeSetLayout, nullptr);
	MotionPipeline = TaauPipeline = VK_NULL_HANDLE;
	PointClamp = LinearClamp = VK_NULL_HANDLE;
	ComputeLayout = VK_NULL_HANDLE;
	ComputeSetLayout = VK_NULL_HANDLE;
}

/*
** Gamma ramp (SetGammaRamp). D3D9 hands the ramp to the display hardware; here the back buffer goes
** through a compute pass into GammaOutput, which is then presented. Identity ramps skip the pass.
*/
GpuImage *Device::Apply_Gamma(VkCommandBuffer cmd, GpuImage &back)
{
	struct GammaConstants
	{
		float size[4];
		uint32_t ramp[32];
	} constants = {};
	static_assert(sizeof(GammaConstants) <= sizeof(UpscaleConstants), "push constant layout");
	if (GammaPipeline == VK_NULL_HANDLE || back.Image == VK_NULL_HANDLE) {
		return &back;
	}
	bool identity = true;
	for (unsigned i = 0; i < 64; ++i) {
		// 64 points over the 256-entry ramp (0, 255/63, ...): the channels of the game's ramps are equal,
		// so one curve (the mean) is enough.
		const unsigned index = (i * 255 + 31) / 63;
		const unsigned value = (unsigned(GammaRamp.red[index]) + GammaRamp.green[index] + GammaRamp.blue[index]) / 3;
		const unsigned expected = index * 65535 / 255;
		if (value + 512 < expected || value > expected + 512) {
			identity = false;
		}
		constants.ramp[i / 2] |= uint32_t(value & 0xFFFF) << (16 * (i % 2));
	}
	static const bool disabled = getenv("OPENW3D_GAMMA") != nullptr && getenv("OPENW3D_GAMMA")[0] == '0';
	bool unset = true;
	for (unsigned i = 0; i < 256 && unset; ++i) {
		unset = GammaRamp.red[i] == 0 && GammaRamp.green[i] == 0 && GammaRamp.blue[i] == 0;
	}
	if (identity || unset || disabled) {
		return &back;
	}
	if (GammaOutput.Image == VK_NULL_HANDLE || GammaOutput.Width != back.Width || GammaOutput.Height != back.Height) {
		Destroy_Image_Deferred(GammaOutput);
		if (!Create_Image(GammaOutput, VK_FORMAT_R8G8B8A8_UNORM, back.Width, back.Height, 1,
				VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
			return &back;
		}
	}
	Init_Layout(cmd, GammaOutput);
	constants.size[0] = float(back.Width);
	constants.size[1] = float(back.Height);
	const VkDescriptorImageInfo back_info = { PointClamp, back.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo out_info = { VK_NULL_HANDLE, GammaOutput.View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet writes[2] = {};
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &back_info, nullptr, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out_info, nullptr, nullptr };
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, GammaPipeline);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputeLayout, 0, 2, writes);
	vkCmdPushConstants(cmd, ComputeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
	vkCmdDispatch(cmd, (back.Width + 7) / 8, (back.Height + 7) / 8, 1);
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
	return &GammaOutput;
}

void Device::SetWorldCamera(const D3DMATRIX &view, const D3DMATRIX &projection)
{
	WorldView = view;
	WorldProjection = projection;
	WorldViewProjection = Multiply(view, projection);
	HaveWorldCamera = true;
}

bool Device::Object_Motion_Attached(void) const
{
	return ObjectMotion.Image != VK_NULL_HANDLE && World_Redirect() && Temporal_Active();
}

// Opaque, depth-writing world draws define the visible surface and write its object motion.
bool Device::Writes_Object_Motion(void) const
{
	return DepthStencil != nullptr && RenderStates[D3DRS_ZWRITEENABLE] != 0 && RenderStates[D3DRS_ALPHABLENDENABLE] == 0 &&
		(RenderStates[D3DRS_COLORWRITEENABLE] & 0xF) != 0 && (FVF & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW;
}

// Blended world draws (particles, smoke, muzzle flashes, glows) mark the reactive mask: the upscalers
// then trust the current frame there instead of the history.
int Device::Reactive_Mode(void) const
{
	if (RenderStates[D3DRS_ALPHABLENDENABLE] == 0 || (RenderStates[D3DRS_COLORWRITEENABLE] & 0xF) == 0 || SurfaceLayerDraw) {
		return 0;
	}
	const DWORD src = RenderStates[D3DRS_SRCBLEND], dst = RenderStates[D3DRS_DESTBLEND];
	if (dst == D3DBLEND_ONE) {
		return 2;	// additive
	}
	if (src == D3DBLEND_SRCALPHA || src == D3DBLEND_BOTHSRCALPHA || dst == D3DBLEND_INVSRCALPHA) {
		return 1;	// alpha blend
	}
	return 0;		// multiplicative (decals, shadows) and others: leave the mask alone
}

void Device::SetVertexMotion(UINT first_vertex, UINT count, const float *xyz)
{
	static const bool disabled = getenv("OPENW3D_SKIN_MOTION") != nullptr && atoi(getenv("OPENW3D_SKIN_MOTION")) == 0;
	if (count == 0 || xyz == nullptr || disabled) {
		VertexMotion.clear();
		return;
	}
	VertexMotionFirst = first_vertex;
	VertexMotion.assign(xyz, xyz + size_t(count) * 3);
	// Test hook: OPENW3D_SKIN_MOTION_TEST="x y z" adds a world-space offset (previous - current) to every
	// skinned vertex, to check the per-vertex path while game time is frozen.
	static float test[3] = {};
	static const bool testing = getenv("OPENW3D_SKIN_MOTION_TEST") != nullptr &&
		sscanf(getenv("OPENW3D_SKIN_MOTION_TEST"), "%f %f %f", &test[0], &test[1], &test[2]) == 3;
	if (testing) {
		for (size_t i = 0; i < VertexMotion.size(); i += 3) {
			VertexMotion[i] += test[0];
			VertexMotion[i + 1] += test[1];
			VertexMotion[i + 2] += test[2];
		}
	}
}

void Device::SetMotionObject(const void *key, const D3DMATRIX *transform)
{
	DrawObject = key;
	MotionMoving = MotionHasMoved = false;
	static const bool disabled = getenv("OPENW3D_OBJECT_MOTION") && getenv("OPENW3D_OBJECT_MOTION")[0] == '0';
	if (key == nullptr || transform == nullptr || disabled) {
		return;
	}
	MotionObjectState &state = MotionObjects[key];
	if (state.Frame != MotionFrame) {
		// Seen last frame: its transform then is the previous one. Otherwise (new object, or a pointer
		// reused after a gap) treat it as not moving.
		state.Previous = state.Frame + 1 == MotionFrame ? state.Current : *transform;
		state.Current = *transform;
		state.Frame = MotionFrame;
	}
	state.Moved = state.Moved || memcmp(&state.Previous, &state.Current, sizeof(D3DMATRIX)) != 0;
	MotionHasMoved = state.Moved;
	D3DMATRIX previous = state.Previous;
	// OPENW3D_MOTION_TEST="x y z": pretend every object was offset by this world translation last
	// frame (checks the object motion path with the capture harness, whose game time is frozen).
	static const char *test = getenv("OPENW3D_MOTION_TEST");
	if (test != nullptr) {
		float x = 0.0f, y = 0.0f, z = 0.0f;
		sscanf(test, "%f %f %f", &x, &y, &z);
		previous._41 += x;
		previous._42 += y;
		previous._43 += z;
	}
	if (memcmp(&previous, &state.Current, sizeof(D3DMATRIX)) == 0) {
		return;		// not moving (exact: static objects keep their transform bit for bit)
	}
	D3DMATRIX inverse;
	if (!Invert(state.Current, inverse)) {
		return;
	}
	D3DMATRIX delta = Multiply(inverse, previous);
	float largest = 0.0f;
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			delta.m[i][j] -= i == j ? 1.0f : 0.0f;
			largest = std::max(largest, std::fabs(delta.m[i][j]));
		}
	}
	if (largest > 1e-6f) {
		MotionDelta = delta;
		MotionMoving = true;
		if (getenv("OPENW3D_MOTION_LOG") != nullptr && MotionLogged < 400) {
			++MotionLogged;
			Log("motion: frame %u key %p translation (%.4f %.4f %.4f) -> (%.4f %.4f %.4f)%c", MotionFrame, key,
				state.Previous._41, state.Previous._42, state.Previous._43, state.Current._41, state.Current._42, state.Current._43, 10);
		}
	}
}

void Device::Begin_World_Frame(void)
{
	HaveWorldCamera = false;
	OpaqueShapes.clear();
	TreeDraws.clear();
	GrassDraws.clear();		// draws noted after the last OpaqueWorldDone: their buffers may be gone
	Rt_Begin_Frame();
	++MotionFrame;
	if ((MotionFrame & 255) == 0) {
		for (auto it = Falls.begin(); it != Falls.end();) {		// waterfalls not seen for a while (another level)
			it = uint32_t(FrameNumber) - it->LastFrame > 3600 ? Falls.erase(it) : std::next(it);
		}
		for (auto it = MotionObjects.begin(); it != MotionObjects.end();) {
			it = it->second.Frame + 2 < MotionFrame ? MotionObjects.erase(it) : std::next(it);
		}
	}
	if (Temporal_Active()) {
		// DLSS / FSR: 8 phases per output pixel, i.e. 8 * (output / render)^2 (both programming guides).
		uint32_t phases = 8;
		const RhiUpscaler upscaler = Rhi_Get_Upscaler();
		if ((upscaler == RhiUpscaler::DLSS || upscaler == RhiUpscaler::FSR) && SceneColor.Width > 0 && SceneColor.Height > 0) {
			GpuImage *back = BackBuffer->Get_Gpu_Image();
			const double ratio = double(back->Width) * back->Height / (double(SceneColor.Width) * SceneColor.Height);
			phases = std::max(8u, uint32_t(std::ceil(8.0 * ratio)));
		}
		JitterIndex = JitterIndex % phases + 1;
		JitterX = Halton(JitterIndex, 2) - 0.5f;
		JitterY = Halton(JitterIndex, 3) - 0.5f;
	} else {
		JitterX = JitterY = 0.0f;
	}
}

bool Device::Run_Temporal_Upscaler(VkCommandBuffer cmd)
{
	if (!Temporal_Active() || MotionPipeline == VK_NULL_HANDLE || ObjectMotion.Image == VK_NULL_HANDLE) {
		HistoryValid = false;
		HavePreviousCamera = false;
		return false;
	}
	GpuImage *back = BackBuffer->Get_Gpu_Image();
	const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	bool fresh = false;
	if (!Ensure_Image(this, MotionVectors, VK_FORMAT_R16G16_SFLOAT, SceneColor.Width, SceneColor.Height, usage)) {
		return false;
	}
	for (GpuImage &history : History) {
		const bool existed = history.Image != VK_NULL_HANDLE && history.Width == back->Width && history.Height == back->Height;
		if (!Ensure_Image(this, history, VK_FORMAT_R16G16B16A16_SFLOAT, back->Width, back->Height, usage)) {
			return false;
		}
		fresh |= !existed;
	}
	Init_Layout(cmd, MotionVectors);
	Init_Layout(cmd, History[0]);
	Init_Layout(cmd, History[1]);

	// Reprojection: current clip -> previous clip. Without a camera report, assume a static camera.
	UpscaleConstants constants;
	memset(&constants, 0, sizeof(constants));
	D3DMATRIX inverse;
	const bool camera_ok = HaveWorldCamera && Invert(WorldViewProjection, inverse);
	if (camera_ok && HavePreviousCamera) {
		constants.reproject = Multiply(inverse, PreviousViewProjection);
	} else {
		constants.reproject = D3DMATRIX{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	}
	// Camera cut (teleport, cinematic cut, respawn): more than 10 m or 60 degrees in one frame. The
	// history shows another place, so start over (DLSS/FSR get the same reset).
	bool cut = false;
	if (camera_ok && HavePreviousCamera) {
		D3DMATRIX camera, previous_camera;
		if (Invert(WorldView, camera) && Invert(PreviousView, previous_camera)) {
			const float dx = camera._41 - previous_camera._41, dy = camera._42 - previous_camera._42, dz = camera._43 - previous_camera._43;
			const float forward = camera._31 * previous_camera._31 + camera._32 * previous_camera._32 + camera._33 * previous_camera._33;
			cut = dx * dx + dy * dy + dz * dz > 100.0f || forward < 0.5f;
		}
	}
	const bool reset = fresh || cut || !HistoryValid || !(camera_ok && HavePreviousCamera);
	constants.render[0] = float(SceneColor.Width);
	constants.render[1] = float(SceneColor.Height);
	constants.render[2] = JitterX;
	constants.render[3] = JitterY;
	constants.misc[0] = float(back->Width);
	constants.misc[1] = float(back->Height);
	constants.misc[2] = 0.1f;
	constants.misc[3] = reset ? 1.0f : 0.0f;
	// Object term of motion.comp; without a usable camera report it is dropped (zero matrices).
	const D3DMATRIX zero = {};
	constants.inverse_vp = camera_ok ? inverse : zero;
	constants.previous_vp = camera_ok ? (HavePreviousCamera ? PreviousViewProjection : WorldViewProjection) : zero;
	if (const char *debug = getenv("OPENW3D_TAAU_DEBUG")) {
		constants.misc[3] += debug[0] == '2' ? 4.0f : 2.0f;	// debug view (taau.comp); 2 = signed motion
	}

	GpuImage &previous = History[HistoryIndex ^ 1];
	GpuImage &current = History[HistoryIndex];
	const VkDescriptorImageInfo color_info = { PointClamp, SceneColor.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo depth_info = { PointClamp, SceneDepth.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo object_info = { PointClamp, ObjectMotion.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo motion_write = { VK_NULL_HANDLE, MotionVectors.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo motion_read = { PointClamp, MotionVectors.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo history_read = { LinearClamp, previous.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo history_write = { VK_NULL_HANDLE, current.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo reactive_info = { PointClamp, Reactive.View, VK_IMAGE_LAYOUT_GENERAL };
	auto write = [](uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo *info) {
		VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		w.dstBinding = binding;
		w.descriptorCount = 1;
		w.descriptorType = type;
		w.pImageInfo = info;
		return w;
	};

	// 1. Motion vectors
	{
		const VkWriteDescriptorSet writes[3] = {
			write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &object_info),
			write(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info),
			write(2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &motion_write),
		};
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, MotionPipeline);
		vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputeLayout, 0, 3, writes);
		vkCmdPushConstants(cmd, ComputeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
		vkCmdDispatch(cmd, (SceneColor.Width + 7) / 8, (SceneColor.Height + 7) / 8, 1);
		Barrier_All(cmd);
	}
	// 2. DLSS / FSR write the output into the history image (RGBA16F storage, output resolution).
	bool resolved = false;
	const RhiUpscaler upscaler = Rhi_Get_Upscaler();
	const bool external = (upscaler == RhiUpscaler::DLSS && Dlss_Available()) || (upscaler == RhiUpscaler::FSR && Fsr_Available());
	if (external && !(constants.misc[3] >= 2.0f)) {
		UpscaleFrame frame;
		frame.Cmd = cmd;
		frame.Color = &SceneColor;
		frame.Depth = &SceneDepth;
		frame.Motion = &MotionVectors;
		frame.Reactive = &Reactive;
		frame.Output = &current;
		frame.View = WorldView;
		frame.Projection = WorldProjection;
		frame.ClipToPreviousClip = constants.reproject;
		frame.JitterX = JitterX;
		frame.JitterY = JitterY;
		frame.Reset = reset;
		frame.FrameIndex = ExternalFrameIndex++;
		resolved = upscaler == RhiUpscaler::DLSS ? Dlss_Evaluate(frame) : Fsr_Evaluate(frame);
		if (resolved) {
			Barrier_All(cmd);
			BoundPipeline = VK_NULL_HANDLE;		// the SDK leaves its own pipeline/descriptor state bound
		}
	}
	// 2b. Built-in temporal resolve into the history
	if (!resolved) {
		const VkWriteDescriptorSet writes[6] = {
			write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &color_info),
			write(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info),
			write(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &motion_read),
			write(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &history_read),
			write(5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &history_write),
			write(6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &reactive_info),
		};
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, TaauPipeline);
		vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputeLayout, 0, 6, writes);
		vkCmdPushConstants(cmd, ComputeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
		vkCmdDispatch(cmd, (back->Width + 7) / 8, (back->Height + 7) / 8, 1);
		Barrier_All(cmd);
	}
	// 3. Motion blur / depth of field at the output resolution (the history stays unblurred), then
	// into the back buffer (format conversion only).
	Copy_Image(cmd, Post_Process(cmd, current, true), *back);
	if (getenv("OPENW3D_TAAU_DEBUG") != nullptr) {
		static unsigned logged = 0;
		if (logged++ < 3) {
			Log("taau: camera %d previous %d reset %d jitter %.3f %.3f%c", int(HaveWorldCamera), int(HavePreviousCamera), int(reset), JitterX, JitterY, 10);
		}
	}

	HistoryIndex ^= 1;
	HistoryValid = true;
	if (camera_ok) {
		PreviousViewProjection = WorldViewProjection;
		PreviousView = WorldView;
		HavePreviousCamera = true;
	} else {
		HavePreviousCamera = false;
	}
	return true;
}

} // namespace vkrhi
