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
** HDR world image, tone mapping and bloom (--hdr / OPENW3D_HDR).
**
** With HDR on, the world pass renders into an RGBA16F image instead of one in the back buffer's 8-bit
** format, so light above 1 survives: additive effects stack (explosions, muzzle flashes, glows),
** modulate-2x textures over bright vertex colours and the ray traced passes (dynamic lights, relight)
** no longer clip. Before the upscaler, Hdr_Resolve runs:
**   bloom: a bright pass + 13-tap downsample chain (half size down to ~8 px, at most 6 levels), then a
**          tent-filter upsample chain adding each level back (hdr_bloom_down / hdr_bloom_up.comp);
**   tone map: scene x exposure + bloom x strength through a curve that is the identity below the
**          shoulder (0.9: the original image is unchanged there) and rolls off smoothly to 1
**          (hdr_tonemap.comp). The result is back in 0..1, so the upscalers see what they always did.
** Compute passes on the upscaler's push-descriptor layout (ComputeLayout); no ray tracing needed.
*/

#include "vk_device.h"
#include "hdr_bloom_down_comp.h"
#include "hdr_bloom_up_comp.h"
#include "hdr_tonemap_comp.h"

#include <algorithm>
#include <cstdlib>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

namespace {

float Env_Float(const char *name, float value, float low, float high)
{
	const char *text = getenv(name);
	return text != nullptr ? std::min(std::max(float(atof(text)), low), high) : value;
}

struct HdrConstants
{
	float size[4];
	float params[4];
};

} // namespace

bool Device::Create_Hdr_Resources(void)
{
	HdrOn = Rhi_Get_Enhancement(RhiEnhancement::HDR);
	if (const char *hdr = getenv("OPENW3D_HDR")) {
		HdrOn = atoi(hdr) != 0;
	}
	if (!HdrOn) {
		return true;
	}
	HdrBloomStrength = Env_Float("OPENW3D_BLOOM", HdrBloomStrength, 0.0f, 4.0f);
	HdrBloomThreshold = Env_Float("OPENW3D_BLOOM_THRESHOLD", HdrBloomThreshold, 0.0f, 8.0f);
	HdrShoulder = Env_Float("OPENW3D_HDR_SHOULDER", HdrShoulder, 0.0f, 0.99f);
	HdrExposure = Env_Float("OPENW3D_HDR_EXPOSURE", HdrExposure, 0.1f, 8.0f);
	VkFormatProperties props;
	vkGetPhysicalDeviceFormatProperties(Ctx->Physical, VK_FORMAT_R16G16B16A16_SFLOAT, &props);
	const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
		VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	if (ComputeLayout == VK_NULL_HANDLE || (props.optimalTilingFeatures & needed) != needed) {
		Log("HDR: not supported (RGBA16F blending / storage / blit missing)%c", 10);
		HdrOn = false;
		return true;
	}
	BloomDownPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, hdr_bloom_down_comp_spv, sizeof(hdr_bloom_down_comp_spv));
	BloomUpPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, hdr_bloom_up_comp_spv, sizeof(hdr_bloom_up_comp_spv));
	TonemapPipeline = Rt_Compute_Pipeline(Dev, ComputeLayout, hdr_tonemap_comp_spv, sizeof(hdr_tonemap_comp_spv));
	if (BloomDownPipeline == VK_NULL_HANDLE || BloomUpPipeline == VK_NULL_HANDLE || TonemapPipeline == VK_NULL_HANDLE) {
		Log("HDR: pipeline creation failed%c", 10);
		Destroy_Hdr_Resources();
		HdrOn = false;
		return true;
	}
	Log("HDR: on (bloom %.2f above %.2f, shoulder %.2f, exposure %.2f)%c", HdrBloomStrength, HdrBloomThreshold, HdrShoulder, HdrExposure, 10);
	return true;
}

void Device::Destroy_Hdr_Resources(void)
{
	for (VkPipeline *pipeline : { &BloomDownPipeline, &BloomUpPipeline, &TonemapPipeline }) {
		if (*pipeline != VK_NULL_HANDLE) {
			vkDestroyPipeline(Dev, *pipeline, nullptr);
			*pipeline = VK_NULL_HANDLE;
		}
	}
	for (GpuImage &image : BloomDown) {
		Destroy_Image_Deferred(image);
	}
	for (GpuImage &image : BloomUp) {
		Destroy_Image_Deferred(image);
	}
	Destroy_Image_Deferred(HdrOutput);
}

bool Device::Hdr_Ensure(GpuImage &image, unsigned width, unsigned height)
{
	if (image.Image != VK_NULL_HANDLE && image.Width == width && image.Height == height) {
		return true;
	}
	Destroy_Image_Deferred(image);
	return Create_Image(image, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 1,
		VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
}

void Device::Hdr_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, GpuImage &input, VkSampler sampler, GpuImage *second, GpuImage &output,
	const float size[4], const float params[4])
{
	Init_Layout(cmd, input);
	Init_Layout(cmd, output);
	const VkDescriptorImageInfo input_info = { sampler, input.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo output_info = { VK_NULL_HANDLE, output.View, VK_IMAGE_LAYOUT_GENERAL };
	VkDescriptorImageInfo second_info = {};
	VkWriteDescriptorSet writes[3] = {};
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &input_info, nullptr, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &output_info, nullptr, nullptr };
	uint32_t count = 2;
	if (second != nullptr) {
		Init_Layout(cmd, *second);
		second_info = { LinearClamp, second->View, VK_IMAGE_LAYOUT_GENERAL };
		writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &second_info, nullptr, nullptr };
		count = 3;
	}
	HdrConstants constants;
	std::copy(size, size + 4, constants.size);
	std::copy(params, params + 4, constants.params);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputeLayout, 0, count, writes);
	vkCmdPushConstants(cmd, ComputeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
	vkCmdDispatch(cmd, (unsigned(size[0]) + 7) / 8, (unsigned(size[1]) + 7) / 8, 1);
	output.WrittenByGpu = true;
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
}

void Device::Hdr_Resolve(VkCommandBuffer cmd)
{
	if (!HdrOn || TonemapPipeline == VK_NULL_HANDLE || SceneColor.Image == VK_NULL_HANDLE || SceneColor.Format != VK_FORMAT_R16G16B16A16_SFLOAT) {
		return;
	}
	Barrier_All(cmd);
	// Bloom chain.
	GpuImage *bloom = nullptr;
	if (HdrBloomStrength > 0.0f) {
		unsigned widths[HDR_BLOOM_LEVELS], heights[HDR_BLOOM_LEVELS];
		int levels = 0;
		unsigned w = SceneColor.Width, h = SceneColor.Height;
		while (levels < HDR_BLOOM_LEVELS && w >= 16 && h >= 16) {
			w = (w + 1) / 2;
			h = (h + 1) / 2;
			widths[levels] = w;
			heights[levels] = h;
			if (!Hdr_Ensure(BloomDown[levels], w, h) || (levels > 0 && !Hdr_Ensure(BloomUp[levels - 1], widths[levels - 1], heights[levels - 1]))) {
				break;
			}
			++levels;
		}
		for (int i = 0; i < levels; ++i) {
			GpuImage &source = i == 0 ? SceneColor : BloomDown[i - 1];
			const float size[4] = { float(widths[i]), float(heights[i]), 1.0f / float(source.Width), 1.0f / float(source.Height) };
			const float params[4] = { i == 0 ? 1.0f : 0.0f, HdrBloomThreshold, HdrBloomThreshold * 0.5f, 0.0f };
			Hdr_Dispatch(cmd, BloomDownPipeline, source, LinearClamp, nullptr, BloomDown[i], size, params);
		}
		for (int i = levels - 2; i >= 0; --i) {
			GpuImage &smaller = i == levels - 2 ? BloomDown[levels - 1] : BloomUp[i + 1];
			const float size[4] = { float(widths[i]), float(heights[i]), 1.0f / float(smaller.Width), 1.0f / float(smaller.Height) };
			const float params[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
			Hdr_Dispatch(cmd, BloomUpPipeline, smaller, LinearClamp, &BloomDown[i], BloomUp[i], size, params);
		}
		if (levels >= 2) {
			bloom = &BloomUp[0];
		} else if (levels == 1) {
			bloom = &BloomDown[0];
		}
	}
	if (!Hdr_Ensure(HdrOutput, SceneColor.Width, SceneColor.Height)) {
		return;
	}
	const float size[4] = { float(SceneColor.Width), float(SceneColor.Height), 0.0f, 0.0f };
	// Bloom is a sum over the chain's levels (about one level's worth per level): normalized here.
	const float params[4] = { bloom != nullptr ? HdrBloomStrength / float(HDR_BLOOM_LEVELS) : 0.0f, HdrShoulder, HdrExposure, 0.5f };
	Hdr_Dispatch(cmd, TonemapPipeline, SceneColor, PointClamp, bloom != nullptr ? bloom : &SceneColor, HdrOutput, size, params);
	Copy_Image(cmd, HdrOutput, SceneColor);
	Barrier_All(cmd);
}

} // namespace vkrhi
