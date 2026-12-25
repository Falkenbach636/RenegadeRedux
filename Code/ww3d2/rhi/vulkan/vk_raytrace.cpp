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
** Ray tracing scene (Phase 4): acceleration structures built from the world pass's own draws.
**
** The engine has no scene description the RHI could use, so the backend collects it from the draws:
** every opaque, depth-writing triangle-list draw of the world pass (the same set that defines the
** depth buffer) becomes a TLAS instance of a BLAS made from exactly the vertices and indices it drew,
** with its world transform.
**
** - BLASes are keyed by (vertex buffer, its version, index buffer, its version, draw range) and built
**   once; static level geometry is drawn the same way every frame, so after the first frames nothing
**   is rebuilt. Entries unused for RT_EVICT_FRAMES frames are freed.
** - Dynamic vertex buffers (CPU-skinned characters) change every frame: their BLASes are built for
**   the frame that drew them and freed after it (PREFER_FAST_BUILD).
** - Draws made with another camera than the world camera (the first-person weapon) are left out.
** - Instances carry the surface's lighting class (RhiDrawLighting): mask RT_MASK_STATIC for prelit
**   and unknown surfaces, RT_MASK_DYNAMIC for dynamically lit ones (custom index bit RT_CUSTOM_DYNAMIC).
** - The TLAS is rebuilt every frame from the instances seen in that frame (deduplicated: multi-pass
**   materials draw the same mesh several times).
** - Builds and the TLAS run when the world pass ends, before the upscaler, so the passes that trace
**   rays see this frame's scene.
*/

#include "vk_device.h"
#include "../../hdtexture.h"
#include "rt_debug_comp.h"
#include "rt_lighting_comp.h"
#include "rt_denoise_comp.h"
#include "rt_composite_comp.h"
#include "rt_reflect_comp.h"
#include "rt_gi_comp.h"
#include "rt_gi_apply_comp.h"
#include "rt_relight_comp.h"
#include "rt_relight_apply_comp.h"

#include <algorithm>
#include <string>
#include <chrono>
#include <cmath>
#include <cstring>

namespace vkrhi {

bool Rt_Invert(const D3DMATRIX &in, D3DMATRIX &out);	// vk_upscale.cpp
VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);

namespace {

const uint32_t RT_EVICT_FRAMES = 600;
const uint32_t RT_MASK_STATIC = 1;		// prelit / unknown surfaces
const uint32_t RT_MASK_DYNAMIC = 2;		// dynamically lit surfaces (characters, vehicles)
const uint32_t RT_CUSTOM_DYNAMIC = 1;
const uint32_t RT_CUSTOM_SUNLIT = 2;		// drawn with the sun among its lights
const uint32_t RT_PERSIST_FRAMES = 600;
const uint32_t RT_REFLECT_WATER = 1;		// mirror-like: Fresnel blend towards the reflection
const uint32_t RT_REFLECT_ENV = 2;		// environment-mapped (shiny): the reflection is added, like the env pass
const uint32_t RT_REFLECT_GLOSSY = 3;	// material pass: metal / polished surfaces by texture name (RtMaterial.surface)
const uint32_t RT_SURFACE_METAL = 1, RT_SURFACE_POLISHED = 2, RT_SURFACE_GLASS = 3;

/*
** Material pass: what a surface is made of, from its texture's file name. Renegade has no material
** data beyond textures; its names are descriptive (dsp_metal1, cht_tile, lv8_flr, glass-2). Rough
** materials win over shiny words (metal_nod_symbol_rust, lv8_stone-flr).
*/
static uint32_t Rt_Classify_Surface(const char *name)
{
	if (name == nullptr) {
		return 0;
	}
	std::string n(name);
	for (char &c : n) {
		c = char(tolower((unsigned char)c));
	}
	auto has = [&n](const char *word) { return n.find(word) != std::string::npos; };
	static const char *const rough[] = { "rust", "dirt", "drt", "earth", "stone", "wood", "conc", "terra", "grass", "sand", "rock",
		"mud", "dust", "carpet", "cloth", "bush", "tree", "grate", "dmg", "damage", "burn", "scorch", "decal", "rubble", "brick" };
	for (const char *word : rough) {
		if (has(word)) {
			return 0;
		}
	}
	if (has("glass") || has("glas") || has("windw") || has("window")) {
		return RT_SURFACE_GLASS;
	}
	if (has("metal") || has("metl") || has("mtl") || has("steel") || has("chrome") || has("plate") || has("alum")) {
		return RT_SURFACE_METAL;
	}
	if (has("tile") || has("flr") || has("flor") || has("floor") || has("marble") || has("polish")) {
		return RT_SURFACE_POLISHED;
	}
	return 0;
}

/*
** OPENW3D_RT_MATERIALS=1 (default 0): generated materials (hdtex/build_materials.py writes
** Data\HD\materials\materials.txt) decide which textures get glossy reflections and carry their roughness, metalness and
** AO to rt_reflect.comp, packed into the surface word (rt_common.glsl RT_SURFACE_MATERIAL). Textures
** without an entry, and glass (always by name: its bump map is skipped in vk_resources.cpp), keep the
** name heuristic above.
*/
const uint32_t RT_SURFACE_MATERIAL = 0x80000000u;

static bool Rt_Materials_On()
{
	static const bool on = [] {
		const char *text = getenv("OPENW3D_RT_MATERIALS");
		return text != nullptr && atoi(text) != 0;
	}();
	return on;
}

static uint32_t Rt_Material_Surface(const char *name, uint32_t name_class)
{
	float roughness, metalness, ao;
	if (name_class == RT_SURFACE_GLASS || !Rt_Materials_On() || !HDTextures::Find_Material(name, &roughness, &metalness, &ao)) {
		return name_class;
	}
	// Conservative: only smooth surfaces reflect; a rough map switches the name's guess off.
	uint32_t surface_class = 0;
	if (metalness >= 0.5f && roughness <= 0.6f) {
		surface_class = RT_SURFACE_METAL;
	} else if (roughness <= 0.45f) {
		surface_class = RT_SURFACE_POLISHED;
	}
	if (surface_class == 0) {
		return 0;
	}
	auto unorm = [](float v, float scale) { return uint32_t(std::min(std::max(v, 0.0f), 1.0f) * scale + 0.5f); };
	return surface_class | RT_SURFACE_MATERIAL | (unorm(roughness, 255.0f) << 8) | (unorm(metalness, 255.0f) << 16) |
		(unorm(ao, 127.0f) << 24);
}

// Texture names of light sources: lamps, light panels, screens, neon (drawn unlit and bright).
static bool Rt_Is_Glow_Name(const char *name)
{
	if (name == nullptr) {
		return false;
	}
	std::string n(name);
	for (char &c : n) {
		c = char(tolower((unsigned char)c));
	}
	auto has = [&n](const char *word) { return n.find(word) != std::string::npos; };
	if (has("lightning") || has("highlight") || has("flight") || has("lighthouse") || has("dmg") || has("off")) {
		return false;
	}
	return has("glow") || has("neon") || has("lamp") || has("lite") || has("light") || has("screen") || has("monitor") || has("bulb") ||
		has("flour") || has("fluor") || has("led_");
}

uint64_t Mix(uint64_t h, uint64_t v)
{
	h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
	return h * 0xFF51AFD7ED558CCDull;
}

// Byte offset of texture coordinate set 'set' (two floats or more) in an FVF vertex.
bool Rt_Texcoord_Offset(DWORD fvf, DWORD set, uint32_t &offset)
{
	switch (fvf & D3DFVF_POSITION_MASK) {
		case D3DFVF_XYZ: offset = 12; break;
		case D3DFVF_XYZB1: offset = 16; break;
		case D3DFVF_XYZB2: offset = 20; break;
		case D3DFVF_XYZB3: offset = 24; break;
		case D3DFVF_XYZB4: offset = 28; break;
		case D3DFVF_XYZB5: offset = 32; break;
		default: return false;
	}
	if (fvf & D3DFVF_NORMAL) offset += 12;
	if (fvf & D3DFVF_PSIZE) offset += 4;
	if (fvf & D3DFVF_DIFFUSE) offset += 4;
	if (fvf & D3DFVF_SPECULAR) offset += 4;
	const DWORD count = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
	if (set >= count) {
		return false;
	}
	for (DWORD i = 0; i <= set; ++i) {
		const unsigned size_code = (fvf >> (16 + i * 2)) & 3;
		const uint32_t components = size_code == D3DFVF_TEXTUREFORMAT1 ? 1 : size_code == D3DFVF_TEXTUREFORMAT3 ? 3 :
			size_code == D3DFVF_TEXTUREFORMAT4 ? 4 : 2;
		if (i == set) {
			return components >= 2;
		}
		offset += components * 4;
	}
	return false;
}

// Byte offset of the normal (float3) in an FVF vertex.
bool Rt_Normal_Offset(DWORD fvf, uint32_t &offset)
{
	switch (fvf & D3DFVF_POSITION_MASK) {
		case D3DFVF_XYZ: offset = 12; break;
		case D3DFVF_XYZB1: offset = 16; break;
		case D3DFVF_XYZB2: offset = 20; break;
		case D3DFVF_XYZB3: offset = 24; break;
		case D3DFVF_XYZB4: offset = 28; break;
		case D3DFVF_XYZB5: offset = 32; break;
		default: return false;
	}
	return (fvf & D3DFVF_NORMAL) != 0;
}

// Byte offset of the diffuse colour (D3DCOLOR) in an FVF vertex.
bool Rt_Diffuse_Offset(DWORD fvf, uint32_t &offset)
{
	switch (fvf & D3DFVF_POSITION_MASK) {
		case D3DFVF_XYZ: offset = 12; break;
		case D3DFVF_XYZB1: offset = 16; break;
		case D3DFVF_XYZB2: offset = 20; break;
		case D3DFVF_XYZB3: offset = 24; break;
		case D3DFVF_XYZB4: offset = 28; break;
		case D3DFVF_XYZB5: offset = 32; break;
		default: return false;
	}
	if (fvf & D3DFVF_NORMAL) offset += 12;
	if (fvf & D3DFVF_PSIZE) offset += 4;
	return (fvf & D3DFVF_DIFFUSE) != 0;
}

// Per instance (set 1, binding 0); instanceCustomIndex >> 2 is its index + 1. Mirrors rt_common.glsl.
struct RtMaterial
{
	uint32_t positions[2];	// device addresses (low, high) of the BLAS's float3 positions,
	uint32_t indices[2];	// uint32 indices,
	uint32_t uvs[2];		// float2 stage 0 UVs (RT_MATERIAL_UV),
	uint32_t colors[2];		// D3DCOLOR diffuse colours (RT_MATERIAL_COLOR),
	uint32_t normals[2];	// float3 vertex normals (RT_MATERIAL_NORMAL)
	uint32_t texture;		// slot in rt_textures[] (0: white)
	float alpha_ref;
	uint32_t alpha_func;	// D3DCMP_*
	uint32_t flags;			// RT_MATERIAL_*
	uint32_t reflect;		// RT_REFLECT_*
	float diffuse[3];		// FFP material diffuse (RT_MATERIAL_GI)
	float ambient[3];		// FFP ambient term: global ambient x material ambient (RT_MATERIAL_GI)
	uint32_t surface;		// RT_SURFACE_* (RT_REFLECT_GLOSSY), + RT_SURFACE_MATERIAL data
	float sun_ratio;		// sunlit dynamic draws: sun diffuse / the rest of the draw's light (0: unknown)
	float bump_scale;		// prelit: strength of the surface detail (rt_relight.comp)
	float to_world[12];		// the instance's transform
};
static_assert(sizeof(RtMaterial) == 144, "std430 layout of rt_common.glsl");
const uint32_t RT_MATERIAL_ALPHA = 1, RT_MATERIAL_UV = 2, RT_MATERIAL_COLOR = 4, RT_MATERIAL_DYNAMIC = 8, RT_MATERIAL_NORMAL = 16,
	RT_MATERIAL_GI = 32, RT_MATERIAL_DIFFUSE_VERTEX = 64, RT_MATERIAL_AMBIENT_VERTEX = 128, RT_MATERIAL_CONTAINS_EYE = 256,
	RT_MATERIAL_RELIGHT = 512, RT_MATERIAL_VIEW_MODEL = 1024;
const uint32_t RT_TEXTURES = 1024;
const uint32_t RT_MAX_MATERIALS = (1u << 21) - 2;		// (rt_pack_surface has 23 bits for the custom index)
const size_t RT_MAX_LIGHTS = 2048;			// local lights per frame (indices go through RGBA16F reservoirs)
const uint32_t RT_GRID_MAX_PER_CELL = 32;	// lights listed per grid cell (the strongest kept)
const VkDeviceSize RT_LIGHTS_HEADER = 144;	// rt_common.glsl RtLights header
const size_t RT_MAX_DYNAMIC_LIGHTS = 48;		// SetDynamicLights (after the level's lights)
const size_t RT_MAX_EMISSIVE_LIGHTS = 24;		// emissive surfaces (after the dynamic lights)

} // namespace


VkDeviceAddress Device::Rt_Address(VkBuffer buffer) const
{
	VkBufferDeviceAddressInfo info = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
	info.buffer = buffer;
	return vkGetBufferDeviceAddress(Dev, &info);
}

bool Device::Rt_Create_Buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, VkDeviceSize alignment, RtBuffer &out)
{
	out = RtBuffer();
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = std::max<VkDeviceSize>(size, 256);
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	VmaAllocationCreateInfo alloc = {};
	alloc.usage = VMA_MEMORY_USAGE_AUTO;
	if (host) {
		alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
	}
	VmaAllocationInfo result = {};
	const VkResult r = alignment > 1 ?
		vmaCreateBufferWithAlignment(Allocator, &info, &alloc, alignment, &out.Buffer, &out.Allocation, &result) :
		vmaCreateBuffer(Allocator, &info, &alloc, &out.Buffer, &out.Allocation, &result);
	if (r != VK_SUCCESS) {
		out = RtBuffer();
		return false;
	}
	out.Size = info.size;
	out.Mapped = static_cast<uint8_t *>(result.pMappedData);
	out.Address = Rt_Address(out.Buffer);
	return true;
}

void Device::Rt_Destroy_Buffer(RtBuffer &buffer, bool deferred)
{
	if (buffer.Buffer != VK_NULL_HANDLE) {
		if (deferred) {
			std::lock_guard<std::mutex> lock(DeferredMutex);
			Frames[FrameIndex].DeferredBuffers.emplace_back(buffer.Buffer, buffer.Allocation);
		} else {
			vmaDestroyBuffer(Allocator, buffer.Buffer, buffer.Allocation);
		}
	}
	buffer = RtBuffer();
}

bool Device::Create_Rt_Resources(void)
{
	RtEnabled = false;
	if (!RayTracingSupported) {
		return true;
	}
	VkPhysicalDeviceAccelerationStructurePropertiesKHR as_props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
	VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	props.pNext = &as_props;
	vkGetPhysicalDeviceProperties2(Ctx->Physical, &props);
	RtScratchAlignment = std::max<VkDeviceSize>(as_props.minAccelerationStructureScratchOffsetAlignment, 1);
	RtTimestampPeriod = props.properties.limits.timestampPeriod;
	VkQueryPoolCreateInfo query_info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
	query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	query_info.queryCount = 2 * FRAME_COUNT;
	if (vkCreateQueryPool(Dev, &query_info, nullptr, &RtQueryPool) != VK_SUCCESS) {
		RtQueryPool = VK_NULL_HANDLE;
	}

	// 0 depth, 1 TLAS, 2 output (storage), 3 input A, 4 input B, 5 second storage image (or the output again)
	// 6 grass height above the ground (1x1: no grass this frame), 7 reactive mask (1x1: none): how much
	// transparent things cover a pixel
	VkDescriptorSetLayoutBinding bindings[8] = {
		{ 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
	};
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 8;
	set_info.pBindings = bindings;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &RtSetLayout) != VK_SUCCESS) {
		return false;
	}
	// Set 1: materials and their textures, written once per frame (one set per frame slot).
	VkDescriptorSetLayoutBinding material_bindings[8] = {
		{ 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_TEXTURES, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
		{ 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },	// local lights
		{ 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },	// their grid
		{ 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },	// relighting exposure sums
		{ 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },	// tiles with work (vk_surface.cpp)
		{ 6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },	// the surface each pixel shows
		{ 7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },		// the same, to write it
	};
	VkDescriptorSetLayoutCreateInfo material_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	material_info.bindingCount = 8;
	material_info.pBindings = material_bindings;
	if (vkCreateDescriptorSetLayout(Dev, &material_info, nullptr, &RtMaterialSetLayout) != VK_SUCCESS) {
		return false;
	}
	const VkDescriptorPoolSize pool_sizes[3] = {
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5 * FRAME_COUNT },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (RT_TEXTURES + 1) * FRAME_COUNT },
		{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, FRAME_COUNT },
	};
	VkDescriptorPoolCreateInfo pool_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = FRAME_COUNT;
	pool_info.poolSizeCount = 3;
	pool_info.pPoolSizes = pool_sizes;
	if (vkCreateDescriptorPool(Dev, &pool_info, nullptr, &RtMaterialPool) != VK_SUCCESS) {
		return false;
	}
	for (RtFrameData &frame : RtFrames) {
		VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		alloc.descriptorPool = RtMaterialPool;
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts = &RtMaterialSetLayout;
		if (vkAllocateDescriptorSets(Dev, &alloc, &frame.MaterialSet) != VK_SUCCESS) {
			return false;
		}
	}
	VkSamplerCreateInfo sampler_info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler_info.magFilter = VK_FILTER_LINEAR;
	sampler_info.minFilter = VK_FILTER_LINEAR;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	sampler_info.maxLod = VK_LOD_CLAMP_NONE;
	if (vkCreateSampler(Dev, &sampler_info, nullptr, &RtTextureSampler) != VK_SUCCESS) {
		return false;
	}

	VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RtPassConstants) };
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	const VkDescriptorSetLayout set_layouts[2] = { RtSetLayout, RtMaterialSetLayout };
	layout_info.setLayoutCount = 2;
	layout_info.pSetLayouts = set_layouts;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &range;
	if (vkCreatePipelineLayout(Dev, &layout_info, nullptr, &RtLayout) != VK_SUCCESS) {
		return false;
	}
	RtDebugPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_debug_comp_spv, sizeof(rt_debug_comp_spv));
	if (RtDebugPipeline == VK_NULL_HANDLE) {
		Log("RT: debug pipeline creation failed%c", 10);
		return false;
	}
	const char *debug = getenv("OPENW3D_RT_DEBUG");
	RtDebugView = debug != nullptr ? atoi(debug) : 0;
	// Video options (Rhi_Set_Ray_Traced_*), overridden by the environment.
	const char *shadows = getenv("OPENW3D_RT_SHADOWS");
	RtShadowMode = shadows != nullptr ? atoi(shadows) : (Rhi_Get_Ray_Traced_Shadows() ? 1 : 0);
	RtAoStrength = Rhi_Get_Ray_Traced_AO() ? 0.6f : 0.0f;
	RtShadowDebug = getenv("OPENW3D_RT_SHADOW_DEBUG") ? atoi(getenv("OPENW3D_RT_SHADOW_DEBUG")) : 0;
	auto env_float = [](const char *name, float value, float low, float high) {
		const char *text = getenv(name);
		return text != nullptr ? std::min(std::max(float(atof(text)), low), high) : value;
	};
	auto env_int = [](const char *name, int value, int low, int high) {
		const char *text = getenv(name);
		return text != nullptr ? std::min(std::max(atoi(text), low), high) : value;
	};
	RtGlossy = env_int("OPENW3D_RT_GLOSSY", 1, 0, 1) != 0;
	RtShadowStrength = env_float("OPENW3D_RT_SHADOW_STRENGTH", RtShadowStrength, 0.0f, 1.0f);
	RtLocalShadowStrength = env_float("OPENW3D_RT_LOCAL_SHADOWS", RtLocalShadowStrength, 0.0f, 1.0f);
	const char *ao = getenv("OPENW3D_RT_AO");
	if (ao != nullptr) {
		// 1 = on at the default strength, or the strength itself (0..1)
		const float value = float(atof(ao));
		RtAoStrength = value >= 1.0f ? 0.6f : std::max(value, 0.0f);	// 0 = off
	}
	RtAoRadius = env_float("OPENW3D_RT_AO_RADIUS", RtAoRadius, 0.1f, 20.0f);
	RtShadowSamples = env_int("OPENW3D_RT_SHADOW_SAMPLES", RtShadowSamples, 1, 16);
	RtAoSamples = env_int("OPENW3D_RT_AO_SAMPLES", RtAoSamples, 1, 32);
	RtReflectStrength = Rhi_Get_Ray_Traced_Reflections() ? 1.0f : 0.0f;
	const char *reflections = getenv("OPENW3D_RT_REFLECTIONS");
	if (reflections != nullptr) {
		RtReflectStrength = std::min(std::max(float(atof(reflections)), 0.0f), 2.0f);	// 0 off, 1 default strength
	}
	RtReflectDebug = env_int("OPENW3D_RT_REFLECT_DEBUG", 0, 0, 2);
	RtGiStrength = Rhi_Get_Ray_Traced_GI() ? 1.0f : 0.0f;
	if (const char *gi = getenv("OPENW3D_RT_GI")) {
		RtGiStrength = std::min(std::max(float(atof(gi)), 0.0f), 2.0f);	// 0 off, 1 full replacement of the ambient term
	}
	RtGiSamples = env_int("OPENW3D_RT_GI_SAMPLES", RtGiSamples, 1, 32);
	RtGiRange = env_float("OPENW3D_RT_GI_RANGE", RtGiRange, 1.0f, 200.0f);
	RtGiDebug = env_int("OPENW3D_RT_GI_DEBUG", 0, 0, 2);
	RtRelightStrength = Rhi_Get_Ray_Traced_Relight() ? 1.0f : 0.0f;
	if (const char *relight = getenv("OPENW3D_RT_RELIGHT")) {
		RtRelightStrength = std::min(std::max(float(atof(relight)), 0.0f), 1.0f);	// 0 off, 1 the bake fully replaced
	}
	// (a temporal upscaler averages the noise of fewer rays)
	RtRelightSamples = env_int("OPENW3D_RT_RELIGHT_SAMPLES", Rhi_Get_Upscaler() != RhiUpscaler::NONE ? 2 : 4, 1, 32);
	RtRelightDebug = env_int("OPENW3D_RT_RELIGHT_DEBUG", 0, 0, 4);
	// Surface detail on prelit geometry comes with the bump map option (with or without relighting).
	RtRelightBump = env_float("OPENW3D_RT_RELIGHT_BUMP", BumpStrength > 0.0f ? 8.0f * BumpStrength : 0.0f, 0.0f, 20.0f);
	RtDenoisePasses = env_int("OPENW3D_RT_DENOISE", RtDenoisePasses, 0, 5);
	RtSunAngle = env_float("OPENW3D_RT_SUN_ANGLE", RtSunAngle, 0.0f, 0.2f);
	// Fixed settings of the lighting pass as specialization constants (ids 0..2).
	struct { int32_t shadow_samples, ao_samples; float sun_angle; int32_t list; } spec_data = { RtShadowSamples, RtAoSamples, RtSunAngle, RT_TILES_LIGHT };
	const VkSpecializationMapEntry spec_entries[4] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 }, { 10, 12, 4 } };
	const VkSpecializationInfo spec = { 4, spec_entries, sizeof(spec_data), &spec_data };
	RtLightingPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_lighting_comp_spv, sizeof(rt_lighting_comp_spv), &spec);
	const VkSpecializationMapEntry list_entry = { 10, 12, 4 };
	const VkSpecializationInfo list_spec = { 1, &list_entry, sizeof(spec_data), &spec_data };
	RtDenoisePipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_denoise_comp_spv, sizeof(rt_denoise_comp_spv), &list_spec);
	RtCompositePipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_composite_comp_spv, sizeof(rt_composite_comp_spv));
	RtReflectPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_reflect_comp_spv, sizeof(rt_reflect_comp_spv));
	{
		struct { int32_t samples; float range; int32_t list; } gi_data = { RtGiSamples, RtGiRange, RT_TILES_GI };
		const VkSpecializationMapEntry gi_entries[3] = { { 0, 0, 4 }, { 1, 4, 4 }, { 10, 8, 4 } };
		const VkSpecializationInfo gi_spec = { 3, gi_entries, sizeof(gi_data), &gi_data };
		RtGiPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_gi_comp_spv, sizeof(rt_gi_comp_spv), &gi_spec);
		const int32_t mode = 1;
		const VkSpecializationMapEntry mode_entry = { 0, 0, 4 };
		const VkSpecializationInfo mode_spec = { 1, &mode_entry, sizeof(mode), &mode };
		RtGiDenoisePipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_denoise_comp_spv, sizeof(rt_denoise_comp_spv), &mode_spec);
		RtGiApplyPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_gi_apply_comp_spv, sizeof(rt_gi_apply_comp_spv));
		struct { int32_t samples; float range; float sun_angle; float bump; } relight_data = { RtRelightSamples, RtGiRange, RtSunAngle, RtRelightBump };
		const VkSpecializationMapEntry relight_entries[4] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 }, { 3, 12, 4 } };
		const VkSpecializationInfo relight_spec = { 4, relight_entries, sizeof(relight_data), &relight_data };
		RtRelightPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_relight_comp_spv, sizeof(rt_relight_comp_spv), &relight_spec);
		RtRelightApplyPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_relight_apply_comp_spv, sizeof(rt_relight_apply_comp_spv));
	}
	if (RtLightingPipeline == VK_NULL_HANDLE || RtDenoisePipeline == VK_NULL_HANDLE || RtCompositePipeline == VK_NULL_HANDLE ||
		RtReflectPipeline == VK_NULL_HANDLE || RtGiPipeline == VK_NULL_HANDLE || RtGiDenoisePipeline == VK_NULL_HANDLE || RtGiApplyPipeline == VK_NULL_HANDLE ||
		RtRelightPipeline == VK_NULL_HANDLE || RtRelightApplyPipeline == VK_NULL_HANDLE || !Create_Surface_Pipelines()) {
		Log("RT: lighting pipeline creation failed%c", 10);
		return false;
	}
	// The scene is only built when a pass traces rays.
	VolumetricOn = Rhi_Get_Enhancement(RhiEnhancement::VOLUMETRIC_FOG);
	VolumetricFogQuality = Rhi_Get_Volumetric_Fog_Quality();
	if (const char *volumetric = getenv("OPENW3D_VOLUMETRIC")) {
		VolumetricOn = atoi(volumetric) != 0;
	}
	VolumetricStrength = env_float("OPENW3D_VOLUMETRIC_STRENGTH", VolumetricStrength, 0.0f, 8.0f);
	if (VolumetricOn && !Create_Volumetric_Pipeline()) {
		VolumetricOn = false;
	}
	SmokeOn = Rhi_Get_Enhancement(RhiEnhancement::VOLUMETRIC_SMOKE);
	if (const char *smoke = getenv("OPENW3D_SMOKE")) {
		SmokeOn = atoi(smoke) != 0;
	}
	Create_Fire();			// (vk_fire.cpp; the smoke pass draws the fire too)
	if ((SmokeOn || FireOn) && !Create_Smoke_Pipeline()) {
		SmokeOn = FireOn = false;
	}
	DynamicLightsOn = Rhi_Get_Enhancement(RhiEnhancement::DYNAMIC_LIGHTS);
	if (const char *dynamic = getenv("OPENW3D_DYNAMIC_LIGHTS")) {
		DynamicLightsOn = atoi(dynamic) != 0;
	}
	DynamicLightStrength = env_float("OPENW3D_DYNAMIC_LIGHT_STRENGTH", DynamicLightStrength, 0.0f, 8.0f);
	if (DynamicLightsOn && !Create_Dynlight_Pipeline()) {
		DynamicLightsOn = false;
	}
	EmissiveLightsOn = Rhi_Get_Enhancement(RhiEnhancement::EMISSIVE_LIGHTS);
	if (const char *emissive = getenv("OPENW3D_EMISSIVE_LIGHTS")) {
		EmissiveLightsOn = atoi(emissive) != 0;
	}
	EmissiveStrength = env_float("OPENW3D_EMISSIVE_STRENGTH", EmissiveStrength, 0.0f, 8.0f);
	if (EmissiveLightsOn && !DynamicLightsOn && !Create_Dynlight_Pipeline()) {
		EmissiveLightsOn = false;
	}
	WaterOn = Rhi_Get_Enhancement(RhiEnhancement::WATER);
	if (const char *water = getenv("OPENW3D_WATER")) {
		WaterOn = atoi(water) != 0;
	}
	WaterWaves = env_float("OPENW3D_WATER_WAVES", WaterWaves, 0.0f, 4.0f);
	WaterClarity = env_float("OPENW3D_WATER_CLARITY", WaterClarity, 0.0f, 50.0f);
	if (WaterOn && !Create_Water_Pipeline()) {
		WaterOn = false;
	}
	Create_Weather();
	RtEnabled = WaterOn || EmissiveLightsOn || DynamicLightsOn || SoftParticles || VolumetricOn || SmokeOn || RtDebugView != 0 || Rt_Lighting_On() || Rt_Reflections_On() || Rt_Gi_On() || Rt_Relight_On();
	Log("RT: scene %s; shadows %d (%d rays, strength %.2f, local lights %.2f), AO %.2f (%d rays, %.1f m), denoise %d, reflections %.2f, indirect %.2f (%d rays, %.0f m)%c", RtEnabled ? "on" : "off (no ray traced pass enabled)",
		RtShadowMode, RtShadowSamples, RtShadowStrength, RtShadowMode != 0 ? RtLocalShadowStrength : 0.0f, RtAoStrength, RtAoSamples, RtAoRadius, RtDenoisePasses, RtReflectStrength, RtGiStrength, RtGiSamples, RtGiRange, 10);
	Log("RT: level relighting %.2f (%d bounce rays, surface detail %.1f)%c", RtRelightStrength, RtRelightSamples, RtRelightBump, 10);
	return true;
}

void Device::Destroy_Rt_Resources(void)
{
	for (auto &entry : RtBlases) {
		if (entry.second.As) vkDestroyAccelerationStructureKHR(Dev, entry.second.As, nullptr);
		Rt_Destroy_Buffer(entry.second.Storage, false);
		Rt_Destroy_Buffer(entry.second.Attributes, false);
	}
	RtBlases.clear();
	for (RtFrameData &frame : RtFrames) {
		if (frame.Tlas) vkDestroyAccelerationStructureKHR(Dev, frame.Tlas, nullptr);
		frame.Tlas = VK_NULL_HANDLE;
		Rt_Destroy_Buffer(frame.TlasStorage, false);
		Rt_Destroy_Buffer(frame.Scratch, false);
		Rt_Destroy_Buffer(frame.Instances, false);
		for (auto &old : frame.DeferredAs) {
			vkDestroyAccelerationStructureKHR(Dev, old.first, nullptr);
			Rt_Destroy_Buffer(old.second, false);
		}
		frame.DeferredAs.clear();
	}
	RtPending.clear();
	RtFrameInstances.clear();
	Destroy_Image_Deferred(RtOutput);
	if (RtDebugPipeline) vkDestroyPipeline(Dev, RtDebugPipeline, nullptr);
	if (RtQueryPool) vkDestroyQueryPool(Dev, RtQueryPool, nullptr);
	if (RtMarkPool) vkDestroyQueryPool(Dev, RtMarkPool, nullptr);
	RtMarkPool = VK_NULL_HANDLE;
	if (RtMaterialPool) vkDestroyDescriptorPool(Dev, RtMaterialPool, nullptr);
	if (RtMaterialSetLayout) vkDestroyDescriptorSetLayout(Dev, RtMaterialSetLayout, nullptr);
	if (RtTextureSampler) vkDestroySampler(Dev, RtTextureSampler, nullptr);
	RtMaterialPool = VK_NULL_HANDLE;
	RtMaterialSetLayout = VK_NULL_HANDLE;
	RtTextureSampler = VK_NULL_HANDLE;
	for (RtFrameData &frame : RtFrames) {
		frame.MaterialSet = VK_NULL_HANDLE;
		Rt_Destroy_Buffer(frame.Materials, false);
		Rt_Destroy_Buffer(frame.Lights, false);
		Rt_Destroy_Buffer(frame.LightGrid, false);
		Rt_Destroy_Buffer(frame.Stats, false);
		Rt_Destroy_Buffer(frame.StatsRead, false);
		Rt_Destroy_Buffer(frame.Smoke, false);
	}
	RtQueryPool = VK_NULL_HANDLE;
	for (VkPipeline *pipeline : { &RtLightingPipeline, &RtDenoisePipeline, &RtCompositePipeline, &RtReflectPipeline, &RtGiPipeline, &RtGiDenoisePipeline, &RtGiApplyPipeline, &RtRelightPipeline, &RtRelightApplyPipeline }) {
		if (*pipeline) vkDestroyPipeline(Dev, *pipeline, nullptr);
		*pipeline = VK_NULL_HANDLE;
	}
	Destroy_Image_Deferred(RtMask[0]);
	Destroy_Image_Deferred(RtMask[1]);
	Destroy_Image_Deferred(RtReservoir[0]);
	Destroy_Image_Deferred(RtReservoir[1]);
	RtReservoirValid = false;
	Destroy_Image_Deferred(RtGi[0]);
	Destroy_Image_Deferred(RtGi[1]);
	Destroy_Image_Deferred(RtGiTexture);
	Destroy_Image_Deferred(RtRelight[0]);
	Destroy_Image_Deferred(RtRelight[1]);
	Destroy_Image_Deferred(RtRelightBaked);
	Destroy_Image_Deferred(RtFogHalf);
	Destroy_Surface_Pipelines();
	RtTransientKeys.clear();
	RtPersistent.clear();
	RtPersistentViews.clear();
	RtFrameBaseKeys.clear();
	RtEnvMarks.clear();
	Destroy_Volumetric_Pipeline();
	Destroy_Smoke_Pipeline();
	Destroy_Fire();
	Destroy_Dynlight_Pipeline();
	Destroy_Water_Pipeline();
	Destroy_Weather();
	if (RtLayout) vkDestroyPipelineLayout(Dev, RtLayout, nullptr);
	if (RtSetLayout) vkDestroyDescriptorSetLayout(Dev, RtSetLayout, nullptr);
	RtDebugPipeline = VK_NULL_HANDLE;
	RtLayout = VK_NULL_HANDLE;
	RtSetLayout = VK_NULL_HANDLE;
	RtEnabled = false;
}

/*
** Called by DrawIndexedPrimitive for every draw; keeps those that belong in the RT scene. Returns true
** when the draw should not be rasterised: an environment-map pass that ray traced reflections replace.
*/
bool Device::Rt_Record_Draw(D3DPRIMITIVETYPE type, INT base_vertex, UINT min_index, UINT num_vertices, UINT start_index, UINT prim_count)
{
	if (!RtEnabled || !World_Redirect() || Stream == nullptr || Indices == nullptr || StreamStride < 12 || type != D3DPT_TRIANGLELIST) {
		return false;
	}
	const UINT index_size = Indices->Desc.Format == D3DFMT_INDEX32 ? 4 : 2;
	const UINT index_count = prim_count * 3;
	const size_t first_vertex = StreamOffset / StreamStride + size_t(int64_t(base_vertex) + min_index);
	const size_t vertex_begin = size_t(StreamOffset) + size_t(int64_t(base_vertex) + min_index) * StreamStride;
	if (num_vertices == 0 || index_count == 0 || vertex_begin + size_t(num_vertices) * StreamStride > Stream->Storage.Data.size() ||
		size_t(start_index + index_count) * index_size > Indices->Storage.Data.size()) {
		return false;
	}
	const bool other_camera = HaveWorldCamera && memcmp(&Transforms[D3DTS_VIEW], &WorldView, sizeof(D3DMATRIX)) != 0;
	const D3DMATRIX &w = Transforms[D3DTS_WORLD];

	// The draw's geometry, independent of how it is shaded; with the transform it names one surface,
	// so a material's passes (base pass, environment-map pass) can be matched.
	uint64_t base_key = Mix(0, uint64_t(uintptr_t(&Stream->Storage)));
	base_key = Mix(base_key, Stream->Storage.Version);
	base_key = Mix(base_key, uint64_t(uintptr_t(&Indices->Storage)));
	base_key = Mix(base_key, Indices->Storage.Version);
	base_key = Mix(base_key, (uint64_t(first_vertex) << 32) | num_vertices);
	base_key = Mix(base_key, (uint64_t(start_index) << 32) | index_count);
	base_key = Mix(base_key, (uint64_t(StreamStride) << 32) | min_index);
	uint64_t reflect_key = base_key;
	for (int i = 0; i < 16; ++i) {
		uint32_t bits;
		memcpy(&bits, &(&w._11)[i], 4);
		reflect_key = Mix(reflect_key, bits);
	}

	// Environment-mapped passes (camera-space normal / reflection vector texture coordinates), blended
	// over a surface drawn earlier this frame: that surface is reflective. With ray traced reflections
	// the pass itself is not drawn; the reflection pass adds the real reflection instead.
	for (int stage = 0; stage < 2; ++stage) {
		const DWORD tci = StageStates[stage][D3DTSS_TEXCOORDINDEX] >> 16;
		if (Textures[stage] != nullptr && (tci == 1 || tci == 3) && RenderStates[D3DRS_ALPHABLENDENABLE] != 0 &&
			RenderStates[D3DRS_ZWRITEENABLE] == 0) {
			++RtStats.EnvDraws;
			if (!other_camera && RtFrameBaseKeys.count(reflect_key) != 0) {
				RtEnvMarks.insert(reflect_key);
				++RtStats.EnvMarked;
				if (Rt_Reflections_On()) {
					++RtStats.EnvSkipped;
					return true;
				}
			}
			return false;
		}
	}

	// The surfaces that define the depth buffer: opaque, depth-writing, transformed (not XYZRHW).
	if ((FVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW || DepthStencil == nullptr ||
		RenderStates[D3DRS_ZWRITEENABLE] == 0 || RenderStates[D3DRS_ALPHABLENDENABLE] != 0 ||
		(RenderStates[D3DRS_COLORWRITEENABLE] & 0xF) == 0) {
		return false;
	}
	// Stage 0's texture and plain texture coordinates (hit shading). Alpha-tested draws (fences,
	// foliage, grates) are traced with an any-hit alpha test of that texture; with generated or
	// transformed coordinates they stay out of the scene.
	const bool alpha = RenderStates[D3DRS_ALPHATESTENABLE] != 0;
	Texture *texture = static_cast<Texture *>(Textures[0]);
	GpuImage *image = texture ? texture->Get_Gpu_Image() : nullptr;
	const VkImageView view = image != nullptr ? image->View : VK_NULL_HANDLE;
	const DWORD tci = StageStates[0][D3DTSS_TEXCOORDINDEX];
	uint32_t uv_offset = 0;
	const bool has_uv = view != VK_NULL_HANDLE && (tci >> 16) == 0 && Rt_Texcoord_Offset(FVF, tci & 0xFFFF, uv_offset) && uv_offset + 8 <= StreamStride;
	if (alpha && (!has_uv || StageStates[0][D3DTSS_TEXTURETRANSFORMFLAGS] != 0)) {
		++RtStats.AlphaTested;
		return false;
	}
	uint32_t color_offset = 0;
	const bool has_color = (FVF & D3DFVF_DIFFUSE) != 0 && Rt_Diffuse_Offset(FVF, color_offset) && color_offset + 4 <= StreamStride;
	uint32_t normal_offset = 0;
	const bool has_normal = Rt_Normal_Offset(FVF, normal_offset) && normal_offset + 12 <= StreamStride;
	if (other_camera) {
		++RtStats.OtherCamera;		// first-person weapon: drawn with its own camera, not part of the world
		return false;
	}
	RtFrameBaseKeys.insert(reflect_key);
	if (RenderStates[D3DRS_FOGENABLE] != 0) {
		RtFogColor = RenderStates[D3DRS_FOGCOLOR];
		memcpy(&RtFogStart, &RenderStates[D3DRS_FOGSTART], 4);
		memcpy(&RtFogEnd, &RenderStates[D3DRS_FOGEND], 4);
		RtFogValid = true;
	}
	const bool transient = (Stream->Desc.Usage & D3DUSAGE_DYNAMIC) != 0;	// skins: new vertices every frame

	// What stays is named by its contents, not by where it lies in the buffers (vk_geometry.cpp).
	const uint64_t shape_key = transient ? base_key : Geometry_Key(vertex_begin, num_vertices, min_index, start_index, index_count);
	uint64_t key = Mix(shape_key, (uint64_t(has_normal ? normal_offset : 0xFFFF) << 32) | (uint64_t(has_uv ? uv_offset : 0xFFFF) << 16) | (has_color ? color_offset : 0xFFFF));
	if (transient) {
		key = Mix(key, 0xD1);
	}
	if (alpha) {
		key = Mix(key, 0xA1);
	}

	auto found = RtBlases.find(key);
	if (found == RtBlases.end()) {
		// New geometry: copy its positions, (rebased) indices and shading attributes for the build at the end of the pass.
		RtPendingBuild build;
		build.Key = key;
		build.Positions.resize(size_t(num_vertices) * 3);
		RtBlas blas;
		for (int k = 0; k < 3; ++k) {
			blas.Lo[k] = 1e30f;
			blas.Hi[k] = -1e30f;
		}
		const uint8_t *src = Stream->Storage.Data.data() + vertex_begin;
		for (UINT v = 0; v < num_vertices; ++v) {
			float *dst = &build.Positions[size_t(v) * 3];
			memcpy(dst, src + size_t(v) * StreamStride, 12);
			for (int k = 0; k < 3; ++k) {
				if (!std::isfinite(dst[k]) || std::fabs(dst[k]) > 1e7f) {
					dst[k] = 0.0f;
					++RtStats.BadVertices;
				}
				blas.Lo[k] = std::min(blas.Lo[k], dst[k]);
				blas.Hi[k] = std::max(blas.Hi[k], dst[k]);
			}
		}
		build.Indices.resize(index_count);
		const uint8_t *indices = Indices->Storage.Data.data() + size_t(start_index) * index_size;
		for (UINT i = 0; i < index_count; ++i) {
			const uint32_t value = index_size == 4 ? reinterpret_cast<const uint32_t *>(indices)[i] : reinterpret_cast<const uint16_t *>(indices)[i];
			// Index values address base_vertex + value; our vertex 0 is base_vertex + min_index.
			const int64_t local = int64_t(value) - int64_t(min_index);
			build.Indices[i] = (local >= 0 && local < int64_t(num_vertices)) ? uint32_t(local) : 0u;
		}
		if (has_uv) {
			build.Uvs.resize(size_t(num_vertices) * 2);
			for (UINT v = 0; v < num_vertices; ++v) {
				memcpy(&build.Uvs[size_t(v) * 2], src + size_t(v) * StreamStride + uv_offset, 8);
			}
		}
		if (has_normal) {
			build.Normals.resize(size_t(num_vertices) * 3);
			for (UINT v = 0; v < num_vertices; ++v) {
				float *n = &build.Normals[size_t(v) * 3];
				memcpy(n, src + size_t(v) * StreamStride + normal_offset, 12);
				if (!std::isfinite(n[0]) || !std::isfinite(n[1]) || !std::isfinite(n[2])) {
					n[0] = n[1] = 0.0f;
					n[2] = 1.0f;
				}
			}
		}
		if (has_color) {
			build.Colors.resize(num_vertices);
			for (UINT v = 0; v < num_vertices; ++v) {
				memcpy(&build.Colors[v], src + size_t(v) * StreamStride + color_offset, 4);
			}
		}
		RtPending.push_back(std::move(build));
		blas.Triangles = prim_count;
		blas.Transient = transient;
		blas.Alpha = alpha;
		blas.HasUv = has_uv;
		blas.HasColor = has_color;
		blas.HasNormal = has_normal;
		found = RtBlases.emplace(key, std::move(blas)).first;
		if (transient) {
			RtTransientKeys.push_back(key);
			++RtStats.Dynamic;
		}
	}
	found->second.LastFrame = RtFrameCounter;

	// Instance: the world transform. VkTransformMatrixKHR is 3x4 for column vectors; D3D's world
	// matrix is for row vectors (p' = p W), so the instance matrix is the transpose of W's first 3 columns.
	for (int i = 0; i < 16; ++i) {
		if (!std::isfinite((&w._11)[i]) || std::fabs((&w._11)[i]) > 1e7f) {
			++RtStats.BadTransforms;	// one non-finite instance would break the whole TLAS
			return false;
		}
	}
	RtInstanceRecord record;
	record.Key = key;
	record.ReflectKey = reflect_key;
	for (int r = 0; r < 3; ++r) {
		for (int c = 0; c < 4; ++c) {
			record.Transform.matrix[r][c] = w.m[c][r];
		}
	}
	// Facing: the raster culls by screen-space winding (D3D: clockwise = front, CULL_CCW default), ray
	// tracing by object-space winding, so a mirrored world matrix flips it. Two-sided draws stay two-sided.
	// Measured (OPENW3D_RT_DEBUG=2 on C&C_Field): with FLIP_FACING for CULL_CCW, 0.14% of pixels
	// disagree with the depth buffer when back faces are culled; without it, 93%.
	const DWORD cull = RenderStates[D3DRS_CULLMODE];
	if (cull == D3DCULL_NONE) {
		record.Flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	} else {
		const float det = w._11 * (w._22 * w._33 - w._23 * w._32) - w._12 * (w._21 * w._33 - w._23 * w._31) + w._13 * (w._21 * w._32 - w._22 * w._31);
		const bool flip = (cull == D3DCULL_CW) == (det < 0.0f);
		record.Flags = flip ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0;
	}
	const bool dynamic_lit = transient || DrawLighting == RhiDrawLighting::DYNAMIC;
	record.Mask = TraceMode == RhiTraceMode::SHADOW_ONLY ? 4u : TraceMode == RhiTraceMode::VIEW_MODEL ? 8u :	// rt_common.glsl RT_SEEN, RT_CASTS
		(dynamic_lit ? RT_MASK_DYNAMIC : RT_MASK_STATIC);
	record.Custom = dynamic_lit ? RT_CUSTOM_DYNAMIC : 0;
	if (dynamic_lit && SunValid && RenderStates[D3DRS_LIGHTING] != 0) {
		// The engine only adds the sun to the lights of objects that are in the sun (not indoors).
		// Without it there is no sunlight on the surface to take away.
		for (int i = 0; i < 8; ++i) {
			const D3DLIGHT9 &light = Lights[i];
			if (!LightEnabled[i] || light.Type != D3DLIGHT_DIRECTIONAL) {
				continue;
			}
			const float length = std::sqrt(light.Direction.x * light.Direction.x + light.Direction.y * light.Direction.y + light.Direction.z * light.Direction.z);
			if (length > 1e-6f && -(light.Direction.x * SunDirection[0] + light.Direction.y * SunDirection[1] + light.Direction.z * SunDirection[2]) > 0.99f * length) {
				record.Custom |= RT_CUSTOM_SUNLIT;
				++RtStats.Sunlit;
				// The sun's share of this draw's light, for shadows that take away what it gives: its
				// diffuse over the ambient term plus half the other lights' diffuse (their N.L is unknown).
				// The material diffuse scales the sun and the other lights alike; the ambient term uses
				// the material ambient relative to it.
				auto luma = [](const D3DCOLORVALUE &c) { return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b; };
				const DWORD g = RenderStates[D3DRS_AMBIENT];
				float ambient = (0.299f * float((g >> 16) & 255) + 0.587f * float((g >> 8) & 255) + 0.114f * float(g & 255)) / 255.0f;
				float others = 0.0f;
				for (int j = 0; j < 8; ++j) {
					if (LightEnabled[j]) {
						ambient += luma(Lights[j].Ambient);
						if (j != i) {
							others += luma(Lights[j].Diffuse);
						}
					}
				}
				const bool vertex_colors = RenderStates[D3DRS_COLORVERTEX] != 0 && (FVF & D3DFVF_DIFFUSE) != 0;
				const bool material_ratio = !vertex_colors || (RenderStates[D3DRS_AMBIENTMATERIALSOURCE] != D3DMCS_COLOR1 &&
					RenderStates[D3DRS_DIFFUSEMATERIALSOURCE] != D3DMCS_COLOR1);
				if (material_ratio) {
					ambient *= luma(Material.Ambient) / std::max(luma(Material.Diffuse), 0.05f);
				}
				record.SunRatio = luma(light.Diffuse) / std::max(ambient + 0.5f * others, 0.02f);
				break;
			}
		}
	}
	if (!RtSceneLightsValid && dynamic_lit && RenderStates[D3DRS_LIGHTING] != 0 && RtShadowMode != 0 && RtLocalShadowStrength > 0.0f) {
		Rt_Gather_Lights();
	}
	record.Texture = view;
	if (EmissiveLightsOn && texture != nullptr && !alpha) {
		// Emissive surfaces as lights: self-lit lit draws, unlit draws of glowing textures.
		float tint[3] = { 0.0f, 0.0f, 0.0f };
		if (RenderStates[D3DRS_LIGHTING] != 0) {
			const bool emissive_vertex = RenderStates[D3DRS_COLORVERTEX] != 0 && has_color && RenderStates[D3DRS_EMISSIVEMATERIALSOURCE] == D3DMCS_COLOR1;
			const float e = std::max(Material.Emissive.r, std::max(Material.Emissive.g, Material.Emissive.b));
			if (emissive_vertex) {
				tint[0] = tint[1] = tint[2] = 1.0f;
			} else if (e > 0.2f) {
				tint[0] = Material.Emissive.r;
				tint[1] = Material.Emissive.g;
				tint[2] = Material.Emissive.b;
			}
		} else if (texture->Glow && RenderStates[D3DRS_ALPHABLENDENABLE] == 0) {
			tint[0] = tint[1] = tint[2] = 1.0f;
		}
		if (tint[0] + tint[1] + tint[2] > 0.0f) {
			Rt_Add_Emissive(texture, w, found->second.Lo, found->second.Hi, tint);
		}
	}
	// Indirect lighting replaces the FFP ambient term of dynamically lit surfaces whose colour is
	// texture x lit diffuse (stage 0 MODULATE / SELECTARG2, the way W3D draws them).
	if (dynamic_lit && RenderStates[D3DRS_LIGHTING] != 0) {
		const DWORD op = StageStates[0][D3DTSS_COLOROP];
		const DWORD arg1 = StageStates[0][D3DTSS_COLORARG1] & D3DTA_SELECTMASK, arg2 = StageStates[0][D3DTSS_COLORARG2] & D3DTA_SELECTMASK;
		const bool modulate = op == D3DTOP_MODULATE && ((arg1 == D3DTA_TEXTURE && arg2 == D3DTA_DIFFUSE) || (arg1 == D3DTA_DIFFUSE && arg2 == D3DTA_TEXTURE));
		const bool diffuse_only = (op == D3DTOP_SELECTARG2 && arg2 == D3DTA_DIFFUSE) || (op == D3DTOP_SELECTARG1 && arg1 == D3DTA_DIFFUSE);
		// Self-lit (emissive) surfaces such as terminal screens saturate the lit colour: their ambient
		// share is not what the term says, and they do not need light from the scene. Left alone.
		const bool emissive_vertex = RenderStates[D3DRS_COLORVERTEX] != 0 && has_color && RenderStates[D3DRS_EMISSIVEMATERIALSOURCE] == D3DMCS_COLOR1;
		const bool emissive = emissive_vertex || std::max(Material.Emissive.r, std::max(Material.Emissive.g, Material.Emissive.b)) > 0.2f;
		if ((modulate || diffuse_only) && !emissive) {
			const DWORD g = RenderStates[D3DRS_AMBIENT];
			float ambient[3] = { float((g >> 16) & 255) / 255.0f, float((g >> 8) & 255) / 255.0f, float(g & 255) / 255.0f };
			for (int i = 0; i < 8; ++i) {
				if (LightEnabled[i]) {
					ambient[0] += Lights[i].Ambient.r;
					ambient[1] += Lights[i].Ambient.g;
					ambient[2] += Lights[i].Ambient.b;
				}
			}
			const bool vertex_colors = RenderStates[D3DRS_COLORVERTEX] != 0 && has_color;
			const bool ambient_vertex = vertex_colors && RenderStates[D3DRS_AMBIENTMATERIALSOURCE] == D3DMCS_COLOR1;
			const bool diffuse_vertex = vertex_colors && RenderStates[D3DRS_DIFFUSEMATERIALSOURCE] == D3DMCS_COLOR1;
			const float mat_ambient[3] = { Material.Ambient.r, Material.Ambient.g, Material.Ambient.b };
			const float mat_diffuse[3] = { Material.Diffuse.r, Material.Diffuse.g, Material.Diffuse.b };
			for (int k = 0; k < 3; ++k) {
				record.Ambient[k] = ambient[k] * (ambient_vertex ? 1.0f : mat_ambient[k]);	// vertex: x the vertex colour in the shader
				record.Diffuse[k] = diffuse_vertex ? 1.0f : mat_diffuse[k];
			}
			record.Gi = true;
			record.GiFlags = (ambient_vertex ? RT_MATERIAL_AMBIENT_VERTEX : 0) | (diffuse_vertex ? RT_MATERIAL_DIFFUSE_VERTEX : 0);
			RtGlobalAmbient = g;
			if (diffuse_only) {
				record.Texture = VK_NULL_HANDLE;	// white
			}
		}
	}
	record.Object = DrawObject;
	record.SelfLit = !dynamic_lit && texture != nullptr && texture->SelfLit;
	// Level relighting: prelit draws whose colour is texture x vertex colour (the baked light), or the
	// vertex colour alone.
	// Not lamps, screens and lit windows: they shine by themselves.
	if (!dynamic_lit && RenderStates[D3DRS_LIGHTING] == 0 && has_color && !(texture != nullptr && texture->SelfLit)) {
		const DWORD op = StageStates[0][D3DTSS_COLOROP];
		const DWORD arg1 = StageStates[0][D3DTSS_COLORARG1] & D3DTA_SELECTMASK, arg2 = StageStates[0][D3DTSS_COLORARG2] & D3DTA_SELECTMASK;
		record.Relight = (op == D3DTOP_MODULATE && ((arg1 == D3DTA_TEXTURE && arg2 == D3DTA_DIFFUSE) || (arg1 == D3DTA_DIFFUSE && arg2 == D3DTA_TEXTURE))) ||
			(op == D3DTOP_SELECTARG2 && arg2 == D3DTA_DIFFUSE) || (op == D3DTOP_SELECTARG1 && arg1 == D3DTA_DIFFUSE);
	}
	if (alpha) {
		record.Alpha = true;
		record.AlphaFunc = RenderStates[D3DRS_ALPHAFUNC];
		record.AlphaRef = float(RenderStates[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
		++RtStats.AlphaInstances;
	}
	// Water: a large, flat, horizontal opaque surface with animated texture coordinates.
	if (!dynamic_lit && (StageStates[0][D3DTSS_TEXTURETRANSFORMFLAGS] != 0 || StageStates[1][D3DTSS_TEXTURETRANSFORMFLAGS] != 0)) {
		const RtBlas &blas = found->second;
		float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
		for (int corner = 0; corner < 8; ++corner) {
			const float p[3] = { (corner & 1) ? blas.Hi[0] : blas.Lo[0], (corner & 2) ? blas.Hi[1] : blas.Lo[1], (corner & 4) ? blas.Hi[2] : blas.Lo[2] };
			for (int k = 0; k < 3; ++k) {
				const float x = p[0] * w.m[0][k] + p[1] * w.m[1][k] + p[2] * w.m[2][k] + w.m[3][k];
				lo[k] = std::min(lo[k], x);
				hi[k] = std::max(hi[k], x);
			}
		}
		const float extent = std::max(hi[0] - lo[0], hi[1] - lo[1]);
		if (extent > 20.0f && hi[2] - lo[2] < 0.02f * extent + 0.05f) {
			record.Reflect = RT_REFLECT_WATER;
			++RtStats.Water;
		}
	}
	record.BumpScale = texture != nullptr ? texture->BumpScale : 1.0f;
	// Material pass: shiny surfaces by texture name get glossy reflections.
	if (record.Reflect == 0 && RtGlossy && texture != nullptr && texture->SurfaceClass != 0 && !alpha) {
		record.Reflect = RT_REFLECT_GLOSSY;
		record.Surface = texture->SurfaceClass;
	}
	uint64_t instance_key = Mix(key, record.Flags | (record.Mask << 8));
	if (alpha) {
		instance_key = Mix(instance_key, uint64_t(uintptr_t(view)));
	}
	for (int r = 0; r < 3; ++r) {
		for (int c = 0; c < 4; ++c) {
			uint32_t bits;
			memcpy(&bits, &record.Transform.matrix[r][c], 4);
			instance_key = Mix(instance_key, bits);
		}
	}
	// Alpha-tested instances are not kept (the instance key would need their texture).
	if (!transient && !alpha && DrawLighting == RhiDrawLighting::BAKED) {
		RtPersistentInstance &persistent = RtPersistent[instance_key];
		persistent.Record = record;
		persistent.LastFrame = RtFrameCounter;
		if (view != VK_NULL_HANDLE) {
			RtPersistentViews.insert(view);
		}
		return false;
	}
	if (RtInstanceKeys.insert(instance_key).second) {
		RtFrameInstances.push_back(record);
	}
	return false;
}

void Device::Rt_Begin_Frame(void)
{
	++RtFrameCounter;
	RtFrameInstances.clear();
	RtInstanceKeys.clear();
	RtFrameBaseKeys.clear();
	RtEnvMarks.clear();
	RtFogValid = false;
	RtFrameLights.clear();
	RtEmissive.clear();
	RtSmokeParticles.clear();
	RtStats = RtFrameStats();
	RtWorldEnded = false;
	Rt_Update_Particle_Set();
}

/*
** Lit particles: point this slot's particle set at its TLAS (from FRAME_COUNT frames ago; the slot's
** fence has been waited) and its light buffers (rewritten by the host this frame before submission).
*/
void Device::Rt_Update_Particle_Set(void)
{
	if (!LitParticles || ParticleSets[FrameIndex] == VK_NULL_HANDLE) {
		return;
	}
	RtFrameData &frame = RtFrames[FrameIndex];
	ParticleSetValid[FrameIndex] = false;
	if (!frame.TlasBuilt || frame.Tlas == VK_NULL_HANDLE || frame.Lights.Buffer == VK_NULL_HANDLE || frame.LightGrid.Buffer == VK_NULL_HANDLE) {
		return;
	}
	VkWriteDescriptorSetAccelerationStructureKHR as_info = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
	as_info.accelerationStructureCount = 1;
	as_info.pAccelerationStructures = &frame.Tlas;
	const VkDescriptorBufferInfo light_info = { frame.Lights.Buffer, 0, VK_WHOLE_SIZE };
	const VkDescriptorBufferInfo grid_info = { frame.LightGrid.Buffer, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet writes[3] = {};
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as_info, ParticleSets[FrameIndex], 0, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ParticleSets[FrameIndex], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &light_info, nullptr };
	writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ParticleSets[FrameIndex], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &grid_info, nullptr };
	vkUpdateDescriptorSets(Dev, 3, writes, 0, nullptr);
	ParticleSetValid[FrameIndex] = true;
}

/*
** End of the world pass: build new BLASes, the TLAS, then run the passes that trace rays.
*/
void Device::Rt_End_World(VkCommandBuffer cmd)
{
	RtWorldEnded = true;
	if (!RtEnabled) {
		return;
	}
	RtFrameData &frame = RtFrames[FrameIndex];
	// GPU time of the RT work (this slot's previous frame has finished): OPENW3D_RT_LOG reports it.
	if (RtQueryPool != VK_NULL_HANDLE) {
		if (RtQueryWritten[FrameIndex]) {
			uint64_t ticks[2] = {};
			if (vkGetQueryPoolResults(Dev, RtQueryPool, 2 * FrameIndex, 2, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
				ticks[1] >= ticks[0]) {
				RtGpuMsSum += double(ticks[1] - ticks[0]) * RtTimestampPeriod * 1e-6;
				++RtGpuMsCount;
			}
		}
		vkCmdResetQueryPool(cmd, RtQueryPool, 2 * FrameIndex, 2);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, RtQueryPool, 2 * FrameIndex);
	}
	if (RtGpuMsCount >= 60) {
		static const bool log_time = getenv("OPENW3D_RT_LOG") != nullptr;
		if (log_time) {
			Log("RT: GPU time %.3f ms/frame (average of %u frames, %ux%u)%c", RtGpuMsSum / RtGpuMsCount, RtGpuMsCount, SceneColor.Width, SceneColor.Height, 10);
		}
		RtGpuMsSum = 0.0;
		RtGpuMsCount = 0;
	}
	for (auto &old : frame.DeferredAs) {
		vkDestroyAccelerationStructureKHR(Dev, old.first, nullptr);
		Rt_Destroy_Buffer(old.second, false);
	}
	frame.DeferredAs.clear();
	Rt_Forget_Dead_Views();
	Rt_Mark(cmd, nullptr);

	Tree_Trace();

	// 1. BLAS builds for new geometry (one batch).
	if (!RtPending.empty()) {
		std::vector<VkAccelerationStructureGeometryKHR> geometries(RtPending.size());
		std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos(RtPending.size());
		std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(RtPending.size());
		std::vector<const VkAccelerationStructureBuildRangeInfoKHR *> range_ptrs(RtPending.size());
		std::vector<VkDeviceSize> scratch_offsets(RtPending.size());
		std::vector<uint64_t> keys(RtPending.size());
		VkDeviceSize scratch_total = 0;
		size_t built = 0;
		// Out of memory: the entry is removed, so that the scene never refers to geometry that wasn't built and
		// the next draw tries again.
		const auto failed = [this](uint64_t key) {
			static bool logged_failure = false;
			if (!logged_failure) {
				logged_failure = true;
				Log("RT: out of memory for geometry, trying again%c", 10);
			}
			RtBlases.erase(key);
		};
		for (size_t i = 0; i < RtPending.size(); ++i) {
			RtPendingBuild &pending = RtPending[i];
			RtBlas &blas = RtBlases[pending.Key];
			const VkDeviceSize position_bytes = pending.Positions.size() * sizeof(float);
			const VkDeviceSize index_bytes = pending.Indices.size() * sizeof(uint32_t);
			const VkDeviceSize uv_bytes = pending.Uvs.size() * sizeof(float);
			const VkDeviceSize color_bytes = pending.Colors.size() * sizeof(uint32_t);
			const VkDeviceSize index_offset = (position_bytes + 15) & ~VkDeviceSize(15);
			const VkDeviceSize uv_offset = (index_offset + index_bytes + 15) & ~VkDeviceSize(15);
			const VkDeviceSize normal_bytes = pending.Normals.size() * sizeof(float);
			const VkDeviceSize color_offset = (uv_offset + uv_bytes + 15) & ~VkDeviceSize(15);
			const VkDeviceSize normal_offset = (color_offset + color_bytes + 15) & ~VkDeviceSize(15);
			RtBuffer input;
			if (!Rt_Create_Buffer(normal_offset + normal_bytes + 16,
					VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, input)) {
				failed(pending.Key);
				continue;
			}
			memcpy(input.Mapped, pending.Positions.data(), size_t(position_bytes));
			memcpy(input.Mapped + index_offset, pending.Indices.data(), size_t(index_bytes));
			if (uv_bytes > 0) {
				memcpy(input.Mapped + uv_offset, pending.Uvs.data(), size_t(uv_bytes));
			}
			if (color_bytes > 0) {
				memcpy(input.Mapped + color_offset, pending.Colors.data(), size_t(color_bytes));
			}
			if (normal_bytes > 0) {
				memcpy(input.Mapped + normal_offset, pending.Normals.data(), size_t(normal_bytes));
			}
			vmaFlushAllocation(Allocator, input.Allocation, 0, VK_WHOLE_SIZE);

			VkAccelerationStructureGeometryKHR &geometry = geometries[built];
			geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
			geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
			// Alpha-tested geometry is not opaque: ray queries see its candidate hits and run the alpha test.
			geometry.flags = blas.Alpha ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR;
			VkAccelerationStructureGeometryTrianglesDataKHR &triangles = geometry.geometry.triangles;
			triangles = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR };
			triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
			triangles.vertexData.deviceAddress = input.Address;
			triangles.vertexStride = 12;
			triangles.maxVertex = uint32_t(pending.Positions.size() / 3) - 1;
			triangles.indexType = VK_INDEX_TYPE_UINT32;
			triangles.indexData.deviceAddress = input.Address + index_offset;

			VkAccelerationStructureBuildGeometryInfoKHR &info = infos[built];
			info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			info.flags = blas.Transient ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
			info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			info.geometryCount = 1;
			info.pGeometries = &geometry;
			const uint32_t triangle_count = uint32_t(pending.Indices.size() / 3);
			VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
			vkGetAccelerationStructureBuildSizesKHR(Dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &triangle_count, &sizes);

			if (!Rt_Create_Buffer(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, 256, blas.Storage)) {
				Rt_Destroy_Buffer(input, true);
				failed(pending.Key);
				continue;
			}
			VkAccelerationStructureCreateInfoKHR create = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
			create.buffer = blas.Storage.Buffer;
			create.size = sizes.accelerationStructureSize;
			create.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			if (vkCreateAccelerationStructureKHR(Dev, &create, nullptr, &blas.As) != VK_SUCCESS) {
				Rt_Destroy_Buffer(blas.Storage, false);
				Rt_Destroy_Buffer(input, true);
				failed(pending.Key);
				continue;
			}
			VkAccelerationStructureDeviceAddressInfoKHR address = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
			address.accelerationStructure = blas.As;
			blas.Address = vkGetAccelerationStructureDeviceAddressKHR(Dev, &address);
			info.dstAccelerationStructure = blas.As;
			scratch_offsets[built] = scratch_total;
			scratch_total += (sizes.buildScratchSize + RtScratchAlignment - 1) & ~(RtScratchAlignment - 1);
			ranges[built] = { triangle_count, 0, 0, 0 };
			range_ptrs[built] = &ranges[built];
			blas.Attributes = input;		// kept: the any-hit test and hit shading read it
			blas.IndexOffset = index_offset;
			blas.UvOffset = uv_offset;
			blas.ColorOffset = color_offset;
			blas.NormalOffset = normal_offset;
			RtStats.BuiltTriangles += triangle_count;
			keys[built] = pending.Key;
			++built;
		}
		if (built > 0) {
			RtBuffer scratch;
			if (Rt_Create_Buffer(scratch_total, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, RtScratchAlignment, scratch)) {
				for (size_t i = 0; i < built; ++i) {
					infos[i].pGeometries = &geometries[i];
					infos[i].scratchData.deviceAddress = scratch.Address + scratch_offsets[i];
				}
				vkCmdBuildAccelerationStructuresKHR(cmd, uint32_t(built), infos.data(), range_ptrs.data());
				Rt_Destroy_Buffer(scratch, true);
				RtStats.BuiltBlases += uint32_t(built);
			} else {
				for (size_t i = 0; i < built; ++i) {
					RtBlas &blas = RtBlases[keys[i]];
					vkDestroyAccelerationStructureKHR(Dev, blas.As, nullptr);		// no command uses it yet
					Rt_Destroy_Buffer(blas.Storage, false);
					Rt_Destroy_Buffer(blas.Attributes, true);
					failed(keys[i]);
				}
			}
		}
		RtPending.clear();
		VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
			0, 1, &barrier, 0, nullptr, 0, nullptr);
	}

	// 2. Instances of this frame plus the prelit ones drawn recently (BLASes that failed to build are skipped).
	for (auto it = RtPersistent.begin(); it != RtPersistent.end();) {
		if (RtFrameCounter - it->second.LastFrame > RT_PERSIST_FRAMES) {
			it = RtPersistent.erase(it);
			continue;
		}
		auto blas = RtBlases.find(it->second.Record.Key);
		if (blas == RtBlases.end()) {
			it = RtPersistent.erase(it);
			continue;
		}
		blas->second.LastFrame = std::max(blas->second.LastFrame, it->second.LastFrame);
		RtFrameInstances.push_back(it->second.Record);
		++RtStats.Persistent;
		++it;
	}
	std::vector<uint32_t> material_of_record;
	Rt_Write_Materials(RtFrameInstances, material_of_record);
	std::vector<VkAccelerationStructureInstanceKHR> instances;
	instances.reserve(RtFrameInstances.size());
	for (size_t r = 0; r < RtFrameInstances.size(); ++r) {
		const RtInstanceRecord &record = RtFrameInstances[r];
		auto found = RtBlases.find(record.Key);
		if (found == RtBlases.end() || found->second.Address == 0) {
			continue;
		}
		VkAccelerationStructureInstanceKHR instance = {};
		instance.transform = record.Transform;
		// Custom index: bits 0-1 lighting class, bits 2-23 material + 1 (0 = none).
		instance.instanceCustomIndex = record.Custom | (material_of_record[r] << 2);
		instance.mask = record.Mask;
		instance.instanceShaderBindingTableRecordOffset = 0;
		instance.flags = record.Flags | (record.Alpha ? 0 : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR);
		instance.accelerationStructureReference = found->second.Address;
		instances.push_back(instance);
		RtStats.Triangles += found->second.Triangles;
	}
	RtStats.Instances = uint32_t(instances.size());
	static const int dump_frame = getenv("OPENW3D_RT_DUMP_FRAME") ? atoi(getenv("OPENW3D_RT_DUMP_FRAME")) : -1;
	if (int(RtFrameCounter) == dump_frame) {
		for (size_t i = 0; i < instances.size(); ++i) {
			const VkTransformMatrixKHR &t = instances[i].transform;
			for (const auto &b : RtBlases) {
				if (b.second.Address == instances[i].accelerationStructureReference) {
					Log("RT box %zu: tris %u alpha %d transient %d mask %u lo %.2f %.2f %.2f hi %.2f %.2f %.2f%c", i, b.second.Triangles, int(b.second.Alpha), int(b.second.Transient), unsigned(instances[i].mask),
						b.second.Lo[0], b.second.Lo[1], b.second.Lo[2], b.second.Hi[0], b.second.Hi[1], b.second.Hi[2], 10);
					break;
				}
			}
			Log("RT dump %zu: blas %llx flags %u row0 %.3f %.3f %.3f %.2f row1 %.3f %.3f %.3f %.2f row2 %.3f %.3f %.3f %.2f%c", i,
				(unsigned long long)instances[i].accelerationStructureReference, unsigned(instances[i].flags),
				t.matrix[0][0], t.matrix[0][1], t.matrix[0][2], t.matrix[0][3], t.matrix[1][0], t.matrix[1][1], t.matrix[1][2], t.matrix[1][3],
				t.matrix[2][0], t.matrix[2][1], t.matrix[2][2], t.matrix[2][3], 10);
		}
	}
	RtTlasValid = false;
	if (!instances.empty()) {
		const VkDeviceSize instance_bytes = instances.size() * sizeof(VkAccelerationStructureInstanceKHR);
		if (frame.Instances.Size < instance_bytes) {
			Rt_Destroy_Buffer(frame.Instances, true);
			Rt_Create_Buffer(instance_bytes * 2, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true, 16, frame.Instances);
		}
		if (frame.Instances.Mapped != nullptr) {
			memcpy(frame.Instances.Mapped, instances.data(), size_t(instance_bytes));
			vmaFlushAllocation(Allocator, frame.Instances.Allocation, 0, VK_WHOLE_SIZE);

			VkAccelerationStructureGeometryKHR geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
			geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
			geometry.geometry.instances = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR };
			geometry.geometry.instances.data.deviceAddress = frame.Instances.Address;
			VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
			info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
			info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			info.geometryCount = 1;
			info.pGeometries = &geometry;
			const uint32_t count = uint32_t(instances.size());
			VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
			vkGetAccelerationStructureBuildSizesKHR(Dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
			if (frame.Tlas == VK_NULL_HANDLE || frame.TlasStorage.Size < sizes.accelerationStructureSize) {
				if (frame.Tlas != VK_NULL_HANDLE) {
					frame.DeferredAs.emplace_back(frame.Tlas, frame.TlasStorage);
					frame.Tlas = VK_NULL_HANDLE;
					frame.TlasStorage = RtBuffer();
				}
				if (Rt_Create_Buffer(sizes.accelerationStructureSize * 2, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, 256, frame.TlasStorage)) {
					VkAccelerationStructureCreateInfoKHR create = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
					create.buffer = frame.TlasStorage.Buffer;
					create.size = frame.TlasStorage.Size;
					create.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
					if (vkCreateAccelerationStructureKHR(Dev, &create, nullptr, &frame.Tlas) != VK_SUCCESS) {
						frame.Tlas = VK_NULL_HANDLE;
					}
				}
			}
			if (frame.Scratch.Size < sizes.buildScratchSize) {
				Rt_Destroy_Buffer(frame.Scratch, true);
				Rt_Create_Buffer(sizes.buildScratchSize * 2, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, RtScratchAlignment, frame.Scratch);
			}
			if (frame.Tlas != VK_NULL_HANDLE && frame.Scratch.Buffer != VK_NULL_HANDLE) {
				info.dstAccelerationStructure = frame.Tlas;
				info.scratchData.deviceAddress = frame.Scratch.Address;
				VkAccelerationStructureBuildRangeInfoKHR range = { count, 0, 0, 0 };
				const VkAccelerationStructureBuildRangeInfoKHR *range_ptr = &range;
				vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &range_ptr);
				frame.TlasBuilt = true;
				VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
				barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					0, 1, &barrier, 0, nullptr, 0, nullptr);
				RtTlasValid = true;
			}
		}
	}

	// 3. This frame's dynamic geometry is not reused: freed once the frame's commands have run.
	for (uint64_t key : RtTransientKeys) {
		auto it = RtBlases.find(key);
		if (it != RtBlases.end()) {
			if (it->second.As != VK_NULL_HANDLE) {
				frame.DeferredAs.emplace_back(it->second.As, it->second.Storage);
				Rt_Destroy_Buffer(it->second.Attributes, true);
			}
			RtBlases.erase(it);
		}
	}
	RtTransientKeys.clear();

	// 4. Evict geometry nobody drew for a while (another level, destroyed objects, relocked buffers).
	if ((RtFrameCounter & 63) == 0) {
		Forget_Old_Geometry();
		for (auto it = RtBlases.begin(); it != RtBlases.end();) {
			if (RtFrameCounter - it->second.LastFrame > RT_EVICT_FRAMES) {
				if (it->second.As != VK_NULL_HANDLE) {
					frame.DeferredAs.emplace_back(it->second.As, it->second.Storage);
					Rt_Destroy_Buffer(it->second.Attributes, true);
				}
				it = RtBlases.erase(it);
			} else {
				++it;
			}
		}
	}

	static unsigned logged = 0;
	static const int log_mode = getenv("OPENW3D_RT_LOG") ? atoi(getenv("OPENW3D_RT_LOG")) : 0;
	if ((log_mode == 1 && logged < 20 && (RtStats.BuiltBlases > 0 || (RtFrameCounter % 120) == 0)) || (log_mode == 2 && logged < 2000)) {
		++logged;
		Log("RT: frame %u instances %u (%u prelit kept, %u sunlit draws, %u alpha-tested, %u textures) triangles %u, built %u BLAS (%u tris, %u dynamic), %zu cached, skipped alpha-test %u other-camera %u bad-transform %u, bad vertices %u; reflective %u (water draws %u, env passes %u marked %u skipped %u), indirect-lit %u, local lights %u, emissive lights %u (of %zu candidates)%c",
			RtFrameCounter, RtStats.Instances, RtStats.Persistent, RtStats.Sunlit, RtStats.AlphaInstances, RtStats.Textures, RtStats.Triangles, RtStats.BuiltBlases, RtStats.BuiltTriangles, RtStats.Dynamic, RtBlases.size(),
			RtStats.AlphaTested, RtStats.OtherCamera, RtStats.BadTransforms, RtStats.BadVertices, RtStats.Reflective, RtStats.Water, RtStats.EnvDraws, RtStats.EnvMarked, RtStats.EnvSkipped, RtStats.GiInstances, RtStats.Lights, RtStats.Emissive, RtEmissive.size(), 10);
	}

	// 5. Passes that trace rays.
	if (RtTlasValid && HaveWorldCamera && SceneDepth.Image != VK_NULL_HANDLE) {
		Rt_Mark(cmd, "scene");
		if (!Rt_Surface_Pass(cmd)) {
			return;
		}
		Rt_Mark(cmd, "surface");
		if (Rt_Relight_On()) {
			Rt_Relight_Passes(cmd);		// first: the shadow / AO mask leaves relit pixels alone
		}
		Rt_Mark(cmd, "relight");
		if (Rt_Lighting_On()) {
			Rt_Lighting_Passes(cmd);
		}
		Rt_Mark(cmd, "shadows+ao");
		if (Rt_Gi_On() && RtStats.GiInstances > 0) {
			Rt_Gi_Passes(cmd);
		}
		Rt_Mark(cmd, "indirect");
		Rt_Weather_Pass(cmd);		// cloud shadows, wet ground
		Rt_Mark(cmd, "weather");
		if (WaterOn && RtStats.Water > 0) {
			Rt_Water_Pass(cmd);
		}
		RtReflectionsInFrame = Rt_Reflections_On() && RtStats.Reflective > 0;
		if (RtReflectionsInFrame) {
			Rt_Reflection_Pass(cmd);
		}
		Rt_Mark(cmd, "water+reflections");
		if ((DynamicLightsOn || EmissiveLightsOn) && RtFrameDynamicLights > 0) {
			Rt_Dynamic_Light_Pass(cmd);
		}
		Rt_Mark(cmd, "lights");
		Fire_Timestamp(cmd, false);
		Rt_Smoke_Pass(cmd);		// before the fog: the smoke is inside the medium
		Fire_Sparks_Pass(cmd);
		Fire_Timestamp(cmd, true);
		Rt_Mark(cmd, "smoke+fire");
		if (VolumetricOn) {
			Update_Volumetric_Medium();
			Rt_Volumetric_Pass(cmd);
		}
		Rt_Mark(cmd, "fog");
		if (RtDebugView != 0) {
			Rt_Debug_Pass(cmd);
		}
	}
	if (RtQueryPool != VK_NULL_HANDLE) {
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, RtQueryPool, 2 * FrameIndex + 1);
		RtQueryWritten[FrameIndex] = true;
	}
}

void Device::SetSunLight(const float *toward_sun)
{
	SunValid = toward_sun != nullptr && std::isfinite(toward_sun[0]) && std::isfinite(toward_sun[1]) && std::isfinite(toward_sun[2]);
	if (SunValid) {
		memcpy(SunDirection, toward_sun, sizeof(SunDirection));
	}
}

void Device::SetSunColor(const float *rgb)
{
	if (rgb != nullptr && std::isfinite(rgb[0]) && std::isfinite(rgb[1]) && std::isfinite(rgb[2])) {
		memcpy(SunColor, rgb, sizeof(SunColor));
	}
}

void Device::SetDrawLighting(RhiDrawLighting lighting)
{
	DrawLighting = lighting;
}

void Device::SetTextureName(RhiBaseTexture *texture, const char *name)
{
	if (texture != nullptr && texture->GetType() == D3DRTYPE_TEXTURE) {
		static_cast<Texture *>(texture)->SurfaceClass = Rt_Material_Surface(name, Rt_Classify_Surface(name));
		static_cast<Texture *>(texture)->Glow = Rt_Is_Glow_Name(name);
		std::string &lower = static_cast<Texture *>(texture)->Name;
		lower = name != nullptr ? name : "";
		for (char &c : lower) {
			c = char(tolower((unsigned char)c));
		}
		auto has = [&lower](std::initializer_list<const char *> words) {
			return std::any_of(words.begin(), words.end(), [&lower](const char *word) { return lower.find(word) != std::string::npos; });
		};
		Texture *named = static_cast<Texture *>(texture);
		named->SelfLit = named->Glow || has({ "panel", "scrn", "pterm", "mct_", "console", "keyb", "button", "disp_" });
		named->Halo = has({ "halo", "flare", "flar0" });
		named->Water = has({ "water", "wtr", "ocean", "wave" });
		named->Fall = has({ "wtrfall", "waterfall" });
		named->Creek = has({ "creek" });
		named->Sky = lower.compare(0, 10, "cloudlayer") == 0 ? 1 : (lower.compare(0, 4, "sun.") == 0 ? 2 : 0);
		named->Crystal = has({ "tibcrys" }) || lower.compare(0, 8, "tiber_02") == 0 || lower.compare(0, 8, "tiber_03") == 0;
		named->Tree = Tree_Kind(lower);
		named->Tiberium = has({ "tibgrnd" });
		named->Cracked = has({ "l03_tibgrnd" });		// ("l01-tibgrnd" is a meteorite's rock)
		named->Concrete = has({ "cemnt", "cement", "cmnt", "conc" });
		// Fine detail up close (ffp.frag), by how far these pictures are stretched in the levels (texels per metre).
		const bool far_away = has({ "bckdr", "djam", "cht_mount", "cc_bldg" });
		named->Detail = far_away ? 0.0f :
			named->Concrete ? -0.8f :
			has({ "tarma", "asphalt", "shingle", "brick", "brk", "wall", "stone", "stn", "tmb", "flor", "floor", "tile" }) ? -0.6f :
			has({ "metal", "metl", "mtl", "steel", "pipe", "hull" }) ? -0.45f :
			has({ "sand", "snd", "beach", "mtn", "mnt", "mountn", "cliff", "rock", "rck", "drt", "dirt", "grass", "gras", "grs", "gravel", "scree",
				"cave", "grnd", "mud", "snow", "snw", "ice", "cbble", "road", "tibgrnd" }) ? 1.0f : 0.0f;
		Rock_Kind(lower, named->Rock);
		named->BumpScale = named->Cracked && GrassOn ? 0.0f :		// (its relief comes with the cracks)
			named->Concrete ? 1.0f : has({ "bchsnd", "beach", "snd.", "sand", "snow" }) ? 0.0f :
			(has({ "mtn", "mnt", "cliff", "rock", "rck", "drt", "dirt", "grass", "gras", "grs", "gravel", "scree", "cave", "grnd", "bushes", "mud" }) ? 0.3f :
			(has({ "brick", "brk", "stone", "stn", "plast", "wall", "wood" }) ? 0.25f : 0.35f));
	}
}

void Device::SetSceneLights(UINT count, const RhiLightSource *lights)
{
	RtSceneLights.clear();
	for (UINT i = 0; i < count && lights != nullptr && RtSceneLights.size() < RT_MAX_LIGHTS; ++i) {
		const RhiLightSource &source = lights[i];
		if (source.type == RhiLightSource::NONE || !(source.atten_end > source.atten_start) ||
			std::max(source.diffuse[0], std::max(source.diffuse[1], source.diffuse[2])) < 0.02f) {
			continue;
		}
		RtLight light = {};
		memcpy(light.position, source.position, sizeof(light.position));
		memcpy(light.color, source.diffuse, sizeof(light.color));
		light.atten_start = source.atten_start;
		light.atten_end = source.atten_end;
		if (source.type == RhiLightSource::SPOT) {
			memcpy(light.spot, source.spot_direction, sizeof(light.spot));
			light.spot_cos = source.spot_cos;
		} else {
			light.spot_cos = -2.0f;
		}
		RtSceneLights.push_back(light);
	}
	RtSceneLightsValid = true;
}

void Device::Rt_Add_Emissive(Texture *texture, const D3DMATRIX &world, const float lo[3], const float hi[3], const float tint[3])
{
	float color[3];
	if (RtEmissive.size() >= 4096 || !texture->Get_Glow_Color(color)) {
		return;
	}
	for (int k = 0; k < 3; ++k) {
		color[k] *= std::min(tint[k], 1.0f);
	}
	if (0.299f * color[0] + 0.587f * color[1] + 0.114f * color[2] < 0.2f) {
		return;		// not bright enough to light anything
	}
	const float c[3] = { (lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f };
	RtEmissiveCandidate candidate;
	for (int k = 0; k < 3; ++k) {
		candidate.Position[k] = c[0] * world.m[0][k] + c[1] * world.m[1][k] + c[2] * world.m[2][k] + world.m[3][k];
	}
	const float scale = std::sqrt(world._11 * world._11 + world._12 * world._12 + world._13 * world._13);
	const float ex = hi[0] - lo[0], ey = hi[1] - lo[1], ez = hi[2] - lo[2];
	const float size = std::sqrt(ex * ex + ey * ey + ez * ez) * scale;
	if (!(size > 0.05f) || size > 30.0f) {
		return;		// degenerate, or a whole level chunk (its glow is the texture's, not a lamp's)
	}
	candidate.Radius = std::min(std::max(2.5f + 1.5f * size, 2.5f), 8.0f);
	const float intensity = EmissiveStrength * std::min(std::max(size, 0.4f), 1.5f) * 0.2f;
	for (int k = 0; k < 3; ++k) {
		candidate.Color[k] = color[k] * intensity;
	}
	// Two longest half axes in the world, 12 bits per component (+-15 m): a * 4096 + b is exact in a float.
	const float half[3] = { ex * 0.5f, ey * 0.5f, ez * 0.5f };
	const int thin = half[0] <= half[1] && half[0] <= half[2] ? 0 : (half[1] <= half[2] ? 1 : 2);
	const int first = (thin + 1) % 3, second = (thin + 2) % 3;
	auto pack = [](float v) { return std::floor(std::min(std::max(v / 15.0f, -1.0f), 1.0f) * 2047.0f + 0.5f) + 2048.0f; };
	for (int k = 0; k < 3; ++k) {
		candidate.Axes[k] = pack(half[first] * world.m[first][k]) * 4096.0f + pack(half[second] * world.m[second][k]);
	}
	RtEmissive.push_back(candidate);
}

void Device::SetDynamicLights(UINT count, const RhiLightSource *lights)
{
	RtDynamicLights.clear();
	for (UINT i = 0; i < count && lights != nullptr && RtDynamicLights.size() < RT_MAX_DYNAMIC_LIGHTS; ++i) {
		const RhiLightSource &source = lights[i];
		if (!(source.atten_end > source.atten_start)) {
			continue;
		}
		RtLight light = {};
		memcpy(light.position, source.position, sizeof(light.position));
		memcpy(light.color, source.diffuse, sizeof(light.color));
		light.atten_start = source.atten_start;
		light.atten_end = source.atten_end;
		light.spot_cos = -2.0f;
		if (source.type == RhiLightSource::SPOT) {
			memcpy(light.spot, source.spot_direction, sizeof(light.spot));
			light.spot_cos = source.spot_cos;
		}
		RtDynamicLights.push_back(light);
	}
}

/*
** Local lights binned into a world grid: cells of RtGridCell metres over the lights' reach, each listing
** the lights whose range touches it (the strongest RT_GRID_MAX_PER_CELL). Rebuilt when the lights change.
*/
void Device::Rt_Build_Light_Grid(void)
{
	uint64_t hash = 1469598103934665603ull;
	for (const RtLight &light : RtFrameLights) {
		const unsigned char *bytes = reinterpret_cast<const unsigned char *>(&light);
		for (size_t i = 0; i < sizeof(RtLight); ++i) {
			hash = (hash ^ bytes[i]) * 1099511628211ull;
		}
	}
	hash ^= RtFrameLights.size();
	RtLightsChanged = hash != RtGridHash;
	if (!RtLightsChanged && !RtLightGrid.empty()) {
		return;
	}
	RtGridHash = hash;
	RtLightGrid.clear();
	if (RtFrameLights.empty()) {
		RtGridDims[0] = RtGridDims[1] = RtGridDims[2] = 0;
		RtLightGrid.push_back(0);
		return;
	}
	float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
	for (const RtLight &light : RtFrameLights) {
		for (int k = 0; k < 3; ++k) {
			lo[k] = std::min(lo[k], light.position[k] - light.atten_end);
			hi[k] = std::max(hi[k], light.position[k] + light.atten_end);
		}
	}
	// 4 m cells, coarser if the grid would get too big (at most 64^3 cells).
	float cell = 4.0f;
	for (;;) {
		bool fits = true;
		for (int k = 0; k < 3; ++k) {
			fits = fits && (hi[k] - lo[k]) / cell <= 64.0f;
		}
		if (fits) {
			break;
		}
		cell *= 1.5f;
	}
	RtGridCell = cell;
	for (int k = 0; k < 3; ++k) {
		RtGridLo[k] = lo[k];
		RtGridDims[k] = std::max(1, int(std::ceil((hi[k] - lo[k]) / cell)));
	}
	const size_t cells = size_t(RtGridDims[0]) * RtGridDims[1] * RtGridDims[2];
	std::vector<std::vector<std::pair<float, uint32_t>>> lists(cells);
	for (uint32_t index = 0; index < RtFrameLights.size(); ++index) {
		const RtLight &light = RtFrameLights[index];
		const float strength = (light.color[0] * 0.299f + light.color[1] * 0.587f + light.color[2] * 0.114f) * light.atten_end;
		int c0[3], c1[3];
		for (int k = 0; k < 3; ++k) {
			c0[k] = std::max(0, int(std::floor((light.position[k] - light.atten_end - lo[k]) / cell)));
			c1[k] = std::min(RtGridDims[k] - 1, int(std::floor((light.position[k] + light.atten_end - lo[k]) / cell)));
		}
		for (int z = c0[2]; z <= c1[2]; ++z) {
			for (int y = c0[1]; y <= c1[1]; ++y) {
				for (int x = c0[0]; x <= c1[0]; ++x) {
					// Does the light's sphere touch the cell box?
					float d2 = 0.0f;
					const int c[3] = { x, y, z };
					for (int k = 0; k < 3; ++k) {
						const float a = lo[k] + c[k] * cell, b = a + cell;
						const float v = light.position[k] < a ? a - light.position[k] : (light.position[k] > b ? light.position[k] - b : 0.0f);
						d2 += v * v;
					}
					if (d2 <= light.atten_end * light.atten_end) {
						lists[(size_t(z) * RtGridDims[1] + y) * RtGridDims[0] + x].push_back({ strength, index });
					}
				}
			}
		}
	}
	RtLightGrid.resize(cells + 1);
	uint32_t offset = uint32_t(cells + 1);
	for (size_t i = 0; i < cells; ++i) {
		auto &list = lists[i];
		if (list.size() > RT_GRID_MAX_PER_CELL) {
			std::partial_sort(list.begin(), list.begin() + RT_GRID_MAX_PER_CELL, list.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			list.resize(RT_GRID_MAX_PER_CELL);
		}
		RtLightGrid[i] = offset;
		offset += uint32_t(list.size());
	}
	RtLightGrid[cells] = offset;
	for (size_t i = 0; i < cells; ++i) {
		for (const auto &entry : lists[i]) {
			RtLightGrid.push_back(entry.second);
		}
	}
}

void Device::SetLightSources(UINT count, const RhiLightSource *sources)
{
	for (UINT i = 0; i < 8; ++i) {
		LightSources[i] = i < count && sources != nullptr ? sources[i] : RhiLightSource{};
	}
}

/*
** The point and spot lights of the level that light the dynamic object drawn now (the engine passes
** them as directional stand-ins plus SetLightSources): collected once per frame for local light shadows.
*/
void Device::Rt_Gather_Lights(void)
{
	for (int i = 0; i < 8; ++i) {
		const RhiLightSource &source = LightSources[i];
		if (!LightEnabled[i] || source.type == RhiLightSource::NONE || !(source.atten_end > source.atten_start) ||
			std::max(source.diffuse[0], std::max(source.diffuse[1], source.diffuse[2])) < 0.02f) {
			continue;
		}
		bool known = false;
		for (const RtLight &light : RtFrameLights) {
			const float dx = light.position[0] - source.position[0], dy = light.position[1] - source.position[1], dz = light.position[2] - source.position[2];
			if (dx * dx + dy * dy + dz * dz < 1e-4f && std::fabs(light.atten_end - source.atten_end) < 1e-3f) {
				known = true;
				break;
			}
		}
		if (known || RtFrameLights.size() >= RT_MAX_LIGHTS) {
			continue;
		}
		RtLight light = {};
		memcpy(light.position, source.position, sizeof(light.position));
		memcpy(light.color, source.diffuse, sizeof(light.color));
		light.atten_start = source.atten_start;
		light.atten_end = source.atten_end;
		if (source.type == RhiLightSource::SPOT) {
			memcpy(light.spot, source.spot_direction, sizeof(light.spot));
			light.spot_cos = source.spot_cos;
		} else {
			light.spot_cos = -2.0f;
		}
		RtFrameLights.push_back(light);
	}
}

/*
** Materials of this frame's instances: a table (set 1, binding 0) and their textures (set 1, binding 1;
** slot 0 and unused slots hold the white dummy texture). material_of_record gets each record's material
** index + 1, or 0 (no material: no attributes, or no room left). Alpha-tested records whose texture
** finds no slot lose their alpha test (the instance becomes opaque).
*/
void Device::Rt_Write_Materials(std::vector<RtInstanceRecord> &records, std::vector<uint32_t> &material_of_record)
{
	RtFrameData &frame = RtFrames[FrameIndex];
	material_of_record.assign(records.size(), 0);
	std::vector<RtMaterial> materials;
	materials.reserve(records.size());
	std::vector<VkImageView> textures(1, DummyTexture.View);
	std::unordered_map<VkImageView, uint32_t> texture_slot;
	// The camera's position: dynamic instances around it (the player's own body in first person) are
	// not what the pixels show (the first-person weapon is drawn there with its own camera).
	D3DMATRIX inverse_view;
	const bool have_eye = HaveWorldCamera && Rt_Invert(WorldView, inverse_view);
	const float eye[3] = { have_eye ? inverse_view._41 : 0.0f, have_eye ? inverse_view._42 : 0.0f, have_eye ? inverse_view._43 : 0.0f };
	auto split = [](VkDeviceAddress address, uint32_t out[2]) {
		out[0] = uint32_t(address);
		out[1] = uint32_t(address >> 32);
	};
	std::unordered_set<const void *> lit_objects;	// meshes with a self-lit panel
	for (const RtInstanceRecord &record : records) {
		if (record.SelfLit && record.Object != nullptr) {
			lit_objects.insert(record.Object);
		}
	}
	for (size_t r = 0; r < records.size(); ++r) {
		RtInstanceRecord &record = records[r];
		auto blas = RtBlases.find(record.Key);
		if (blas == RtBlases.end() || blas->second.Attributes.Buffer == VK_NULL_HANDLE || materials.size() >= RT_MAX_MATERIALS) {
			record.Alpha = false;
			continue;
		}
		const RtBlas &b = blas->second;
		RtMaterial material = {};
		const VkDeviceAddress base = b.Attributes.Address;
		split(base, material.positions);
		split(base + b.IndexOffset, material.indices);
		split(base + b.UvOffset, material.uvs);
		split(base + b.ColorOffset, material.colors);
		split(base + b.NormalOffset, material.normals);
		uint32_t slot_index = 0;
		if (record.Texture != VK_NULL_HANDLE) {
			auto slot = texture_slot.find(record.Texture);
			if (slot != texture_slot.end()) {
				slot_index = slot->second;
			} else if (textures.size() < RT_TEXTURES) {
				slot_index = uint32_t(textures.size());
				texture_slot.emplace(record.Texture, slot_index);
				textures.push_back(record.Texture);
			}
		}
		material.texture = slot_index;
		material.flags = (b.HasUv ? RT_MATERIAL_UV : 0) | (b.HasColor ? RT_MATERIAL_COLOR : 0) | ((record.Custom & RT_CUSTOM_DYNAMIC) ? RT_MATERIAL_DYNAMIC : 0) |
			(b.HasNormal ? RT_MATERIAL_NORMAL : 0);
		if (have_eye && (record.Custom & RT_CUSTOM_DYNAMIC)) {
			// World bounds of the object-space box (row k of the 3x4 instance matrix).
			float lo[3], hi[3], size = 0.0f;
			for (int k = 0; k < 3; ++k) {
				const float *row = record.Transform.matrix[k];
				lo[k] = hi[k] = row[3];
				for (int j = 0; j < 3; ++j) {
					const float a = row[j] * b.Lo[j], c = row[j] * b.Hi[j];
					lo[k] += std::min(a, c);
					hi[k] += std::max(a, c);
				}
				size = std::max(size, hi[k] - lo[k]);
			}
			// The camera inside a part: the player's own body in first person. Only with the camera
			// (nearly) inside: a cutscene close-up comes within a metre of an actor's body and head,
			// which must keep their lighting and shadows (a 1 m margin made them flip while it moved).
			const float margin = 0.25f;
			(void)size;
			bool inside = true;
			for (int k = 0; k < 3 && inside; ++k) {
				inside = eye[k] >= lo[k] - margin && eye[k] <= hi[k] + margin;
			}
			if (inside) {
				material.flags |= RT_MATERIAL_CONTAINS_EYE;
			}
		}
		if (record.Mask == 8u) {
			material.flags |= RT_MATERIAL_VIEW_MODEL;
		}
		// A console's casing keeps its painted light like its panels (small meshes only, not a room's walls).
		const RtBlas &shape = blas->second;
		const float sx = shape.Hi[0] - shape.Lo[0], sy = shape.Hi[1] - shape.Lo[1], sz = shape.Hi[2] - shape.Lo[2];
		if (record.Relight && !(sx * sx + sy * sy + sz * sz < 100.0f && lit_objects.count(record.Object) != 0)) {
			material.flags |= RT_MATERIAL_RELIGHT;
		}
		material.sun_ratio = record.SunRatio;
		material.bump_scale = record.BumpScale;
		memcpy(material.to_world, record.Transform.matrix, sizeof(material.to_world));
		if (record.Gi) {
			material.flags |= RT_MATERIAL_GI | record.GiFlags;
			memcpy(material.diffuse, record.Diffuse, sizeof(material.diffuse));
			memcpy(material.ambient, record.Ambient, sizeof(material.ambient));
			++RtStats.GiInstances;
		}
		if (record.Alpha && b.Alpha && b.HasUv && slot_index != 0) {
			material.flags |= RT_MATERIAL_ALPHA;
			material.alpha_ref = record.AlphaRef;
			material.alpha_func = record.AlphaFunc;
		} else {
			record.Alpha = false;
		}
		if (record.Reflect == 0 && RtEnvMarks.count(record.ReflectKey) != 0) {
			record.Reflect = RT_REFLECT_ENV;
		}
		material.reflect = record.Reflect;
		material.surface = record.Surface;
		RtStats.Reflective += record.Reflect != 0;
		materials.push_back(material);
		material_of_record[r] = uint32_t(materials.size());
	}
	RtStats.Textures = uint32_t(textures.size() - 1);

	const VkDeviceSize bytes = std::max<VkDeviceSize>(materials.size(), 1) * sizeof(RtMaterial);
	if (frame.Materials.Size < bytes) {
		Rt_Destroy_Buffer(frame.Materials, true);
		Rt_Create_Buffer(bytes * 2, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, frame.Materials);
	}
	if (frame.Materials.Mapped != nullptr && !materials.empty()) {
		memcpy(frame.Materials.Mapped, materials.data(), materials.size() * sizeof(RtMaterial));
		vmaFlushAllocation(Allocator, frame.Materials.Allocation, 0, VK_WHOLE_SIZE);
	}
	if (frame.MaterialSet == VK_NULL_HANDLE || frame.Materials.Mapped == nullptr || !Rt_Ensure_Surface()) {
		material_of_record.assign(records.size(), 0);
		for (RtInstanceRecord &record : records) {
			record.Alpha = false;
		}
		return;
	}
	// Local lights: a header, the lights, and their grid.
	if (RtSceneLightsValid) {
		RtFrameLights = RtSceneLights;
	}
	Rt_Build_Light_Grid();
	RtStats.Lights = uint32_t(RtFrameLights.size());
	if (RtFrameLights.size() > RT_MAX_LIGHTS) {
		RtFrameLights.resize(RT_MAX_LIGHTS);
	}
	// Lights after the level's: this frame's dynamic lights, then the emissive surfaces that send the
	// most light towards the camera (intensity x range^2 / distance^2), merged when they share a place.
	static std::vector<RtLight> extra;
	extra.clear();
	if (DynamicLightsOn) {
		extra.assign(RtDynamicLights.begin(), RtDynamicLights.begin() + std::min(RtDynamicLights.size(), RT_MAX_DYNAMIC_LIGHTS));
	}
	D3DMATRIX emissive_view;
	if (EmissiveLightsOn && !RtEmissive.empty() && Rt_Invert(WorldView, emissive_view)) {
		const float eye[3] = { emissive_view._41, emissive_view._42, emissive_view._43 };
		static std::vector<std::pair<float, size_t>> order;
		order.clear();
		for (size_t i = 0; i < RtEmissive.size(); ++i) {
			const RtEmissiveCandidate &c = RtEmissive[i];
			const float dx = c.Position[0] - eye[0], dy = c.Position[1] - eye[1], dz = c.Position[2] - eye[2];
			const float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 > (c.Radius + 40.0f) * (c.Radius + 40.0f)) {
				continue;		// too far to matter
			}
			const float luma = 0.299f * c.Color[0] + 0.587f * c.Color[1] + 0.114f * c.Color[2];
			order.emplace_back(luma * c.Radius * c.Radius / std::max(d2, 1.0f), i);
		}
		std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
		const size_t first_emissive = extra.size();
		for (const auto &entry : order) {
			if (extra.size() - first_emissive >= RT_MAX_EMISSIVE_LIGHTS) {
				break;
			}
			const RtEmissiveCandidate &c = RtEmissive[entry.second];
			bool merged = false;
			for (size_t k = first_emissive; k < extra.size() && !merged; ++k) {
				const float dx = extra[k].position[0] - c.Position[0], dy = extra[k].position[1] - c.Position[1], dz = extra[k].position[2] - c.Position[2];
				merged = dx * dx + dy * dy + dz * dz < 0.5f * 0.5f;		// the same surface drawn twice (passes)
			}
			if (merged) {
				continue;
			}
			RtLight light = {};
			memcpy(light.position, c.Position, sizeof(light.position));
			memcpy(light.color, c.Color, sizeof(light.color));
			light.atten_start = 0.0f;
			light.atten_end = c.Radius;
			memcpy(light.spot, c.Axes, sizeof(light.spot));
			light.spot_cos = -3.0f;		// a glowing surface: spot = its half axes
			extra.push_back(light);
		}
		RtStats.Emissive = uint32_t(extra.size() - first_emissive);
	}
	RtFrameDynamicLights = uint32_t(extra.size());
	const VkDeviceSize light_bytes = RT_LIGHTS_HEADER + std::max<VkDeviceSize>(RtFrameLights.size() + RtFrameDynamicLights, 1) * sizeof(RtLight);
	if (frame.Lights.Size < light_bytes) {
		Rt_Destroy_Buffer(frame.Lights, true);
		Rt_Create_Buffer(RT_LIGHTS_HEADER + (RT_MAX_LIGHTS + RT_MAX_DYNAMIC_LIGHTS + RT_MAX_EMISSIVE_LIGHTS) * sizeof(RtLight), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16,
			frame.Lights);
	}
	const VkDeviceSize grid_bytes = RtLightGrid.size() * sizeof(uint32_t);
	if (frame.LightGrid.Size < grid_bytes) {
		Rt_Destroy_Buffer(frame.LightGrid, true);
		Rt_Create_Buffer(grid_bytes * 2, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, frame.LightGrid);
	}
	if (frame.Lights.Mapped == nullptr || frame.LightGrid.Mapped == nullptr) {
		material_of_record.assign(records.size(), 0);
		for (RtInstanceRecord &record : records) {
			record.Alpha = false;
		}
		return;
	}
	{
		// Temporal reuse of last frame's reservoirs: same lights, same images, a previous camera.
		const bool temporal = RtReservoirValid && !RtLightsChanged && HavePreviousCamera &&
			RtReservoir[0].Width == SceneColor.Width && RtReservoir[0].Height == SceneColor.Height;
		D3DMATRIX inverse_previous_view;
		const bool previous_eye = Rt_Invert(PreviousView, inverse_previous_view);
		struct
		{
			float h0[4];		// count, strength, cell size, temporal reuse (1)
			float lo[4];		// grid origin
			int32_t dims[4];	// grid cells x, y, z
			D3DMATRIX previous_vp;
			float previous_eye[4];	// w = dynamic lights after the level's (SetDynamicLights)
			float sun_color[4];	// rgb sun diffuse, w = level relighting strength (prelit pixels: no shadow / AO mask)
		} header = {};
		static_assert(sizeof(header) == RT_LIGHTS_HEADER, "rt_common.glsl RtLights header");
		header.h0[0] = float(RtFrameLights.size());
		header.h0[1] = RtShadowMode != 0 ? RtLocalShadowStrength : 0.0f;
		header.h0[2] = RtGridCell;
		header.h0[3] = temporal && previous_eye ? 1.0f : 0.0f;
		memcpy(header.lo, RtGridLo, sizeof(RtGridLo));
		memcpy(header.dims, RtGridDims, sizeof(RtGridDims));
		header.previous_vp = PreviousViewProjection;
		if (previous_eye) {
			header.previous_eye[0] = inverse_previous_view._41;
			header.previous_eye[1] = inverse_previous_view._42;
			header.previous_eye[2] = inverse_previous_view._43;
		}
		header.previous_eye[3] = float(RtFrameDynamicLights);
		header.sun_color[0] = SunColor[0];
		header.sun_color[1] = SunColor[1];
		header.sun_color[2] = SunColor[2];
		header.sun_color[3] = RtRelightStrength;
		memcpy(frame.Lights.Mapped, &header, sizeof(header));
		if (!RtFrameLights.empty()) {
			memcpy(frame.Lights.Mapped + RT_LIGHTS_HEADER, RtFrameLights.data(), RtFrameLights.size() * sizeof(RtLight));
		}
		if (RtFrameDynamicLights > 0) {
			memcpy(frame.Lights.Mapped + RT_LIGHTS_HEADER + RtFrameLights.size() * sizeof(RtLight), extra.data(),
				RtFrameDynamicLights * sizeof(RtLight));
		}
		vmaFlushAllocation(Allocator, frame.Lights.Allocation, 0, VK_WHOLE_SIZE);
		memcpy(frame.LightGrid.Mapped, RtLightGrid.data(), grid_bytes);
		vmaFlushAllocation(Allocator, frame.LightGrid.Allocation, 0, VK_WHOLE_SIZE);
	}
	// Relighting exposure: this slot's sums are from FRAME_COUNT frames ago (its fence has been waited).
	// The sums are in GPU memory and copied for the CPU: the shader's atomics on memory the CPU can see cost 5 to 8 ms
	// where that is system memory (PCs without Resizable BAR).
	if (frame.Stats.Buffer == VK_NULL_HANDLE) {
		Rt_Create_Buffer(64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, 16, frame.Stats);
		Rt_Create_Buffer(64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, 16, frame.StatsRead);
		if (frame.StatsRead.Mapped != nullptr) {
			memset(frame.StatsRead.Mapped, 0, 64);
			vmaFlushAllocation(Allocator, frame.StatsRead.Allocation, 0, VK_WHOLE_SIZE);
		}
	}
	if (frame.StatsRead.Mapped != nullptr) {
		vmaInvalidateAllocation(Allocator, frame.StatsRead.Allocation, 0, VK_WHOLE_SIZE);
		uint32_t sums[3];
		memcpy(sums, frame.StatsRead.Mapped, sizeof(sums));	// log2 new light, log2 baked light (+8, x 256), samples
		const float new_log = sums[2] ? float(sums[0]) / 256.0f / float(sums[2]) - 8.0f : 0.0f;
		const float baked_log = sums[2] ? float(sums[1]) / 256.0f / float(sums[2]) - 8.0f : 0.0f;
		if (sums[2] >= 64) {
			const float target = std::min(std::max(std::exp2(baked_log - new_log), 0.25f), 4.0f);
			RtRelightExposure += (target - RtRelightExposure) * 0.15f;
		}
		static const bool log_exposure = getenv("OPENW3D_RT_LOG") != nullptr && atoi(getenv("OPENW3D_RT_LOG")) == 9;
		if (log_exposure && (RtFrameCounter % 30) == 0) {
			Log("RT relight: samples %u, log-mean new %.3f baked %.3f, exposure %.3f%c", sums[2], std::exp2(new_log), std::exp2(baked_log), RtRelightExposure, 10);
		}
		memset(frame.StatsRead.Mapped, 0, 64);
		vmaFlushAllocation(Allocator, frame.StatsRead.Allocation, 0, VK_WHOLE_SIZE);
	}
	const VkDescriptorBufferInfo stats_info = { frame.Stats.Buffer, 0, VK_WHOLE_SIZE };
	const VkDescriptorBufferInfo light_info = { frame.Lights.Buffer, 0, VK_WHOLE_SIZE };
	const VkDescriptorBufferInfo grid_info = { frame.LightGrid.Buffer, 0, VK_WHOLE_SIZE };
	const VkDescriptorBufferInfo buffer_info = { frame.Materials.Buffer, 0, VK_WHOLE_SIZE };
	std::vector<VkDescriptorImageInfo> image_infos(RT_TEXTURES);
	for (uint32_t i = 0; i < RT_TEXTURES; ++i) {
		image_infos[i] = { RtTextureSampler, i < textures.size() ? textures[i] : DummyTexture.View, VK_IMAGE_LAYOUT_GENERAL };
	}
	const VkDescriptorBufferInfo tiles_info = { RtTiles.Buffer, 0, VK_WHOLE_SIZE };
	const VkDescriptorImageInfo surface_info = { PointClamp, RtSurface.View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet writes[8] = {};
	writes[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &tiles_info, nullptr };
	writes[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 6, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &surface_info, nullptr, nullptr };
	writes[7] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &surface_info, nullptr, nullptr };
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer_info, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 1, 0, RT_TEXTURES, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, image_infos.data(), nullptr, nullptr };
	writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &light_info, nullptr };
	writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &grid_info, nullptr };
	writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, frame.MaterialSet, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &stats_info, nullptr };
	const bool stats = frame.Stats.Buffer != VK_NULL_HANDLE;
	if (!stats) {
		writes[4] = writes[7];
	}
	vkUpdateDescriptorSets(Dev, stats ? 8 : 7, writes, 0, nullptr);
}

/*
** Images destroyed since the last frame: kept prelit instances stop using their views (a later image
** may get the same handle).
*/
void Device::Rt_Forget_Dead_Views(void)
{
	std::vector<VkImageView> dead;
	{
		std::lock_guard<std::mutex> lock(DeferredMutex);
		dead.swap(RtDeadViews);
	}
	for (VkImageView view : dead) {
		if (RtPersistentViews.erase(view) == 0) {
			continue;
		}
		Tree_Forget_View(view);
		for (auto &entry : RtPersistent) {
			if (entry.second.Record.Texture == view) {
				entry.second.Record.Texture = VK_NULL_HANDLE;
			}
		}
	}
}

bool Device::Rt_Ensure_Image(GpuImage &image)
{
	if (image.Image != VK_NULL_HANDLE && image.Width == SceneColor.Width && image.Height == SceneColor.Height) {
		return true;
	}
	Destroy_Image_Deferred(image);
	return Create_Image(image, VK_FORMAT_R16G16B16A16_SFLOAT, SceneColor.Width, SceneColor.Height, 1,
		VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
}

bool Device::Rt_Constants(RtPassConstants &constants)
{
	memset(&constants, 0, sizeof(constants));
	D3DMATRIX inverse_view;
	if (!Rt_Invert(WorldViewProjection, constants.inverse_vp) || !Rt_Invert(WorldView, inverse_view)) {
		return false;
	}
	constants.eye[0] = inverse_view._41;
	constants.eye[1] = inverse_view._42;
	constants.eye[2] = inverse_view._43;
	if (getenv("OPENW3D_RT_LOG") != nullptr && atoi(getenv("OPENW3D_RT_LOG")) == 3) {
		Log("RT camera frame %u: eye %.2f %.2f %.2f  sun %d %.3f %.3f %.3f%c", RtFrameCounter, constants.eye[0], constants.eye[1], constants.eye[2],
			int(SunValid), SunDirection[0], SunDirection[1], SunDirection[2], 10);
	}
	constants.render[0] = float(SceneColor.Width);
	constants.render[1] = float(SceneColor.Height);
	constants.render[2] = JitterX;
	constants.render[3] = JitterY;
	constants.sun[0] = SunDirection[0];
	constants.sun[1] = SunDirection[1];
	constants.sun[2] = SunDirection[2];
	constants.sun[3] = RtShadowStrength;
	constants.params[0] = SunValid ? float(RtShadowMode) : 0.0f;
	constants.params[1] = float(RtShadowDebug);
	constants.params[2] = RtAoStrength;
	constants.params[3] = RtAoRadius;
	return true;
}

/*
** One compute pass at render resolution: depth (0), TLAS (1), output storage image (2), inputs (3, 4).
** tiles >= 0: only the tiles of that list (its pipeline has TILE_LIST set).
*/
void Device::Rt_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, const void *constants, GpuImage &output, GpuImage &input_a, GpuImage &input_b, GpuImage *extra, int tiles)
{
	RtFrameData &frame = RtFrames[FrameIndex];
	const VkDescriptorImageInfo depth_info = { PointClamp, SceneDepth.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo output_info = { VK_NULL_HANDLE, output.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo a_info = { PointClamp, input_a.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo b_info = { PointClamp, input_b.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo extra_info = { VK_NULL_HANDLE, (extra != nullptr ? *extra : output).View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSetAccelerationStructureKHR as_info = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
	as_info.accelerationStructureCount = 1;
	as_info.pAccelerationStructures = &frame.Tlas;
	const VkDescriptorImageInfo grass_info = { PointClamp, (GrassHeightFrame == FrameNumber && GrassHeight.View != VK_NULL_HANDLE ? GrassHeight : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo reactive_info = { PointClamp, (Temporal_Active() && Reactive.View != VK_NULL_HANDLE && Reactive.WrittenByGpu ? Reactive : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet writes[8] = {};
	writes[7] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 7, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &reactive_info, nullptr, nullptr };
	writes[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 6, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &grass_info, nullptr, nullptr };
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info, nullptr, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as_info, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr };
	writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &output_info, nullptr, nullptr };
	writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &a_info, nullptr, nullptr };
	writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &b_info, nullptr, nullptr };
	writes[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &extra_info, nullptr, nullptr };
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, RtLayout, 0, 8, writes);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, RtLayout, 1, 1, &frame.MaterialSet, 0, nullptr);
	vkCmdPushConstants(cmd, RtLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RtPassConstants), constants);
	if (tiles >= 0) {
		vkCmdDispatchIndirect(cmd, RtTiles.Buffer, VkDeviceSize(tiles) * 16);
	} else {
		vkCmdDispatch(cmd, (SceneColor.Width + 7) / 8, (SceneColor.Height + 7) / 8, 1);
	}
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
}

void Device::Rt_Debug_Pass(VkCommandBuffer cmd)
{
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	constants.eye[3] = float(RtDebugView);
	Rt_Dispatch(cmd, RtDebugPipeline, &constants, RtOutput, SceneColor, SceneColor);
	Copy_Image(cmd, RtOutput, SceneColor);		// the check replaces the world image
	Barrier_All(cmd);
}

/*
** Ray traced sun shadows and ambient occlusion:
**   rt_lighting   rays per pixel -> RtMask[0] (shadow darkening, AO factor, distance)
**   rt_denoise    depth-aware a-trous passes (steps 1, 2, 4, ...) ping-ponging RtMask[0] / [1]
**   rt_composite  world colour x mask -> RtOutput, copied over the world image
** The rays' noise pattern changes every frame only when a temporal upscaler (TAAU, DLSS, FSR) runs:
** its accumulation then averages the remaining noise. Without one it stays fixed (no flicker).
*/
void Device::Rt_Lighting_Passes(VkCommandBuffer cmd)
{
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Ensure_Image(RtMask[0]) || !Rt_Ensure_Image(RtMask[1]) || !Rt_Constants(constants) ||
		!Rt_Ensure_Image(RtReservoir[0]) || !Rt_Ensure_Image(RtReservoir[1])) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	Init_Layout(cmd, RtMask[0]);
	Init_Layout(cmd, RtMask[1]);
	Init_Layout(cmd, RtReservoir[0]);
	Init_Layout(cmd, RtReservoir[1]);
	const bool temporal = Temporal_Active();
	constants.eye[3] = temporal ? float(RtFrameCounter & 1023) : 0.0f;
	// Local light reservoirs: last frame's in (binding 4), this frame's out (binding 5).
	const unsigned previous = RtReservoirIndex;
	RtReservoirIndex ^= 1;
	Rt_Dispatch(cmd, RtLightingPipeline, &constants, RtMask[0], SceneColor, RtReservoir[previous], &RtReservoir[RtReservoirIndex], RT_TILES_LIGHT);
	Rt_Mark(cmd, "shadows rays", true);
	RtReservoirValid = true;
	int current = 0;
	if (RtShadowDebug == 0) {
		for (int pass = 0; pass < RtDenoisePasses; ++pass) {
			RtPassConstants denoise = constants;
			denoise.eye[3] = float(1 << pass);
			Rt_Dispatch(cmd, RtDenoisePipeline, &denoise, RtMask[current ^ 1], RtMask[current], RtMask[current], nullptr, RT_TILES_LIGHT);
			current ^= 1;
		}
	}
	Rt_Mark(cmd, "shadows filter", true);
	if (Rt_In_Place() && RtShadowDebug == 0) {
		Rt_Dispatch(cmd, RtCompositeInPlace, &constants, SceneColor, SceneColor, RtMask[current], nullptr, RT_TILES_LIGHT);
		return;
	}
	Rt_Dispatch(cmd, RtCompositePipeline, &constants, RtOutput, SceneColor, RtMask[current]);
	Copy_Image(cmd, RtOutput, SceneColor);
	Barrier_All(cmd);
}

/*
** Ray traced reflections of flagged surfaces (water planes, environment-mapped materials):
**   rt_reflect   one mirror ray per reflective pixel, shaded from the screen where the hit is visible,
**                else from its material (texture x vertex colour) -> RtOutput, copied over the world image.
*/
void Device::Rt_Reflection_Pass(VkCommandBuffer cmd)
{
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	constants.eye[3] = Rt_Wave_Time();	// wave time (s)
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = RtReflectStrength;
	constants.params[1] = WaterOn && RtReflectDebug == 0 ? -1.0f : float(RtReflectDebug);	// -1: water done by the water pass
	memcpy(&constants.params[2], &RtFogColor, 4);		// raw D3DCOLOR bits
	constants.params[3] = RtFogValid ? 1.0f : 0.0f;
	Rt_Dispatch_And_Copy(cmd, RtReflectPipeline, RtReflectTilesPipeline, RtCopyReflectTiles, constants, RT_TILES_REFLECT, RtReflectDebug != 0);
}

/*
** Ray traced indirect lighting of dynamically lit surfaces (characters, vehicles), replacing the
** fixed-function ambient term with light gathered from the scene:
**   rt_gi        cosine rays per pixel -> RtGi[0] (diffuse x radiance - ambient term, demodulated),
**                RtGiTexture (the surface's texture colour)
**   rt_denoise   GI mode: depth-aware a-trous passes over RtGi
**   rt_gi_apply  colour + texture x RtGi -> RtOutput, copied over the world image
*/
void Device::Rt_Gi_Passes(VkCommandBuffer cmd)
{
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Ensure_Image(RtGi[0]) || !Rt_Ensure_Image(RtGi[1]) || !Rt_Ensure_Image(RtGiTexture) ||
		!Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	Init_Layout(cmd, RtGi[0]);
	Init_Layout(cmd, RtGi[1]);
	Init_Layout(cmd, RtGiTexture);
	constants.eye[3] = Temporal_Active() ? float(RtFrameCounter & 1023) : 0.0f;
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = RtGiStrength;
	constants.params[1] = float(RtGiDebug);
	memcpy(&constants.params[2], &RtGlobalAmbient, 4);		// raw D3DCOLOR bits: radiance of rays that miss (sky)
	Rt_Dispatch(cmd, RtGiPipeline, &constants, RtGi[0], SceneColor, SceneColor, &RtGiTexture, RT_TILES_GI);
	Rt_Mark(cmd, "indirect rays", true);
	int current = 0;
	for (int pass = 0; pass < RtDenoisePasses; ++pass) {
		RtPassConstants denoise = constants;
		denoise.eye[3] = float(1 << pass);
		Rt_Dispatch(cmd, RtGiTilesPipeline, &denoise, RtGi[current ^ 1], RtGi[current], RtGi[current], nullptr, RT_TILES_GI);
		current ^= 1;
	}
	Rt_Mark(cmd, "indirect filter", true);
	if (Rt_In_Place() && RtGiDebug == 0) {
		Rt_Dispatch(cmd, RtGiApplyInPlace, &constants, SceneColor, SceneColor, RtGi[current], &RtGiTexture, RT_TILES_GI);
		return;
	}
	Rt_Dispatch(cmd, RtGiApplyPipeline, &constants, RtOutput, SceneColor, RtGi[current], &RtGiTexture);
	Copy_Image(cmd, RtOutput, SceneColor);
	Barrier_All(cmd);
}

/*
** Ray traced lighting of the prelit level geometry:
**   rt_relight        per prelit pixel: sun (N.L x visibility), the level's lights (one sampled from the
**                     light grid, with a shadow ray) and one bounce (cosine rays) -> RtRelight[0];
**                     the baked light there (vertex colour) -> RtRelightBaked
**   rt_denoise        GI mode over RtRelight
**   rt_relight_apply  colour x mix(1, new / baked, strength) -> RtOutput, copied over the world image
*/
void Device::Rt_Relight_Passes(VkCommandBuffer cmd)
{
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Ensure_Image(RtRelight[0]) || !Rt_Ensure_Image(RtRelight[1]) ||
		!Rt_Ensure_Image(RtRelightBaked) || !Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	Init_Layout(cmd, RtRelight[0]);
	Init_Layout(cmd, RtRelight[1]);
	Init_Layout(cmd, RtRelightBaked);
	constants.eye[3] = Temporal_Active() ? float(RtFrameCounter & 1023) : 0.0f;
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = RtRelightStrength;
	constants.params[1] = float(RtRelightDebug);
	memcpy(&constants.params[2], &RtGlobalAmbient, 4);		// raw D3DCOLOR bits: radiance of rays that miss (sky)
	constants.params[3] = RtRelightExposure;
	GpuImage &relief = Rocks != nullptr && Object_Motion_Attached() ? ObjectMotion : DummyTexture;		// normals of rock (vk_rocks.cpp)
	const RtFrameData &frame = RtFrames[FrameIndex];
	const bool stats = frame.Stats.Buffer != VK_NULL_HANDLE && frame.StatsRead.Buffer != VK_NULL_HANDLE;
	if (stats) {
		vkCmdFillBuffer(cmd, frame.Stats.Buffer, 0, VK_WHOLE_SIZE, 0);		// (the barrier after the rays covers it)
	}
	Rt_Dispatch(cmd, RtRelightPipeline, &constants, RtRelight[0], SceneColor, relief, &RtRelightBaked);
	Rt_Mark(cmd, "relight rays", true);
	int current = 0;
	for (int pass = 0; pass < (RtRelightStrength > 0.0f ? RtDenoisePasses : 0); ++pass) {
		RtPassConstants denoise = constants;
		denoise.eye[3] = float(1 << pass);
		Rt_Dispatch(cmd, RtGiDenoisePipeline, &denoise, RtRelight[current ^ 1], RtRelight[current], RtRelight[current]);
		current ^= 1;
	}
	Rt_Mark(cmd, "relight filter", true);
	if (Rt_In_Place() && RtRelightDebug == 0) {
		Rt_Dispatch(cmd, RtRelightApplyInPlace, &constants, SceneColor, SceneColor, RtRelight[current], &RtRelightBaked);
	} else {
		Rt_Dispatch(cmd, RtRelightApplyPipeline, &constants, RtOutput, SceneColor, RtRelight[current], &RtRelightBaked);
		Copy_Image(cmd, RtOutput, SceneColor);
		Barrier_All(cmd);
	}
	if (stats) {
		const VkBufferCopy copy = { 0, 0, 64 };
		vkCmdCopyBuffer(cmd, frame.Stats.Buffer, frame.StatsRead.Buffer, 1, &copy);
		VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	}
}

} // namespace vkrhi
