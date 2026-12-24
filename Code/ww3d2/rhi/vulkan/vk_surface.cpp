/*
**	Command & Conquer Renegade(tm)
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

/*
** What each pixel shows, once per frame for all ray traced passes (rt_surface.comp): the instance, triangle and
** barycentrics a ray from the eye finds at the pixel's depth, in RtSurface (RGBA32UI). The passes used to trace that
** ray each for themselves, over the whole screen, although most of them only deal with a few surfaces: the shadow /
** AO mask leaves relit pixels alone, indirect light is for people and vehicles, reflections for water and metal.
** The same pass lists the 8 x 8 tiles that have such surfaces (RtTiles); those passes, their filters and what puts
** their result into the picture are dispatched for these tiles only. Images that a filter reads beyond its tiles
** are cleared to "nothing here" first.
**
** With HDR the world image can be written by compute shaders: passes that change a pixel by itself do it in place
** instead of writing a second full image and copying it back. Without HDR (the back buffer's format) they write
** RtOutput for the whole screen and copy, as before.
*/

#include "vk_device.h"
#include "rt_surface_comp.h"
#include "rt_copy_tiles_comp.h"
#include "rt_denoise_comp.h"
#include "rt_composite_comp.h"
#include "rt_gi_apply_comp.h"
#include "rt_relight_apply_comp.h"
#include "rt_reflect_comp.h"
#include "rt_water_comp.h"
#include "rt_dynlight_comp.h"

#include <cstring>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

namespace {

struct TilesHeader		// rt_tiles.glsl RtTiles
{
	uint32_t args[4][4];	// VkDispatchIndirectCommand per list, room per list
	D3DMATRIX vp;
};

} // namespace

bool Device::Create_Surface_Pipelines(void)
{
	bool ok = true;
	auto make = [this, &ok](const uint32_t *code, size_t size, int list, bool in_place, int mode = 0) {
		const int32_t data[3] = { mode, list, in_place ? 1 : 0 };
		const VkSpecializationMapEntry entries[3] = { { 0, 0, 4 }, { 10, 4, 4 }, { 11, 8, 4 } };
		const VkSpecializationInfo info = { 3, entries, sizeof(data), data };
		const VkPipeline pipeline = Rt_Compute_Pipeline(Dev, RtLayout, code, size, &info);
		ok = ok && pipeline != VK_NULL_HANDLE;
		return pipeline;
	};
	RtSurfacePipeline = make(rt_surface_comp_spv, sizeof(rt_surface_comp_spv), -1, false);
	RtGiTilesPipeline = make(rt_denoise_comp_spv, sizeof(rt_denoise_comp_spv), RT_TILES_GI, false, 1);
	RtCompositeInPlace = make(rt_composite_comp_spv, sizeof(rt_composite_comp_spv), RT_TILES_LIGHT, true);
	RtGiApplyInPlace = make(rt_gi_apply_comp_spv, sizeof(rt_gi_apply_comp_spv), RT_TILES_GI, true);
	RtRelightApplyInPlace = make(rt_relight_apply_comp_spv, sizeof(rt_relight_apply_comp_spv), -1, true);
	RtReflectTilesPipeline = make(rt_reflect_comp_spv, sizeof(rt_reflect_comp_spv), RT_TILES_REFLECT, false);
	RtWaterTilesPipeline = make(rt_water_comp_spv, sizeof(rt_water_comp_spv), RT_TILES_WATER, false);
	RtDynLightInPlace = make(rt_dynlight_comp_spv, sizeof(rt_dynlight_comp_spv), -1, true);
	RtCopyReflectTiles = make(rt_copy_tiles_comp_spv, sizeof(rt_copy_tiles_comp_spv), RT_TILES_REFLECT, true);
	RtCopyWaterTiles = make(rt_copy_tiles_comp_spv, sizeof(rt_copy_tiles_comp_spv), RT_TILES_WATER, true);
	return ok;
}

void Device::Destroy_Surface_Pipelines(void)
{
	for (VkPipeline *pipeline : { &RtSurfacePipeline, &RtGiTilesPipeline, &RtCompositeInPlace, &RtGiApplyInPlace, &RtRelightApplyInPlace,
			&RtReflectTilesPipeline, &RtWaterTilesPipeline, &RtDynLightInPlace, &RtCopyReflectTiles, &RtCopyWaterTiles }) {
		if (*pipeline) vkDestroyPipeline(Dev, *pipeline, nullptr);
		*pipeline = VK_NULL_HANDLE;
	}
	Destroy_Image_Deferred(RtSurface);
	Rt_Destroy_Buffer(RtTiles, false);
}

// The image and the lists at the render resolution (before the frame's descriptors are written).
bool Device::Rt_Ensure_Surface(void)
{
	if (RtSurface.Image == VK_NULL_HANDLE || RtSurface.Width != SceneColor.Width || RtSurface.Height != SceneColor.Height) {
		Destroy_Image_Deferred(RtSurface);
		if (!Create_Image(RtSurface, VK_FORMAT_R32G32B32A32_UINT, SceneColor.Width, SceneColor.Height, 1, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
			return false;
		}
	}
	const uint32_t room = ((SceneColor.Width + 7) / 8) * ((SceneColor.Height + 7) / 8);
	if (RtTiles.Buffer == VK_NULL_HANDLE || RtTilesRoom < room) {
		Rt_Destroy_Buffer(RtTiles, true);
		RtTilesRoom = room;
		return Rt_Create_Buffer(sizeof(TilesHeader) + VkDeviceSize(room) * RT_TILE_LISTS * sizeof(uint32_t),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, 16, RtTiles);
	}
	return true;
}

// The world image can be the output of a pass that only changes pixels by themselves.
bool Device::Rt_In_Place(void) const
{
	return SceneStorage && SceneColor.Format == VK_FORMAT_R16G16B16A16_SFLOAT;
}

/*
** Before the first pass that reads it. Also clears what the tile passes of this frame leave out.
*/
bool Device::Rt_Surface_Pass(VkCommandBuffer cmd)
{
	const bool reflections = (Rt_Reflections_On() && RtStats.Reflective > 0) || (WaterOn && RtStats.Water > 0);
	const bool lights = (DynamicLightsOn || EmissiveLightsOn) && RtFrameDynamicLights > 0;
	const bool wet = WetOn && WeatherValid && Weather.wetness > 0.0f;
	if (!Rt_Relight_On() && !Rt_Lighting_On() && !(Rt_Gi_On() && RtStats.GiInstances > 0) && !reflections && !lights && !wet) {
		return true;		// nobody asks
	}
	RtPassConstants constants;
	if (RtSurface.Image == VK_NULL_HANDLE || RtTiles.Buffer == VK_NULL_HANDLE || !Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		return false;
	}
	Init_Layout(cmd, RtOutput);
	Init_Layout(cmd, RtSurface);
	auto clear = [this, cmd](GpuImage &image, float r, float g, float b, float a) {
		if (!Rt_Ensure_Image(image)) {
			return;
		}
		Init_Layout(cmd, image);
		const VkClearColorValue value = { { r, g, b, a } };
		const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCmdClearColorImage(cmd, image.Image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
	};
	if (Rt_Lighting_On()) {
		clear(RtMask[0], 0.0f, 1.0f, 0.0f, 0.0f);
		clear(RtMask[1], 0.0f, 1.0f, 0.0f, 0.0f);
		clear(RtReservoir[RtReservoirIndex ^ 1], -1.0f, 0.0f, 0.0f, -1.0f);		// the one this frame writes
	}
	if (Rt_Gi_On() && RtStats.GiInstances > 0) {
		clear(RtGi[0], 0.0f, 0.0f, 0.0f, -1.0f);
		clear(RtGi[1], 0.0f, 0.0f, 0.0f, -1.0f);
	}
	TilesHeader header = {};
	for (uint32_t (&args)[4] : header.args) {
		args[1] = args[2] = 1;
		args[3] = RtTilesRoom;
	}
	header.vp = WorldViewProjection;
	vkCmdUpdateBuffer(cmd, RtTiles.Buffer, 0, sizeof(header), &header);
	Barrier_All(cmd);
	Rt_Mark(cmd, "surface clear", true);
	constants.params[0] = WaterOn && RtStats.Water > 0 ? 1.0f : 0.0f;
	constants.params[1] = RtShadowDebug != 0 ? 1.0f : 0.0f;
	Rt_Dispatch(cmd, RtSurfacePipeline, &constants, RtOutput, SceneColor, SceneColor);
	return true;
}

// Reflections and water read the picture around a pixel too: into RtOutput, then back, both for the tiles of the list.
void Device::Rt_Dispatch_And_Copy(VkCommandBuffer cmd, VkPipeline whole, VkPipeline tiles, VkPipeline copy, const RtPassConstants &constants, int list, bool all)
{
	if (all || !Rt_In_Place()) {
		Rt_Dispatch(cmd, whole, &constants, RtOutput, SceneColor, SceneColor);
		Copy_Image(cmd, RtOutput, SceneColor);
		Barrier_All(cmd);
		return;
	}
	Rt_Dispatch(cmd, tiles, &constants, RtOutput, SceneColor, SceneColor, nullptr, list);
	Rt_Dispatch(cmd, copy, &constants, SceneColor, RtOutput, RtOutput, nullptr, list);
}

} // namespace vkrhi
