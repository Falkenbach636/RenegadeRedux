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
** Natural rock (part of "Bump maps"; OPENW3D_ROCKS=0 turns it off, OPENW3D_ROCK_DEPTH scales the relief): the cliffs,
** mountains and cave walls of the prelit levels are drawn with ffp.frag compiled with ROCK (rock.glsl). Their pictures are
** stretched over 15 to 60 metres; the shader keeps their colour and large shapes and adds, by the place in the world, the
** same picture at a natural size and a relief with parallax (vk_rockmap.cpp computes it in the background at startup).
**   - Rock_Kind: which pictures are rock (by file name), how bedded it is and whether snow lies on it;
**   - Rock_Draw: is the current draw such a surface, or soil blended over one (its edge then follows the relief);
**   - with ray tracing the relief's normal goes out in the motion target (rgb, a = 2 + lit by the sun) and
**     rt_relight.comp and rt_dynlight.comp light it; without, the shader lights it itself.
** The geometry stays as it is: rays, shadows, reflections and collision see the flat triangles and the level's picture.
*/

#include "vk_device.h"
#include "vk_rockmap.h"
#include "ffp_rock_frag.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>

namespace vkrhi {

const unsigned ROCK_MAP_SIZE = 2048;		// rock.glsl ROCK_TEXELS

struct RockState
{
	std::future<std::vector<std::vector<uint16_t>>> Making;
	GpuImage Map;
	VkShaderModule Shader = VK_NULL_HANDLE;
	float Depth = 1.0f;
	bool Failed = false;
	// Surfaces of several layers (Device::SurfaceShape): what the opaque one and the ones over it are.
	enum { BASE_ROCK = 1, BASE_OTHER = 2, SOIL_OVER = 4 };
	struct Layers { uint8_t Seen = 0; uint32_t Frame = 0; };
	std::unordered_map<uint64_t, Layers> Shapes;
	// The levels' meshes come without normals. Smooth ones, the sum of all rock triangles at a place whatever mesh they
	// belong to, only decide from which sides the relief is laid on: it then runs on over edges and from mesh to mesh.
	struct Cell { float Sum[3]; };
	std::unordered_map<uint64_t, uint32_t> CellOf;		// place (cm)
	std::vector<Cell> Cells;
	uint32_t Version = 0;		// counts added triangle lists
	struct Mesh { uint64_t Data = 0; uint32_t Version = 0; std::vector<uint32_t> Cell; std::vector<float> Normals; };
	std::unordered_map<uint64_t, Mesh> Meshes;		// by buffer and vertex range
	std::unordered_set<uint64_t> Added;				// index ranges already in the sums
};

bool Rock_Kind(const std::string &name, RockKind &kind)
{
	auto has = [&name](std::initializer_list<const char *> words) {
		return std::any_of(words.begin(), words.end(), [&name](const char *word) { return name.find(word) != std::string::npos; });
	};
	kind = RockKind();
	// Backdrops, masonry, gravel and ground that only sound like rock.
	if (has({ "bck", "djam", "cht_", "0201mountn", "cemnt", "cmnt", "cement", "rckwin", "l03_rock02", "church", "lavarck", "rocket", "rokt", "crocket", "tibgrnd", "floor" })) {
		return false;
	}
	if (!has({ "mtn", "_mnt", "snwmnt", "cliff", "rock", "rck", "cave" })) {
		return false;
	}
	kind.Rock = true;
	kind.Bedded = has({ "l10_cliff", "lv8_rock" }) ? 0.75f : has({ "botcliff" }) ? 0.65f : has({ "l05_rckwall", "l03_rock01", "bshrck", "l11_rock" }) ? 0.45f :
		has({ "cc_mnt1", "cave" }) ? 0.30f : 0.15f;
	kind.Depth = has({ "cave" }) ? 0.26f : has({ "mossrock", "lvrock", "bshrck", "grn_rck" }) ? 0.24f : 0.30f;
	kind.Snow = has({ "snw", "l02_mnt02" }) ? 1.0f : 0.0f;
	return true;
}

void Device::Create_Rock_Resources(void)
{
	const char *on = getenv("OPENW3D_ROCKS");
	if (GroundDetail <= 0.0f || (on != nullptr && atoi(on) == 0)) {
		return;
	}
	VkFormatProperties format = {};
	vkGetPhysicalDeviceFormatProperties(Ctx->Physical, VK_FORMAT_R16G16_UNORM, &format);
	if ((format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) == 0) {
		Log("Rock: no filtered 16 bit textures; off%c", 10);
		return;
	}
	Rocks = new RockState;
	const char *depth = getenv("OPENW3D_ROCK_DEPTH");
	Rocks->Depth = depth != nullptr ? std::min(std::max(float(atof(depth)), 0.0f), 3.0f) : 1.0f;
	VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	info.codeSize = sizeof(ffp_rock_frag_spv);
	info.pCode = ffp_rock_frag_spv;
	if (vkCreateShaderModule(Dev, &info, nullptr, &Rocks->Shader) != VK_SUCCESS) {
		Rocks->Shader = VK_NULL_HANDLE;
		Rocks->Failed = true;
		return;
	}
	Rocks->Making = std::async(std::launch::async, []() {
		std::vector<std::vector<uint16_t>> levels;
		Make_Rock_Relief(ROCK_MAP_SIZE, levels);
		return levels;
	});
	Log("Rock: relief of cliffs and caves on (depth %.2f)%c", Rocks->Depth, 10);
}

void Device::Destroy_Rock_Resources(void)
{
	if (Rocks == nullptr) {
		return;
	}
	if (Rocks->Making.valid()) {
		Rocks->Making.wait();
	}
	GpuImage &map = Rocks->Map;
	if (map.Image != VK_NULL_HANDLE) {
		if (map.View) vkDestroyImageView(Dev, map.View, nullptr);
		if (map.AttachmentView && map.AttachmentView != map.View) vkDestroyImageView(Dev, map.AttachmentView, nullptr);
		vmaDestroyImage(Allocator, map.Image, map.Allocation);
	}
	if (Rocks->Shader != VK_NULL_HANDLE) {
		vkDestroyShaderModule(Dev, Rocks->Shader, nullptr);
	}
	delete Rocks;
	Rocks = nullptr;
}

// Smooth normals (object space xyz, 0) of the draw's vertices.
const float *Device::Rock_Normals(size_t vertex_begin, UINT num_vertices, UINT min_index, size_t index_begin, unsigned index_size, UINT index_count)
{
	RockState &rocks = *Rocks;
	if (rocks.Cells.size() > 300000) {
		rocks.CellOf.clear();
		rocks.Cells.clear();
		rocks.Meshes.clear();
		rocks.Added.clear();
	}
	const D3DMATRIX &world = Transforms[D3DTS_WORLD];
	uint64_t key = SurfaceShape;
	RockState::Mesh &mesh = rocks.Meshes[key];
	const uint64_t data = Stream->Storage.Version + 1;
	if (mesh.Data != data || mesh.Cell.size() != num_vertices) {
		mesh.Data = data;
		mesh.Version = ~0u;
		mesh.Cell.resize(num_vertices);
		mesh.Normals.assign(size_t(num_vertices) * 4, 0.0f);
		for (UINT v = 0; v < num_vertices; ++v) {
			float p[3];
			memcpy(p, Stream->Storage.Data.data() + vertex_begin + size_t(v) * StreamStride, sizeof(p));
			uint64_t place = 0;
			for (int k = 0; k < 3; ++k) {
				const float at = p[0] * world.m[0][k] + p[1] * world.m[1][k] + p[2] * world.m[2][k] + world.m[3][k];
				place = (place << 21) | (uint64_t(int64_t(std::floor(at * 100.0f + 0.5f)) + (1 << 20)) & 0x1FFFFF);
			}
			const auto cell = rocks.CellOf.emplace(place, uint32_t(rocks.Cells.size()));
			if (cell.second) {
				rocks.Cells.push_back({ { 0.0f, 0.0f, 0.0f } });
			}
			mesh.Cell[v] = cell.first->second;
		}
	}
	const uint64_t range = (key ^ (uint64_t(index_begin) * 0x9E3779B97F4A7C15ull)) + index_count + (Indices->Storage.Id << 40);
	if (static_cast<Texture *>(Textures[0])->Rock.Rock && rocks.Added.insert(range).second) {
		++rocks.Version;
		const uint8_t *indices = Indices->Storage.Data.data() + index_begin, *vertices = Stream->Storage.Data.data() + vertex_begin;
		for (UINT i = 0; i + 2 < index_count; i += 3) {
			uint32_t corner[3] = {};
			float p[3][3];
			bool good = true;
			for (int c = 0; c < 3; ++c) {
				if (index_size == 4) {
					memcpy(&corner[c], indices + size_t(i + c) * 4, 4);
				} else {
					uint16_t index;
					memcpy(&index, indices + size_t(i + c) * 2, 2);
					corner[c] = index;
				}
				corner[c] -= min_index;
				good = good && corner[c] < num_vertices;
				if (good) {
					memcpy(p[c], vertices + size_t(corner[c]) * StreamStride, sizeof(p[c]));
				}
			}
			if (!good) {
				continue;
			}
			const float a[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] }, b[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
			const float n[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
			const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
			if (!(length > 1e-8f)) {
				continue;
			}
			const float weight = std::sqrt(length) / length;		// by the triangle's size, not its area: no single large one decides
			for (int k = 0; k < 3; ++k) {
				const float w = (n[0] * world.m[0][k] + n[1] * world.m[1][k] + n[2] * world.m[2][k]) * weight;
				for (uint32_t c : corner) {
					rocks.Cells[mesh.Cell[c]].Sum[k] += w;
				}
			}
		}
	}
	if (mesh.Version != rocks.Version) {
		mesh.Version = rocks.Version;
		for (UINT v = 0; v < num_vertices; ++v) {
			const float *sum = rocks.Cells[mesh.Cell[v]].Sum;
			const float length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
			const float scale = length > 1e-6f ? 1.0f / length : 0.0f;
			for (int k = 0; k < 3; ++k) {
				mesh.Normals[size_t(v) * 4 + k] = (sum[0] * world.m[k][0] + sum[1] * world.m[k][1] + sum[2] * world.m[k][2]) * scale;
			}
		}
	}
	return mesh.Normals.data();
}

VkShaderModule Device::Rock_Shader(void) const
{
	return Rocks->Shader;
}

// Uploads the relief, made by a thread since the start. Outside rendering.
GpuImage *Device::Rock_Map(void)
{
	RockState &rocks = *Rocks;
	if (rocks.Failed) {
		return nullptr;
	}
	if (rocks.Making.valid()) {
		const std::vector<std::vector<uint16_t>> levels = rocks.Making.get();
		rocks.Failed = !Create_Image(rocks.Map, VK_FORMAT_R16G16_UNORM, ROCK_MAP_SIZE, ROCK_MAP_SIZE, unsigned(levels.size()),
			VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
		for (unsigned level = 0; level < levels.size() && !rocks.Failed; ++level) {
			const unsigned size = ROCK_MAP_SIZE >> level;
			Upload_Level(rocks.Map, level, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(levels[level].data()), size * 4, size, size);	// (copied as it is: 4 bytes a texel)
		}
	}
	return rocks.Failed || rocks.Map.View == VK_NULL_HANDLE ? nullptr : &rocks.Map;
}

// Called before rendering begins for the draw; SurfaceShape and SurfaceLayerDraw are set.
bool Device::Rock_Draw(D3DPRIMITIVETYPE type, RockDrawData &data)
{
	data = RockDrawData();
	if (Rocks == nullptr || !World_Redirect() || !HaveWorldCamera || SurfaceShape == 0 || type != D3DPT_TRIANGLELIST ||
		DrawLighting != RhiDrawLighting::BAKED || RenderStates[D3DRS_LIGHTING] != 0 || TraceMode == RhiTraceMode::SHADOW_ONLY ||
		RenderStates[D3DRS_ALPHATESTENABLE] != 0 || (FVF & D3DFVF_POSITION_MASK) != D3DFVF_XYZ || Textures[0] == nullptr || Textures[0]->GetType() != D3DRTYPE_TEXTURE ||
		(StageStates[0][D3DTSS_TEXCOORDINDEX] >> 16) != 0 || StageStates[0][D3DTSS_COLOROP] == D3DTOP_DISABLE ||
		memcmp(&Transforms[D3DTS_VIEW], &WorldView, sizeof(D3DMATRIX)) != 0) {
		return false;
	}
	const Texture *texture = static_cast<Texture *>(Textures[0]);
	const RockKind &kind = texture->Rock;
	const bool blended = RenderStates[D3DRS_ALPHABLENDENABLE] != 0;
	if (!blended && RenderStates[D3DRS_ZWRITEENABLE] == 0) {
		return false;
	}
	if (Rocks->Shapes.size() > 20000) {
		Rocks->Shapes.clear();
	}
	RockState::Layers &layers = Rocks->Shapes[SurfaceShape];
	const bool by_alpha = blended && SurfaceLayerDraw && RenderStates[D3DRS_SRCBLEND] == D3DBLEND_SRCALPHA && RenderStates[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA;
	bool cover = false, other_base = false;
	if (!blended) {
		layers.Seen |= kind.Rock ? RockState::BASE_ROCK : RockState::BASE_OTHER;
	} else {
		if (!by_alpha) {
			return false;
		}
		const bool on_rock = (layers.Seen & RockState::BASE_ROCK) != 0;
		other_base = (layers.Seen & RockState::BASE_OTHER) != 0;
		if (!kind.Rock && on_rock) {
			layers.Seen |= RockState::SOIL_OVER;
			cover = !other_base && !texture->Cracked && !texture->Tiberium && !texture->Crystal && !texture->Water && !texture->Fall && !texture->Creek;
		}
	}
	if ((!kind.Rock && !cover) || Rock_Map() == nullptr) {
		return false;
	}
	const bool lit_later = RtTlasValid && Rt_Relight_On() && RtRelightBump > 0.0f && Object_Motion_Attached() && !other_base && (blended || Writes_Object_Motion());
	data.Params[0][0] = cover ? -2.0f : -1.0f;
	data.Params[0][1] = lit_later ? 1.0f : 0.0f;
	data.Params[0][2] = kind.Bedded;
	data.Params[0][3] = (cover ? 0.3f : kind.Depth) * Rocks->Depth;
	data.Params[1][0] = kind.Snow;
	data.Params[1][1] = !blended && (layers.Seen & RockState::SOIL_OVER) ? 1.0f : 0.0f;
	data.Params[1][2] = other_base ? 1.0f : 0.0f;
	return true;
}

} // namespace vkrhi
