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
** Motion blur and depth of field (--motion-blur / --depth-of-field, both off by default).
**
** Post_Process runs on the finished world image at the output resolution: after the HDR resolve and
** after the upscaler (DLSS / FSR / TAAU want an unblurred input), before the HUD is drawn, so the HUD
** stays sharp. Order: depth of field, then motion blur.
**   depth of field: autofocus on what the crosshair points at (post_focus.comp, eased over ~0.25 s),
**          then a far-field disk blur (post_dof.comp). Nothing in front of the focus point blurs.
**   motion blur: along per-pixel motion (post_mblur.comp). With a temporal upscaler its motion vectors
**          are used (camera and moving objects); without one, camera motion comes from depth and the
**          previous frame's camera. A camera cut (teleport, respawn, cinematic cut) is not blurred.
** Both read the enhancement flags every frame, so the options apply at once. Strength overrides:
** OPENW3D_MOTION_BLUR / OPENW3D_DOF (0..2; 0 turns the effect off, any value turns it on).
** Compute passes on the upscaler's push-descriptor layout (ComputeLayout); no ray tracing needed.
*/

#include "vk_device.h"
#include "post_focus_comp.h"
#include "post_dof_comp.h"
#include "post_mblur_comp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp
D3DMATRIX Multiply(const D3DMATRIX &a, const D3DMATRIX &b);	// vk_upscale.cpp
bool Invert(const D3DMATRIX &in, D3DMATRIX &out);

namespace {

struct PostConstants
{
	D3DMATRIX reproject;
	float size[4];		// output width, height, render width, height
	float params[4];	// strength, motion vectors valid / focus blend, proj _33, proj _43
	float extra[4];		// max blur radius (output pixels), reset
};
static_assert(sizeof(PostConstants) == 112, "push constant layout");

// Effect strength: the option (on = 1), or OPENW3D_<name> when set (0..2).
float Strength(RhiEnhancement which, const char *env)
{
	if (const char *text = getenv(env)) {
		return std::min(std::max(float(atof(text)), 0.0f), 2.0f);
	}
	return Rhi_Get_Enhancement(which) ? 1.0f : 0.0f;
}

} // namespace

bool Device::Create_Post_Resources(void)
{
	if (ComputeLayout == VK_NULL_HANDLE) {
		return true;
	}
	VkFormatProperties props;
	vkGetPhysicalDeviceFormatProperties(Ctx->Physical, VK_FORMAT_R16G16B16A16_SFLOAT, &props);
	const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		VK_FORMAT_FEATURE_BLIT_SRC_BIT;
	if ((props.optimalTilingFeatures & needed) != needed) {
		Log("Motion blur / depth of field: not supported (RGBA16F storage / blit missing)%c", 10);
		return true;
	}
	PostFocusPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, post_focus_comp_spv, sizeof(post_focus_comp_spv));
	PostDofPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, post_dof_comp_spv, sizeof(post_dof_comp_spv));
	PostBlurPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, post_mblur_comp_spv, sizeof(post_mblur_comp_spv));
	if (PostFocusPipeline == VK_NULL_HANDLE || PostDofPipeline == VK_NULL_HANDLE || PostBlurPipeline == VK_NULL_HANDLE) {
		Log("Motion blur / depth of field: pipeline creation failed%c", 10);
		Destroy_Post_Resources();
	}
	return true;
}

void Device::Destroy_Post_Resources(void)
{
	for (VkPipeline *pipeline : { &PostFocusPipeline, &PostDofPipeline, &PostBlurPipeline }) {
		if (*pipeline != VK_NULL_HANDLE) {
			vkDestroyPipeline(Dev, *pipeline, nullptr);
			*pipeline = VK_NULL_HANDLE;
		}
	}
	for (GpuImage &image : PostColor) {
		Destroy_Image_Deferred(image);
	}
	Destroy_Image_Deferred(PostFocus);
	PostFocusValid = false;
	PostHavePrevious = false;
}

void Device::Post_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, GpuImage &input, GpuImage *motion, GpuImage &output,
	const void *constants, unsigned width, unsigned height)
{
	Init_Layout(cmd, input);
	Init_Layout(cmd, SceneDepth);
	Init_Layout(cmd, output);
	Init_Layout(cmd, PostFocus);
	if (motion != nullptr) {
		Init_Layout(cmd, *motion);
	}
	const VkDescriptorImageInfo input_info = { LinearClamp, input.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo depth_info = { PointClamp, SceneDepth.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo output_info = { VK_NULL_HANDLE, output.View, VK_IMAGE_LAYOUT_GENERAL };
	// Every binding a shader declares gets a valid image (an unused motion binding sees the input).
	const VkDescriptorImageInfo motion_info = { PointClamp, motion != nullptr ? motion->View : input.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo focus_info = { PointClamp, PostFocus.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkWriteDescriptorSet writes[5] = {
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &input_info, nullptr, nullptr },
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info, nullptr, nullptr },
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &output_info, nullptr, nullptr },
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &motion_info, nullptr, nullptr },
		{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &focus_info, nullptr, nullptr },
	};
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputeLayout, 0, 5, writes);
	vkCmdPushConstants(cmd, ComputeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PostConstants), constants);
	vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
	output.WrittenByGpu = true;
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
}

GpuImage &Device::Post_Process(VkCommandBuffer cmd, GpuImage &input, bool motion_valid)
{
	// Camera bookkeeping runs every frame, so turning motion blur on mid-game has a previous camera.
	D3DMATRIX inverse;
	const bool camera_ok = HaveWorldCamera && Invert(WorldViewProjection, inverse) && std::fabs(WorldProjection._34) == 1.0f;
	bool cut = !PostHavePrevious;
	if (camera_ok && PostHavePrevious) {
		D3DMATRIX camera, previous_camera;
		if (Invert(WorldView, camera) && Invert(PostPreviousView, previous_camera)) {
			const float dx = camera._41 - previous_camera._41, dy = camera._42 - previous_camera._42, dz = camera._43 - previous_camera._43;
			const float forward = camera._31 * previous_camera._31 + camera._32 * previous_camera._32 + camera._33 * previous_camera._33;
			cut = dx * dx + dy * dy + dz * dz > 100.0f || forward < 0.5f;
		}
	}
	// Test hook: OPENW3D_POST_FAKE_TURN=degrees pretends the camera turned that far since the
	// previous frame (motion blur in still captures).
	if (const char *turn = getenv("OPENW3D_POST_FAKE_TURN")) {
		if (camera_ok) {
			const float a = float(atof(turn)) * 3.14159265f / 180.0f;
			const D3DMATRIX yaw = { std::cos(a), 0, -std::sin(a), 0, 0, 1, 0, 0, std::sin(a), 0, std::cos(a), 0, 0, 0, 0, 1 };
			PostPreviousViewProjection = Multiply(Multiply(WorldView, yaw), WorldProjection);
			PostPreviousView = WorldView;
			PostHavePrevious = true;
			cut = false;
		}
	}
	PostConstants constants = {};
	constants.reproject =(camera_ok && !cut) ? Multiply(inverse, PostPreviousViewProjection) : D3DMATRIX{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	if (camera_ok) {
		PostPreviousViewProjection = WorldViewProjection;
		PostPreviousView = WorldView;
		PostHavePrevious = true;
	} else {
		PostHavePrevious = false;
	}
	const auto now = std::chrono::steady_clock::now();
	const double dt = PostHaveTime ? std::chrono::duration<double>(now - PostLastTime).count() : 0.0;
	PostLastTime = now;
	PostHaveTime = true;

	const float blur = PostBlurPipeline != VK_NULL_HANDLE ? Strength(RhiEnhancement::MOTION_BLUR, "OPENW3D_MOTION_BLUR") : 0.0f;
	const float dof = PostDofPipeline != VK_NULL_HANDLE ? Strength(RhiEnhancement::DEPTH_OF_FIELD, "OPENW3D_DOF") : 0.0f;
	if (dof <= 0.0f) {
		PostFocusValid = false;		// focus starts fresh when it is turned on again
	}
	if (blur > 0.0f || dof > 0.0f) {
		static unsigned logged = 0;
		if (logged < 2) {	// first frames only: which path runs
			++logged;
			Log("post: blur %.2f dof %.2f camera %d (have %d, _34 %.3f) cut %d depth %d input %ux%u%c", blur, dof, int(camera_ok),
				int(HaveWorldCamera), WorldProjection._34, int(cut), int(SceneDepth.Image != VK_NULL_HANDLE), input.Width, input.Height, 10);
		}
	}
	if ((blur <= 0.0f && dof <= 0.0f) || !camera_ok || SceneDepth.Image == VK_NULL_HANDLE || input.Image == VK_NULL_HANDLE) {
		return input;
	}
	const unsigned width = input.Width, height = input.Height;
	for (GpuImage &image : PostColor) {
		if (!Hdr_Ensure(image, width, height)) {
			return input;
		}
	}
	if (!Hdr_Ensure(PostFocus, 1, 1)) {
		return input;
	}
	constants.size[0] = float(width);
	constants.size[1] = float(height);
	constants.size[2] = float(SceneColor.Width);
	constants.size[3] = float(SceneColor.Height);
	constants.params[2] = WorldProjection._33 / WorldProjection._34;	// left- or right-handed
	constants.params[3] = WorldProjection._43;
	Barrier_All(cmd);

	GpuImage *current = &input;
	int next = 0;
	if (dof > 0.0f) {
		// Autofocus, eased with a ~0.25 s time constant (instant on the first frame and after a cut).
		const bool reset = !PostFocusValid || cut;
		constants.params[0] = dof;
		constants.params[1] = float(1.0 - std::exp(-std::min(dt, 0.5) / 0.25));
		constants.extra[0] = float(height) * 0.008f;	// ~8.6 px at 1080p
		constants.extra[1] = reset ? 1.0f : 0.0f;
		constants.extra[2] = getenv("OPENW3D_DOF_DEBUG") != nullptr ? 1.0f : 0.0f;
		Post_Dispatch(cmd, PostFocusPipeline, *current, nullptr, PostFocus, &constants, 1, 1);
		PostFocusValid = true;
		Post_Dispatch(cmd, PostDofPipeline, *current, nullptr, PostColor[next], &constants, width, height);
		current = &PostColor[next];
		next ^= 1;
	}
	if (blur > 0.0f && !cut) {
		const bool use_vectors = motion_valid && getenv("OPENW3D_POST_FAKE_TURN") == nullptr && MotionVectors.Image != VK_NULL_HANDLE &&
			MotionVectors.Width == SceneColor.Width && MotionVectors.Height == SceneColor.Height;
		constants.params[0] = blur;
		constants.params[1] = use_vectors ? 1.0f : 0.0f;
		constants.extra[0] = 0.0f;
		constants.extra[1] = 0.0f;
		constants.extra[2] = 0.0f;
		Post_Dispatch(cmd, PostBlurPipeline, *current, use_vectors ? &MotionVectors : nullptr, PostColor[next], &constants, width, height);
		current = &PostColor[next];
	}
	return *current;
}

} // namespace vkrhi
