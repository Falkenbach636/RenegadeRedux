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
** Vulkan backend draw path: Direct3D 9 fixed-function state -> pipeline + dynamic state +
** shader constants (shaders/ffp.vert, shaders/ffp.frag).
**
** Per draw, the used vertex range, the indices and a DrawConstants block are copied into the
** frame's ring buffer (exactly D3D9's "the buffer contents at draw time" semantics), and the
** constants and textures are bound with push descriptors.
**
** Pipelines are keyed on what Vulkan can't change dynamically: vertex layout, topology, blending,
** colour write mask, fill mode and attachment formats. Depth, stencil, culling, depth bias,
** viewport and scissor are dynamic state.
*/

#include "vk_device.h"

#include "ffp_vert.h"
#include "ffp_frag.h"
#include "ffp_pn_tesc.h"
#include "ffp_pn_tese.h"
#include "ffp_particle_vert.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <windows.h>
#include <cmath>
#include <iterator>
#include <vector>
#include <cstddef>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

namespace {

/*
** Constants block (std140, matches shaders/ffp_common.glsl)
*/
struct Vec4 { float x, y, z, w; };
struct IVec4 { int32_t x, y, z, w; };

struct LightConstants
{
	Vec4 diffuse;
	Vec4 specular;
	Vec4 ambient;
	Vec4 position;
	Vec4 direction;
	Vec4 attenuation;
	Vec4 spot;
};

struct DrawConstants
{
	D3DMATRIX world_view;
	D3DMATRIX proj;
	D3DMATRIX normal_matrix;
	D3DMATRIX tex_matrix[2];

	Vec4 mat_diffuse;
	Vec4 mat_ambient;
	Vec4 mat_specular;
	Vec4 mat_emissive;
	Vec4 global_ambient;
	Vec4 fog_params;
	Vec4 fog_color;
	Vec4 tfactor;
	Vec4 misc;
	Vec4 bump_matrix[2];
	Vec4 bump_luminance[2];

	IVec4 vs_flags;
	IVec4 mat_sources;
	IVec4 tex_gen[2];
	IVec4 stage_color[2];
	IVec4 stage_alpha[2];
	IVec4 stage_misc[2];
	IVec4 ps_flags;

	LightConstants lights[4];

	D3DMATRIX motion_delta;		// object space -> world-space motion (previous - current)
	Vec4 motion_misc;

	D3DMATRIX inverse_view;		// soft / lit particles
	Vec4 particle_sun;
	Vec4 particle_params;
	Vec4 particle_ambient;

	Vec4 fall[3];				// waterfalls (vk_water.cpp)
};
static_assert(sizeof(DrawConstants) == 64 * 5 + 16 * 13 + 16 * 11 + 112 * 4 + 64 + 16 + 64 + 48 + 48, "DrawConstants must match the std140 layout");

// Inverse of a rigid (rotation + translation) D3D row-vector matrix.
D3DMATRIX Rigid_Inverse(const D3DMATRIX &m)
{
	D3DMATRIX r = {};
	for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) {
			r.m[i][j] = m.m[j][i];
		}
	}
	for (int j = 0; j < 3; ++j) {
		r.m[3][j] = -(m.m[3][0] * r.m[0][j] + m.m[3][1] * r.m[1][j] + m.m[3][2] * r.m[2][j]);
	}
	r.m[3][3] = 1.0f;
	return r;
}

enum
{
	VS_LIGHTING = 1,
	VS_NORMALIZE = 2,
	VS_LOCAL_VIEWER = 4,
	VS_SPECULAR = 8,
	VS_COLOR_VERTEX = 16,
	VS_RANGE_FOG = 32,
	VS_HAS_NORMAL = 64,
	VS_HAS_DIFFUSE = 128,
	VS_HAS_SPECULAR = 256,
	VS_FOG = 512,
};

inline float As_Float(DWORD value)
{
	float f;
	memcpy(&f, &value, 4);
	return f;
}

inline Vec4 To_Vec4(const D3DCOLORVALUE &c) { return { c.r, c.g, c.b, c.a }; }

inline Vec4 To_Vec4(D3DCOLOR c)
{
	return { ((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f, (c >> 24) / 255.0f };
}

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

// Inverse transpose of the upper 3x3 (for normals), as a 4x4 in D3D layout.
D3DMATRIX Normal_Matrix(const D3DMATRIX &m)
{
	const float a = m._11, b = m._12, c = m._13;
	const float d = m._21, e = m._22, f = m._23;
	const float g = m._31, h = m._32, i = m._33;
	const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
	const float det = a * A + b * B + c * C;
	const float s = std::fabs(det) > 1e-20f ? 1.0f / det : 0.0f;
	// inverse = adjugate / det; inverse transpose = cofactor matrix / det
	D3DMATRIX r = {};
	r._11 = A * s;                   r._12 = B * s;                   r._13 = C * s;
	r._21 = -(b * i - c * h) * s;    r._22 = (a * i - c * g) * s;     r._23 = -(a * h - b * g) * s;
	r._31 = (b * f - c * e) * s;     r._32 = -(a * f - c * d) * s;    r._33 = (a * e - b * d) * s;
	r._44 = 1.0f;
	return r;
}

Vec4 Transform_Point(const D3DVECTOR &p, const D3DMATRIX &m)
{
	return { p.x * m._11 + p.y * m._21 + p.z * m._31 + m._41,
			 p.x * m._12 + p.y * m._22 + p.z * m._32 + m._42,
			 p.x * m._13 + p.y * m._23 + p.z * m._33 + m._43, 1.0f };
}

Vec4 Transform_Direction(const D3DVECTOR &d, const D3DMATRIX &m)
{
	Vec4 r = { d.x * m._11 + d.y * m._21 + d.z * m._31,
			   d.x * m._12 + d.y * m._22 + d.z * m._32,
			   d.x * m._13 + d.y * m._23 + d.z * m._33, 0.0f };
	const float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
	if (len > 1e-20f) {
		r.x /= len; r.y /= len; r.z /= len;
	}
	return r;
}

/*
** D3D -> Vulkan enums
*/
VkBlendFactor Blend_Factor(DWORD blend)
{
	switch (blend) {
		case D3DBLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
		case D3DBLEND_ONE: return VK_BLEND_FACTOR_ONE;
		case D3DBLEND_SRCCOLOR: return VK_BLEND_FACTOR_SRC_COLOR;
		case D3DBLEND_INVSRCCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
		case D3DBLEND_SRCALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
		case D3DBLEND_INVSRCALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		case D3DBLEND_DESTALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
		case D3DBLEND_INVDESTALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		case D3DBLEND_DESTCOLOR: return VK_BLEND_FACTOR_DST_COLOR;
		case D3DBLEND_INVDESTCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
		case D3DBLEND_SRCALPHASAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
		case D3DBLEND_BLENDFACTOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
		case D3DBLEND_INVBLENDFACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
		default: return VK_BLEND_FACTOR_ONE;
	}
}

VkBlendOp Blend_Op(DWORD op)
{
	switch (op) {
		case D3DBLENDOP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
		case D3DBLENDOP_REVSUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
		case D3DBLENDOP_MIN: return VK_BLEND_OP_MIN;
		case D3DBLENDOP_MAX: return VK_BLEND_OP_MAX;
		default: return VK_BLEND_OP_ADD;
	}
}

VkCompareOp Compare_Op(DWORD func)
{
	return (func >= D3DCMP_NEVER && func <= D3DCMP_ALWAYS) ? VkCompareOp(func - 1) : VK_COMPARE_OP_ALWAYS;
}

VkStencilOp Stencil_Op(DWORD op)
{
	return (op >= D3DSTENCILOP_KEEP && op <= D3DSTENCILOP_DECR) ? VkStencilOp(op - 1) : VK_STENCIL_OP_KEEP;
}

VkSamplerAddressMode Address_Mode(DWORD mode)
{
	switch (mode) {
		case D3DTADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
		case D3DTADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		case D3DTADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
		case D3DTADDRESS_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
		default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
}

VkPrimitiveTopology Topology(D3DPRIMITIVETYPE type)
{
	switch (type) {
		case D3DPT_POINTLIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
		case D3DPT_LINELIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		case D3DPT_LINESTRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
		case D3DPT_TRIANGLESTRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
		case D3DPT_TRIANGLEFAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
		default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	}
}

UINT Index_Count(D3DPRIMITIVETYPE type, UINT primitives)
{
	switch (type) {
		case D3DPT_POINTLIST: return primitives;
		case D3DPT_LINELIST: return primitives * 2;
		case D3DPT_LINESTRIP: return primitives + 1;
		case D3DPT_TRIANGLESTRIP:
		case D3DPT_TRIANGLEFAN: return primitives + 2;
		default: return primitives * 3;
	}
}

/*
** FVF -> vertex input
*/
struct VertexLayout
{
	VkVertexInputAttributeDescription Attributes[8];
	uint32_t AttributeCount = 0;
	int TexCoordCounts[8] = {};
	bool HasNormal = false;
	bool HasDiffuse = false;
	bool HasSpecular = false;
};

// Default attribute values (binding 1, stride 0) for components the vertex format lacks.
struct DefaultAttributeData
{
	float Normal[3];
	uint32_t Diffuse;
	uint32_t Specular;
	float Tex[4];
};

VertexLayout Decode_FVF(DWORD fvf)
{
	VertexLayout layout;
	uint32_t offset = 0;
	auto add = [&](uint32_t location, VkFormat format, uint32_t size) {
		layout.Attributes[layout.AttributeCount++] = { location, 0, format, offset };
		offset += size;
	};

	switch (fvf & D3DFVF_POSITION_MASK) {
		case D3DFVF_XYZRHW: add(0, VK_FORMAT_R32G32B32_SFLOAT, 16); break;
		case D3DFVF_XYZB1: add(0, VK_FORMAT_R32G32B32_SFLOAT, 16); break;
		case D3DFVF_XYZB2: add(0, VK_FORMAT_R32G32B32_SFLOAT, 20); break;
		case D3DFVF_XYZB3: add(0, VK_FORMAT_R32G32B32_SFLOAT, 24); break;
		case D3DFVF_XYZB4: add(0, VK_FORMAT_R32G32B32_SFLOAT, 28); break;
		case D3DFVF_XYZB5: add(0, VK_FORMAT_R32G32B32_SFLOAT, 32); break;
		default: add(0, VK_FORMAT_R32G32B32_SFLOAT, 12); break;
	}
	if (fvf & D3DFVF_NORMAL) { add(1, VK_FORMAT_R32G32B32_SFLOAT, 12); layout.HasNormal = true; }
	if (fvf & D3DFVF_PSIZE) { offset += 4; }
	if (fvf & D3DFVF_DIFFUSE) { add(2, VK_FORMAT_B8G8R8A8_UNORM, 4); layout.HasDiffuse = true; }
	if (fvf & D3DFVF_SPECULAR) { add(3, VK_FORMAT_B8G8R8A8_UNORM, 4); layout.HasSpecular = true; }

	const int tex_count = int((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
	for (int i = 0; i < tex_count; ++i) {
		const unsigned size_code = (fvf >> (16 + i * 2)) & 3;
		const int count = size_code == D3DFVF_TEXTUREFORMAT1 ? 1 : size_code == D3DFVF_TEXTUREFORMAT3 ? 3 :
			size_code == D3DFVF_TEXTUREFORMAT4 ? 4 : 2;
		layout.TexCoordCounts[i] = count;
		if (i < 4) {
			const VkFormat format = count == 1 ? VK_FORMAT_R32_SFLOAT : count == 2 ? VK_FORMAT_R32G32_SFLOAT :
				count == 3 ? VK_FORMAT_R32G32B32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
			add(4 + i, format, uint32_t(count) * 4);
		} else {
			offset += uint32_t(count) * 4;
		}
	}
	return layout;
}

// OPENW3D_VK_DEBUG_DRAW=1: no culling, no depth test, every fragment magenta.
bool Debug_Draw(void)
{
	static const bool enabled = [] {
		const char *value = getenv("OPENW3D_VK_DEBUG_DRAW");
		return value != nullptr && value[0] == '1';
	}();
	return enabled;
}

uint64_t Hash(uint64_t h, uint64_t value)
{
	h ^= value + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
	return h;
}

} // namespace

/*
** Setup
*/
// Pipeline cache on disk: graphics pipelines are built on first use of each state combination,
// which costs a few milliseconds each. Saving the driver's cache makes later sessions skip that.
// File: %LOCALAPPDATA%\OpenW3D\vk_pipeline_cache.bin (OPENW3D_PIPELINE_CACHE=0 disables it).
static bool Pipeline_Cache_Enabled(void)
{
	const char *env = getenv("OPENW3D_PIPELINE_CACHE");
	return !(env && atoi(env) == 0);
}

static std::string Pipeline_Cache_Path(void)
{
	char base[MAX_PATH] = {};
	DWORD len = GetEnvironmentVariableA("LOCALAPPDATA", base, MAX_PATH);
	if (len == 0 || len >= MAX_PATH) {
		return std::string();
	}
	std::string dir = std::string(base) + "/OpenW3D";
	CreateDirectoryA(dir.c_str(), nullptr);
	return dir + "/vk_pipeline_cache.bin";
}

static std::vector<uint8_t> Load_Pipeline_Cache(const VkPhysicalDeviceProperties &props)
{
	std::vector<uint8_t> data;
	std::string path = Pipeline_Cache_Path();
	if (path.empty()) return data;
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) return data;
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (size > 32 && size < 256 * 1024 * 1024) {
		data.resize((size_t)size);
		if (fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
	}
	fclose(f);
	// Header (VkPipelineCacheHeaderVersionOne): length, version, vendor, device, UUID.
	// Drivers must ignore mismatched data, but check anyway so a GPU or driver change starts clean.
	if (data.size() >= 32) {
		uint32_t header[4];
		memcpy(header, data.data(), sizeof(header));
		if (header[1] != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || header[2] != props.vendorID
			|| header[3] != props.deviceID || memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) != 0) {
			data.clear();
		}
	}
	return data;
}

void Device::Save_Pipeline_Cache(void)
{
	if (!PipelineCache || !Pipeline_Cache_Enabled()) return;
	size_t size = 0;
	VkResult r = vkGetPipelineCacheData(Dev, PipelineCache, &size, nullptr);
	if (r != VK_SUCCESS || size == 0) {
		Log("Pipeline cache: no data to save (result %d, size %zu)%c", (int)r, size, 10);
		return;
	}
	std::vector<uint8_t> data(size);
	r = vkGetPipelineCacheData(Dev, PipelineCache, &size, data.data());
	if (r != VK_SUCCESS) {
		Log("Pipeline cache: reading data failed (result %d)%c", (int)r, 10);
		return;
	}
	std::string path = Pipeline_Cache_Path();
	if (path.empty()) {
		Log("Pipeline cache: LOCALAPPDATA not set, not saved%c", 10);
		return;
	}
	// Write to a temporary file first so a crash mid-write never leaves a torn cache.
	std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "wb");
	if (!f) {
		Log("Pipeline cache: cannot write %s%c", tmp.c_str(), 10);
		return;
	}
	bool ok = fwrite(data.data(), 1, size, f) == size;
	ok = (fclose(f) == 0) && ok;
	if (ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		Log("Pipeline cache saved: %zu KB, %u pipelines built this session in %.1f ms%c",
			size / 1024, PipelineBuilds, PipelineBuildMs, 10);
	} else {
		Log("Pipeline cache: writing %s failed (error %lu)%c", path.c_str(), GetLastError(), 10);
		DeleteFileA(tmp.c_str());
	}
}

bool Device::Create_Draw_Resources(void)
{
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(Ctx->Physical, &props);
	UniformAlignment = std::max<VkDeviceSize>(16, props.limits.minUniformBufferOffsetAlignment);

	VkDescriptorSetLayoutBinding bindings[5] = {};
	bindings[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
		VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, nullptr };
	bindings[1] = { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	bindings[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	bindings[3] = { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };	// stage 0's normal map
	bindings[4] = { 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };	// soft particles: depth copy
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 5;
	set_info.pBindings = bindings;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &SetLayout) != VK_SUCCESS) {
		return false;
	}
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &SetLayout;
	if (vkCreatePipelineLayout(Dev, &layout_info, nullptr, &PipelineLayout) != VK_SUCCESS) {
		return false;
	}

	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = sizeof(ffp_vert_spv);
	module_info.pCode = ffp_vert_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &VertexShader);
	module_info.codeSize = sizeof(ffp_frag_spv);
	module_info.pCode = ffp_frag_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &FragmentShader);
	module_info.codeSize = sizeof(ffp_pn_tesc_spv);
	module_info.pCode = ffp_pn_tesc_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &PnControlShader);
	module_info.codeSize = sizeof(ffp_pn_tese_spv);
	module_info.pCode = ffp_pn_tese_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &PnEvalShader);
	SmoothSilhouettes = Rhi_Get_Enhancement(RhiEnhancement::SMOOTH_SILHOUETTES);
	if (const char *pn = getenv("OPENW3D_PN")) {
		SmoothSilhouettes = atoi(pn) != 0;
	}
	Log("Smooth silhouettes (PN triangles): %s%c", SmoothSilhouettes ? "on" : "off", 10);

	VkPipelineCacheCreateInfo cache_info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
	std::vector<uint8_t> cache_data;
	if (Pipeline_Cache_Enabled()) {
		cache_data = Load_Pipeline_Cache(Ctx->Properties);
	}
	cache_info.initialDataSize = cache_data.size();
	cache_info.pInitialData = cache_data.empty() ? nullptr : cache_data.data();
	if (vkCreatePipelineCache(Dev, &cache_info, nullptr, &PipelineCache) != VK_SUCCESS && !cache_data.empty()) {
		cache_info.initialDataSize = 0;
		cache_info.pInitialData = nullptr;
		vkCreatePipelineCache(Dev, &cache_info, nullptr, &PipelineCache);
		cache_data.clear();
	}
	Log("Pipeline cache: %s (%zu KB)%c", cache_data.empty() ? "empty" : "loaded from disk", cache_data.size() / 1024, 10);
	PipelineBuilds = PipelineBuildsSeen = PipelineBuildsSaved = PipelineQuietFrames = 0;
	PipelineBuildMs = 0.0;

	// Default attributes (read with stride 0 for components the vertex format lacks).
	{
		VkBufferCreateInfo buffer_info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		buffer_info.size = sizeof(DefaultAttributeData);
		buffer_info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
		VmaAllocationCreateInfo alloc = {};
		alloc.usage = VMA_MEMORY_USAGE_AUTO;
		alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo info;
		if (vmaCreateBuffer(Allocator, &buffer_info, &alloc, &DefaultAttributes, &DefaultAttributesAllocation, &info) != VK_SUCCESS) {
			return false;
		}
		DefaultAttributeData data = { { 0.0f, 0.0f, 0.0f }, 0xFFFFFFFFu, 0x00000000u, { 0.0f, 0.0f, 0.0f, 1.0f } };
		memcpy(info.pMappedData, &data, sizeof(data));
		vmaFlushAllocation(Allocator, DefaultAttributesAllocation, 0, VK_WHOLE_SIZE);
	}

	// Per-frame rings
	for (Frame &frame : Frames) {
		VkBufferCreateInfo buffer_info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		buffer_info.size = RING_SIZE;
		buffer_info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		VmaAllocationCreateInfo alloc = {};
		alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
		alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo info;
		if (vmaCreateBuffer(Allocator, &buffer_info, &alloc, &frame.Ring, &frame.RingAllocation, &info) != VK_SUCCESS) {
			Log("Ring buffer allocation failed\n");
			return false;
		}
		frame.RingPtr = static_cast<uint8_t *>(info.pMappedData);
		frame.RingUsed = 0;
	}

	// 1x1 texture bound to unused stages (descriptors must be valid).
	if (!Create_Image(DummyTexture, VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		return false;
	}
	const uint32_t white = 0xFFFFFFFFu;
	Upload_Level(DummyTexture, 0, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(&white), 4, 1, 1);
	if (!Create_Image(FlatNormal, VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		return false;
	}
	const uint32_t flat = 0xFF8080FFu;
	Upload_Level(FlatNormal, 0, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(&flat), 4, 1, 1);
	BumpStrength = Rhi_Get_Enhancement(RhiEnhancement::BUMP_MAPS) ? 1.0f : 0.0f;
	if (const char *bump = getenv("OPENW3D_BUMP")) {
		BumpStrength = std::min(std::max(float(atof(bump)), 0.0f), 4.0f);
	}
	Log("Generated normal maps: strength %.2f%c", BumpStrength, 10);
	SoftParticles = Rhi_Get_Enhancement(RhiEnhancement::SOFT_PARTICLES);
	if (const char *soft = getenv("OPENW3D_SOFT_PARTICLES")) {
		SoftParticles = atoi(soft) != 0;
	}
	if (!Create_Rt_Resources()) {
		Log("RT: resources could not be created; ray tracing off%c", 10);
	}
	Create_Particle_Lighting();
	Create_Grass_Resources();
	Create_Tree_Resources();
	Create_Traces();
	GroundDetail = BumpStrength > 0.0f ? 1.0f : 0.0f;		// part of the "Bump maps" option
	if (const char *detail = getenv("OPENW3D_GROUND_DETAIL")) {
		GroundDetail = float(atof(detail));
	}
	Create_Rock_Resources();
	Log("Soft particles: %s, lit: %s%c", SoftParticles ? "on" : "off", LitParticles ? "on" : "off", 10);
	if (!Create_Upscale_Resources()) {
		return false;
	}
	if (!Create_Hdr_Resources()) {
		return false;
	}
	return Create_Post_Resources();
}

void Device::Destroy_Draw_Resources(void)
{
	for (auto &entry : Pipelines) {
		vkDestroyPipeline(Dev, entry.second, nullptr);
	}
	Pipelines.clear();
	for (auto &entry : Samplers) {
		vkDestroySampler(Dev, entry.second, nullptr);
	}
	Samplers.clear();
	for (Frame &frame : Frames) {
		if (frame.Ring) {
			vmaDestroyBuffer(Allocator, frame.Ring, frame.RingAllocation);
			frame.Ring = VK_NULL_HANDLE;
		}
	}
	Destroy_Image_Deferred(SceneColor);
	Destroy_Image_Deferred(SceneDepth);
	Destroy_Image_Deferred(ObjectMotion);
	Destroy_Image_Deferred(Reactive);
	Destroy_Rt_Resources();
	Destroy_Post_Resources();
	Destroy_Hdr_Resources();
	Destroy_Upscale_Resources();
	Destroy_Particle_Lighting();
	Destroy_Tree_Resources();
	Destroy_Grass_Resources();
	Destroy_Traces();
	if (ParticleDepth.Image) {
		if (ParticleDepth.View) vkDestroyImageView(Dev, ParticleDepth.View, nullptr);
		vmaDestroyImage(Allocator, ParticleDepth.Image, ParticleDepth.Allocation);
		ParticleDepth = GpuImage();
	}
	if (FlatNormal.Image) {
		if (FlatNormal.View) vkDestroyImageView(Dev, FlatNormal.View, nullptr);
		vmaDestroyImage(Allocator, FlatNormal.Image, FlatNormal.Allocation);
		FlatNormal = GpuImage();
	}
	if (DummyTexture.Image) {
		if (DummyTexture.View) vkDestroyImageView(Dev, DummyTexture.View, nullptr);
		vmaDestroyImage(Allocator, DummyTexture.Image, DummyTexture.Allocation);
		DummyTexture = GpuImage();
	}
	if (DefaultAttributes) {
		vmaDestroyBuffer(Allocator, DefaultAttributes, DefaultAttributesAllocation);
		DefaultAttributes = VK_NULL_HANDLE;
	}
	if (PipelineCache) {
		Save_Pipeline_Cache();
		vkDestroyPipelineCache(Dev, PipelineCache, nullptr);
		PipelineCache = VK_NULL_HANDLE;
	}
	if (VertexShader) vkDestroyShaderModule(Dev, VertexShader, nullptr);
	Destroy_Rock_Resources();
	if (FragmentShader) vkDestroyShaderModule(Dev, FragmentShader, nullptr);
	if (PnControlShader) vkDestroyShaderModule(Dev, PnControlShader, nullptr);
	if (PnEvalShader) vkDestroyShaderModule(Dev, PnEvalShader, nullptr);
	PnControlShader = PnEvalShader = VK_NULL_HANDLE;
	Welds.clear();
	if (PipelineLayout) vkDestroyPipelineLayout(Dev, PipelineLayout, nullptr);
	if (SetLayout) vkDestroyDescriptorSetLayout(Dev, SetLayout, nullptr);
}

uint8_t *Device::Allocate_Ring(VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize &offset)
{
	Frame *frame = &Frames[FrameIndex];
	VkDeviceSize start = (frame->RingUsed + alignment - 1) & ~(alignment - 1);
	if (start + size > RING_SIZE) {
		if (size > RING_SIZE) {
			return nullptr;
		}
		Flush_And_Wait();
		frame = &Frames[FrameIndex];
		frame->RingUsed = 0;
		BoundPipeline = VK_NULL_HANDLE;
		start = 0;
	}
	frame->RingUsed = start + size;
	offset = start;
	return frame->RingPtr + start;
}

/*
** Pipelines and samplers
*/
VkPipeline Device::Get_Pipeline(D3DPRIMITIVETYPE type)
{
	GpuImage *color = Color_Target();
	GpuImage *depth = Depth_Target();
	const VkFormat depth_format = depth ? depth->Format : VK_FORMAT_UNDEFINED;

	const bool blend = RenderStates[D3DRS_ALPHABLENDENABLE] != 0;
	uint64_t key = Hash(0, FVF);
	key = Hash(key, StreamStride);
	key = Hash(key, type);
	key = Hash(key, blend ? 1 : 0);
	if (blend) {
		key = Hash(key, RenderStates[D3DRS_SRCBLEND]);
		key = Hash(key, RenderStates[D3DRS_DESTBLEND]);
		key = Hash(key, RenderStates[D3DRS_BLENDOP]);
	}
	key = Hash(key, RenderStates[D3DRS_COLORWRITEENABLE]);
	key = Hash(key, RenderStates[D3DRS_FILLMODE]);
	key = Hash(key, color->Format);
	key = Hash(key, depth_format);
	const bool object_motion = Object_Motion_Attached();
	const bool writes_motion = object_motion && Writes_Object_Motion();
	const int reactive = object_motion ? Reactive_Mode() : 0;
	const bool vertex_motion = object_motion && VertexMotionDraw;
	key = Hash(key, (object_motion ? 1 : 0) | (writes_motion ? 2 : 0) | (reactive << 2) | (vertex_motion ? 32 : 0) | (PnDraw ? 64 : 0) | (ParticleLitDraw ? 128 : 0) | (RockDrawOn ? 256 : 0));

	auto found = Pipelines.find(key);
	if (found != Pipelines.end()) {
		return found->second;
	}

	VertexLayout layout = Decode_FVF(FVF);
	VkVertexInputBindingDescription vertex_bindings[4] = {
		{ 0, StreamStride, VK_VERTEX_INPUT_RATE_VERTEX },
		{ 1, 0, VK_VERTEX_INPUT_RATE_VERTEX },
		{ 2, 3 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX },
		{ 3, 4 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX },	// welded normals (smooth silhouettes)
	};
	std::vector<VkVertexInputAttributeDescription> attributes(layout.Attributes, layout.Attributes + layout.AttributeCount);
	if (!layout.HasNormal) attributes.push_back({ 1, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DefaultAttributeData, Normal) });
	if (!layout.HasDiffuse) attributes.push_back({ 2, 1, VK_FORMAT_B8G8R8A8_UNORM, offsetof(DefaultAttributeData, Diffuse) });
	if (!layout.HasSpecular) attributes.push_back({ 3, 1, VK_FORMAT_B8G8R8A8_UNORM, offsetof(DefaultAttributeData, Specular) });
	for (uint32_t i = 0; i < 4; ++i) {
		if (layout.TexCoordCounts[i] == 0) {
			attributes.push_back({ 4 + i, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(DefaultAttributeData, Tex) });
		}
	}
	// Per-vertex motion (skins) from its own stream, else the zero default normal.
	if (vertex_motion) {
		attributes.push_back({ 8, 2, VK_FORMAT_R32G32B32_SFLOAT, 0 });
	} else {
		attributes.push_back({ 8, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DefaultAttributeData, Normal) });
	}

	// Welded normals (tessellated draws) from their own stream, else (0, 0, 0, 1): weight read as 1 but unused.
	if (PnDraw || RockDrawOn) {
		attributes.push_back({ 9, 3, VK_FORMAT_R32G32B32A32_SFLOAT, 0 });
	} else {
		attributes.push_back({ 9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(DefaultAttributeData, Tex) });
	}

	VkPipelineVertexInputStateCreateInfo vertex_input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vertex_input.vertexBindingDescriptionCount = PnDraw || RockDrawOn ? 4 : (vertex_motion ? 3 : 2);
	vertex_input.pVertexBindingDescriptions = vertex_bindings;
	vertex_input.vertexAttributeDescriptionCount = uint32_t(attributes.size());
	vertex_input.pVertexAttributeDescriptions = attributes.data();

	VkPipelineInputAssemblyStateCreateInfo input_assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	input_assembly.topology = PnDraw ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : Topology(type);
	VkPipelineTessellationStateCreateInfo tessellation = { VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO };
	tessellation.patchControlPoints = 3;

	VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;

	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = RenderStates[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? VK_POLYGON_MODE_LINE :
		RenderStates[D3DRS_FILLMODE] == D3DFILL_POINT ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL;
	raster.lineWidth = 1.0f;

	VkPipelineMultisampleStateCreateInfo multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	VkPipelineDepthStencilStateCreateInfo depth_stencil = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };

	VkPipelineColorBlendAttachmentState attachment = {};
	attachment.blendEnable = blend ? VK_TRUE : VK_FALSE;
	attachment.srcColorBlendFactor = Blend_Factor(RenderStates[D3DRS_SRCBLEND]);
	attachment.dstColorBlendFactor = Blend_Factor(RenderStates[D3DRS_DESTBLEND]);
	attachment.colorBlendOp = Blend_Op(RenderStates[D3DRS_BLENDOP]);
	// D3D9 without SEPARATEALPHABLENDENABLE blends alpha with the colour factors.
	attachment.srcAlphaBlendFactor = attachment.srcColorBlendFactor;
	attachment.dstAlphaBlendFactor = attachment.dstColorBlendFactor;
	attachment.alphaBlendOp = attachment.colorBlendOp;
	// BOTHSRCALPHA / BOTHINVSRCALPHA (D3D7 legacy): src = srcalpha, dst = 1 - srcalpha
	if (RenderStates[D3DRS_SRCBLEND] == D3DBLEND_BOTHSRCALPHA) {
		attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
		attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	} else if (RenderStates[D3DRS_SRCBLEND] == D3DBLEND_BOTHINVSRCALPHA) {
		attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	}
	attachment.colorWriteMask = RenderStates[D3DRS_COLORWRITEENABLE] & 0xF;

	// Object motion attachment: no blending; written only by opaque, depth-writing draws.
	VkPipelineColorBlendAttachmentState attachments[3] = { attachment, {}, {} };
	attachments[1].colorWriteMask = writes_motion ? 0xF : 0;
	// Reactive mask: opaque surfaces reset it to 0, blended effects raise it (MAX).
	attachments[2].colorWriteMask = (writes_motion || reactive != 0) ? VK_COLOR_COMPONENT_R_BIT : 0;
	if (reactive != 0) {
		attachments[2].blendEnable = VK_TRUE;
		attachments[2].srcColorBlendFactor = attachments[2].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
		attachments[2].srcAlphaBlendFactor = attachments[2].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		attachments[2].colorBlendOp = attachments[2].alphaBlendOp = VK_BLEND_OP_MAX;
	}
	VkPipelineColorBlendStateCreateInfo color_blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	color_blend.attachmentCount = object_motion ? 3 : 1;
	color_blend.pAttachments = attachments;

	const VkDynamicState dynamic_states[] = {
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
		VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
		VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
		VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
	};
	VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = uint32_t(sizeof(dynamic_states) / sizeof(dynamic_states[0]));
	dynamic.pDynamicStates = dynamic_states;

	VkPipelineShaderStageCreateInfo stages[4] = {};
	stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
		ParticleLitDraw ? ParticleVertexShader : VertexShader, "main", nullptr };
	stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, RockDrawOn ? Rock_Shader() : FragmentShader, "main", nullptr };
	stages[2] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, PnControlShader, "main", nullptr };
	stages[3] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, PnEvalShader, "main", nullptr };

	VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	const VkFormat color_formats[3] = { color->Format, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM };
	rendering.colorAttachmentCount = object_motion ? 3 : 1;
	rendering.pColorAttachmentFormats = color_formats;
	rendering.depthAttachmentFormat = depth_format;
	if (depth && (depth->Aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) {
		rendering.stencilAttachmentFormat = depth_format;
	}

	VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.pNext = &rendering;
	info.stageCount = PnDraw ? 4 : 2;
	info.pStages = stages;
	info.pTessellationState = PnDraw ? &tessellation : nullptr;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &input_assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth_stencil;
	info.pColorBlendState = &color_blend;
	info.pDynamicState = &dynamic;
	info.layout = ParticleLitDraw ? ParticlePipelineLayout : PipelineLayout;

	VkPipeline pipeline = VK_NULL_HANDLE;
	const auto build_start = std::chrono::steady_clock::now();
	VkResult build_result = vkCreateGraphicsPipelines(Dev, PipelineCache, 1, &info, nullptr, &pipeline);
	PipelineBuildMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - build_start).count();
	PipelineBuilds++;
	if (build_result != VK_SUCCESS) {
		Log("vkCreateGraphicsPipelines failed (fvf 0x%lx, stride %u)\n", (unsigned long)FVF, StreamStride);
	}
	Pipelines.emplace(key, pipeline);
	return pipeline;
}

VkSampler Device::Get_Sampler(unsigned stage)
{
	const DWORD *s = SamplerStates[stage];
	uint64_t key = 0;
	key = Hash(key, s[D3DSAMP_ADDRESSU]);
	key = Hash(key, s[D3DSAMP_ADDRESSV]);
	key = Hash(key, s[D3DSAMP_MAGFILTER]);
	key = Hash(key, s[D3DSAMP_MINFILTER]);
	key = Hash(key, s[D3DSAMP_MIPFILTER]);
	key = Hash(key, s[D3DSAMP_MAXANISOTROPY]);
	// Temporal upscaling samples textures at the output resolution's detail: bias by log2(scale).
	float lod_bias = As_Float(s[D3DSAMP_MIPMAPLODBIAS]);
	if (World_Redirect() && Temporal_Active()) {
		float sx, sy;
		Target_Scale(sx, sy);
		lod_bias += std::log2(std::max(0.01f, std::min(sx, sy)));
	}
	uint32_t lod_bits;
	memcpy(&lod_bits, &lod_bias, 4);
	key = Hash(key, lod_bits);
	key = Hash(key, s[D3DSAMP_MAXMIPLEVEL]);
	key = Hash(key, s[D3DSAMP_BORDERCOLOR]);
	const bool sharp = GroundDetail > 0.0f && World_Redirect();
	key = Hash(key, sharp ? 1 : 0);
	auto found = Samplers.find(key);
	if (found != Samplers.end()) {
		return found->second;
	}

	VkSamplerCreateInfo info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	// With the ground detail on, the world always gets 16x anisotropic filtering: ground seen at a flat angle smears
	// without it, whatever the game's own texture filter setting.
	// (the setting "Bilinear", which nearly everyone has, picks the nearest mip level: counted in, and blended too)
	const bool forced = sharp && s[D3DSAMP_MIPFILTER] != D3DTEXF_NONE && s[D3DSAMP_MINFILTER] >= D3DTEXF_LINEAR;
	const bool aniso = forced || s[D3DSAMP_MINFILTER] == D3DTEXF_ANISOTROPIC || s[D3DSAMP_MAGFILTER] == D3DTEXF_ANISOTROPIC;
	info.magFilter = s[D3DSAMP_MAGFILTER] <= D3DTEXF_POINT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	info.minFilter = s[D3DSAMP_MINFILTER] <= D3DTEXF_POINT ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	info.mipmapMode = forced || s[D3DSAMP_MIPFILTER] == D3DTEXF_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
	info.addressModeU = Address_Mode(s[D3DSAMP_ADDRESSU]);
	info.addressModeV = Address_Mode(s[D3DSAMP_ADDRESSV]);
	info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	info.mipLodBias = lod_bias;
	info.anisotropyEnable = aniso ? VK_TRUE : VK_FALSE;
	info.maxAnisotropy = forced ? 16.0f : aniso ? float(std::max<DWORD>(1, std::min<DWORD>(16, s[D3DSAMP_MAXANISOTROPY]))) : 1.0f;
	info.minLod = float(s[D3DSAMP_MAXMIPLEVEL]);
	// MIPFILTER NONE samples only the top level.
	info.maxLod = s[D3DSAMP_MIPFILTER] == D3DTEXF_NONE ? info.minLod : VK_LOD_CLAMP_NONE;
	info.borderColor = (s[D3DSAMP_BORDERCOLOR] >> 24) ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

	VkSampler sampler = VK_NULL_HANDLE;
	vkCreateSampler(Dev, &info, nullptr, &sampler);
	Samplers.emplace(key, sampler);
	return sampler;
}

void Device::Prepare_Textures(void)
{
	bool need_barrier = false;
	// Generated normal map for lit, opaque draws with a stage 0 texture (made here: uploads outside rendering).
	DrawNormalMap = nullptr;
	if (BumpStrength > 0.0f && !(GrassOn && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && static_cast<Texture *>(Textures[0])->Cracked) &&
		RenderStates[D3DRS_LIGHTING] != 0 && RenderStates[D3DRS_ALPHABLENDENABLE] == 0 && Textures[0] != nullptr &&
		StageStates[0][D3DTSS_COLOROP] != D3DTOP_DISABLE && (FVF & D3DFVF_NORMAL) != 0 && (StageStates[0][D3DTSS_TEXCOORDINDEX] >> 16) == 0) {
		DrawNormalMap = static_cast<Texture *>(Textures[0])->Get_Normal_Map(BumpStrength);
	}
	for (unsigned stage = 0; stage < 2; ++stage) {
		if (StageStates[stage][D3DTSS_COLOROP] == D3DTOP_DISABLE) {
			break;
		}
		Texture *texture = static_cast<Texture *>(Textures[stage]);
		if (texture == nullptr) {
			continue;
		}
		texture->Prepare_For_Sampling();
		GpuImage *image = texture->Get_Gpu_Image();
		if (image->WrittenByGpu) {
			// Rendered to earlier in this frame: make the writes visible before sampling.
			need_barrier = true;
			image->WrittenByGpu = false;
		}
	}
	if (need_barrier) {
		End_Rendering();	// ends with a full barrier
	}
}

/*
** Draw
*/
HRESULT Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base_vertex, UINT min_index, UINT num_vertices, UINT start_index, UINT prim_count)
{
	if (Stream == nullptr || Indices == nullptr || RenderTarget == nullptr || prim_count == 0 || num_vertices == 0 || StreamStride == 0) {
		++DrawSkips[0];
		return D3D_OK;
	}
	++DrawCalls;

	// Gather data first: ring allocation may flush the GPU, which ends rendering.
	const UINT index_size = Indices->Desc.Format == D3DFMT_INDEX32 ? 4 : 2;
	const UINT index_count = Index_Count(type, prim_count);
	const size_t vertex_begin = size_t(StreamOffset) + size_t(int64_t(base_vertex) + min_index) * StreamStride;
	const size_t vertex_bytes = size_t(num_vertices) * StreamStride;
	const size_t index_begin = size_t(start_index) * index_size;
	const size_t index_bytes = size_t(index_count) * index_size;
	if (vertex_begin + vertex_bytes > Stream->Storage.Data.size() || index_begin + index_bytes > Indices->Storage.Data.size()) {
		Log("Draw outside buffer bounds (vertices %zu+%zu of %zu, indices %zu+%zu of %zu)\n", vertex_begin, vertex_bytes,
			Stream->Storage.Data.size(), index_begin, index_bytes, Indices->Storage.Data.size());
		return D3DERR_INVALIDCALL;
	}

	Prepare_Textures();

	// Trees (vk_trees.cpp): leaves are drawn after the opaque meshes, a trunk sways while it is drawn.
	if (TreesOn && type == D3DPT_TRIANGLELIST && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && static_cast<Texture *>(Textures[0])->Tree > 0 &&
		Tree_Draw(UINT(vertex_begin / StreamStride), num_vertices, min_index, start_index, index_count)) {
		return D3D_OK;
	}
	const TreeSway tree_sway(*this, UINT(vertex_begin / StreamStride), num_vertices);

	SurfaceLayerDraw = false;
	SurfaceShape = 0;
	if (World_Redirect() && DrawLighting == RhiDrawLighting::BAKED && RenderStates[D3DRS_LIGHTING] == 0) {
		// Each pass of a mesh has its own indices, but all use the same vertices.
		uint64_t shape = Hash(Stream->Storage.Id, uint32_t(int64_t(base_vertex) + min_index));
		shape = Hash(shape, num_vertices);
		uint32_t place[3];
		memcpy(place, &Transforms[D3DTS_WORLD]._41, sizeof(place));
		for (uint32_t value : place) {
			shape = Hash(shape, value);
		}
		SurfaceShape = shape;
		if (RenderStates[D3DRS_ALPHABLENDENABLE] == 0) {
			if (RenderStates[D3DRS_ZWRITEENABLE] != 0) {
				OpaqueShapes.insert(shape);
			}
		} else {
			SurfaceLayerDraw = RenderStates[D3DRS_DESTBLEND] != D3DBLEND_ONE && OpaqueShapes.count(shape) != 0;	// glows stay out
		}
	}

	RockDrawData rock_data;
	const bool rock = !Debug_Draw() && Rock_Draw(type, rock_data);

	// The engine's sky: clouds (vk_weather.cpp).
	const int sky_draw = CloudsOn && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && !Debug_Draw() ?
		Weather_Sky_Draw(static_cast<Texture *>(Textures[0])) : 0;
	if (sky_draw == 1) {
		return D3D_OK;
	}

	// Waterfalls (part of the Water option): the blended sheets get their own shading, mist and foam.
	FallMesh *fall = nullptr;
	static const bool falls_on = getenv("OPENW3D_FALLS") == nullptr || atoi(getenv("OPENW3D_FALLS")) != 0;
	if (falls_on && WaterOn && World_Redirect() && HaveWorldCamera && type == D3DPT_TRIANGLELIST && (FVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZ &&
		Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && !Debug_Draw() && TraceMode != RhiTraceMode::SHADOW_ONLY) {
		const Texture *texture = static_cast<Texture *>(Textures[0]);
		const D3DMATRIX &scroll = Transforms[D3DTS_TEXTURE0];
		const bool blended = RenderStates[D3DRS_ALPHABLENDENABLE] != 0;
		const bool sheet = (texture->Fall || texture->Creek) && blended && RenderStates[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA &&
			RenderStates[D3DRS_ZWRITEENABLE] == 0 && RenderStates[D3DRS_ZENABLE] != D3DZB_FALSE && SceneDepth.Image != VK_NULL_HANDLE &&
			Depth_Target() == &SceneDepth && (StageStates[0][D3DTSS_TEXCOORDINDEX] >> 16) == 0 &&
			memcmp(&Transforms[D3DTS_VIEW], &WorldView, sizeof(D3DMATRIX)) == 0;
		if (sheet || !Falls.empty()) {
			FallGeometry geometry = {};
			geometry.Vertices = Stream->Storage.Data.data() + vertex_begin;
			geometry.Stride = StreamStride;
			geometry.Count = num_vertices;
			geometry.Indices = Indices->Storage.Data.data() + index_begin;
			geometry.IndexSize = index_size;
			geometry.IndexCount = index_count;
			geometry.MinIndex = min_index;
			geometry.World = &Transforms[D3DTS_WORLD];
			geometry.Uv = geometry.Color = -1;
			uint64_t key = Hash(Stream->Storage.Id, Stream->Storage.Version);
			key = Hash(key, start_index);
			key = Hash(key, vertex_begin);
			key = Hash(key, index_count);
			uint32_t place[3];
			memcpy(place, &Transforms[D3DTS_WORLD]._41, sizeof(place));
			key = Hash(Hash(Hash(key, place[0]), place[1]), place[2]);
			if (sheet) {
				const VertexLayout fall_layout = Decode_FVF(FVF);
				const uint32_t uv_location = 4 + (StageStates[0][D3DTSS_TEXCOORDINDEX] & 0xFFFF);
				for (uint32_t i = 0; i < fall_layout.AttributeCount; ++i) {
					if (fall_layout.Attributes[i].location == uv_location) geometry.Uv = int(fall_layout.Attributes[i].offset);
					if (fall_layout.Attributes[i].location == 2) geometry.Color = int(fall_layout.Attributes[i].offset);
				}
				fall = Fall_Find(geometry, !texture->Fall);
				if (fall != nullptr) {
					fall->Moving |= (StageStates[0][D3DTSS_TEXTURETRANSFORMFLAGS] & 0xFF) != 0 && (scroll._31 != 0.0f || scroll._32 != 0.0f);
					if (!fall->Steep || !fall->Moving) {
						fall = nullptr;
					}
				}
			}
			const bool water = texture->Water || texture->Creek;
			const bool sorted = (Stream->Desc.Usage & D3DUSAGE_DYNAMIC) != 0;
			if (fall == nullptr && (sorted ? water : DrawLighting == RhiDrawLighting::BAKED) && (blended ? water : RenderStates[D3DRS_ZWRITEENABLE] != 0)) {
				Fall_Test_Ground(sorted ? 0 : key, geometry, water);
			}
		}
	}

	if (FallPending != nullptr && fall != FallPending) {
		Fall_Draw_Spray();
	}

	// Soft particles: blended, depth-tested draws without depth writes or bias in the world pass. The world
	// depth is copied once per frame, at the first one (later opaque draws are rare at that point).
	int particle_kind = 0;		// 1 alpha blend (fade alpha), 2 additive (fade colour)
	bool particle_lit = false;
	static const bool particle_log = getenv("OPENW3D_PARTICLE_LOG") != nullptr;
	if (particle_log && RenderStates[D3DRS_ALPHABLENDENABLE] != 0) {
		static unsigned counts[8] = {};
		++counts[0];
		if (World_Redirect()) ++counts[1];
		if (Depth_Target() == &SceneDepth) ++counts[2];
		if (RenderStates[D3DRS_ZWRITEENABLE] == 0) ++counts[3];
		if (RenderStates[D3DRS_ZENABLE] != D3DZB_FALSE) ++counts[4];
		if (RenderStates[D3DRS_DEPTHBIAS] == 0 && RenderStates[D3DRS_SLOPESCALEDEPTHBIAS] == 0) ++counts[5];
		if (RenderStates[D3DRS_DESTBLEND] == D3DBLEND_ONE) ++counts[6];
		if (RenderStates[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA) ++counts[7];
		if ((counts[0] % 2000) == 0) {
			Log("particles: blended %u redirect %u scene-depth %u no-zwrite %u ztest %u no-bias %u add %u alpha %u (soft %d)%c", counts[0], counts[1],
				counts[2], counts[3], counts[4], counts[5], counts[6], counts[7], int(SoftParticles), 10);
		}
	}
	// Not light glows (dazzles, lens flares): those are drawn over everything, without a depth comparison.
	if (SoftParticles && World_Redirect() && SceneDepth.Image != VK_NULL_HANDLE && Depth_Target() == &SceneDepth &&
		RenderStates[D3DRS_ZFUNC] != D3DCMP_ALWAYS && DrawLighting == RhiDrawLighting::UNKNOWN &&	// (nor meshes)
		!(Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && static_cast<Texture *>(Textures[0])->Halo) &&	// (nor a lamp's halo)
		RenderStates[D3DRS_ALPHABLENDENABLE] != 0 && RenderStates[D3DRS_ZWRITEENABLE] == 0 && RenderStates[D3DRS_ZENABLE] != D3DZB_FALSE &&
		RenderStates[D3DRS_DEPTHBIAS] == 0 && RenderStates[D3DRS_SLOPESCALEDEPTHBIAS] == 0 && !Debug_Draw()) {
		const DWORD dst = RenderStates[D3DRS_DESTBLEND];
		particle_kind = dst == D3DBLEND_ONE ? 2 : (dst == D3DBLEND_INVSRCALPHA ? 1 : 0);
	}
	if (particle_kind != 0 || fall != nullptr) {
		if (ParticleDepthFrame != FrameNumber) {
			End_Rendering();
			VkCommandBuffer copy_cmd = Frames[FrameIndex].Main;
			if (ParticleDepth.Image == VK_NULL_HANDLE || ParticleDepth.Width != SceneDepth.Width || ParticleDepth.Height != SceneDepth.Height ||
				ParticleDepth.Format != SceneDepth.Format) {
				if (ParticleDepth.Image != VK_NULL_HANDLE) {
					Destroy_Image_Deferred(ParticleDepth);
				}
				Create_Image(ParticleDepth, SceneDepth.Format, SceneDepth.Width, SceneDepth.Height, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
			}
			if (ParticleDepth.Image != VK_NULL_HANDLE) {
				Copy_Image(copy_cmd, SceneDepth, ParticleDepth);
				Barrier_All(copy_cmd);
				ParticleDepthFrame = FrameNumber;
			}
		}
		if (ParticleDepthFrame != FrameNumber) {
			particle_kind = 0;
			fall = nullptr;
		}
		particle_lit = particle_kind == 1 && LitParticles && !RtWorldEnded && ParticleSetValid[FrameIndex] && (FVF & D3DFVF_NORMAL) == 0 &&
			RenderStates[D3DRS_LIGHTING] == 0;
	}

	// Smooth silhouettes: indexed triangle lists of dynamically lit meshes (XYZ + normal), whole vertices.
	const float *welded = nullptr;
	if (SmoothSilhouettes && type == D3DPT_TRIANGLELIST && DrawLighting == RhiDrawLighting::DYNAMIC && RenderStates[D3DRS_LIGHTING] != 0 &&
		(FVF & D3DFVF_POSITION_MASK) == D3DFVF_XYZ && (FVF & D3DFVF_NORMAL) != 0 && RenderStates[D3DRS_FILLMODE] == D3DFILL_SOLID &&
		!Debug_Draw() && vertex_begin % StreamStride == 0 &&
		!(Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && (static_cast<Texture *>(Textures[0])->Water ||
			(static_cast<Texture *>(Textures[0])->Crystal && static_cast<Texture *>(Textures[0])->Name.compare(0, 8, "tiber_03") != 0 && GrassOn)))) {
		// (crystals keep their edges; not "tiber_03", whose second, mirroring pass would no longer lie on it)
		welded = Get_Welded_Normals(Stream->Storage, StreamStride);
	}

	// Per-vertex motion covering this draw's vertices (skins)
	const size_t first_vertex = StreamStride ? StreamOffset / StreamStride + size_t(int64_t(base_vertex) + min_index) : 0;
	const bool vertex_motion = !VertexMotion.empty() && Object_Motion_Attached() && first_vertex >= VertexMotionFirst &&
		first_vertex + num_vertices <= VertexMotionFirst + VertexMotion.size() / 3;

	VkDeviceSize vertex_offset, index_offset, constants_offset, motion_offset = 0;
	uint8_t *vertex_ptr = Allocate_Ring(vertex_bytes, 16, vertex_offset);
	uint8_t *index_ptr = Allocate_Ring(index_bytes, 16, index_offset);
	uint8_t *constants_ptr = Allocate_Ring(sizeof(DrawConstants), UniformAlignment, constants_offset);
	uint8_t *motion_ptr = vertex_motion ? Allocate_Ring(size_t(num_vertices) * 12, 16, motion_offset) : nullptr;
	VkDeviceSize welded_offset = 0;
	uint8_t *welded_ptr = welded || rock ? Allocate_Ring(size_t(num_vertices) * 16, 16, welded_offset) : nullptr;
	if (!vertex_ptr || !index_ptr || !constants_ptr || (vertex_motion && !motion_ptr) || ((welded || rock) && !welded_ptr)) {
		return D3DERR_OUTOFVIDEOMEMORY;
	}
	if (welded_ptr) {
		memcpy(welded_ptr, rock ? Rock_Normals(vertex_begin, num_vertices, min_index, index_begin, index_size, index_count) :
			welded + (vertex_begin / StreamStride) * 4, size_t(num_vertices) * 16);
	}
	if (motion_ptr) {
		memcpy(motion_ptr, VertexMotion.data() + (first_vertex - VertexMotionFirst) * 3, size_t(num_vertices) * 12);
	}
	// A flush inside Allocate_Ring would have recycled earlier allocations of this draw; the
	// ring is large enough that this only matters in theory, but keep the data consistent.
	memcpy(vertex_ptr, Stream->Storage.Data.data() + vertex_begin, vertex_bytes);
	memcpy(index_ptr, Indices->Storage.Data.data() + index_begin, index_bytes);

	/*
	** Constants
	*/
	DrawConstants c;
	memset(&c, 0, sizeof(c));
	const D3DMATRIX &world = Transforms[D3DTS_WORLD];
	const D3DMATRIX &view = Transforms[D3DTS_VIEW];
	c.world_view = Multiply(world, view);
	c.proj = Transforms[D3DTS_PROJECTION];
	c.normal_matrix = Normal_Matrix(c.world_view);
	c.tex_matrix[0] = Transforms[D3DTS_TEXTURE0];
	c.tex_matrix[1] = Transforms[D3DTS_TEXTURE1];
	if (MotionMoving) {
		c.motion_delta = Multiply(world, MotionDelta);	// world position * (inverse(T) * T_prev - I)
	}
	if (World_Redirect() && Temporal_Active()) {
		static const float reactive_scale = getenv("OPENW3D_REACTIVE_SCALE") ? float(atof(getenv("OPENW3D_REACTIVE_SCALE"))) : 0.9f;
		c.motion_misc = { float(Reactive_Mode()), reactive_scale, 0.0f, 0.0f };
	}

	if (RenderStates[D3DRS_LIGHTING] == 0 && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE &&
		static_cast<Texture *>(Textures[0])->Concrete && Rt_Relight_On()) {
		c.motion_misc.z = 1.0f;
	}
	if (GroundDetail > 0.0f && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE && static_cast<Texture *>(Textures[0])->Detail != 0.0f &&
		RenderStates[D3DRS_LIGHTING] == 0 && (StageStates[0][D3DTSS_TEXCOORDINDEX] >> 16) == 0) {
		c.motion_misc.w = GroundDetail * static_cast<Texture *>(Textures[0])->Detail;
	}

	c.mat_diffuse = To_Vec4(Material.Diffuse);
	c.mat_ambient = To_Vec4(Material.Ambient);
	c.mat_specular = To_Vec4(Material.Specular);
	c.mat_emissive = To_Vec4(Material.Emissive);
	c.global_ambient = To_Vec4(D3DCOLOR(RenderStates[D3DRS_AMBIENT]));
	c.fog_params = { As_Float(RenderStates[D3DRS_FOGSTART]), As_Float(RenderStates[D3DRS_FOGEND]), As_Float(RenderStates[D3DRS_FOGDENSITY]), 0.0f };
	c.fog_color = To_Vec4(D3DCOLOR(RenderStates[D3DRS_FOGCOLOR]));
	c.tfactor = To_Vec4(D3DCOLOR(RenderStates[D3DRS_TEXTUREFACTOR]));
	const D3DVIEWPORT9 effective_viewport = Effective_Viewport();
	const float vw = float(std::max<DWORD>(1, effective_viewport.Width)), vh = float(std::max<DWORD>(1, effective_viewport.Height));
	c.misc = { Material.Power, float(RenderStates[D3DRS_ALPHAREF] & 0xFF), 1.0f / vw, -1.0f / vh };
	if (World_Redirect() && Temporal_Active()) {
		// Sub-pixel jitter for the temporal upscaler: shifts the image by (JitterX, JitterY) render pixels.
		c.misc.z += 2.0f * JitterX / vw;
		c.misc.w -= 2.0f * JitterY / vh;
	}

	const VertexLayout layout = Decode_FVF(FVF);
	int vs = 0;
	if (RenderStates[D3DRS_LIGHTING]) vs |= VS_LIGHTING;
	if (RenderStates[D3DRS_NORMALIZENORMALS]) vs |= VS_NORMALIZE;
	if (RenderStates[D3DRS_LOCALVIEWER]) vs |= VS_LOCAL_VIEWER;
	if (RenderStates[D3DRS_SPECULARENABLE]) vs |= VS_SPECULAR;
	if (RenderStates[D3DRS_COLORVERTEX]) vs |= VS_COLOR_VERTEX;
	// Fog distance (range or depth) is evaluated per pixel in ffp.frag, like the reference driver.
	if (RenderStates[D3DRS_RANGEFOGENABLE]) vs |= VS_RANGE_FOG;
	if (layout.HasNormal) vs |= VS_HAS_NORMAL;
	if (layout.HasDiffuse) vs |= VS_HAS_DIFFUSE;
	if (layout.HasSpecular) vs |= VS_HAS_SPECULAR;
	const bool fog = RenderStates[D3DRS_FOGENABLE] != 0;
	DWORD fog_mode = RenderStates[D3DRS_FOGTABLEMODE] != D3DFOG_NONE ? RenderStates[D3DRS_FOGTABLEMODE] : RenderStates[D3DRS_FOGVERTEXMODE];
	if (fog && fog_mode != D3DFOG_NONE) vs |= VS_FOG;

	// Enabled lights, transformed to camera space.
	int light_count = 0;
	if (vs & VS_LIGHTING) {
		for (int i = 0; i < 8 && light_count < 4; ++i) {
			if (!LightEnabled[i]) {
				continue;
			}
			const D3DLIGHT9 &l = Lights[i];
			LightConstants &out = c.lights[light_count++];
			out.diffuse = To_Vec4(l.Diffuse);
			out.specular = To_Vec4(l.Specular);
			out.ambient = To_Vec4(l.Ambient);
			out.position = Transform_Point(l.Position, view);
			out.position.w = float(l.Type);
			out.direction = Transform_Direction(l.Direction, view);
			out.direction.w = l.Type == D3DLIGHT_DIRECTIONAL ? 1e30f : l.Range;
			out.attenuation = { l.Attenuation0, l.Attenuation1, l.Attenuation2, l.Falloff };
			out.spot = { std::cos(l.Theta * 0.5f), std::cos(l.Phi * 0.5f), 0.0f, 0.0f };
		}
	}
	c.vs_flags = { vs, int(fog_mode), light_count, TracesOn && DrawLighting == RhiDrawLighting::DYNAMIC && (DrawObject == nullptr || MotionHasMoved) ? 1 : 0 };
	c.mat_sources = { int(RenderStates[D3DRS_AMBIENTMATERIALSOURCE]), int(RenderStates[D3DRS_DIFFUSEMATERIALSOURCE]),
					  int(RenderStates[D3DRS_SPECULARMATERIALSOURCE]), int(RenderStates[D3DRS_EMISSIVEMATERIALSOURCE]) };

	for (int stage = 0; stage < 2; ++stage) {
		const DWORD *ts = StageStates[stage];
		const DWORD index = ts[D3DTSS_TEXCOORDINDEX] & 0xFFFF;
		const DWORD tci = ts[D3DTSS_TEXCOORDINDEX] >> 16;
		const int input_count = index < 8 && layout.TexCoordCounts[index] ? layout.TexCoordCounts[index] : 2;
		c.tex_gen[stage] = { int(index), int(tci), int(ts[D3DTSS_TEXTURETRANSFORMFLAGS]), input_count };
		c.stage_color[stage] = { int(ts[D3DTSS_COLOROP]), int(ts[D3DTSS_COLORARG1]), int(ts[D3DTSS_COLORARG2]), int(ts[D3DTSS_COLORARG0]) };
		c.stage_alpha[stage] = { int(ts[D3DTSS_ALPHAOP]), int(ts[D3DTSS_ALPHAARG1]), int(ts[D3DTSS_ALPHAARG2]), int(ts[D3DTSS_ALPHAARG0]) };
		c.stage_misc[stage] = { int(ts[D3DTSS_RESULTARG]), Textures[stage] != nullptr ? 1 : 0,
			stage == 0 ? (DrawNormalMap != nullptr ? 1 : 0) : (welded != nullptr ? 1 : 0), stage == 1 ? int(effective_viewport.Height) : 0 };
		c.bump_matrix[stage] = { As_Float(ts[D3DTSS_BUMPENVMAT00]), As_Float(ts[D3DTSS_BUMPENVMAT01]),
								 As_Float(ts[D3DTSS_BUMPENVMAT10]), As_Float(ts[D3DTSS_BUMPENVMAT11]) };
		c.bump_luminance[stage] = { As_Float(ts[D3DTSS_BUMPENVLSCALE]), As_Float(ts[D3DTSS_BUMPENVLOFFSET]), 0.0f, 0.0f };
	}
	if (particle_kind != 0) {
		static const float fade = getenv("OPENW3D_SOFT_FADE") ? float(atof(getenv("OPENW3D_SOFT_FADE"))) : 0.75f;
		c.inverse_view = Rigid_Inverse(view);
		c.particle_sun = { SunDirection[0], SunDirection[1], SunDirection[2], SunValid ? 1.0f : 0.0f };
		c.particle_params = { fade, float(particle_kind), particle_lit ? 1.0f : 0.0f, 0.0f };
		c.particle_ambient = To_Vec4(D3DCOLOR(RtGlobalAmbient));
	}
	c.ps_flags = { RenderStates[D3DRS_ALPHATESTENABLE] ? int(RenderStates[D3DRS_ALPHAFUNC]) : 0, fog ? 1 : 0,
				   RenderStates[D3DRS_SPECULARENABLE] ? 1 : 0, Debug_Draw() ? 1 : 0 };
	bool tib_map = false;
	GpuImage *tib_soil = nullptr;
	// Tiberium (with the Grass option): crystal shading on the level's crystal meshes, dried-out, cracked soil.
	if (GrassOn && fall == nullptr && World_Redirect() && HaveWorldCamera && Textures[0] != nullptr && Textures[0]->GetType() == D3DRTYPE_TEXTURE &&
		(StageStates[0][D3DTSS_TEXCOORDINDEX] >> 16) == 0 &&
		(RenderStates[D3DRS_ALPHABLENDENABLE] == 0 || RenderStates[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA ||
		RenderStates[D3DRS_DESTBLEND] == D3DBLEND_SRCCOLOR)) {
		const Texture *texture = static_cast<Texture *>(Textures[0]);
		if (texture->Crystal || texture->Tiberium) {
			c.inverse_view = Rigid_Inverse(view);
			c.particle_sun = { SunDirection[0], SunDirection[1], SunDirection[2], SunValid ? 1.0f : 0.0f };
			c.fall[0].x = texture->Crystal ? 5.0f : 6.0f;
			c.fall[0].y = (texture->Crystal ? texture->Name.compare(0, 8, "tiber_02") != 0 : texture->Cracked) ? 1.0f : 0.0f;
			// The field's soil is the ground around it (as the second texture), its crystals are in TibMap (vk_grass.cpp).
			const auto piece = texture->Cracked ? TibPieceOf.find(Tib_Piece_Key(Grass_Draw_Key(start_index, index_count), RenderStates[D3DRS_ALPHABLENDENABLE] != 0)) : TibPieceOf.end();
			if (piece != TibPieceOf.end() && TibMapValid && StageStates[1][D3DTSS_COLOROP] == D3DTOP_DISABLE) {
				tib_map = true;
				c.fall[0].w = 1.0f;
				const int soil = TibPieces[piece->second].Soil;
				tib_soil = soil >= 0 ? TibSoils[size_t(soil)].Image->Get_Gpu_Image() : nullptr;
				if (tib_soil != nullptr && tib_soil->View != VK_NULL_HANDLE) {
					const float *map = TibSoils[size_t(soil)].Map;
					c.fall[0].z = 1.0f;
					c.fall[1] = { map[0], map[1], map[2], map[3] };
					c.fall[2] = { map[4], map[5], 0.0f, 0.0f };
				}
			}
		}
	}
	if (sky_draw != 0) {
		c.inverse_view = Rigid_Inverse(view);
		c.particle_sun = { SunDirection[0], SunDirection[1], SunDirection[2], SunValid ? 1.0f : 0.0f };
		Weather_Sky_Constants(sky_draw, &c.inverse_view._41, &c.fall[0].x, &c.tfactor.x, &c.particle_ambient.x);
	}
	if (fall != nullptr) {
		float base = fall->Lo[2];
		int found = 0;
		for (unsigned i = 0; i < FALL_LINES; ++i) {
			if (fall->Found[i]) {
				base = (found == 0 ? 0.0f : base * float(found)) + fall->Base[i][2];
				base /= float(++found);
			}
		}
		c.inverse_view = Rigid_Inverse(view);
		c.particle_sun = { SunDirection[0], SunDirection[1], SunDirection[2], SunValid ? 1.0f : 0.0f };
		c.particle_ambient = To_Vec4(D3DCOLOR(RtGlobalAmbient));
		c.fall[0] = { static_cast<Texture *>(Textures[0])->Fall ? 1.0f : 2.0f, Rt_Wave_Time(), fall->FlowV ? 1.0f : 0.0f, fall->Sign };
		c.fall[1] = { fall->CrossLo, fall->CrossHi, fall->CrossMetres, fall->FlowMetres };
		c.fall[2] = { base, fall->Hi[2], Transforms[D3DTS_TEXTURE0]._31, Transforms[D3DTS_TEXTURE0]._32 };
		if (fall->SprayFrame != uint32_t(FrameNumber) && FallPending == nullptr) {
			fall->SprayFrame = uint32_t(FrameNumber);
			DrawConstants s = c;
			s.world_view = view;
			s.motion_delta = {};
			s.motion_misc.z = s.motion_misc.w = 0.0f;
			s.vs_flags.x = (vs & (VS_FOG | VS_RANGE_FOG)) | VS_HAS_DIFFUSE;
			s.tex_gen[0] = { 0, 0, 0, 4 };
			s.tex_gen[1] = { 1, 0, 0, 2 };
			s.stage_misc[0].z = 0;
			s.particle_params = { 0.0f, 0.0f, 0.0f, 0.0f };
			FallPending = fall;
			FallPendingConstants.assign(reinterpret_cast<const uint8_t *>(&s), reinterpret_cast<const uint8_t *>(&s + 1));
			FallPendingStates.assign(std::begin(RenderStates), std::end(RenderStates));
		}
	}
	if (rock) {
		c.inverse_view = Rigid_Inverse(view);
		c.particle_sun = { SunDirection[0], SunDirection[1], SunDirection[2], SunValid ? 1.0f : 0.0f };
		memcpy(&c.fall[0], rock_data.Params, sizeof(rock_data.Params));
		if (rock_data.Params[0][0] > -1.5f) {
			c.motion_misc.w = 0.0f;		// its own fine detail instead
		}
	}
	memcpy(constants_ptr, &c, sizeof(c));

	/*
	** Record
	*/
	Begin_Rendering();
	if (!Rendering) {
		++DrawSkips[1];
		return D3D_OK;
	}
	if (GrassOn && type == D3DPT_TRIANGLELIST && StreamOffset % StreamStride == 0) {
		Grass_Record_Draw(UINT(first_vertex), num_vertices, min_index, start_index, index_count);
	}
	if (Rt_Record_Draw(type, base_vertex, min_index, num_vertices, start_index, prim_count)) {
		return D3D_OK;		// environment-map pass replaced by ray traced reflections
	}
	if (TraceMode == RhiTraceMode::SHADOW_ONLY) {
		return D3D_OK;
	}
	VertexMotionDraw = vertex_motion;
	PnDraw = welded != nullptr;
	ParticleLitDraw = particle_lit;
	RockDrawOn = rock;
	VkPipeline pipeline = Get_Pipeline(type);
	VertexMotionDraw = false;
	PnDraw = false;
	ParticleLitDraw = false;
	RockDrawOn = false;
	if (pipeline == VK_NULL_HANDLE) {
		++DrawSkips[2];
		return D3D_OK;
	}
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	VkBuffer ring = Frames[FrameIndex].Ring;
	if (pipeline != BoundPipeline) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		BoundPipeline = pipeline;
	}

	// Viewport: flip Y so D3D's clip space maps onto Vulkan's framebuffer like it does in D3D.
	GpuImage *target = Color_Target();
	const D3DVIEWPORT9 viewport = Effective_Viewport();
	VkViewport vp;
	vp.x = float(viewport.X);
	vp.y = float(viewport.Y + viewport.Height);
	vp.width = float(viewport.Width);
	vp.height = -float(viewport.Height);
	vp.minDepth = viewport.MinZ;
	vp.maxDepth = viewport.MaxZ;
	vkCmdSetViewport(cmd, 0, 1, &vp);
	VkRect2D scissor = { { 0, 0 }, { target->Width, target->Height } };
	vkCmdSetScissor(cmd, 0, 1, &scissor);

	const DWORD cull = Debug_Draw() ? D3DCULL_NONE : RenderStates[D3DRS_CULLMODE];
	vkCmdSetCullMode(cmd, cull == D3DCULL_CCW ? VK_CULL_MODE_BACK_BIT : cull == D3DCULL_CW ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE);
	vkCmdSetFrontFace(cmd, VK_FRONT_FACE_CLOCKWISE);

	const bool has_depth = DepthStencil != nullptr;
	vkCmdSetDepthTestEnable(cmd, !Debug_Draw() && has_depth && RenderStates[D3DRS_ZENABLE] != D3DZB_FALSE);
	vkCmdSetDepthWriteEnable(cmd, has_depth && RenderStates[D3DRS_ZWRITEENABLE] != 0);
	vkCmdSetDepthCompareOp(cmd, Compare_Op(RenderStates[D3DRS_ZFUNC]));
	const float bias = As_Float(RenderStates[D3DRS_DEPTHBIAS]);
	const float slope = As_Float(RenderStates[D3DRS_SLOPESCALEDEPTHBIAS]);
	vkCmdSetDepthBiasEnable(cmd, bias != 0.0f || slope != 0.0f);
	// D3D9's bias is in normalized depth; Vulkan's constant factor is in units of the format's
	// minimum resolvable difference (2^-bits for UNORM; float formats approximated with 2^-23).
	float bias_scale = 16777216.0f;
	if (DepthStencil) {
		const VkFormat depth_format = Depth_Target()->Format;
		if (depth_format == VK_FORMAT_D16_UNORM || depth_format == VK_FORMAT_D16_UNORM_S8_UINT) {
			bias_scale = 65536.0f;
		} else if (depth_format == VK_FORMAT_D32_SFLOAT || depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
			bias_scale = 8388608.0f;
		}
	}
	vkCmdSetDepthBias(cmd, bias * bias_scale, 0.0f, slope);

	const bool stencil = has_depth && RenderStates[D3DRS_STENCILENABLE] != 0;
	vkCmdSetStencilTestEnable(cmd, stencil);
	if (stencil) {
		vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, Stencil_Op(RenderStates[D3DRS_STENCILFAIL]),
			Stencil_Op(RenderStates[D3DRS_STENCILPASS]), Stencil_Op(RenderStates[D3DRS_STENCILZFAIL]), Compare_Op(RenderStates[D3DRS_STENCILFUNC]));
		vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, RenderStates[D3DRS_STENCILMASK]);
		vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, RenderStates[D3DRS_STENCILWRITEMASK]);
		vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, RenderStates[D3DRS_STENCILREF]);
	}
	const Vec4 blend_factor = To_Vec4(D3DCOLOR(RenderStates[D3DRS_BLENDFACTOR]));
	const float blend_constants[4] = { blend_factor.x, blend_factor.y, blend_factor.z, blend_factor.w };
	vkCmdSetBlendConstants(cmd, blend_constants);

	// Descriptors
	VkDescriptorBufferInfo constants_info = { ring, constants_offset, sizeof(DrawConstants) };
	VkDescriptorImageInfo image_infos[2];
	for (int stage = 0; stage < 2; ++stage) {
		Texture *texture = static_cast<Texture *>(Textures[stage]);
		GpuImage *image = texture ? texture->Get_Gpu_Image() : nullptr;
		const bool usable = image && image->View != VK_NULL_HANDLE;
		image_infos[stage].imageView = usable ? image->View : DummyTexture.View;
		image_infos[stage].sampler = Get_Sampler(stage);
		image_infos[stage].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	}
	if (tib_soil != nullptr && tib_soil->View != VK_NULL_HANDLE) {
		image_infos[1] = { Get_Sampler(0), tib_soil->View, VK_IMAGE_LAYOUT_GENERAL };
	}
	if (sky_draw == 2) {
		image_infos[1] = { RtTextureSampler, CloudNoise.View, VK_IMAGE_LAYOUT_GENERAL };
	}
	VkDescriptorImageInfo normal_info = { Get_Sampler(0), DrawNormalMap != nullptr && DrawNormalMap->View != VK_NULL_HANDLE ? DrawNormalMap->View : FlatNormal.View, VK_IMAGE_LAYOUT_GENERAL };
	if (tib_map) {
		normal_info = { PointClamp, TibMap.View, VK_IMAGE_LAYOUT_GENERAL };
	}
	if (rock) {
		normal_info = { Get_Sampler(0), Rock_Map()->View, VK_IMAGE_LAYOUT_GENERAL };
	}
	VkDescriptorImageInfo particle_depth_info = { PointClamp, particle_kind != 0 || fall != nullptr ? ParticleDepth.View : DummyTexture.View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet writes[5] = {};
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &constants_info, nullptr };
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image_infos[0], nullptr, nullptr };
	writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image_infos[1], nullptr, nullptr };
	writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &normal_info, nullptr, nullptr };
	writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &particle_depth_info, nullptr, nullptr };
	const VkPipelineLayout draw_layout = particle_lit ? ParticlePipelineLayout : PipelineLayout;
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, 0, 5, writes);
	if (particle_lit) {
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ParticlePipelineLayout, 1, 1, &ParticleSets[FrameIndex], 0, nullptr);
	}

	const VkBuffer vertex_buffers[4] = { ring, DefaultAttributes, vertex_motion ? ring : DefaultAttributes, ring };
	const VkDeviceSize vertex_offsets[4] = { vertex_offset, 0, vertex_motion ? motion_offset : 0, welded_offset };
	vkCmdBindVertexBuffers(cmd, 0, welded || rock ? 4 : (vertex_motion ? 3 : 2), vertex_buffers, vertex_offsets);
	vkCmdBindIndexBuffer(cmd, ring, index_offset, index_size == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
	// Ring vertex 0 is buffer vertex (base_vertex + min_index); index i addresses base_vertex + i.
	vkCmdDrawIndexed(cmd, index_count, 1, 0, -int32_t(min_index), 0);
	return D3D_OK;
}

/*
** The foam on the pool and the mist of the waterfall drawn last (see FallPending), with its blend and depth states.
*/
void Device::Fall_Draw_Spray(void)
{
	FallMesh *fall = FallPending;
	FallPending = nullptr;
	if (fall == nullptr || !World_Redirect() || !HaveWorldCamera || DepthStencil == nullptr || ParticleDepthFrame != FrameNumber) {
		return;
	}
	size_t foam_vertices = 0;
	Fall_Build_Spray(*fall, FallSpray, foam_vertices);
	if (FallSpray.empty()) {
		return;
	}
	VkDeviceSize vertex_offset, constants_offset[2];
	uint8_t *vertices = Allocate_Ring(FallSpray.size() * sizeof(FallVertex), 16, vertex_offset);
	uint8_t *constants[2] = { Allocate_Ring(sizeof(DrawConstants), UniformAlignment, constants_offset[0]),
		Allocate_Ring(sizeof(DrawConstants), UniformAlignment, constants_offset[1]) };
	if (!vertices || !constants[0] || !constants[1]) {
		return;
	}
	memcpy(vertices, FallSpray.data(), FallSpray.size() * sizeof(FallVertex));
	DrawConstants c;
	memcpy(&c, FallPendingConstants.data(), sizeof(c));
	for (int part = 0; part < 2; ++part) {
		c.fall[0].x = part == 0 ? 4.0f : 3.0f;		// foam, mist (ffp_common.glsl)
		memcpy(constants[part], &c, sizeof(c));
	}

	DWORD states[sizeof(RenderStates) / sizeof(RenderStates[0])];
	memcpy(states, RenderStates, sizeof(states));
	memcpy(RenderStates, FallPendingStates.data(), sizeof(states));
	const auto fvf = FVF;
	const auto stride = StreamStride;
	const bool layer = SurfaceLayerDraw;
	FVF = D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0);
	StreamStride = sizeof(FallVertex);
	SurfaceLayerDraw = false;
	Begin_Rendering();
	VkPipeline pipeline = Rendering ? Get_Pipeline(D3DPT_TRIANGLELIST) : VK_NULL_HANDLE;
	const DWORD depth_func = RenderStates[D3DRS_ZFUNC];
	memcpy(RenderStates, states, sizeof(states));
	FVF = fvf;
	StreamStride = stride;
	SurfaceLayerDraw = layer;
	if (pipeline == VK_NULL_HANDLE) {
		return;
	}
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	VkBuffer ring = Frames[FrameIndex].Ring;
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	BoundPipeline = pipeline;
	const GpuImage *target = Color_Target();
	const VkViewport vp = { 0.0f, float(target->Height), float(target->Width), -float(target->Height), 0.0f, 1.0f };
	const VkRect2D scissor = { { 0, 0 }, { target->Width, target->Height } };
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &scissor);
	vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
	vkCmdSetFrontFace(cmd, VK_FRONT_FACE_CLOCKWISE);
	vkCmdSetDepthTestEnable(cmd, VK_TRUE);
	vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
	vkCmdSetDepthCompareOp(cmd, Compare_Op(depth_func));
	vkCmdSetDepthBiasEnable(cmd, VK_FALSE);
	vkCmdSetDepthBias(cmd, 0.0f, 0.0f, 0.0f);
	vkCmdSetStencilTestEnable(cmd, VK_FALSE);
	const float blend_constants[4] = {};
	vkCmdSetBlendConstants(cmd, blend_constants);

	VkDescriptorBufferInfo constants_info = { ring, 0, sizeof(DrawConstants) };
	const VkDescriptorImageInfo white = { PointClamp, DummyTexture.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo depth = { PointClamp, ParticleDepth.View, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet writes[5] = {};
	writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &constants_info, nullptr };
	for (uint32_t i = 1; i < 5; ++i) {
		writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, i, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, i == 4 ? &depth : &white, nullptr, nullptr };
	}
	const VkBuffer buffers[2] = { ring, DefaultAttributes };
	const VkDeviceSize offsets[2] = { vertex_offset, 0 };
	vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
	const uint32_t first[3] = { 0, uint32_t(foam_vertices), uint32_t(FallSpray.size()) };
	for (int part = 0; part < 2; ++part) {
		if (first[part + 1] > first[part]) {
			constants_info.offset = constants_offset[part];
			vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, PipelineLayout, 0, 5, writes);
			vkCmdDraw(cmd, first[part + 1] - first[part], 1, first[part], 0);
		}
	}
}

/*
** Smooth silhouettes: per vertex, the normals of all vertices at the same position averaged (the
** "welded" normal), and a weight that fades from 1 (all normals within ~20 degrees: a smooth surface)
** to 0 (spread beyond ~50 degrees: a hard corner, whose edges stay straight). Both sides of any edge
** see the same welded normals and weights, so the PN patches meet without cracks.
*/
const float *Device::Get_Welded_Normals(const Buffer &buffer, unsigned stride)
{
	WeldCache &cache = Welds[&buffer];
	cache.LastFrame = uint32_t(FrameNumber);
	if (cache.Id == buffer.Id && cache.Version == buffer.Version && cache.Stride == stride && !cache.Normals.empty()) {
		return cache.Normals.data();
	}
	cache.Id = buffer.Id;
	cache.Version = buffer.Version;
	cache.Stride = stride;
	const size_t count = buffer.Data.size() / stride;
	cache.Normals.assign(count * 4, 0.0f);
	if (count == 0) {
		return cache.Normals.data();
	}
	// Open-addressing table: position bits -> group.
	size_t table_size = 1;
	while (table_size < count * 2) {
		table_size <<= 1;
	}
	std::vector<uint32_t> table(table_size, UINT32_MAX);
	std::vector<uint32_t> group_of(count);
	std::vector<float> sums;		// per group: normal sum xyz, member count
	std::vector<uint32_t> first;	// per group: first vertex (position key)
	sums.reserve(count);
	const uint8_t *data = buffer.Data.data();
	auto position = [&](size_t v) { return reinterpret_cast<const uint32_t *>(data + v * stride); };
	auto normal = [&](size_t v) { return reinterpret_cast<const float *>(data + v * stride + 12); };
	for (size_t v = 0; v < count; ++v) {
		const uint32_t *p = position(v);
		uint64_t h = (uint64_t(p[0]) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(p[1]) * 0xC2B2AE3D27D4EB4Full) ^ (uint64_t(p[2]) * 0x165667B19E3779F9ull);
		h ^= h >> 29;
		size_t slot = size_t(h) & (table_size - 1);
		uint32_t group;
		for (;;) {
			const uint32_t g = table[slot];
			if (g == UINT32_MAX) {
				group = uint32_t(first.size());
				table[slot] = group;
				first.push_back(uint32_t(v));
				sums.insert(sums.end(), { 0.0f, 0.0f, 0.0f, 0.0f });
				break;
			}
			const uint32_t *q = position(first[g]);
			if (q[0] == p[0] && q[1] == p[1] && q[2] == p[2]) {
				group = g;
				break;
			}
			slot = (slot + 1) & (table_size - 1);
		}
		group_of[v] = group;
		const float *n = normal(v);
		const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (len > 1e-6f) {
			sums[group * 4 + 0] += n[0] / len;
			sums[group * 4 + 1] += n[1] / len;
			sums[group * 4 + 2] += n[2] / len;
		}
		sums[group * 4 + 3] += 1.0f;
	}
	// Average directions, then the smallest agreement of any member with it.
	const size_t groups = first.size();
	std::vector<float> agreement(groups, 1.0f);
	for (size_t g = 0; g < groups; ++g) {
		float *s = &sums[g * 4];
		const float len = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
		if (len > 1e-6f) {
			s[0] /= len; s[1] /= len; s[2] /= len;
		} else {
			s[0] = s[1] = s[2] = 0.0f;
			agreement[g] = 0.0f;
		}
	}
	for (size_t v = 0; v < count; ++v) {
		const float *s = &sums[group_of[v] * 4];
		const float *n = normal(v);
		const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		const float d = len > 1e-6f ? (n[0] * s[0] + n[1] * s[1] + n[2] * s[2]) / len : 0.0f;
		agreement[group_of[v]] = std::min(agreement[group_of[v]], d);
	}
	const float hard = 0.643f, soft = 0.940f;		// cos 50, cos 20 degrees
	for (size_t v = 0; v < count; ++v) {
		const uint32_t g = group_of[v];
		const float t = std::min(std::max((agreement[g] - hard) / (soft - hard), 0.0f), 1.0f);
		float *out = &cache.Normals[v * 4];
		out[0] = sums[g * 4 + 0];
		out[1] = sums[g * 4 + 1];
		out[2] = sums[g * 4 + 2];
		out[3] = t * t * (3.0f - 2.0f * t);
	}
	// Forget buffers not drawn for a while (their memory, and addresses that may be reused).
	if ((FrameNumber & 255) == 0) {
		for (auto it = Welds.begin(); it != Welds.end();) {
			it = (uint32_t(FrameNumber) - it->second.LastFrame > 600 && &it->second != &cache) ? Welds.erase(it) : std::next(it);
		}
	}
	return cache.Normals.data();
}

/*
** Lit particles: the particle vertex shader traces against this frame slot's TLAS (built FRAME_COUNT
** frames ago; rebuilt only after the world pass) and reads its lights and light grid (set 1).
*/
void Device::Create_Particle_Lighting(void)
{
	LitParticles = false;
	if (!SoftParticles || RtLayout == VK_NULL_HANDLE || (getenv("OPENW3D_PARTICLE_LIGHT") && atoi(getenv("OPENW3D_PARTICLE_LIGHT")) == 0)) {
		return;
	}
	const VkDescriptorSetLayoutBinding bindings[3] = {
		{ 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
		{ 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
		{ 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr },
	};
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 3;
	set_info.pBindings = bindings;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &ParticleSetLayout) != VK_SUCCESS) {
		return;
	}
	const VkDescriptorSetLayout layouts[2] = { SetLayout, ParticleSetLayout };
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 2;
	layout_info.pSetLayouts = layouts;
	if (vkCreatePipelineLayout(Dev, &layout_info, nullptr, &ParticlePipelineLayout) != VK_SUCCESS) {
		return;
	}
	const VkDescriptorPoolSize sizes[2] = {
		{ VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, FRAME_COUNT },
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * FRAME_COUNT },
	};
	VkDescriptorPoolCreateInfo pool_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = FRAME_COUNT;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = sizes;
	if (vkCreateDescriptorPool(Dev, &pool_info, nullptr, &ParticlePool) != VK_SUCCESS) {
		return;
	}
	VkDescriptorSetLayout set_layouts[FRAME_COUNT];
	for (unsigned i = 0; i < FRAME_COUNT; ++i) {
		set_layouts[i] = ParticleSetLayout;
	}
	VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = ParticlePool;
	alloc.descriptorSetCount = FRAME_COUNT;
	alloc.pSetLayouts = set_layouts;
	if (vkAllocateDescriptorSets(Dev, &alloc, ParticleSets) != VK_SUCCESS) {
		return;
	}
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = sizeof(ffp_particle_vert_spv);
	module_info.pCode = ffp_particle_vert_spv;
	if (vkCreateShaderModule(Dev, &module_info, nullptr, &ParticleVertexShader) != VK_SUCCESS) {
		return;
	}
	LitParticles = true;
}

void Device::Destroy_Particle_Lighting(void)
{
	if (ParticleVertexShader) vkDestroyShaderModule(Dev, ParticleVertexShader, nullptr);
	if (ParticlePool) vkDestroyDescriptorPool(Dev, ParticlePool, nullptr);
	if (ParticlePipelineLayout) vkDestroyPipelineLayout(Dev, ParticlePipelineLayout, nullptr);
	if (ParticleSetLayout) vkDestroyDescriptorSetLayout(Dev, ParticleSetLayout, nullptr);
	ParticleVertexShader = VK_NULL_HANDLE;
	ParticlePool = VK_NULL_HANDLE;
	ParticlePipelineLayout = VK_NULL_HANDLE;
	ParticleSetLayout = VK_NULL_HANDLE;
	for (unsigned i = 0; i < FRAME_COUNT; ++i) {
		ParticleSets[i] = VK_NULL_HANDLE;
		ParticleSetValid[i] = false;
	}
	LitParticles = false;
}

} // namespace vkrhi
