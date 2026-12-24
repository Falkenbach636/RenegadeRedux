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
** Vulkan backend: the world pass (RhiRenderPhase::WORLD).
**
** The engine brackets the 3D world of a frame with SetRenderPhase(WORLD) ... SetRenderPhase(DEFAULT).
** While the phase is active and the engine renders to the back buffer (with the automatic depth
** buffer), draws and clears go to SceneColor/SceneDepth instead, which have the render resolution
** (Rhi_Get_Render_Scale() x back buffer). Viewports and clear rectangles are scaled to match.
**
**   enter: back buffer -> scene targets (keeps what was drawn/cleared before, e.g. Begin_Render's clear)
**   leave: scene targets -> back buffer (the upscale; DLSS/FSR replace this step later)
**
** Render-to-texture passes inside the world phase (other render targets) are not redirected.
*/

#include "vk_device.h"
#include "vk_dlss.h"

#include <algorithm>
#include <cmath>

namespace vkrhi {

bool Device::World_Redirect(void) const
{
	return Phase == RhiRenderPhase::WORLD && SceneColor.Image != VK_NULL_HANDLE && RenderTarget == BackBuffer &&
		(DepthStencil == nullptr || DepthStencil == AutoDepth);
}

GpuImage *Device::Color_Target(void)
{
	return World_Redirect() ? &SceneColor : RenderTarget->Get_Gpu_Image();
}

GpuImage *Device::Depth_Target(void)
{
	if (DepthStencil == nullptr) {
		return nullptr;
	}
	if (World_Redirect() && SceneDepth.Image != VK_NULL_HANDLE) {
		return &SceneDepth;
	}
	return DepthStencil->Get_Gpu_Image();
}

void Device::Target_Scale(float &x, float &y) const
{
	x = y = 1.0f;
	if (World_Redirect()) {
		x = float(SceneColor.Width) / float(std::max<UINT>(1, BackBuffer->Desc.Width));
		y = float(SceneColor.Height) / float(std::max<UINT>(1, BackBuffer->Desc.Height));
	}
}

D3DVIEWPORT9 Device::Effective_Viewport(void) const
{
	float sx, sy;
	Target_Scale(sx, sy);
	if (sx == 1.0f && sy == 1.0f) {
		return Viewport;
	}
	D3DVIEWPORT9 v = Viewport;
	const long x0 = std::lround(Viewport.X * sx), y0 = std::lround(Viewport.Y * sy);
	const long x1 = std::lround((Viewport.X + Viewport.Width) * sx), y1 = std::lround((Viewport.Y + Viewport.Height) * sy);
	v.X = DWORD(x0);
	v.Y = DWORD(y0);
	v.Width = DWORD(std::max(1L, x1 - x0));
	v.Height = DWORD(std::max(1L, y1 - y0));
	return v;
}

bool Device::Ensure_Scene_Targets(void)
{
	GpuImage *back = BackBuffer->Get_Gpu_Image();
	if (back == nullptr || back->Image == VK_NULL_HANDLE) {
		return false;
	}
	const float scale = Rhi_Get_Render_Scale();
	unsigned width = std::max(1u, unsigned(std::lround(back->Width * scale)));
	unsigned height = std::max(1u, unsigned(std::lround(back->Height * scale)));
	if (Rhi_Get_Upscaler() == RhiUpscaler::DLSS) {
		Dlss_Render_Size(back->Width, back->Height, scale, width, height);	// DLSS picks its render size
	}
	GpuImage *depth = AutoDepth ? AutoDepth->Get_Gpu_Image() : nullptr;

	// HDR: light above 1 survives in a float image until Hdr_Resolve tone maps it.
	const VkFormat color_format = HdrOn ? VK_FORMAT_R16G16B16A16_SFLOAT : back->Format;
	const bool color_ok = SceneColor.Image != VK_NULL_HANDLE && SceneColor.Width == width && SceneColor.Height == height &&
		SceneColor.Format == color_format;
	const bool depth_ok = depth == nullptr ||
		(SceneDepth.Image != VK_NULL_HANDLE && SceneDepth.Width == width && SceneDepth.Height == height && SceneDepth.Format == depth->Format);
	const bool motion_ok = Rhi_Get_Upscaler() == RhiUpscaler::NONE ||
		(ObjectMotion.Image != VK_NULL_HANDLE && ObjectMotion.Width == width && ObjectMotion.Height == height);
	if (color_ok && depth_ok && motion_ok) {
		return true;
	}
	Destroy_Image_Deferred(SceneColor);
	Destroy_Image_Deferred(SceneDepth);
	Destroy_Image_Deferred(ObjectMotion);
	Destroy_Image_Deferred(Reactive);
	SceneStorage = RtEnabled && color_format == VK_FORMAT_R16G16B16A16_SFLOAT;		// (Rt_In_Place)
	if (!Create_Image(SceneColor, color_format, width, height, 1,
			(SceneStorage ? VK_IMAGE_USAGE_STORAGE_BIT : 0) | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		return false;
	}
	if (depth && !Create_Image(SceneDepth, depth->Format, width, height, 1,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
			VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		Destroy_Image_Deferred(SceneColor);
		return false;
	}
	if (Rhi_Get_Upscaler() != RhiUpscaler::NONE &&
		!Create_Image(ObjectMotion, VK_FORMAT_R16G16B16A16_SFLOAT, width, height, 1,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		Log("Object motion target could not be created%c", 10);
	}
	if (ObjectMotion.Image != VK_NULL_HANDLE &&
		!Create_Image(Reactive, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		Destroy_Image_Deferred(ObjectMotion);
		Log("Reactive mask target could not be created%c", 10);
	}
	Log("World pass targets: %ux%u (render scale %.3f of %ux%u)%c", width, height, scale, back->Width, back->Height, 10);
	return true;
}

// Same size and format: exact copy. Otherwise a linear (colour) or nearest (depth) blit; depth
// formats that can't be blitted are cleared to the far plane instead.
void Device::Copy_Image(VkCommandBuffer cmd, GpuImage &src, GpuImage &dst)
{
	Init_Layout(cmd, src);
	Init_Layout(cmd, dst);
	const VkImageAspectFlags aspect = src.Aspect;
	if (src.Width == dst.Width && src.Height == dst.Height && src.Format == dst.Format) {
		VkImageCopy copy = {};
		copy.srcSubresource = { aspect, 0, 0, 1 };
		copy.dstSubresource = { aspect, 0, 0, 1 };
		copy.extent = { src.Width, src.Height, 1 };
		vkCmdCopyImage(cmd, src.Image, VK_IMAGE_LAYOUT_GENERAL, dst.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
		return;
	}
	const bool is_depth = (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
	if (is_depth) {
		VkFormatProperties props;
		vkGetPhysicalDeviceFormatProperties(Ctx->Physical, src.Format, &props);
		const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
		if ((props.optimalTilingFeatures & needed) != needed) {
			VkClearDepthStencilValue value = { 1.0f, 0 };
			VkImageSubresourceRange range = { dst.Aspect, 0, 1, 0, 1 };
			vkCmdClearDepthStencilImage(cmd, dst.Image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
			return;
		}
	}
	VkImageBlit blit = {};
	blit.srcSubresource = { aspect, 0, 0, 1 };
	blit.srcOffsets[1] = { int32_t(src.Width), int32_t(src.Height), 1 };
	blit.dstSubresource = { aspect, 0, 0, 1 };
	blit.dstOffsets[1] = { int32_t(dst.Width), int32_t(dst.Height), 1 };
	vkCmdBlitImage(cmd, src.Image, VK_IMAGE_LAYOUT_GENERAL, dst.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
		is_depth ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
}

void Device::SetRenderPhase(RhiRenderPhase phase)
{
	if (phase == Phase) {
		return;
	}
	Fall_Draw_Spray();
	End_Rendering();
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	GpuImage *back = BackBuffer->Get_Gpu_Image();
	GpuImage *depth = AutoDepth ? AutoDepth->Get_Gpu_Image() : nullptr;

	if (phase == RhiRenderPhase::WORLD) {
		if (!Ensure_Scene_Targets()) {
			return;		// stays in DEFAULT: the world renders natively
		}
		Copy_Image(cmd, *back, SceneColor);
		if (depth && SceneDepth.Image) {
			Copy_Image(cmd, *depth, SceneDepth);
		}
		if (ObjectMotion.Image != VK_NULL_HANDLE) {
			// Pixels no world draw covers (sky, clears) have no object motion.
			Init_Layout(cmd, ObjectMotion);
			const VkClearColorValue zero = {};
			const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			vkCmdClearColorImage(cmd, ObjectMotion.Image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
			ObjectMotion.WrittenByGpu = true;
			Init_Layout(cmd, Reactive);
			vkCmdClearColorImage(cmd, Reactive.Image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
			Reactive.WrittenByGpu = true;
		}
		Begin_World_Frame();
	} else if (SceneColor.Image != VK_NULL_HANDLE) {
		Barrier_All(cmd);
		Rt_End_World(cmd);		// acceleration structures for this frame + ray traced passes
		Hdr_Resolve(cmd);		// HDR: bloom + tone map back into 0..1
		if (!Run_Temporal_Upscaler(cmd)) {
			Copy_Image(cmd, Post_Process(cmd, SceneColor, false), *back);	// motion blur / depth of field
		}
		if (depth && SceneDepth.Image) {
			Copy_Image(cmd, SceneDepth, *depth);
		}
		back->WrittenByGpu = true;
	}
	Barrier_All(cmd);
	Phase = phase;
}

} // namespace vkrhi
