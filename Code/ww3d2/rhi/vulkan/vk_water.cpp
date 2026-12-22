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
** Water (rt_water.comp, --water / OPENW3D_WATER): waves, ray traced reflection and refraction, shore
** foam and sun glints on the surfaces the scene flags as water (RT_REFLECT_WATER: large flat planes with
** animated texture coordinates). Runs before the reflection pass, which then leaves water alone.
** Waterfalls (the blended, scrolling sheets with a waterfall or steep creek texture) are not flat water: ffp.frag
** shades them as falling streaks and foam. This file finds out where such a mesh falls, how wide it is and where
** it meets the pool or the ground (Fall_Find, Fall_Test_Ground), and makes the mist and foam there (Fall_Build_Spray).
** OPENW3D_FALLS=0 turns that off, OPENW3D_FALL_LOG=1 logs what is found. OPENW3D_WATER_WAVES scales the wave slopes (1), OPENW3D_WATER_CLARITY is how deep one sees (m, 4).
*/

#include "vk_device.h"
#include "rt_water_comp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

bool Device::Create_Water_Pipeline(void)
{
	RtWaterPipeline = VK_NULL_HANDLE;
	if (RtLayout == VK_NULL_HANDLE) {
		return false;
	}
	RtWaterPipeline = Rt_Compute_Pipeline(Dev, RtLayout, rt_water_comp_spv, sizeof(rt_water_comp_spv));
	if (RtWaterPipeline == VK_NULL_HANDLE) {
		Log("RT: water pipeline creation failed%c", 10);
		return false;
	}
	Log("RT: water (waves %.2f, clarity %.1f m)%c", WaterWaves, WaterClarity, 10);
	return true;
}

void Device::Destroy_Water_Pipeline(void)
{
	if (RtWaterPipeline != VK_NULL_HANDLE) {
		vkDestroyPipeline(Dev, RtWaterPipeline, nullptr);
		RtWaterPipeline = VK_NULL_HANDLE;
	}
}

float Device::Rt_Wave_Time(void) const
{
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return float(std::fmod(std::chrono::duration<double>(clock::now() - start).count(), 3600.0));
}

namespace {

struct Vec
{
	float x, y, z;
	Vec operator+(const Vec &o) const { return { x + o.x, y + o.y, z + o.z }; }
	Vec operator-(const Vec &o) const { return { x - o.x, y - o.y, z - o.z }; }
	Vec operator*(float s) const { return { x * s, y * s, z * s }; }
};
float Dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(const Vec &a, const Vec &b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }

float Random(uint32_t x)
{
	x ^= x >> 16; x *= 0x7feb352du;
	x ^= x >> 15; x *= 0x846ca68bu;
	x ^= x >> 16;
	return float(x & 0xFFFFFF) / 16777216.0f;
}

const float FALL_LINE_AT[5] = { 0.12f, 0.31f, 0.5f, 0.69f, 0.88f };		// across the sheet

}

static_assert(sizeof(FALL_LINE_AT) / sizeof(float) == 5, "Device::FALL_LINES");

static Vec Fall_Position(const Device::FallGeometry &g, size_t v)
{
	float p[3];
	memcpy(p, g.Vertices + v * g.Stride, 12);
	const D3DMATRIX &m = *g.World;
	return { p[0] * m._11 + p[1] * m._21 + p[2] * m._31 + m._41, p[0] * m._12 + p[1] * m._22 + p[2] * m._32 + m._42,
		p[0] * m._13 + p[1] * m._23 + p[2] * m._33 + m._43 };
}

static bool Fall_Triangle(const Device::FallGeometry &g, size_t t, size_t v[3])
{
	for (size_t k = 0; k < 3; ++k) {
		const uint32_t value = g.IndexSize == 4 ? reinterpret_cast<const uint32_t *>(g.Indices)[t * 3 + k] : reinterpret_cast<const uint16_t *>(g.Indices)[t * 3 + k];
		if (value < g.MinIndex || value - g.MinIndex >= g.Count) {
			return false;
		}
		v[k] = value - g.MinIndex;
	}
	return true;
}

/*
** The waterfall a sheet draw belongs to. The sorting renderer draws such meshes in pieces that change with the view, so
** the pieces are collected (by place) and the whole is measured again whenever a new triangle turns up.
*/
Device::FallMesh *Device::Fall_Find(const FallGeometry &g, bool creek)
{
	if (g.Uv < 0) {
		return nullptr;
	}
	float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
	std::vector<float> triangles;		// of a creek only the slopes: the flat stretches keep the ordinary look (ffp.frag)
	size_t v[3];
	for (size_t t = 0; t < g.IndexCount / 3; ++t) {
		if (!Fall_Triangle(g, t, v)) {
			continue;
		}
		const Vec a = Fall_Position(g, v[0]);
		const Vec n = Cross(Fall_Position(g, v[1]) - a, Fall_Position(g, v[2]) - a);
		const bool flat = creek && std::fabs(n.z) > 0.87f * std::sqrt(Dot(n, n));
		for (size_t k = 0; k < 3; ++k) {
			const Vec p = Fall_Position(g, v[k]);
			float uv[2];
			memcpy(uv, g.Vertices + v[k] * g.Stride + g.Uv, 8);
			float color = 0.0f;
			if (g.Color >= 0) {
				memcpy(&color, g.Vertices + v[k] * g.Stride + g.Color, 4);
			}
			const float at[3] = { p.x, p.y, p.z };
			for (int axis = 0; axis < 3; ++axis) {
				if (!std::isfinite(at[axis]) || std::fabs(at[axis]) > 1e6f || !std::isfinite(uv[axis & 1])) {
					return nullptr;
				}
				lo[axis] = std::min(lo[axis], at[axis]);
				hi[axis] = std::max(hi[axis], at[axis]);
			}
			if (flat) {
				continue;
			}
			triangles.insert(triangles.end(), { p.x, p.y, p.z, uv[0], uv[1] });
			triangles.emplace_back();
			memcpy(&triangles.back(), &color, 4);		// raw D3DCOLOR bits
		}
	}
	auto overlaps = [creek](const FallMesh &entry, const float *low, const float *high, float margin) {
		bool close = entry.Creek == creek;
		for (int axis = 0; axis < 3; ++axis) {
			close = close && low[axis] <= entry.Hi[axis] + margin && high[axis] >= entry.Lo[axis] - margin;
		}
		return close;
	};
	std::vector<FallMesh *> grown;
	FallMesh *last = nullptr;
	for (size_t t = 0; t + FALL_TRIANGLE <= triangles.size(); t += FALL_TRIANGLE) {
		const float *f = &triangles[t];
		float low[3], high[3];
		uint64_t key = 0;		// by its corners, whatever their order, to the centimetre
		for (int axis = 0; axis < 3; ++axis) {
			low[axis] = std::min(f[axis], std::min(f[6 + axis], f[12 + axis]));
			high[axis] = std::max(f[axis], std::max(f[6 + axis], f[12 + axis]));
		}
		for (size_t k = 0; k < 3; ++k) {
			uint64_t corner = 1469598103934665603ull;
			for (int axis = 0; axis < 3; ++axis) {
				corner = (corner ^ uint64_t(int64_t(std::lround(f[k * 6 + axis] * 100.0f)))) * 1099511628211ull;
			}
			key += corner ^ (corner >> 31);
		}
		const float margin = creek ? 2.0f : 12.0f;		// a fall is one sheet, whichever of its pieces comes first
		if (last == nullptr || !overlaps(*last, low, high, margin)) {
			last = nullptr;
			for (FallMesh &entry : Falls) {
				if (overlaps(entry, low, high, margin) && (last == nullptr || entry.Triangles.size() > last->Triangles.size())) {
					last = &entry;
				}
			}
		}
		if (last == nullptr) {
			Falls.emplace_back();
			last = &Falls.back();
			last->Creek = creek;
			memcpy(last->Lo, low, sizeof(low));
			memcpy(last->Hi, high, sizeof(high));
		}
		if (last->Known.size() < 4096 && last->Known.insert(key).second) {
			last->Triangles.insert(last->Triangles.end(), f, f + FALL_TRIANGLE);
			for (int axis = 0; axis < 3; ++axis) {
				last->Lo[axis] = std::min(last->Lo[axis], low[axis]);
				last->Hi[axis] = std::max(last->Hi[axis], high[axis]);
			}
			if (std::find(grown.begin(), grown.end(), last) == grown.end()) {
				grown.push_back(last);
			}
		}
	}
	for (FallMesh *entry : grown) {
		Fall_Measure(*entry);
	}
	// The piece's fall: the largest it touches (a piece of creek can be flat and still belong to a slope's edge).
	FallMesh *fall = nullptr;
	for (FallMesh &entry : Falls) {
		if (overlaps(entry, lo, hi, 0.3f) && (fall == nullptr || entry.Triangles.size() > fall->Triangles.size())) {
			fall = &entry;
		}
	}
	if (fall != nullptr) {
		fall->LastFrame = uint32_t(FrameNumber);
	}
	return fall;
}

/*
** Which texture axis runs downhill, the size of the sheet, and the lines down it along which Fall_Test_Ground looks
** for the pool.
*/
void Device::Fall_Measure(FallMesh &fall)
{
	const bool creek = fall.Creek;
	const size_t triangles = fall.Triangles.size() / FALL_TRIANGLE, count_points = triangles * 3;
	std::vector<Vec> points(count_points);
	std::vector<float> uvs(count_points * 2);
	std::vector<uint32_t> colors_raw(count_points);
	for (size_t i = 0; i < count_points; ++i) {
		const float *f = &fall.Triangles[i * 6];
		points[i] = { f[0], f[1], f[2] };
		uvs[i * 2] = f[3];
		uvs[i * 2 + 1] = f[4];
		memcpy(&colors_raw[i], f + 5, 4);
	}
	fall.Lines.clear();
	fall.Tested.clear();
	fall.WaterTests = 0;
	for (unsigned i = 0; i < FALL_LINES; ++i) {
		fall.Found[i] = false;
		fall.Quality[i] = 0;
	}
	// Per texture axis: its change per metre downhill and across, over the steep triangles.
	float area = 0.0f, steep = 0.0f, down_rate[2] = {}, across_rate[2] = {}, outward[2] = {};
	for (size_t t = 0; t < triangles; ++t) {
		const size_t v[3] = { t * 3, t * 3 + 1, t * 3 + 2 };
		const Vec e1 = points[v[1]] - points[v[0]], e2 = points[v[2]] - points[v[0]];
		Vec n = Cross(e1, e2);
		const float length = std::sqrt(Dot(n, n));
		if (length < 1e-6f) {
			continue;
		}
		n = n * (1.0f / length);
		area += length;
		if (std::fabs(n.z) > 0.8f) {
			continue;
		}
		steep += length;
		Vec down = Vec{ 0.0f, 0.0f, -1.0f } + n * n.z;
		down = down * (1.0f / std::sqrt(std::max(Dot(down, down), 1e-9f)));
		const Vec across = Cross(n, down);
		const Vec r1 = Cross(e2, n), r2 = Cross(n, e1);		// gradient = (d1 r1 + d2 r2) / length
		for (int axis = 0; axis < 2; ++axis) {
			const float d1 = uvs[v[1] * 2 + axis] - uvs[v[0] * 2 + axis], d2 = uvs[v[2] * 2 + axis] - uvs[v[0] * 2 + axis];
			const Vec gradient = (r1 * d1 + r2 * d2) * (1.0f / length);
			down_rate[axis] += Dot(gradient, down) * length;
			across_rate[axis] += std::fabs(Dot(gradient, across)) * length;
		}
		outward[0] += down.x * length;
		outward[1] += down.y * length;
	}
	if (steep > 0.0f) {
		fall.Steep = !creek || steep > 25.0f;		// twice the area
		fall.FlowV = std::fabs(down_rate[1]) >= std::fabs(down_rate[0]);
		const int flow = fall.FlowV ? 1 : 0, cross = 1 - flow;
		fall.Sign = down_rate[flow] >= 0.0f ? 1.0f : -1.0f;
		fall.FlowMetres = std::min(std::max(steep / std::max(std::fabs(down_rate[flow]), 1e-6f), 0.5f), 100.0f);
		fall.CrossMetres = std::min(std::max(steep / std::max(across_rate[cross], 1e-6f), 0.5f), 100.0f);
		fall.CrossLo = 1e30f;
		fall.CrossHi = -1e30f;
		for (size_t i = 0; i < count_points; ++i) {
			fall.CrossLo = std::min(fall.CrossLo, uvs[size_t(i) * 2 + cross]);
			fall.CrossHi = std::max(fall.CrossHi, uvs[size_t(i) * 2 + cross]);
		}
		const float o = std::sqrt(outward[0] * outward[0] + outward[1] * outward[1]);
		if (o > 1e-6f) {
			fall.Outward[0] = outward[0] / o;
			fall.Outward[1] = outward[1] / o;
		}
		for (unsigned line = 0; line < FALL_LINES; ++line) {
			const float at = fall.CrossLo + (fall.CrossHi - fall.CrossLo) * FALL_LINE_AT[line];
			Vec lowest = { 0.0f, 0.0f, 1e30f };
			for (size_t t = 0; t < triangles; ++t) {
				const size_t v[3] = { t * 3, t * 3 + 1, t * 3 + 2 };
				Vec ends[3];
				int count = 0;
				for (int k = 0; k < 3; ++k) {
					const size_t a = v[k], b = v[(k + 1) % 3];
					const float ca = uvs[a * 2 + cross] - at, cb = uvs[b * 2 + cross] - at;
					if ((ca < 0.0f) != (cb < 0.0f)) {
						ends[count++] = points[a] + (points[b] - points[a]) * (ca / (ca - cb));
					}
				}
				if (count == 2) {
					const Vec &low = ends[0].z < ends[1].z ? ends[0] : ends[1];
					if (low.z < lowest.z) {
						lowest = low;
					}
					if (creek && (!fall.Found[line] || low.z < fall.Base[line][2])) {		// runs out into more creek
						fall.Found[line] = fall.FoundWater[line] = true;
						fall.Quality[line] = 1;
						fall.Base[line][0] = low.x;
						fall.Base[line][1] = low.y;
						fall.Base[line][2] = low.z;
					}
					fall.Lines.insert(fall.Lines.end(), { ends[0].x, ends[0].y, ends[0].z, ends[1].x, ends[1].y, ends[1].z, float(line) });
				}
			}
			if (lowest.z < 1e29f) {		// some sheets end a little above the ground
				fall.Lines.insert(fall.Lines.end(), { lowest.x, lowest.y, lowest.z, lowest.x, lowest.y, lowest.z - 1.5f, float(line) });
			}
		}
		// The bake darkens vertices under the ground: the lower part's middle half.
		{
			std::vector<std::pair<int, uint32_t>> colors;
			for (size_t i = 0; i < count_points; ++i) {
				const uint32_t color = colors_raw[i];
				if (points[i].z < fall.Lo[2] + 0.7f * (fall.Hi[2] - fall.Lo[2])) {
					colors.push_back({ int((color >> 16) & 255) + int((color >> 8) & 255) + int(color & 255), color });
				}
			}
			std::sort(colors.begin(), colors.end());
			float sum[3] = {};
			const size_t first = colors.size() / 4, last = std::max(first + 1, colors.size() * 3 / 4);
			for (size_t i = first; i < last && i < colors.size(); ++i) {
				sum[0] += float((colors[i].second >> 16) & 255);
				sum[1] += float((colors[i].second >> 8) & 255);
				sum[2] += float(colors[i].second & 255);
			}
			for (int k = 0; k < 3 && !colors.empty(); ++k) {
				fall.Light[k] = sum[k] / (255.0f * float(last - first));
			}
		}
	}
	if (getenv("OPENW3D_FALL_LOG") != nullptr) {
		Log("waterfall: %s %zu triangles, steep %.2f of %.0f m2, z %.1f..%.1f at %.1f %.1f, flows along %s%s, %.1f m wide (%.1f / %.1f m per unit), outward %.2f %.2f, light %.2f %.2f %.2f%c",
			creek ? "creek" : "fall", triangles, area > 0.0f ? steep / area : 0.0f, area * 0.5f, fall.Lo[2], fall.Hi[2], 0.5f * (fall.Lo[0] + fall.Hi[0]), 0.5f * (fall.Lo[1] + fall.Hi[1]),
			fall.Sign > 0.0f ? "+" : "-", fall.FlowV ? "v" : "u", (fall.CrossHi - fall.CrossLo) * fall.CrossMetres, fall.CrossMetres, fall.FlowMetres,
			fall.Outward[0], fall.Outward[1], fall.Light[0], fall.Light[1], fall.Light[2], 10);
	}
}

/*
** Where the lines down the known waterfalls meet the triangles of another level draw (each pair once): the highest
** crossing in the lower part is the surface the water lands on.
*/
void Device::Fall_Test_Ground(uint64_t key, const FallGeometry &g, bool water)
{
	std::vector<Vec> points;
	for (FallMesh &fall : Falls) {
		if (!fall.Steep || !fall.Moving || uint32_t(FrameNumber) - fall.LastFrame > 2 ||
			(fall.Creek && !water) ||		// the rocks in a creek are not where it ends
			(key != 0 ? !fall.Tested.insert(key).second : fall.WaterTests >= 200)) {
			continue;
		}
		fall.WaterTests += key == 0 ? 1 : 0;
		if (points.empty()) {
			points.resize(g.Count);
			for (UINT v = 0; v < g.Count; ++v) {
				points[v] = Fall_Position(g, v);
			}
		}
		const float top = fall.Lo[2] + 0.6f * (fall.Hi[2] - fall.Lo[2]);
		size_t v[3];
		for (size_t t = 0; t < g.IndexCount / 3; ++t) {
			if (!Fall_Triangle(g, t, v)) {
				continue;
			}
			const Vec &a = points[v[0]], &b = points[v[1]], &c = points[v[2]];
			if (std::max(a.x, std::max(b.x, c.x)) < fall.Lo[0] - 1.5f || std::min(a.x, std::min(b.x, c.x)) > fall.Hi[0] + 1.5f ||
				std::max(a.y, std::max(b.y, c.y)) < fall.Lo[1] - 1.5f || std::min(a.y, std::min(b.y, c.y)) > fall.Hi[1] + 1.5f ||
				std::max(a.z, std::max(b.z, c.z)) < fall.Lo[2] - 1.5f || std::min(a.z, std::min(b.z, c.z)) > top) {
				continue;
			}
			const Vec n = Cross(b - a, c - a);
			const float length = std::sqrt(Dot(n, n));
			if (length < 1e-6f || std::fabs(n.z) < 0.7f * length) {
				continue;	// a wall beside the fall, not what it lands on
			}
			for (size_t s = 0; s < fall.Lines.size() * 2; s += 7) {
				const bool front = s >= fall.Lines.size();		// ground that ends just in front of the sheet
				const float *f = &fall.Lines[s % fall.Lines.size()];
				const Vec ahead = { front ? fall.Outward[0] * 1.2f : 0.0f, front ? fall.Outward[1] * 1.2f : 0.0f, 0.0f };
				const Vec p = Vec{ f[0], f[1], f[2] } + ahead, q = Vec{ f[3], f[4], f[5] } + ahead;
				const float dp = Dot(p - a, n), dq = Dot(q - a, n);
				if ((dp < 0.0f) == (dq < 0.0f)) {
					continue;
				}
				const Vec hit = p + (q - p) * (dp / (dp - dq));
				if (hit.z > top || Dot(Cross(b - a, hit - a), n) < 0.0f || Dot(Cross(c - b, hit - b), n) < 0.0f || Dot(Cross(a - c, hit - c), n) < 0.0f) {
					continue;
				}
				const unsigned line = unsigned(f[6]);
				const int quality = front ? 2 : 3;
				// The highest, but the pool rather than the stones around it.
				const float prefer = water == fall.FoundWater[line] ? 0.0f : water ? 2.5f : -2.5f;
				if (!fall.Found[line] || quality > fall.Quality[line] || (quality == fall.Quality[line] && hit.z + prefer > fall.Base[line][2])) {
					fall.Quality[line] = quality;
					fall.Found[line] = true;
					fall.FoundWater[line] = water;
					fall.Base[line][0] = hit.x;
					fall.Base[line][1] = hit.y;
					fall.Base[line][2] = hit.z;
					if (getenv("OPENW3D_FALL_LOG") != nullptr) {
						Log("waterfall: line %u lands at %.1f %.1f %.1f on %s%c", line, hit.x, hit.y, hit.z, water ? "water" : "ground", 10);
					}
				}
			}
		}
	}
}

/*
** The foam on the pool (one flat quad, 'foam_vertices') and the mist (camera-facing puffs that rise and spread from
** where the sheet lands). Texture coordinates: foam: metres across / outward, half sizes; mist: -1..1, seed, age.
*/
void Device::Fall_Build_Spray(const FallMesh &fall, std::vector<FallVertex> &out, size_t &foam_vertices) const
{
	out.clear();
	foam_vertices = 0;
	Vec base[FALL_LINES];
	unsigned count = 0, wet = 0;
	for (unsigned i = 0; i < FALL_LINES; ++i) {
		if (fall.Found[i]) {
			base[count++] = { fall.Base[i][0], fall.Base[i][1], fall.Base[i][2] };
			wet += fall.FoundWater[i] ? 1 : 0;
		}
	}
	if (count < 2) {
		return;
	}
	const Vec outward = { fall.Outward[0], fall.Outward[1], 0.0f };
	const Vec across = { -outward.y, outward.x, 0.0f };
	float lo = 1e30f, hi = -1e30f;
	Vec centre = { 0.0f, 0.0f, 0.0f };
	for (unsigned i = 0; i < count; ++i) {
		centre = centre + base[i] * (1.0f / float(count));
		lo = std::min(lo, Dot(base[i], across));
		hi = std::max(hi, Dot(base[i], across));
	}
	const float width = std::min((hi - lo) * 1.3f, 40.0f);
	const float size = std::min(std::max(width / 9.0f, 0.35f), 1.3f);		// 1 for a fall nine metres wide
	const float height = std::min(std::max((fall.Hi[2] - centre.z) / 15.0f, 0.3f), 1.0f);
	const Vec eye = { -(WorldView._41 * WorldView._11 + WorldView._42 * WorldView._12 + WorldView._43 * WorldView._13),
		-(WorldView._41 * WorldView._21 + WorldView._42 * WorldView._22 + WorldView._43 * WorldView._23),
		-(WorldView._41 * WorldView._31 + WorldView._42 * WorldView._32 + WorldView._43 * WorldView._33) };
	const Vec to_eye = eye - centre;
	const float distance = std::sqrt(Dot(to_eye, to_eye));
	if (distance > 350.0f) {
		return;
	}
	auto color = [&](float opacity) {
		uint32_t value = uint32_t(std::min(std::max(opacity, 0.0f), 1.0f) * 255.0f + 0.5f) << 24;
		for (int k = 0; k < 3; ++k) {
			value |= uint32_t(std::min(std::max(fall.Light[k], 0.0f), 1.0f) * 255.0f + 0.5f) << (16 - 8 * k);
		}
		return value;
	};
	auto quad = [&](const Vec &c, const Vec &x, const Vec &y, uint32_t value, float tx, float ty, float tz, float tw) {
		static const float corners[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };
		for (const float *k : corners) {
			const Vec p = c + x * k[0] + y * k[1];
			out.push_back({ { p.x, p.y, p.z }, value, { k[0] * tx, k[1] * ty, tz, tw } });
		}
	};
	if (wet * 2 > count && !fall.Creek) {		// a creek runs on down its bed: no flat pool
		const float half_across = 0.5f * width + 2.2f * size, half_out = 3.4f * size;
		const Vec c = centre + outward * (half_out * 0.6f) + Vec{ 0.0f, 0.0f, 0.04f + distance * 0.0006f };
		quad(c, across * half_across, outward * half_out, color(1.0f), half_across, half_out, half_across, half_out);
		foam_vertices = out.size();
	}
	const Vec right = { WorldView._11, WorldView._21, WorldView._31 }, up = { WorldView._12, WorldView._22, WorldView._32 };
	const unsigned puffs = unsigned(std::min(std::max(width * 1.6f, 7.0f), 22.0f));
	const float time = Rt_Wave_Time();
	for (unsigned i = 0; i < puffs; ++i) {
		const float life = 2.4f + 1.8f * Random(i * 7919u + 1u);
		const float turn = time / life + Random(i * 104729u + 2u);
		const uint32_t cycle = uint32_t(turn);
		const float age = turn - float(cycle);
		const uint32_t seed = i * 2654435u + cycle * 40503u;
		const float at = (float(i) + Random(seed + 3u)) / float(puffs) * float(count - 1);
		const unsigned k = std::min(unsigned(at), count - 2);
		const Vec from = base[k] + (base[k + 1] - base[k]) * (at - float(k));
		const float rise = (0.15f + (0.5f + 2.2f * Random(seed + 4u)) * std::sqrt(age)) * size * height;
		const float spread = (0.2f + (0.4f + 2.6f * Random(seed + 5u)) * age) * size;
		const Vec p = from + outward * spread + across * ((Random(seed + 6u) - 0.5f) * 1.6f * size * age) + Vec{ 0.0f, 0.0f, rise };
		const float radius = (0.7f + 1.5f * age) * size;
		const Vec d = p - eye;
		const float near_eye = std::min(std::max((std::sqrt(Dot(d, d)) - 1.0f) / 3.0f, 0.0f), 1.0f);
		const float opacity = std::min(age / 0.15f, 1.0f) * (1.0f - age) * (1.0f - age * 0.4f) * (fall.Creek ? 0.24f : 0.36f) * (0.5f + 0.5f * height) * near_eye;
		if (opacity > 0.01f) {
			quad(p, right * radius, up * radius, color(opacity), 1.0f, 1.0f, Random(seed) * 64.0f, age);
		}
	}
}

void Device::Rt_Water_Pass(VkCommandBuffer cmd)
{
	if (RtWaterPipeline == VK_NULL_HANDLE) {
		return;
	}
	RtPassConstants constants;
	if (!Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		return;
	}
	Init_Layout(cmd, RtOutput);
	constants.eye[3] = Rt_Wave_Time();
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = WaterWaves;
	constants.params[1] = WaterClarity;
	memcpy(&constants.params[2], &RtFogColor, 4);		// raw D3DCOLOR bits
	constants.params[3] = RtFogValid ? 1.0f : 0.0f;
	Rt_Dispatch(cmd, RtWaterPipeline, &constants, RtOutput, SceneColor, SceneColor);
	Copy_Image(cmd, RtOutput, SceneColor);
	Barrier_All(cmd);
}

} // namespace vkrhi
