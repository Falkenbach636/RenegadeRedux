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
** Grass (grass.vert / grass.frag, RhiEnhancement::GRASS / OPENW3D_GRASS).
**
** No map data: the prelit level draws whose texture is grass (Grass_Type, by file name) are where grass
** grows. Grass_Record_Draw notes every static level draw of the world pass; OpaqueWorldDone (called by the
** engine between the opaque meshes and the sorted, transparent ones) then
**   - scatters tufts over the triangles of grass draws seen for the first time (one vertex buffer per draw,
**     sorted into cells of a few metres). The painted blend weights between ground layers (vertex alpha)
**     thin them out; steep ground has none, nor does ground under a floor, road or slab;
**   - draws the cells in view, one instance per tuft, its blades made in the vertex shader. Cells further
**     away draw fewer, simpler and wider tufts. The shader reads the ground texture at the tuft's root:
**     grass grows where the texture is green and takes its colour and the level's baked light from there.
**
** Blades are not in the ray tracing scene. They write their height above the ground to GrassHeight, and the
** ray traced lighting passes light such pixels like the ground below them (shadows, lamps, relighting).
**
** Tiberium fields (tiberium.vert/.frag, tibmist.vert/.frag, ffp.frag Cracked_Soil) are ground whose picture is marked
** 'crystal' in GRASS_TYPES. Each piece seen is kept (Tib_Add_Piece); from all of them Tib_Rebuild makes
**   - clusters of crystals on a jittered grid, at most one per cell of SHARD_CELL metres, fewer and smaller towards
**     the edge, none under roads and floors;
**   - TibMap, one texel per cell: the cluster's size, seed and place, and how much the ground here belongs to the
**     field. The ground shader draws light and cracks around the clusters from it, and blends the field out at its edge.
** Tib_Find_Soils picks the ground around a field (the layer under its blended rim, or what adjoins it): the field is
** made of that picture, laid the same way, a little darker, dry and cracked.
*/

#include "vk_device.h"
#include "grass_vert.h"
#include "grass_frag.h"
#include "tiberium_vert.h"
#include "tiberium_frag.h"
#include "tibmist_vert.h"
#include "tibmist_frag.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

namespace {

const float GRASS_CELL = 6.0f;			// metres
const float GRASS_COVER_CELL = 4.0f;
const float GRASS_COVER_HEIGHT = 0.9f;	// no grass under anything closer than this above the ground
const size_t GRASS_MAX_TUFTS = 3000000;	// all draws together (32 bytes each)
const uint32_t GRASS_BLADES = 8;		// per tuft (grass.vert)
const uint32_t GRASS_BLADE_STRIDE = 16;	// vertex numbers per blade (grass.vert)
const int GRASS_LODS = 3;
const int GRASS_SEGMENTS[GRASS_LODS] = { 4, 2, 1 };
const uint32_t SHARD_VERTICES = 42;		// per shard (tiberium.vert): 6 facets of a side (4) and a point (3)
const uint32_t SHARDS[GRASS_LODS] = { 17, 10, 5 };	// per cluster (tiberium.vert shrinks the outer ones before)
const float SHARD_LODS[2] = { 16.0f, 40.0f };	// metres (as in tiberium.vert)
const float SHARD_FULL_DISTANCE = 45.0f;	// metres; further away clusters thin out
const float SHARD_CELL = 1.9f;			// metres, the grid of clusters (as in shaders/cracks.glsl)
const int SHARD_MAP = 256;				// cells, then the map repeats (as in shaders/cracks.glsl)
const float SHARD_REACH = 0.35f;		// metres from the middle of a cluster that must not lie under a road or floor
const float SHARD_EDGE = 3.0f;			// metres over which a field fades towards an edge without painted blending
const uint64_t SHARD_AIM_TRIANGLES = 160000;	// per frame: above, ShardDistance shrinks
const uint64_t SHARD_MAX_TRIANGLES = 350000;	// never more
const uint64_t TIB_PATCH = 0x7469626572ull;		// the clusters' key in GrassPatches
const size_t TIB_LIGHTS = 64;			// clusters near the camera that light things (with the emissive lights)

struct GrassType
{
	const char *name;		// start of the texture's file name
	float height;			// metres
	float density;			// tufts per square metre, relative to GrassDensity
	float green_low, green_high;	// greenness of the texture where grass starts / is full (below -1: everywhere)
	float tint[3];			// colour the blades are pulled towards (relative to the ground's brightness)
	bool crystal;			// tiberium shards instead of blades
	bool cracked;			// dried-out soil (shaders/cracks.glsl)
};

const GrassType GRASS_TYPES[] = {
	{ "cc_grass",		0.38f, 1.00f, -2.00f, -1.50f, { 0.82f, 1.24f, 0.30f } },
	{ "l05_grass",		0.38f, 1.00f, -2.00f, -1.50f, { 0.82f, 1.24f, 0.34f } },
	{ "l01-bluegras",	0.20f, 0.45f, -2.00f, -1.50f, { 0.66f, 1.20f, 0.56f } },
	{ "l03_bushes",		0.34f, 1.00f, -2.00f, -1.50f, { 0.82f, 1.22f, 0.30f } },
	{ "grnd1",			0.40f, 1.00f, 0.02f, 0.12f, { 0.80f, 1.25f, 0.34f } },
	{ "l03_mossrock",	0.28f, 1.00f, 0.04f, 0.16f, { 0.84f, 1.20f, 0.38f } },
	{ "l07_dedgrs",		0.22f, 0.70f, 0.07f, 0.20f, { 0.98f, 1.10f, 0.48f } },
	{ "l03_tibgrnd",	0.46f, 0.075f, 0.15f, 1.05f, { 0.0f, 0.0f, 0.0f }, true, true },
	{ "l01-tibgrnd",	0.46f, 0.075f, 0.15f, 1.05f, { 0.0f, 0.0f, 0.0f }, true, false },
};

const GrassType *Grass_Type(const std::string &name)
{
	for (const GrassType &type : GRASS_TYPES) {
		if (name.compare(0, strlen(type.name), type.name) == 0) {
			return &type;
		}
	}
	return nullptr;
}

using GrassTuft = Device::GrassTuft;
static_assert(sizeof(GrassTuft) == 32, "GrassTuft is a vertex format");

struct GrassFrame		// grass.vert Frame (std140)
{
	D3DMATRIX view;
	D3DMATRIX proj;
	float eye[4];		// w = time (s)
	float previous[4];	// x = last frame's time, y = motion vectors wanted, z = distance limit, w = full density distance
	float screen[4];	// NDC offset x, y (pixel centre + jitter), height of a pixel at 1 m, 0
	float fog_color[4];
	float fog[4];		// start, end, density, mode (0 off, 1 exp, 2 exp2, 3 linear; + 4 by range)
	float sun[4];		// towards the sun, w = 1 valid
};

struct GrassPush		// grass.vert push constants
{
	float shape[4];		// height, segments, green_low, green_high
	float tint[4];
};

float Env_Float(const char *name, float value, float low, float high)
{
	const char *text = getenv(name);
	return text != nullptr ? std::min(std::max(float(atof(text)), low), high) : value;
}

uint32_t Next_Random(uint32_t &state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

float Unit_Random(uint32_t &state)
{
	return float(Next_Random(state) >> 8) / 16777216.0f;
}

// Share of the tufts kept at a distance (also in grass.vert).
float Grass_Keep(float distance, float full, float limit)
{
	const float keep = distance <= full ? 1.0f : std::pow(full / distance, 1.35f);
	const float t = std::min(std::max((distance - limit * 0.7f) / (limit * 0.3f), 0.0f), 1.0f);
	return keep * (1.0f - t * t * (3.0f - 2.0f * t));
}

int64_t Grid_Cell(float x, float y, float size)
{
	const uint32_t cx = uint32_t(int32_t(std::floor(x / size))), cy = uint32_t(int32_t(std::floor(y / size)));
	return int64_t((uint64_t(cx) << 32) | cy);
}

// Is 'point' below the triangle (within GRASS_COVER_HEIGHT)?
bool Covered(const float *t, const float *point)
{
	const float *a = t, *b = t + 3, *c = t + 6;
	const float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
	if (std::fabs(d) < 1e-8f) {
		return false;
	}
	const float u = ((b[1] - c[1]) * (point[0] - c[0]) + (c[0] - b[0]) * (point[1] - c[1])) / d;
	const float v = ((c[1] - a[1]) * (point[0] - c[0]) + (a[0] - c[0]) * (point[1] - c[1])) / d;
	if (u < 0.0f || v < 0.0f || u + v > 1.0f) {
		return false;
	}
	const float above = u * a[2] + v * b[2] + (1.0f - u - v) * c[2] - point[2];
	return above > 0.015f && above < GRASS_COVER_HEIGHT;
}

// The same for a whole cluster of shards (reach > 0): its middle and four points around it.
bool Covered(const float *t, const float *point, float reach)
{
	if (Covered(t, point)) {
		return true;
	}
	for (int k = 0; k < 4 && reach > 0.0f; ++k) {
		const float around[3] = { point[0] + (k == 0 ? reach : k == 1 ? -reach : 0.0f), point[1] + (k == 2 ? reach : k == 3 ? -reach : 0.0f), point[2] - 0.05f };
		if (Covered(t, around)) {
			return true;
		}
	}
	return false;
}

float Distance_To_Edge(const float *e, float x, float y)
{
	const float dx = e[2] - e[0], dy = e[3] - e[1];
	const float t = std::min(std::max(((x - e[0]) * dx + (y - e[1]) * dy) / std::max(dx * dx + dy * dy, 1e-8f), 0.0f), 1.0f);
	const float ox = e[0] + dx * t - x, oy = e[1] + dy * t - y;
	return std::sqrt(ox * ox + oy * oy);
}

// One of a draw's triangles in world space; vertex_of gets the vertex addresses.
void Draw_Triangle(const uint8_t *vertices, const uint8_t *indices, bool wide, uint32_t stride, uint32_t count, uint32_t min_index,
	const D3DMATRIX &w, uint32_t triangle, float out[9], const uint8_t *vertex_of[3])
{
	for (int k = 0; k < 3; ++k) {
		const size_t i = size_t(triangle) * 3 + size_t(k);
		uint32_t index = wide ? reinterpret_cast<const uint32_t *>(indices)[i] : reinterpret_cast<const uint16_t *>(indices)[i];
		index -= min_index;
		const uint8_t *vertex = vertices + size_t(index < count ? index : 0) * stride;
		const float *p = reinterpret_cast<const float *>(vertex);
		for (int c = 0; c < 3; ++c) {
			out[k * 3 + c] = p[0] * w.m[0][c] + p[1] * w.m[1][c] + p[2] * w.m[2][c] + w.m[3][c];
		}
		vertex_of[k] = vertex;
	}
}

}

bool Device::Create_Grass_Resources(void)
{
	GrassOn = Rhi_Get_Enhancement(RhiEnhancement::GRASS);
	if (const char *grass = getenv("OPENW3D_GRASS")) {
		GrassOn = atoi(grass) != 0;
	}
	if (!GrassOn) {
		return true;
	}
	GrassDensity = Env_Float("OPENW3D_GRASS_DENSITY", GrassDensity, 0.5f, 60.0f);
	GrassDistance = Env_Float("OPENW3D_GRASS_DISTANCE", GrassDistance, 10.0f, 300.0f);
	GrassHeightScale = Env_Float("OPENW3D_GRASS_HEIGHT", GrassHeightScale, 0.1f, 5.0f);

	const VkDescriptorSetLayoutBinding bindings[3] = {
		{ 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
		{ 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
		{ 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },		// pressed flat (vk_traces.cpp)
	};
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 3;
	set_info.pBindings = bindings;
	const VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(GrassPush) };
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &GrassSetLayout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &range;
	VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler.maxLod = VK_LOD_CLAMP_NONE;

	// One index list per level of detail: the blades of a tuft, two vertices per joint and the tip.
	std::vector<uint16_t> indices;
	for (int lod = 0; lod < GRASS_LODS; ++lod) {
		GrassFirstIndex[lod] = uint32_t(indices.size());
		const uint32_t segments = uint32_t(GRASS_SEGMENTS[lod]);
		for (uint32_t blade = 0; blade < GRASS_BLADES; ++blade) {
			const uint32_t base = blade * GRASS_BLADE_STRIDE;
			for (uint32_t s = 0; s + 1 < segments; ++s) {
				for (uint32_t corner : { 0u, 1u, 2u, 2u, 1u, 3u }) {
					indices.push_back(uint16_t(base + s * 2 + corner));
				}
			}
			for (uint32_t corner : { 0u, 1u, 2u }) {
				indices.push_back(uint16_t(base + (segments - 1) * 2 + corner));
			}
		}
		GrassIndexCount[lod] = uint32_t(indices.size()) - GrassFirstIndex[lod];
	}
	for (int lod = 0; lod < GRASS_LODS; ++lod) {
		GrassFirstIndex[GRASS_LODS + lod] = uint32_t(indices.size());
		for (uint32_t facet = 0; facet < SHARDS[lod] * 6; ++facet) {
			for (uint32_t corner : { 0u, 1u, 2u, 2u, 1u, 3u, 4u, 5u, 6u }) {
				indices.push_back(uint16_t(facet * (SHARD_VERTICES / 6) + corner));
			}
		}
		GrassIndexCount[GRASS_LODS + lod] = uint32_t(indices.size()) - GrassFirstIndex[GRASS_LODS + lod];
	}
	uint8_t *mapped = nullptr;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &GrassSetLayout) != VK_SUCCESS ||
		vkCreatePipelineLayout(Dev, &layout_info, nullptr, &GrassLayout) != VK_SUCCESS ||
		vkCreateSampler(Dev, &sampler, nullptr, &GrassSampler) != VK_SUCCESS ||
		!Grass_Create_Buffer(indices.size() * sizeof(uint16_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, GrassIndices, GrassIndicesAllocation, mapped)) {
		Log("Grass: resources could not be created%c", 10);
		Destroy_Grass_Resources();
		return false;
	}
	memcpy(mapped, indices.data(), indices.size() * sizeof(uint16_t));
	vmaFlushAllocation(Allocator, GrassIndicesAllocation, 0, VK_WHOLE_SIZE);
	Log("Grass: on (%.1f tufts per square metre, up to %.0f m)%c", GrassDensity, GrassDistance, 10);
	return true;
}

bool Device::Grass_Create_Buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buffer, VmaAllocation &allocation, uint8_t *&mapped)
{
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = size;
	info.usage = usage;
	VmaAllocationCreateInfo alloc = {};
	alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
	alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
	VmaAllocationInfo result;
	if (vmaCreateBuffer(Allocator, &info, &alloc, &buffer, &allocation, &result) != VK_SUCCESS) {
		buffer = VK_NULL_HANDLE;
		return false;
	}
	mapped = static_cast<uint8_t *>(result.pMappedData);
	return mapped != nullptr;
}

void Device::Grass_Clear(void)
{
	for (auto &entry : GrassPatches) {
		if (entry.second.Buffer != VK_NULL_HANDLE) {
			Frames[FrameIndex].DeferredBuffers.emplace_back(entry.second.Buffer, entry.second.Allocation);
		}
	}
	GrassPatches.clear();
	GrassSeen.clear();
	GrassPlaces.clear();
	GrassCover.clear();
	GrassCoverCells.clear();
	GrassDraws.clear();
	GrassTufts = 0;
	Tib_Clear();
}

void Device::LevelChanged(void)
{
	Tree_Clear();
	Grass_Clear();
	Traces_Clear();
	// The old level's walls would stay in the ray traced scene for RT_PERSIST_FRAMES more frames.
	RtPersistent.clear();
	RtPersistentViews.clear();
}

void Device::Destroy_Grass_Resources(void)
{
	for (auto &entry : GrassPatches) {		// the device is idle here
		if (entry.second.Buffer != VK_NULL_HANDLE) {
			vmaDestroyBuffer(Allocator, entry.second.Buffer, entry.second.Allocation);
		}
	}
	GrassPatches.clear();
	Grass_Clear();
	if (GrassHeight.Image) {
		if (GrassHeight.View) vkDestroyImageView(Dev, GrassHeight.View, nullptr);
		if (GrassHeight.AttachmentView && GrassHeight.AttachmentView != GrassHeight.View) vkDestroyImageView(Dev, GrassHeight.AttachmentView, nullptr);
		vmaDestroyImage(Allocator, GrassHeight.Image, GrassHeight.Allocation);
		GrassHeight = GpuImage();
	}
	if (TibMap.Image) {
		if (TibMap.View) vkDestroyImageView(Dev, TibMap.View, nullptr);
		if (TibMap.AttachmentView && TibMap.AttachmentView != TibMap.View) vkDestroyImageView(Dev, TibMap.AttachmentView, nullptr);
		vmaDestroyImage(Allocator, TibMap.Image, TibMap.Allocation);
		TibMap = GpuImage();
	}
	for (auto &entry : GrassPipelines) {
		vkDestroyPipeline(Dev, entry.second, nullptr);
	}
	GrassPipelines.clear();
	if (GrassQueries) vkDestroyQueryPool(Dev, GrassQueries, nullptr);
	GrassQueries = VK_NULL_HANDLE;
	for (bool &written : GrassQueryWritten) {
		written = false;
	}
	if (GrassIndices) vmaDestroyBuffer(Allocator, GrassIndices, GrassIndicesAllocation);
	if (GrassSampler) vkDestroySampler(Dev, GrassSampler, nullptr);
	if (GrassLayout) vkDestroyPipelineLayout(Dev, GrassLayout, nullptr);
	if (GrassSetLayout) vkDestroyDescriptorSetLayout(Dev, GrassSetLayout, nullptr);
	GrassIndices = VK_NULL_HANDLE;
	GrassSampler = VK_NULL_HANDLE;
	GrassLayout = VK_NULL_HANDLE;
	GrassSetLayout = VK_NULL_HANDLE;
	GrassOn = false;
}

// Which piece of geometry, where.
uint64_t Device::Grass_Draw_Key(uint32_t start_index, uint32_t index_count) const
{
	uint32_t place[4] = { start_index, index_count, 0, 0 };
	memcpy(&place[2], &Transforms[D3DTS_WORLD]._41, 8);
	uint64_t key = Stream->Storage.Id * 0x9E3779B97F4A7C15ull;
	for (uint32_t value : place) {
		key = (key ^ value) * 0x100000001B3ull;
		key ^= key >> 31;
	}
	return key;
}

/*
** Every indexed draw: keeps the static, prelit, textured level geometry of the world camera (and tiberium ground
** lit by the engine).
*/
void Device::Grass_Record_Draw(UINT first_vertex, UINT num_vertices, UINT min_index, UINT start_index, UINT index_count)
{
	if (!World_Redirect() || !HaveWorldCamera || DepthStencil == nullptr ||
		(FVF & D3DFVF_POSITION_MASK) != D3DFVF_XYZ || (Stream->Desc.Usage & D3DUSAGE_DYNAMIC) != 0 ||
		RenderStates[D3DRS_ALPHATESTENABLE] != 0 || Textures[0] == nullptr || Textures[0]->GetType() != D3DRTYPE_TEXTURE ||
		(RenderStates[D3DRS_COLORWRITEENABLE] & 0xF) == 0 || memcmp(&Transforms[D3DTS_VIEW], &WorldView, sizeof(D3DMATRIX)) != 0) {
		return;
	}
	const bool baked = RenderStates[D3DRS_LIGHTING] == 0 && DrawLighting == RhiDrawLighting::BAKED;
	if (!baked && !static_cast<Texture *>(Textures[0])->Tiberium) {
		return;
	}
	const bool blend = RenderStates[D3DRS_ALPHABLENDENABLE] != 0;
	if (blend ? (RenderStates[D3DRS_SRCBLEND] != D3DBLEND_SRCALPHA || RenderStates[D3DRS_DESTBLEND] != D3DBLEND_INVSRCALPHA) :
		RenderStates[D3DRS_ZWRITEENABLE] == 0) {
		return;
	}
	// Vertex order: position, normal, point size, diffuse, specular, texture coordinates (2 floats each here).
	uint32_t offset = 12;
	if (FVF & D3DFVF_NORMAL) offset += 12;
	if (FVF & D3DFVF_PSIZE) offset += 4;
	GrassDraw draw;
	draw.ColorOffset = (FVF & D3DFVF_DIFFUSE) ? offset : 0;
	if (FVF & D3DFVF_DIFFUSE) offset += 4;
	if (FVF & D3DFVF_SPECULAR) offset += 4;
	const DWORD tci = StageStates[0][D3DTSS_TEXCOORDINDEX];
	const uint32_t uv_count = (FVF & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
	draw.UvOffset = (tci >> 16) == 0 && (tci & 0xFFFF) < uv_count && (FVF >> 16) == 0 ? offset + (tci & 0xFFFF) * 8 : 0;
	Texture *texture = static_cast<Texture *>(Textures[0]);
	const GrassType *type = draw.UvOffset != 0 ? Grass_Type(texture->Name) : nullptr;
	draw.Type = type != nullptr ? int(type - GRASS_TYPES) : -1;
	const D3DMATRIX &w = Transforms[D3DTS_WORLD];
	draw.Shape = (Stream->Storage.Id * 0x9E3779B97F4A7C15ull) ^ (uint64_t(start_index) << 32) ^ index_count;
	draw.Key = Grass_Draw_Key(start_index, index_count);
	if (!baked) {
		draw.ColorOffset = 0;
	}
	draw.Blend = blend;
	draw.Ground = texture;
	draw.Vertices = &Stream->Storage;
	draw.Indices = &Indices->Storage;
	draw.Wide = Indices->Desc.Format == D3DFMT_INDEX32;
	draw.Stride = StreamStride;
	draw.FirstVertex = first_vertex;
	draw.NumVertices = num_vertices;
	draw.MinIndex = min_index;
	draw.StartIndex = start_index;
	draw.IndexCount = index_count;
	draw.World = w;
	GrassDraws.push_back(draw);
	if (draw.Type >= 0) {
		GrassProjection = Transforms[D3DTS_PROJECTION];
		GrassViewport = Effective_Viewport();
		GrassFogColor = RenderStates[D3DRS_FOGCOLOR];
		memcpy(&GrassFog[0], &RenderStates[D3DRS_FOGSTART], 4);
		memcpy(&GrassFog[1], &RenderStates[D3DRS_FOGEND], 4);
		memcpy(&GrassFog[2], &RenderStates[D3DRS_FOGDENSITY], 4);
		const DWORD mode = RenderStates[D3DRS_FOGTABLEMODE] != D3DFOG_NONE ? RenderStates[D3DRS_FOGTABLEMODE] : RenderStates[D3DRS_FOGVERTEXMODE];
		GrassFog[3] = RenderStates[D3DRS_FOGENABLE] != 0 ? float(mode + (RenderStates[D3DRS_RANGEFOGENABLE] ? 4 : 0)) : 0.0f;
	}
}

// Level geometry that is not grass: what lies just above grass keeps it from growing (floors, roads, slabs).
void Device::Grass_Add_Cover(const GrassDraw &draw)
{
	const uint8_t *vertices = draw.Vertices->Data.data() + size_t(draw.FirstVertex) * draw.Stride;
	const uint8_t *indices = draw.Indices->Data.data() + size_t(draw.StartIndex) * (draw.Wide ? 4 : 2);
	for (uint32_t t = 0; t < draw.IndexCount / 3; ++t) {
		GrassTriangle triangle;
		const uint8_t *vertex_of[3];
		float *p = triangle.P;
		Draw_Triangle(vertices, indices, draw.Wide, draw.Stride, draw.NumVertices, draw.MinIndex, draw.World, t, p, vertex_of);
		const float area = std::fabs((p[3] - p[0]) * (p[7] - p[1]) - (p[4] - p[1]) * (p[6] - p[0])) * 0.5f;
		const float lo_x = std::min(p[0], std::min(p[3], p[6])), hi_x = std::max(p[0], std::max(p[3], p[6]));
		const float lo_y = std::min(p[1], std::min(p[4], p[7])), hi_y = std::max(p[1], std::max(p[4], p[7]));
		if (!(area > 0.01f) || !(hi_x - lo_x < 400.0f) || !(hi_y - lo_y < 400.0f)) {
			continue;
		}
		const uint32_t id = uint32_t(GrassCover.size());
		GrassCover.push_back(triangle);
		const int x0 = int(std::floor(lo_x / GRASS_COVER_CELL)), x1 = int(std::floor(hi_x / GRASS_COVER_CELL));
		const int y0 = int(std::floor(lo_y / GRASS_COVER_CELL)), y1 = int(std::floor(hi_y / GRASS_COVER_CELL));
		for (int y = y0; y <= y1; ++y) {
			for (int x = x0; x <= x1; ++x) {
				GrassCoverCells[Grid_Cell((float(x) + 0.5f) * GRASS_COVER_CELL, (float(y) + 0.5f) * GRASS_COVER_CELL, GRASS_COVER_CELL)].push_back(id);
			}
		}
		// Grass already planted there goes.
		for (auto &entry : GrassPatches) {
			GrassPatch &patch = entry.second;
			if (patch.Buffer == VK_NULL_HANDLE || patch.Hi[0] < lo_x || patch.Lo[0] > hi_x || patch.Hi[1] < lo_y || patch.Lo[1] > hi_y) {
				continue;
			}
			for (const GrassCell &cell : patch.Cells) {
				if (cell.Centre[0] + cell.Radius < lo_x || cell.Centre[0] - cell.Radius > hi_x ||
					cell.Centre[1] + cell.Radius < lo_y || cell.Centre[1] - cell.Radius > hi_y) {
					continue;
				}
				for (uint32_t i = cell.First; i < cell.First + cell.Count; ++i) {
					if (patch.Alive[i] && Covered(p, &patch.Roots[size_t(i) * 3], patch.Crystal ? SHARD_REACH : 0.0f)) {
						patch.Alive[i] = 0;
						reinterpret_cast<GrassTuft *>(patch.Mapped)[i].color = 0;		// the shader drops it
						patch.Touched = true;
						TibDirty |= patch.Crystal;
					}
				}
			}
		}
	}
}

// Scatters tufts over one grass layer. 'later' are the layers blended over it (same geometry).
void Device::Grass_Plant(GrassPatch &patch, const GrassDraw &draw, const std::vector<const GrassDraw *> &later)
{
	const GrassType &type = GRASS_TYPES[draw.Type];
	const uint8_t *vertices = draw.Vertices->Data.data() + size_t(draw.FirstVertex) * draw.Stride;
	const uint8_t *indices = draw.Indices->Data.data() + size_t(draw.StartIndex) * (draw.Wide ? 4 : 2);
	const auto start = std::chrono::steady_clock::now();
	std::vector<GrassTuft> tufts;
	uint32_t random = uint32_t(draw.Key ^ (draw.Key >> 32)) | 1u;
	const float density = GrassDensity * type.density;
	for (uint32_t t = 0; t < draw.IndexCount / 3 && GrassTufts + tufts.size() < GRASS_MAX_TUFTS; ++t) {
		float p[9];
		const uint8_t *vertex_of[3];
		Draw_Triangle(vertices, indices, draw.Wide, draw.Stride, draw.NumVertices, draw.MinIndex, draw.World, t, p, vertex_of);
		const float e[3] = { p[3] - p[0], p[4] - p[1], p[5] - p[2] }, f[3] = { p[6] - p[0], p[7] - p[1], p[8] - p[2] };
		float n[3] = { e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0] };
		const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (!(length > 1e-6f) || !std::isfinite(length)) {
			continue;
		}
		for (float &c : n) {
			c /= length;
		}
		// The visible side of the ground faces up. Steep faces carry no grass.
		const float slope = std::min(std::max((n[2] - 0.50f) / 0.22f, 0.0f), 1.0f);
		if (slope <= 0.0f) {
			continue;
		}
		float weight_of[3];
		for (int k = 0; k < 3; ++k) {
			// The same corner's alpha in a layer's own vertices.
			auto alpha_of = [&](const GrassDraw &layer) {
				if (layer.ColorOffset == 0) {
					return 1.0f;
				}
				float q[9];
				const uint8_t *corner[3];
				Draw_Triangle(layer.Vertices->Data.data() + size_t(layer.FirstVertex) * layer.Stride,
					layer.Indices->Data.data() + size_t(layer.StartIndex) * (layer.Wide ? 4 : 2), layer.Wide, layer.Stride,
					layer.NumVertices, layer.MinIndex, layer.World, t, q, corner);
				return float(corner[k][layer.ColorOffset + 3]) / 255.0f;
			};
			weight_of[k] = draw.Blend ? alpha_of(draw) : 1.0f;
			for (const GrassDraw *layer : later) {
				weight_of[k] *= 1.0f - alpha_of(*layer);
			}
		}
		if (std::max(weight_of[0], std::max(weight_of[1], weight_of[2])) < 0.2f) {
			continue;
		}
		const float wanted = length * 0.5f * density * slope;
		const uint32_t count = uint32_t(wanted) + (Unit_Random(random) < wanted - std::floor(wanted) ? 1u : 0u);
		for (uint32_t i = 0; i < count && GrassTufts + tufts.size() < GRASS_MAX_TUFTS; ++i) {
			float u = Unit_Random(random), v = Unit_Random(random);
			if (u + v > 1.0f) {
				u = 1.0f - u;
				v = 1.0f - v;
			}
			const float b[3] = { 1.0f - u - v, u, v };
			const float weight = b[0] * weight_of[0] + b[1] * weight_of[1] + b[2] * weight_of[2];
			if (weight < 0.15f) {
				continue;
			}
			GrassTuft tuft = {};
			float color[3] = {};
			for (int k = 0; k < 3; ++k) {
				for (int c = 0; c < 3; ++c) {
					tuft.position[c] += b[k] * p[k * 3 + c];
					color[c] += b[k] * (draw.ColorOffset != 0 ? float(vertex_of[k][draw.ColorOffset + c]) : 255.0f);
				}
				const float *uv = reinterpret_cast<const float *>(vertex_of[k] + draw.UvOffset);
				tuft.uv[0] += b[k] * uv[0];
				tuft.uv[1] += b[k] * uv[1];
			}
			bool covered = false;
			const auto cell = GrassCoverCells.find(Grid_Cell(tuft.position[0], tuft.position[1], GRASS_COVER_CELL));
			if (cell != GrassCoverCells.end()) {
				for (uint32_t id : cell->second) {
					if (Covered(GrassCover[id].P, tuft.position)) {
						covered = true;
						break;
					}
				}
			}
			if (covered) {
				continue;
			}
			for (int c = 0; c < 3; ++c) {
				tuft.normal[c] = int8_t(std::lround(n[c] * 127.0f));
			}
			tuft.color = uint32_t(color[0]) | (uint32_t(color[1]) << 8) | (uint32_t(color[2]) << 16) |
				(uint32_t(std::min(weight, 1.0f) * 255.0f) << 24);
			tuft.seed = uint16_t(Next_Random(random) >> 8);
			tufts.push_back(tuft);
		}
	}
	Grass_Store(patch, tufts, random);
	static const bool log_grass = getenv("OPENW3D_GRASS_LOG") != nullptr;
	if (log_grass && !patch.Cells.empty()) {
		const GrassCell &most = *std::max_element(patch.Cells.begin(), patch.Cells.end(), [](const GrassCell &a, const GrassCell &b) { return a.Count < b.Count; });
		Log("Grass: %zu tufts on %s, %zu cells, %.0f %.0f .. %.0f %.0f, densest (%u) at %.1f %.1f %.1f, %.1f ms%c", patch.Alive.size(), draw.Ground->Name.c_str(), patch.Cells.size(),
			patch.Lo[0], patch.Lo[1], patch.Hi[0], patch.Hi[1], most.Count, most.Centre[0], most.Centre[1], most.Centre[2],
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), 10);
	}
}

// Into cells, in random order within each (distant cells draw only the first ones).
void Device::Grass_Store(GrassPatch &patch, std::vector<GrassTuft> &tufts, uint32_t random)
{
	if (tufts.empty()) {
		return;
	}
	for (size_t i = tufts.size(); i > 1; --i) {
		std::swap(tufts[i - 1], tufts[Next_Random(random) % i]);
	}
	std::unordered_map<int64_t, std::vector<uint32_t>> cells;
	for (size_t i = 0; i < tufts.size(); ++i) {
		cells[Grid_Cell(tufts[i].position[0], tufts[i].position[1], GRASS_CELL)].push_back(uint32_t(i));
	}
	if (!Grass_Create_Buffer(tufts.size() * sizeof(GrassTuft), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, patch.Buffer, patch.Allocation, patch.Mapped)) {
		return;
	}
	patch.Alive.assign(tufts.size(), 1);
	patch.Roots.resize(tufts.size() * 3);
	GrassTuft *out = reinterpret_cast<GrassTuft *>(patch.Mapped);
	uint32_t written = 0;
	for (int c = 0; c < 2; ++c) {
		patch.Lo[c] = 1e30f;
		patch.Hi[c] = -1e30f;
	}
	for (const auto &entry : cells) {
		GrassCell cell;
		cell.First = written;
		cell.Count = uint32_t(entry.second.size());
		float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
		for (uint32_t i = 0; i < cell.Count; ++i) {
			GrassTuft tuft = tufts[entry.second[i]];
			tuft.rank = uint16_t(uint64_t(i) * 65535u / cell.Count);
			memcpy(&patch.Roots[size_t(written) * 3], tuft.position, 12);
			out[written++] = tuft;
			for (int c = 0; c < 3; ++c) {
				lo[c] = std::min(lo[c], tuft.position[c]);
				hi[c] = std::max(hi[c], tuft.position[c]);
			}
		}
		float radius = 0.0f;
		for (int c = 0; c < 3; ++c) {
			cell.Centre[c] = (lo[c] + hi[c]) * 0.5f;
			radius += (hi[c] - lo[c]) * (hi[c] - lo[c]) * 0.25f;
		}
		cell.Radius = std::sqrt(radius) + (patch.Crystal ? 2.2f : 0.8f);
		for (int c = 0; c < 2; ++c) {
			patch.Lo[c] = std::min(patch.Lo[c], lo[c]);
			patch.Hi[c] = std::max(patch.Hi[c], hi[c]);
		}
		patch.Cells.push_back(cell);
	}
	patch.Touched = true;
	GrassTufts += written;
}

/*
** Tiberium fields
*/
void Device::Tib_Clear(void)
{
	for (TibSoil &soil : TibSoils) {
		soil.Image->Release();
	}
	TibSoils.clear();
	TibPieces.clear();
	TibPieceOf.clear();
	TibClusters.clear();
	TibCells.clear();
	TibDirty = TibMapValid = false;
	TibSoilFrame = 0;
	TibSoilTries = 0;
	ShardDistance = SHARD_FULL_DISTANCE;
}

// Keeps one layer of tiberium ground. 'later' are the layers blended over it, 'base' the one it is blended over.
void Device::Tib_Add_Piece(const GrassDraw &draw, const std::vector<const GrassDraw *> &later, const GrassDraw *base)
{
	TibPiece piece;
	piece.Opaque = !draw.Blend;
	piece.Cracked = GRASS_TYPES[draw.Type].cracked;
	for (int c = 0; c < 3; ++c) {
		piece.Lo[c] = 1e30f;
		piece.Hi[c] = -1e30f;
	}
	auto triangle_of = [](const GrassDraw &layer, uint32_t t, float p[9], const uint8_t *vertex_of[3]) {
		Draw_Triangle(layer.Vertices->Data.data() + size_t(layer.FirstVertex) * layer.Stride, layer.Indices->Data.data() + size_t(layer.StartIndex) * (layer.Wide ? 4 : 2),
			layer.Wide, layer.Stride, layer.NumVertices, layer.MinIndex, layer.World, t, p, vertex_of);
	};
	auto alpha_of = [&](const GrassDraw &layer, uint32_t t, int k) {
		float q[9];
		const uint8_t *corner[3];
		if (layer.ColorOffset == 0 || t >= layer.IndexCount / 3) {
			return 1.0f;
		}
		triangle_of(layer, t, q, corner);
		return float(corner[k][layer.ColorOffset + 3]) / 255.0f;
	};
	float largest = 0.0f;
	for (uint32_t t = 0; t < draw.IndexCount / 3; ++t) {
		TibTriangle triangle;
		const uint8_t *vertex_of[3];
		float *p = triangle.P, *n = triangle.N;
		triangle_of(draw, t, p, vertex_of);
		const float e[3] = { p[3] - p[0], p[4] - p[1], p[5] - p[2] }, f[3] = { p[6] - p[0], p[7] - p[1], p[8] - p[2] };
		n[0] = e[1] * f[2] - e[2] * f[1];
		n[1] = e[2] * f[0] - e[0] * f[2];
		n[2] = e[0] * f[1] - e[1] * f[0];
		const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (!(length > 1e-6f) || !std::isfinite(length)) {
			continue;
		}
		for (int c = 0; c < 3; ++c) {
			n[c] /= length;
		}
		for (int k = 0; k < 3; ++k) {
			triangle.Weight[k] = draw.Blend ? alpha_of(draw, t, k) : 1.0f;
			for (const GrassDraw *layer : later) {
				triangle.Weight[k] *= 1.0f - alpha_of(*layer, t, k);
			}
			for (int c = 0; c < 3; ++c) {
				triangle.Color[k * 3 + c] = draw.ColorOffset != 0 ? float(vertex_of[k][draw.ColorOffset + c]) : 140.0f;
				piece.Lo[c] = std::min(piece.Lo[c], p[k * 3 + c]);
				piece.Hi[c] = std::max(piece.Hi[c], p[k * 3 + c]);
			}
		}
		if (base != nullptr && length > largest && n[2] > 0.6f && t < base->IndexCount / 3) {
			float q[9];
			const uint8_t *corner[3];
			triangle_of(*base, t, q, corner);
			const int soil = Tib_Add_Soil(*base, q, corner);
			if (soil >= 0) {
				largest = length;
				piece.Base = soil;
			}
		}
		piece.Triangles.push_back(triangle);
	}
	TibPieceOf[Tib_Piece_Key(draw.Key, draw.Blend)] = TibPieces.size();
	TibPieces.push_back(std::move(piece));
	TibDirty = true;
	TibSoilFrame = 0;
	TibSoilTries = 0;
}

// The picture of a ground triangle and how it is laid over the world (seen from above); -1: no use.
int Device::Tib_Add_Soil(const GrassDraw &draw, const float p[9], const uint8_t *const vertex_of[3])
{
	const float ax = p[3] - p[0], ay = p[4] - p[1], bx = p[6] - p[0], by = p[7] - p[1];
	const float d = ax * by - ay * bx;
	if (!(std::fabs(d) > 1e-3f) || draw.UvOffset == 0) {
		return -1;
	}
	const float *uv[3];
	for (int k = 0; k < 3; ++k) {
		uv[k] = reinterpret_cast<const float *>(vertex_of[k] + draw.UvOffset);
	}
	TibSoil soil;
	for (int c = 0; c < 2; ++c) {
		const float du = uv[1][c] - uv[0][c], dv = uv[2][c] - uv[0][c];
		soil.Map[c * 2] = (du * by - dv * ay) / d;
		soil.Map[c * 2 + 1] = (dv * ax - du * bx) / d;
		soil.Map[4 + c] = uv[0][c] - soil.Map[c * 2] * p[0] - soil.Map[c * 2 + 1] * p[1];
		soil.Map[4 + c] -= std::floor(soil.Map[4 + c]);
	}
	const float density = std::fabs(soil.Map[0] * soil.Map[3] - soil.Map[1] * soil.Map[2]);		// pictures per square metre
	if (!(density > 1e-5f && density < 4.0f) || !std::isfinite(soil.Map[4] + soil.Map[5])) {
		return -1;
	}
	for (size_t i = 0; i < TibSoils.size(); ++i) {
		const TibSoil &known = TibSoils[i];
		const float was = std::fabs(known.Map[0] * known.Map[3] - known.Map[1] * known.Map[2]);
		if (known.Image == draw.Ground && density > was * 0.8f && density < was * 1.25f) {
			return int(i);
		}
	}
	soil.Image = draw.Ground;
	soil.Name = draw.Ground->Name;
	soil.Image->AddRef();
	TibSoils.push_back(soil);
	return int(TibSoils.size()) - 1;
}

// Sides that only one triangle of all the fields has: x0 y0 x1 y1 z. Not those of blended pieces, which fade out by themselves.
void Device::Tib_Open_Edges(std::vector<std::array<float, 5>> &edges) const
{
	struct Side { int Count; bool Opaque; std::array<float, 5> Edge; };
	std::unordered_map<uint64_t, Side> sides;
	auto corner = [](const float *v) {
		uint64_t h = uint64_t(int64_t(std::floor(v[0] * 20.0f + 0.5f))) * 0x9E3779B97F4A7C15ull;
		h = (h ^ (h >> 29)) + uint64_t(int64_t(std::floor(v[1] * 20.0f + 0.5f)));
		return h * 0xC2B2AE3D27D4EB4Full;
	};
	for (const TibPiece &piece : TibPieces) {
		for (const TibTriangle &triangle : piece.Triangles) {
			if (std::fabs(triangle.N[2]) < 0.05f) {
				continue;
			}
			for (int k = 0; k < 3; ++k) {
				const float *a = triangle.P + k * 3, *b = triangle.P + ((k + 1) % 3) * 3;
				Side &side = sides[corner(a) + corner(b)];
				++side.Count;
				side.Opaque = piece.Opaque;
				side.Edge = { a[0], a[1], b[0], b[1], (a[2] + b[2]) * 0.5f };
			}
		}
	}
	for (const auto &side : sides) {
		if (side.second.Count == 1 && side.second.Opaque) {
			edges.push_back(side.second.Edge);
		}
	}
}

/*
** What the ground around each field is made of. Pieces that touch are one field and get one soil: the layer under
** its blended rim, or the level ground next to its open edges, whichever covers more. Kept once enough
** of them was seen.
*/
void Device::Tib_Find_Soils(void)
{
	TibSoilFrame = FrameNumber + 30;
	// Textures are replaced when their full size arrives.
	for (TibSoil &soil : TibSoils) {
		for (const GrassDraw &draw : GrassDraws) {
			if (draw.Ground != soil.Image && draw.Ground->Name == soil.Name) {
				draw.Ground->AddRef();
				soil.Image->Release();
				soil.Image = draw.Ground;
				break;
			}
		}
	}
	if (std::all_of(TibPieces.begin(), TibPieces.end(), [](const TibPiece &piece) { return piece.Sure || !piece.Cracked; }) || ++TibSoilTries > 40) {
		return;
	}
	std::vector<std::array<float, 5>> edges;
	Tib_Open_Edges(edges);
	std::vector<char> done(TibPieces.size(), 0);
	for (size_t first = 0; first < TibPieces.size(); ++first) {
		if (done[first]) {
			continue;
		}
		std::vector<size_t> field(1, first);
		done[first] = 1;
		int known = -1;
		bool sure = false;
		for (size_t i = 0; i < field.size(); ++i) {
			const TibPiece &a = TibPieces[field[i]];
			if (a.Sure && !sure) {
				known = a.Soil;
				sure = true;
			}
			for (size_t j = 0; j < TibPieces.size(); ++j) {
				const TibPiece &b = TibPieces[j];
				if (!done[j] && b.Lo[0] < a.Hi[0] + 1.0f && b.Hi[0] > a.Lo[0] - 1.0f && b.Lo[1] < a.Hi[1] + 1.0f && b.Hi[1] > a.Lo[1] - 1.0f &&
					b.Lo[2] < a.Hi[2] + 1.0f && b.Hi[2] > a.Lo[2] - 1.0f) {
					done[j] = 1;
					field.push_back(j);
				}
			}
		}
		if (!sure) {
			std::unordered_map<int, float> votes;
			for (size_t i : field) {
				const TibPiece &piece = TibPieces[i];
				if (piece.Base >= 0) {
					votes[piece.Base] += ((piece.Hi[0] - piece.Lo[0]) + (piece.Hi[1] - piece.Lo[1])) * 2.0f;
				}
			}
			// Just outside the open edges (and inside: no tiberium is looked at there).
			std::vector<std::array<float, 4>> points;		// x, y, z, length
			float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
			for (const std::array<float, 5> &e : edges) {
				const float x = (e[0] + e[2]) * 0.5f, y = (e[1] + e[3]) * 0.5f;
				const bool ours = std::any_of(field.begin(), field.end(), [&](size_t i) {
					const TibPiece &piece = TibPieces[i];
					return x > piece.Lo[0] - 0.1f && x < piece.Hi[0] + 0.1f && y > piece.Lo[1] - 0.1f && y < piece.Hi[1] + 0.1f;
				});
				const float dx = e[2] - e[0], dy = e[3] - e[1], length = std::sqrt(dx * dx + dy * dy);
				if (!ours || !(length > 0.1f)) {
					continue;
				}
				for (float side : { -0.5f, 0.5f }) {
					points.push_back({ x - dy / length * side, y + dx / length * side, e[4], length });
					lo[0] = std::min(lo[0], points.back()[0]);
					hi[0] = std::max(hi[0], points.back()[0]);
					lo[1] = std::min(lo[1], points.back()[1]);
					hi[1] = std::max(hi[1], points.back()[1]);
				}
			}
			// And under the blended pieces.
			for (size_t i : field) {
				const TibPiece &piece = TibPieces[i];
				const size_t step = piece.Triangles.size() / 64 + 1;
				for (size_t t = 0; t < piece.Triangles.size() && !piece.Opaque; t += step) {
					const float *p = piece.Triangles[t].P;
					const float area = std::fabs((p[3] - p[0]) * (p[7] - p[1]) - (p[4] - p[1]) * (p[6] - p[0])) * 0.5f;
					points.push_back({ (p[0] + p[3] + p[6]) / 3.0f, (p[1] + p[4] + p[7]) / 3.0f, (p[2] + p[5] + p[8]) / 3.0f, std::sqrt(area) });
				}
				for (int c = 0; c < 2 && !piece.Opaque; ++c) {
					lo[c] = std::min(lo[c], piece.Lo[c]);
					hi[c] = std::max(hi[c], piece.Hi[c]);
				}
			}
			for (size_t i = 0; i < GrassDraws.size() && !points.empty(); ++i) {
				const GrassDraw &draw = GrassDraws[i];
				if (draw.Blend || draw.UvOffset == 0 || draw.Ground->Tiberium || draw.Ground->Concrete || draw.Ground->Water) {
					continue;
				}
				const uint8_t *vertices = draw.Vertices->Data.data() + size_t(draw.FirstVertex) * draw.Stride;
				const uint8_t *indices = draw.Indices->Data.data() + size_t(draw.StartIndex) * (draw.Wide ? 4 : 2);
				for (uint32_t t = 0; t < draw.IndexCount / 3; ++t) {
					float p[9];
					const uint8_t *vertex_of[3];
					Draw_Triangle(vertices, indices, draw.Wide, draw.Stride, draw.NumVertices, draw.MinIndex, draw.World, t, p, vertex_of);
					if (std::min(p[0], std::min(p[3], p[6])) > hi[0] || std::max(p[0], std::max(p[3], p[6])) < lo[0] ||
						std::min(p[1], std::min(p[4], p[7])) > hi[1] || std::max(p[1], std::max(p[4], p[7])) < lo[1]) {
						continue;
					}
					const float e1[3] = { p[3] - p[0], p[4] - p[1], p[5] - p[2] }, e2[3] = { p[6] - p[0], p[7] - p[1], p[8] - p[2] };
					const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
					if (!(std::fabs(n[2]) > 0.85f * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]))) {
						continue;		// the foot of a cliff or wall
					}
					float votes_here = 0.0f;
					for (const std::array<float, 4> &point : points) {
						const float at[3] = { point[0], point[1], point[2] - 0.45f };		// Covered: up to 0.9 m above
						votes_here += Covered(p, at) ? point[3] : 0.0f;
					}
					if (votes_here > 0.0f) {
						const int soil = Tib_Add_Soil(draw, p, vertex_of);
						if (soil >= 0) {
							votes[soil] += votes_here;
						}
					}
				}
			}
			for (const auto &vote : votes) {
				if (known < 0 || vote.second > votes[known]) {
					known = vote.first;
				}
			}
			sure = known >= 0 && votes[known] >= 20.0f;
			static const bool log_grass = getenv("OPENW3D_GRASS_LOG") != nullptr;
			if (log_grass && known >= 0) {
				for (const auto &vote : votes) {
					Log("Tiberium: field at %.0f %.0f: %s, %.0f%s%c", TibPieces[first].Lo[0], TibPieces[first].Lo[1], TibSoils[size_t(vote.first)].Name.c_str(), vote.second,
						vote.first == known ? " (taken)" : "", 10);
				}
			}
		}
		for (size_t i : field) {
			if (!TibPieces[i].Sure) {
				TibPieces[i].Soil = known;
				TibPieces[i].Sure = sure;
			}
		}
	}
}

// Clusters and map from all pieces seen so far. Every cell decides for itself, so nothing moves when pieces are added.
void Device::Tib_Rebuild(void)
{
	const auto start = std::chrono::steady_clock::now();
	TibDirty = false;
	std::vector<std::array<float, 5>> edges;
	Tib_Open_Edges(edges);
	TibCells.assign(size_t(SHARD_MAP) * SHARD_MAP, 0);
	TibClusters.clear();
	std::vector<GrassTuft> tufts;
	std::unordered_set<int64_t> taken;
	for (const TibPiece &piece : TibPieces) {
		for (const TibTriangle &triangle : piece.Triangles) {
			const float *p = triangle.P;
			if (triangle.N[2] < 0.5f) {
				continue;
			}
			const float lo_x = std::min(p[0], std::min(p[3], p[6])), hi_x = std::max(p[0], std::max(p[3], p[6]));
			const float lo_y = std::min(p[1], std::min(p[4], p[7])), hi_y = std::max(p[1], std::max(p[4], p[7]));
			const float d = (p[4] - p[7]) * (p[0] - p[6]) + (p[6] - p[3]) * (p[1] - p[7]);
			if (std::fabs(d) < 1e-6f || hi_x - lo_x > 400.0f || hi_y - lo_y > 400.0f) {
				continue;
			}
			std::vector<const std::array<float, 5> *> near_edges;
			for (const std::array<float, 5> &e : edges) {
				if (std::min(e[0], e[2]) < hi_x + SHARD_EDGE && std::max(e[0], e[2]) > lo_x - SHARD_EDGE && std::min(e[1], e[3]) < hi_y + SHARD_EDGE &&
					std::max(e[1], e[3]) > lo_y - SHARD_EDGE && std::fabs(e[4] - p[2]) < 30.0f) {
					near_edges.push_back(&e);
				}
			}
			auto inside = [&](float x, float y, float b[3]) {
				b[0] = ((p[4] - p[7]) * (x - p[6]) + (p[6] - p[3]) * (y - p[7])) / d;
				b[1] = ((p[7] - p[1]) * (x - p[6]) + (p[0] - p[6]) * (y - p[7])) / d;
				b[2] = 1.0f - b[0] - b[1];
				return b[0] >= 0.0f && b[1] >= 0.0f && b[2] >= 0.0f;
			};
			auto from_edge = [&](float x, float y) {
				float nearest = SHARD_EDGE;
				for (const std::array<float, 5> *e : near_edges) {
					nearest = std::min(nearest, Distance_To_Edge(e->data(), x, y));
				}
				return nearest;
			};
			const int x0 = int(std::floor(lo_x / SHARD_CELL)), x1 = int(std::floor(hi_x / SHARD_CELL));
			const int y0 = int(std::floor(lo_y / SHARD_CELL)), y1 = int(std::floor(hi_y / SHARD_CELL));
			for (int y = y0; y <= y1; ++y) {
				for (int x = x0; x <= x1; ++x) {
					uint32_t &texel = TibCells[size_t(y & (SHARD_MAP - 1)) * SHARD_MAP + size_t(x & (SHARD_MAP - 1))];
					float b[3];
					if (inside((float(x) + 0.5f) * SHARD_CELL, (float(y) + 0.5f) * SHARD_CELL, b)) {
						const float field = from_edge((float(x) + 0.5f) * SHARD_CELL, (float(y) + 0.5f) * SHARD_CELL) / SHARD_EDGE;
						texel = (texel & 0x00FFFFFFu) | (uint32_t(std::lround(field * 255.0f)) << 24);
					}
					uint32_t random = (uint32_t(x) * 73856093u) ^ (uint32_t(y) * 19349663u) ^ 0x5bd1e995u;
					random = random != 0 ? random : 1u;
					for (int i = 0; i < 4; ++i) {
						Next_Random(random);
					}
					const uint32_t jitter_x = 51 + (Next_Random(random) >> 8) % 154, jitter_y = 51 + (Next_Random(random) >> 8) % 154;	// 0.2 .. 0.8 cells
					GrassTuft tuft = {};
					tuft.position[0] = (float(x) + float(jitter_x) / 255.0f) * SHARD_CELL;
					tuft.position[1] = (float(y) + float(jitter_y) / 255.0f) * SHARD_CELL;
					const float there = Unit_Random(random), large = Unit_Random(random);
					tuft.seed = uint16_t(Next_Random(random) >> 8);
					if (!inside(tuft.position[0], tuft.position[1], b)) {
						continue;
					}
					const float edge = from_edge(tuft.position[0], tuft.position[1]);
					const float weight = (b[0] * triangle.Weight[0] + b[1] * triangle.Weight[1] + b[2] * triangle.Weight[2]) * std::min(edge / 2.2f, 1.0f);
					// Bare patches here and there.
					const float groups = std::sin(tuft.position[0] * 0.31f + std::sin(tuft.position[1] * 0.23f) * 1.7f) * std::sin(tuft.position[1] * 0.27f + std::sin(tuft.position[0] * 0.19f) * 1.9f);
					if (edge < 0.6f || weight < 0.3f || there > weight * (0.80f + 0.22f * groups)) {
						continue;
					}
					tuft.position[2] = b[0] * p[2] + b[1] * p[5] + b[2] * p[8];
					bool covered = false;
					const auto cell = GrassCoverCells.find(Grid_Cell(tuft.position[0], tuft.position[1], GRASS_COVER_CELL));
					if (cell != GrassCoverCells.end()) {
						covered = std::any_of(cell->second.begin(), cell->second.end(), [&](uint32_t id) { return Covered(GrassCover[id].P, tuft.position, SHARD_REACH); });
					}
					if (covered || !taken.insert(int64_t((uint64_t(uint32_t(x)) << 32) | uint32_t(y))).second) {
						continue;
					}
					const float size = std::min((0.50f + 0.50f * large) * (0.45f + 0.55f * weight), 1.0f);		// metres
					const uint32_t steps = std::max(1u, uint32_t(std::lround(size * 15.0f)));
					float color[3];
					for (int c = 0; c < 3; ++c) {
						tuft.normal[c] = int8_t(std::lround(triangle.N[c] * 127.0f));
						color[c] = b[0] * triangle.Color[c] + b[1] * triangle.Color[3 + c] + b[2] * triangle.Color[6 + c];
					}
					tuft.color = uint32_t(color[0]) | (uint32_t(color[1]) << 8) | (uint32_t(color[2]) << 16) | ((steps * 17u) << 24);
					tufts.push_back(tuft);
					if (piece.Cracked) {
						// A8R8G8B8: alpha field, red size and seed, green and blue the place in the cell.
						texel = (texel & 0xFF000000u) | (((steps << 4) | (tuft.seed & 15u)) << 16) | (jitter_x << 8) | jitter_y;
					}
					TibClusters.push_back({ { tuft.position[0], tuft.position[1], tuft.position[2] + size * 0.5f }, size * (0.5f + float(tuft.seed & 15u) / 15.0f) });
				}
			}
		}
	}
	GrassPatch &patch = GrassPatches[TIB_PATCH];
	if (patch.Buffer != VK_NULL_HANDLE) {
		Frames[FrameIndex].DeferredBuffers.emplace_back(patch.Buffer, patch.Allocation);
		GrassTufts -= std::min(GrassTufts, patch.Alive.size());
	}
	patch = GrassPatch();
	patch.Crystal = true;
	const size_t count = tufts.size();
	Grass_Store(patch, tufts, 0x2545F491u);
	if (TibMap.Image == VK_NULL_HANDLE) {
		Create_Image(TibMap, VK_FORMAT_B8G8R8A8_UNORM, SHARD_MAP, SHARD_MAP, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	}
	if (TibMap.Image != VK_NULL_HANDLE) {
		Upload_Level(TibMap, 0, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(TibCells.data()), SHARD_MAP * 4, SHARD_MAP, SHARD_MAP);
		TibMapValid = true;
	}
	static const bool log_grass = getenv("OPENW3D_GRASS_LOG") != nullptr;
	if (log_grass) {
		Log("Tiberium: %zu pieces, %zu clusters, %zu open edges, %.1f ms%c", TibPieces.size(), count, edges.size(),
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), 10);
	}
}

// The clusters around the camera light what stands among them (with the emissive lights).
void Device::Tib_Add_Lights(const float eye[3])
{
	if (!EmissiveLightsOn) {
		return;
	}
	std::vector<std::pair<float, const TibCluster *>> nearest;
	for (const TibCluster &cluster : TibClusters) {
		const float d[3] = { cluster.Position[0] - eye[0], cluster.Position[1] - eye[1], cluster.Position[2] - eye[2] };
		const float distance = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
		if (distance < 24.0f * 24.0f) {
			nearest.emplace_back(distance, &cluster);
		}
	}
	const size_t count = std::min(nearest.size(), TIB_LIGHTS);
	std::partial_sort(nearest.begin(), nearest.begin() + ptrdiff_t(count), nearest.end());
	for (size_t i = 0; i < count && RtEmissive.size() < 4096; ++i) {
		const TibCluster &cluster = *nearest[i].second;
		const float distance = std::sqrt(nearest[i].first);
		const float strength = cluster.Strength * 0.10f * std::min((24.0f - distance) / 8.0f, 1.0f);
		RtEmissiveCandidate candidate = {};
		memcpy(candidate.Position, cluster.Position, sizeof(candidate.Position));
		candidate.Color[0] = 0.42f * strength;
		candidate.Color[1] = 1.00f * strength;
		candidate.Color[2] = 0.45f * strength;
		candidate.Radius = 3.0f;
		for (float &axes : candidate.Axes) {
			axes = 2048.0f * 4096.0f + 2048.0f;		// a point (Rt_Add_Emissive)
		}
		RtEmissive.push_back(candidate);
	}
}

VkPipeline Device::Grass_Pipeline(int kind)
{
	const bool motion = Object_Motion_Attached();
	const uint64_t key = (uint64_t(SceneColor.Format) << 35) | (uint64_t(SceneDepth.Format) << 3) | (uint64_t(kind) << 1) | (motion ? 1u : 0u);
	const auto found = GrassPipelines.find(key);
	if (found != GrassPipelines.end()) {
		return found->second;
	}
	VkShaderModule modules[2] = {};
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = kind == 2 ? sizeof(tibmist_vert_spv) : kind == 1 ? sizeof(tiberium_vert_spv) : sizeof(grass_vert_spv);
	module_info.pCode = kind == 2 ? tibmist_vert_spv : kind == 1 ? tiberium_vert_spv : grass_vert_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[0]);
	module_info.codeSize = kind == 2 ? sizeof(tibmist_frag_spv) : kind == 1 ? sizeof(tiberium_frag_spv) : sizeof(grass_frag_spv);
	module_info.pCode = kind == 2 ? tibmist_frag_spv : kind == 1 ? tiberium_frag_spv : grass_frag_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[1]);
	VkPipelineShaderStageCreateInfo stages[2] = {};
	stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, modules[0], "main", nullptr };
	stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, modules[1], "main", nullptr };

	const VkVertexInputBindingDescription binding = { 0, sizeof(GrassTuft), VK_VERTEX_INPUT_RATE_INSTANCE };
	const VkVertexInputAttributeDescription attributes[5] = {
		{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GrassTuft, position) },
		{ 1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(GrassTuft, normal) },
		{ 2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GrassTuft, uv) },
		{ 3, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(GrassTuft, color) },
		{ 4, 0, VK_FORMAT_R16G16_UINT, offsetof(GrassTuft, rank) },
	};
	VkPipelineVertexInputStateCreateInfo vertex_input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vertex_input.vertexBindingDescriptionCount = 1;
	vertex_input.pVertexBindingDescriptions = &binding;
	vertex_input.vertexAttributeDescriptionCount = 5;
	vertex_input.pVertexAttributeDescriptions = attributes;
	VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depth = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	depth.depthTestEnable = VK_TRUE;
	depth.depthWriteEnable = kind == 2 ? VK_FALSE : VK_TRUE;
	depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	VkPipelineColorBlendAttachmentState blends[4] = {};
	for (VkPipelineColorBlendAttachmentState &state : blends) {
		state.colorWriteMask = 0xF;
	}
	if (kind == 2) {		// premultiplied colour; the reactive mask keeps the larger value; nothing else
		blends[0].blendEnable = blends[3].blendEnable = VK_TRUE;
		blends[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
		blends[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		blends[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		blends[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		blends[3].srcColorBlendFactor = blends[3].dstColorBlendFactor = blends[3].srcAlphaBlendFactor = blends[3].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		blends[3].colorBlendOp = blends[3].alphaBlendOp = VK_BLEND_OP_MAX;
		blends[1].colorWriteMask = blends[2].colorWriteMask = 0;
	}
	VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blend.attachmentCount = motion ? 4 : 2;
	blend.pAttachments = blends;
	const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamic_states;
	const VkFormat formats[4] = { SceneColor.Format, GrassHeight.Format, ObjectMotion.Format, Reactive.Format };
	VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	rendering.colorAttachmentCount = motion ? 4 : 2;
	rendering.pColorAttachmentFormats = formats;
	rendering.depthAttachmentFormat = SceneDepth.Format;
	if (SceneDepth.Aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
		rendering.stencilAttachmentFormat = SceneDepth.Format;
	}
	VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = GrassLayout;
	VkPipeline pipeline = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(Dev, PipelineCache, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
		Log("Grass: pipeline creation failed%c", 10);
	}
	for (VkShaderModule module : modules) {
		vkDestroyShaderModule(Dev, module, nullptr);
	}
	GrassPipelines.emplace(key, pipeline);
	return pipeline;
}

/*
** The opaque part of a scene has been drawn: plant what is new, draw the grass in view.
*/
void Device::Grass_Draw(void)
{
	Tree_Draw_All();
	if (!GrassOn || GrassDraws.empty() || !World_Redirect() || SceneDepth.Image == VK_NULL_HANDLE) {
		GrassDraws.clear();
		return;
	}
	const float time = Rt_Wave_Time();
	if (std::fabs(time - GrassTime) > 1.0f) {
		GrassTimePrevious = time;		// a pause (or the clock's wrap): no motion
	} else if (GrassTimeFrame != FrameNumber) {
		GrassTimePrevious = GrassTime;
	}
	GrassTime = time;
	GrassTimeFrame = FrameNumber;

	// Layers of the same geometry belong together, in drawing order.
	std::unordered_map<uint64_t, std::vector<size_t>> surfaces;		// with grass among them
	for (const GrassDraw &draw : GrassDraws) {
		if (draw.Type >= 0) {
			surfaces[draw.Key];
		}
	}
	for (size_t i = 0; i < GrassDraws.size(); ++i) {
		const GrassDraw &draw = GrassDraws[i];
		const auto surface = surfaces.find(draw.Key);
		if (surface != surfaces.end()) {
			surface->second.push_back(i);
		} else if (!draw.Blend && GrassSeen.insert(draw.Key).second && ++GrassPlaces[draw.Shape] <= 64) {
			Grass_Add_Cover(draw);		// (something seen at ever new places moves: a lift, a door)
		}
	}
	struct Visible { GrassPatch *Patch; const GrassDraw *Draw; };
	std::vector<Visible> visible;
	std::unordered_set<uint64_t> tib_drawn;
	for (const auto &surface : surfaces) {
		for (size_t n = 0; n < surface.second.size(); ++n) {
			const GrassDraw &draw = GrassDraws[surface.second[n]];
			if (draw.Type < 0) {
				continue;
			}
			if (GRASS_TYPES[draw.Type].crystal) {
				const uint64_t piece = Tib_Piece_Key(draw.Key, draw.Blend);
				tib_drawn.insert(piece);
				if (TibPieceOf.find(piece) == TibPieceOf.end()) {
					std::vector<const GrassDraw *> later;
					for (size_t m = n + 1; m < surface.second.size(); ++m) {
						if (GrassDraws[surface.second[m]].Blend) {
							later.push_back(&GrassDraws[surface.second[m]]);
						}
					}
					const GrassDraw *base = nullptr;
					for (size_t m = 0; m < n; ++m) {
						const GrassDraw &under = GrassDraws[surface.second[m]];
						if (under.UvOffset != 0 && !under.Ground->Tiberium) {
							base = &under;
						}
					}
					Tib_Add_Piece(draw, later, base);
				}
				continue;
			}
			const uint64_t key = draw.Key * 31u + uint64_t(draw.Type) * 2u + (draw.Blend ? 1u : 0u);
			auto found = GrassPatches.find(key);
			if (found == GrassPatches.end()) {
				std::vector<const GrassDraw *> later;
				for (size_t m = n + 1; m < surface.second.size(); ++m) {
					if (GrassDraws[surface.second[m]].Blend) {
						later.push_back(&GrassDraws[surface.second[m]]);
					}
				}
				found = GrassPatches.emplace(key, GrassPatch()).first;
				Grass_Plant(found->second, draw, later);
			}
			if (found->second.Buffer != VK_NULL_HANDLE) {
				visible.push_back({ &found->second, &draw });
			}
		}
	}
	if (!TibPieces.empty()) {
		if (TibSoilFrame == 0 || FrameNumber >= TibSoilFrame) {
			Tib_Find_Soils();
		}
		if (TibDirty) {
			Tib_Rebuild();
		}
		const auto clusters = GrassPatches.find(TIB_PATCH);
		if (!tib_drawn.empty() && clusters != GrassPatches.end() && clusters->second.Buffer != VK_NULL_HANDLE) {
			visible.push_back({ &clusters->second, nullptr });
		}
	}
	if (visible.empty()) {
		GrassDraws.clear();
		return;
	}

	// Attachments: colour, height above ground, (with a temporal upscaler) motion and reactive mask.
	if (GrassHeight.Image == VK_NULL_HANDLE || GrassHeight.Width != SceneColor.Width || GrassHeight.Height != SceneColor.Height) {
		Destroy_Image_Deferred(GrassHeight);
		Create_Image(GrassHeight, VK_FORMAT_R16_SFLOAT, SceneColor.Width, SceneColor.Height, 1,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
		GrassHeightFrame = ~0ull;
	}
	VkPipeline pipelines[2] = {}, mist_pipeline = VK_NULL_HANDLE;		// grass, tiberium
	for (const Visible &item : visible) {
		VkPipeline &pipeline = pipelines[item.Patch->Crystal ? 1 : 0];
		if (GrassHeight.Image != VK_NULL_HANDLE && pipeline == VK_NULL_HANDLE) {
			pipeline = Grass_Pipeline(item.Patch->Crystal ? 1 : 0);
		}
		if (GrassHeight.Image != VK_NULL_HANDLE && item.Patch->Crystal) {
			mist_pipeline = Grass_Pipeline(2);
		}
	}
	VkDeviceSize frame_offset = 0;
	uint8_t *frame_ptr = pipelines[0] != VK_NULL_HANDLE || pipelines[1] != VK_NULL_HANDLE ?
		Allocate_Ring(sizeof(GrassFrame), UniformAlignment, frame_offset) : nullptr;
	VkDeviceSize shard_frame_offset = 0;
	uint8_t *shard_frame_ptr = frame_ptr != nullptr ? Allocate_Ring(sizeof(GrassFrame), UniformAlignment, shard_frame_offset) : nullptr;
	if (shard_frame_ptr == nullptr) {
		GrassDraws.clear();
		return;
	}
	const bool motion = Object_Motion_Attached();
	const D3DMATRIX &v = WorldView;
	const D3DMATRIX &proj = GrassProjection;
	float eye[3];
	for (int c = 0; c < 3; ++c) {
		eye[c] = -(v.m[3][0] * v.m[c][0] + v.m[3][1] * v.m[c][1] + v.m[3][2] * v.m[c][2]);
	}
	const float vw = float(std::max<DWORD>(1, GrassViewport.Width)), vh = float(std::max<DWORD>(1, GrassViewport.Height));
	const float grass_full = GrassDistance * 0.16f;
	GrassFrame frame = {};
	frame.view = v;
	frame.proj = proj;
	memcpy(frame.eye, eye, 12);
	frame.eye[3] = time;
	frame.previous[0] = GrassTimePrevious;
	frame.previous[1] = motion ? 1.0f : 0.0f;
	frame.previous[2] = GrassDistance;
	frame.previous[3] = grass_full;
	frame.screen[0] = (1.0f + (Temporal_Active() ? 2.0f * JitterX : 0.0f)) / vw;		// as DrawIndexedPrimitive
	frame.screen[1] = (-1.0f - (Temporal_Active() ? 2.0f * JitterY : 0.0f)) / vh;
	frame.screen[2] = 2.0f / std::max(proj.m[1][1] * vh, 1e-3f);
	GpuImage *trample = Traces_Trample();
	frame.screen[3] = trample != nullptr ? 1.0f : 0.0f;
	frame.fog_color[0] = float((GrassFogColor >> 16) & 0xFF) / 255.0f;
	frame.fog_color[1] = float((GrassFogColor >> 8) & 0xFF) / 255.0f;
	frame.fog_color[2] = float(GrassFogColor & 0xFF) / 255.0f;
	memcpy(frame.fog, GrassFog, sizeof(frame.fog));
	memcpy(frame.sun, SunDirection, 12);
	frame.sun[3] = SunValid ? 1.0f : 0.0f;
	memcpy(frame_ptr, &frame, sizeof(frame));
	frame.previous[3] = ShardDistance;
	memcpy(shard_frame_ptr, &frame, sizeof(frame));
	Tib_Add_Lights(eye);

	static const bool log_grass = getenv("OPENW3D_GRASS_LOG") != nullptr;
	End_Rendering();
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	Barrier_All(cmd);
	static double gpu_ms = 0.0;
	static uint32_t logged = 0;
	static uint64_t timed_frame = ~0ull;		// (the trees may have written GrassHeight before)
	const bool timed = log_grass && timed_frame != FrameNumber;
	timed_frame = FrameNumber;
	if (timed) {
		if (GrassQueries == VK_NULL_HANDLE) {
			VkQueryPoolCreateInfo query_info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
			query_info.queryCount = 2 * FRAME_COUNT;
			vkCreateQueryPool(Dev, &query_info, nullptr, &GrassQueries);
		}
		uint64_t ticks[2] = {};
		if (GrassQueryWritten[FrameIndex] && vkGetQueryPoolResults(Dev, GrassQueries, 2 * FrameIndex, 2, sizeof(ticks), ticks, sizeof(uint64_t),
			VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			gpu_ms += double(ticks[1] - ticks[0]) * Ctx->Properties.limits.timestampPeriod * 1e-6;
		}
		vkCmdResetQueryPool(cmd, GrassQueries, 2 * FrameIndex, 2);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, GrassQueries, 2 * FrameIndex);
	}
	Init_Layout(cmd, GrassHeight);
	VkRenderingAttachmentInfo attachments[4] = {};
	const VkImageView views[4] = { SceneColor.AttachmentView, GrassHeight.AttachmentView, ObjectMotion.AttachmentView, Reactive.AttachmentView };
	for (int i = 0; i < 4; ++i) {
		attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		attachments[i].imageView = views[i];
		attachments[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		attachments[i].loadOp = i == 1 && GrassHeightFrame != FrameNumber ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	}
	VkRenderingAttachmentInfo depth = attachments[0];
	depth.imageView = SceneDepth.AttachmentView;
	VkRenderingInfo rendering = { VK_STRUCTURE_TYPE_RENDERING_INFO };
	rendering.renderArea = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	rendering.layerCount = 1;
	rendering.colorAttachmentCount = motion ? 4 : 2;
	rendering.pColorAttachments = attachments;
	rendering.pDepthAttachment = &depth;
	if (SceneDepth.Aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
		rendering.pStencilAttachment = &depth;
	}
	vkCmdBeginRendering(cmd, &rendering);
	GrassHeight.WrittenByGpu = true;
	GrassHeightFrame = FrameNumber;
	// Flipped like every other draw (DrawIndexedPrimitive).
	const VkViewport viewport = { float(GrassViewport.X), float(GrassViewport.Y + GrassViewport.Height), float(GrassViewport.Width),
		-float(GrassViewport.Height), GrassViewport.MinZ, GrassViewport.MaxZ };
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	const VkRect2D scissor = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	vkCmdSetScissor(cmd, 0, 1, &scissor);
	vkCmdBindIndexBuffer(cmd, GrassIndices, 0, VK_INDEX_TYPE_UINT16);
	const float side_x = std::sqrt(1.0f + proj.m[0][0] * proj.m[0][0]), side_y = std::sqrt(1.0f + proj.m[1][1] * proj.m[1][1]);
	uint64_t drawn = 0, triangles = 0, shard_triangles = 0;
	VkPipeline bound_pipeline = VK_NULL_HANDLE;
	for (const Visible &item : visible) {
		GrassPatch &patch = *item.Patch;
		if (patch.Touched) {
			vmaFlushAllocation(Allocator, patch.Allocation, 0, VK_WHOLE_SIZE);
			patch.Touched = false;
		}
		GpuImage *image = item.Draw != nullptr ? item.Draw->Ground->Get_Gpu_Image() : &DummyTexture;
		const VkPipeline pipeline = pipelines[patch.Crystal ? 1 : 0];
		const float full = patch.Crystal ? ShardDistance : grass_full;
		if (image == nullptr || image->View == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE) {
			continue;
		}
		const GrassType &type = GRASS_TYPES[item.Draw != nullptr ? item.Draw->Type : 0];
		bool bound = false;
		for (const GrassCell &cell : patch.Cells) {
			const float d[3] = { cell.Centre[0] - eye[0], cell.Centre[1] - eye[1], cell.Centre[2] - eye[2] };
			const float distance = std::max(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) - cell.Radius, 0.0f);
			if (distance >= GrassDistance) {
				continue;
			}
			float c[3];
			for (int k = 0; k < 3; ++k) {
				c[k] = cell.Centre[0] * v.m[0][k] + cell.Centre[1] * v.m[1][k] + cell.Centre[2] * v.m[2][k] + v.m[3][k];
			}
			const float ahead = c[2] * proj.m[2][3];		// W3D's camera looks along -z
			if (ahead < -cell.Radius || std::fabs(c[0] * proj.m[0][0]) > ahead + cell.Radius * side_x ||
				std::fabs(c[1] * proj.m[1][1]) > ahead + cell.Radius * side_y) {
				continue;
			}
			const uint32_t count = std::min(cell.Count, uint32_t(std::ceil(float(cell.Count) * Grass_Keep(distance, full, GrassDistance) * 1.15f)));
			if (count == 0) {
				continue;
			}
			if (bound_pipeline != pipeline) {
				bound_pipeline = pipeline;
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			}
			if (!bound) {
				bound = true;
				const VkDescriptorBufferInfo buffer_info = { Frames[FrameIndex].Ring, patch.Crystal ? shard_frame_offset : frame_offset, sizeof(GrassFrame) };
				const VkDescriptorImageInfo image_info = { GrassSampler, image->View, VK_IMAGE_LAYOUT_GENERAL };
				const VkDescriptorImageInfo trample_info = { GrassSampler, (trample != nullptr ? trample : &DummyTexture)->View, VK_IMAGE_LAYOUT_GENERAL };
				VkWriteDescriptorSet writes[3] = {};
				writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buffer_info, nullptr };
				writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image_info, nullptr, nullptr };
				writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &trample_info, nullptr, nullptr };
				vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, GrassLayout, 0, 3, writes);
				const VkDeviceSize zero = 0;
				vkCmdBindVertexBuffers(cmd, 0, 1, &patch.Buffer, &zero);
			}
			const int lod = patch.Crystal ? (distance < SHARD_LODS[0] ? 0 : distance < SHARD_LODS[1] ? 1 : 2) : distance < full ? 0 : (distance < full * 2.5f ? 1 : 2);
			const int mesh = lod + (patch.Crystal ? GRASS_LODS : 0);
			const uint64_t cell_triangles = uint64_t(count) * GrassIndexCount[mesh] / 3;
			if (patch.Crystal && (shard_triangles += cell_triangles) > SHARD_MAX_TRIANGLES) {
				continue;
			}
			const GrassPush push = { { type.height * GrassHeightScale, float(GRASS_SEGMENTS[lod]), type.green_low, type.green_high },
				{ type.tint[0], type.tint[1], type.tint[2], 0.0f } };
			vkCmdPushConstants(cmd, GrassLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, GrassIndexCount[mesh], count, GrassFirstIndex[mesh], 0, cell.First);
			drawn += count;
			triangles += cell_triangles;
		}
	}
	// Mist and sparkles over the tiberium, in front of everything opaque.
	if (mist_pipeline != VK_NULL_HANDLE) {
		const GrassPatch &patch = GrassPatches[TIB_PATCH];
		const VkDescriptorBufferInfo buffer_info = { Frames[FrameIndex].Ring, shard_frame_offset, sizeof(GrassFrame) };
		const VkDescriptorImageInfo image_info = { GrassSampler, DummyTexture.View, VK_IMAGE_LAYOUT_GENERAL };
		VkWriteDescriptorSet writes[2] = {};
		writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buffer_info, nullptr };
		writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image_info, nullptr, nullptr };
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mist_pipeline);
		vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, GrassLayout, 0, 2, writes);
		const VkDeviceSize zero = 0;
		vkCmdBindVertexBuffers(cmd, 0, 1, &patch.Buffer, &zero);
		for (const GrassCell &cell : patch.Cells) {
			const float d[3] = { cell.Centre[0] - eye[0], cell.Centre[1] - eye[1], cell.Centre[2] - eye[2] };
			if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 80.0f * 80.0f) {
				vkCmdDraw(cmd, 24, cell.Count, 0, cell.First);
			}
		}
	}
	vkCmdEndRendering(cmd);
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
	// Slowly, so that clusters grow and shrink instead of popping.
	ShardDistance = shard_triangles > SHARD_AIM_TRIANGLES ? std::max(ShardDistance * 0.99f, 7.0f) :
		shard_triangles < SHARD_AIM_TRIANGLES * 4 / 5 ? std::min(ShardDistance * 1.005f, SHARD_FULL_DISTANCE) : ShardDistance;
	if (timed) {
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, GrassQueries, 2 * FrameIndex + 1);
		GrassQueryWritten[FrameIndex] = true;
		if (++logged == 20) {
			Log("Grass: %zu areas, %zu tufts planted, %zu cover triangles; %llu tufts, %llu triangles drawn (%llu of shards), GPU %.2f ms at %ux%u%c", GrassPatches.size(),
				GrassTufts, GrassCover.size(), (unsigned long long)drawn, (unsigned long long)triangles, (unsigned long long)shard_triangles, gpu_ms / 20.0, SceneColor.Width, SceneColor.Height, 10);
			logged = 0;
			gpu_ms = 0.0;
		}
	}
	GrassDraws.clear();
}

} // namespace vkrhi
