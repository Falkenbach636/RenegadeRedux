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
** Names for the geometry of static draws that follow what is drawn, not where it lies.
**
** The mesh renderer packs many meshes into shared vertex and index buffers and locks them again whenever a mesh
** joins (a new object comes into view, a level loads its parts). Every lock is a new version of the whole buffer,
** so caches keyed by buffer and version took all other meshes in it for new geometry too: the ray traced scene
** built them again and, as instances stay for 600 frames, held up to 18 copies of the same walls and rocks at
** the same place (M01's intro: 462 instances, 95 different ones). Each ray went through all of them.
**
** Geometry_Key hashes the vertices and the (rebased) indices of the draw once per buffer version.
*/

#include "vk_device.h"

#include <cstring>

namespace vkrhi {

namespace {

const uint32_t GEOMETRY_KEEP_FRAMES = 600;

uint64_t Mix(uint64_t h, uint64_t v)
{
	h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
	return h * 0xFF51AFD7ED558CCDull;
}

} // namespace

// 'vertex_begin' in bytes from the start of the vertex buffer. The draw's ranges have been checked by the caller.
uint64_t Device::Geometry_Key(size_t vertex_begin, UINT num_vertices, UINT min_index, UINT start_index, UINT index_count)
{
	const Buffer &vertices = Stream->Storage, &indices = Indices->Storage;
	const bool wide = Indices->Desc.Format == D3DFMT_INDEX32;
	uint64_t place = Mix(Mix(vertices.Id, vertices.Version), Mix(indices.Id, indices.Version));
	place = Mix(Mix(place, (uint64_t(vertex_begin) << 24) ^ num_vertices), (uint64_t(start_index) << 32) | index_count);
	place = Mix(place, (uint64_t(StreamStride) << 32) | min_index);
	if (GeometryNames.size() > 50000) {
		GeometryNames.clear();		// (without ray tracing nobody calls Forget_Old_Geometry)
	}
	GeometryName &name = GeometryNames[place];
	name.LastFrame = RtFrameCounter;
	if (name.Key != 0) {
		return name.Key;
	}
	uint64_t h = Mix((uint64_t(num_vertices) << 32) | index_count, StreamStride);
	const uint8_t *data = vertices.Data.data() + vertex_begin;
	const size_t bytes = size_t(num_vertices) * StreamStride;
	size_t at = 0;
	for (; at + 8 <= bytes; at += 8) {
		uint64_t v;
		memcpy(&v, data + at, 8);
		h = Mix(h, v);
	}
	if (at < bytes) {
		uint64_t v = 0;
		memcpy(&v, data + at, bytes - at);
		h = Mix(h, v);
	}
	const uint8_t *from = indices.Data.data() + size_t(start_index) * (wide ? 4 : 2);
	for (UINT i = 0; i < index_count; ++i) {
		uint32_t value = 0;
		if (wide) {
			memcpy(&value, from + size_t(i) * 4, 4);
		} else {
			uint16_t narrow;
			memcpy(&narrow, from + size_t(i) * 2, 2);
			value = narrow;
		}
		h = Mix(h, value - min_index);
	}
	name.Key = h != 0 ? h : 1;
	return name.Key;
}

void Device::Forget_Old_Geometry(void)
{
	for (auto it = GeometryNames.begin(); it != GeometryNames.end();) {
		it = RtFrameCounter - it->second.LastFrame > GEOMETRY_KEEP_FRAMES ? GeometryNames.erase(it) : std::next(it);
	}
}

} // namespace vkrhi
