/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 Electronic Arts Inc.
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
** The pictures of the traces (vk_traces.cpp), made in code: 4 x 4 tiles in the order of RhiTraceKind.
** A tile holds a height and a colour factor; x runs across from -1 to 1, y along (tracks: in repeats, a whole
** number of which fits half a tile). Output: normal xy (-gradient of the height), factor / 2, cover.
*/

#include "vk_device.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace vkrhi {

void Make_Trace_Atlas(std::vector<std::vector<uint32_t>> &levels);

namespace {

constexpr int TILE = 256;

float Clamp01(float v) { return std::min(std::max(v, 0.0f), 1.0f); }
float Step(float a, float b, float v)
{
	const float t = Clamp01((v - a) / (b - a));
	return t * t * (3.0f - 2.0f * t);
}
float Mix(float a, float b, float t) { return a + (b - a) * t; }

float Hash(int x, int y, int seed)
{
	uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(seed) * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return float((h ^ (h >> 16)) & 0xFFFFFF) / 16777215.0f;
}

// Value noise 0..1; with a period it repeats after that many cells in x.
float Noise(float x, float y, int seed, int period = 0)
{
	const float fx = std::floor(x), fy = std::floor(y);
	const int ix = int(fx), iy = int(fy);
	float tx = x - fx, ty = y - fy;
	tx = tx * tx * (3.0f - 2.0f * tx);
	ty = ty * ty * (3.0f - 2.0f * ty);
	const auto at = [&](int cx, int cy) { return Hash(period > 0 ? ((cx % period) + period) % period : cx, cy, seed); };
	return Mix(Mix(at(ix, iy), at(ix + 1, iy), tx), Mix(at(ix, iy + 1), at(ix + 1, iy + 1), tx), ty);
}

float Fbm(float x, float y, int seed, int octaves = 4)
{
	float sum = 0.0f, size = 0.5f;
	for (int i = 0; i < octaves; ++i, x *= 2.03f, y *= 2.03f, size *= 0.5f) {
		sum += Noise(x, y, seed + i * 17) * size;
	}
	return sum / (1.0f - size * 2.0f);
}

// Around a centre: noise by the angle without a seam.
float Ring_Noise(float angle, float cells, float out, int seed)
{
	return Noise(angle / 6.2831853f * cells + cells, out, seed, int(cells));
}

// A cell pattern with straight edges (broken plaster): the distance to the nearest edge and the cell's number.
float Shards(float x, float y, int seed, float &id)
{
	float best = 9.0f, second = 9.0f;
	const int ix = int(std::floor(x)), iy = int(std::floor(y));
	for (int cy = iy - 1; cy <= iy + 1; ++cy) {
		for (int cx = ix - 1; cx <= ix + 1; ++cx) {
			const float dx = float(cx) + Hash(cx, cy, seed) - x, dy = float(cy) + Hash(cx, cy, seed + 1) - y;
			const float d = std::sqrt(dx * dx + dy * dy);
			if (d < best) {
				second = best;
				best = d;
				id = Hash(cx, cy, seed + 2);
			} else {
				second = std::min(second, d);
			}
		}
	}
	return second - best;
}

struct Texel { float Height, Factor, Cover; };

Texel Tyre(float x, float y)
{
	// Two rows of slanted lugs and a rib between them.
	const float ax = std::fabs(x), edge = 0.80f;
	const float p = y * 5.0f + ax * 0.75f + (x > 0.0f ? 0.5f : 0.0f);
	const float f = p - std::floor(p);
	float lug = Step(0.05f, 0.17f, f) * (1.0f - Step(0.56f, 0.68f, f)) * Step(0.10f, 0.17f, ax);
	lug = std::max(lug, 1.0f - Step(0.04f, 0.09f, ax));
	const float inside = 1.0f - Step(edge - 0.07f, edge + 0.03f, ax);
	const float berm = Step(edge - 0.10f, edge, ax) * (1.0f - Step(edge, edge + 0.17f, ax));
	Texel t;
	t.Height = -inside * (0.45f + 0.55f * lug) + 0.35f * berm;
	t.Factor = Mix(1.06f, Mix(0.80f, 0.56f, lug), inside);
	t.Cover = 1.0f - Step(edge, 0.99f, ax);
	return t;
}

Texel Track(float x, float y)
{
	// The plates of a tank track: a bar across, two rubber pads, the gap between plates.
	const float ax = std::fabs(x), edge = 0.86f;
	const float p = y * 6.0f, f = p - std::floor(p);
	const float bar = Step(0.04f, 0.12f, f) * (1.0f - Step(0.24f, 0.32f, f));
	const float pad = Step(0.38f, 0.45f, f) * (1.0f - Step(0.84f, 0.91f, f)) * Step(0.12f, 0.18f, ax) * (1.0f - Step(0.66f, 0.72f, ax));
	const float inside = 1.0f - Step(edge - 0.05f, edge + 0.02f, ax);
	const float berm = Step(edge - 0.07f, edge + 0.01f, ax) * (1.0f - Step(edge + 0.01f, 0.98f, ax));
	Texel t;
	t.Height = -inside * (0.40f + std::max(0.60f * bar, 0.42f * pad)) + 0.4f * berm;
	t.Factor = Mix(1.06f, 0.82f - std::max(0.30f * bar, 0.20f * pad), inside);
	t.Cover = 1.0f - Step(edge, 0.99f, ax);
	return t;
}

Texel Boot(float x, float y)
{
	// Sole and heel of a left boot pointing along +y; the print is 0.30 m long in a box of 0.36 m.
	const float bend = 0.05f * std::sin((y + 0.2f) * 2.2f);
	const auto oval = [&](float cx, float cy, float rx, float ry) {
		const float dx = (x - cx - bend) / rx, dy = (y - cy) / ry;
		return (1.0f - std::sqrt(dx * dx + dy * dy)) * std::min(rx, ry);
	};
	const float sole = std::max(oval(0.0f, 0.36f, 0.29f, 0.47f), oval(-0.02f, 0.0f, 0.20f, 0.42f)), heel = oval(0.0f, -0.58f, 0.235f, 0.26f);
	const float inside = std::max(Step(-0.015f, 0.03f, sole), Step(-0.015f, 0.03f, heel));
	const float waist = 1.0f - 0.6f * Step(-0.40f, -0.32f, y) * (1.0f - Step(-0.22f, -0.12f, y));
	const float p = y * 7.5f + std::fabs(x - bend) * 1.2f, f = p - std::floor(p);
	const float lug = Step(0.08f, 0.2f, f) * (1.0f - Step(0.60f, 0.72f, f)) * Step(0.02f, 0.06f, std::max(sole, heel));
	const float rim = std::max(Step(-0.11f, -0.02f, sole), Step(-0.11f, -0.02f, heel)) * (1.0f - inside);
	Texel t;
	t.Height = -inside * waist * (0.55f + 0.45f * lug) + 0.22f * rim;
	t.Factor = Mix(1.06f, Mix(0.66f, 0.48f, lug), inside * waist);
	t.Cover = std::max(inside * (0.35f + 0.65f * waist), rim * 0.8f);
	return t;
}

Texel Scorch(float x, float y, int seed)
{
	const float r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
	const float rough = Fbm(x * 3.0f + 20.0f, y * 3.0f + 20.0f, seed) - 0.5f, little = Fbm(x * 11.0f + 40.0f, y * 11.0f + 40.0f, seed + 5) - 0.5f;
	// Tongues: the edge reaches out further in some directions.
	const float reach = 0.58f + 0.30f * (Ring_Noise(a, 6.0f, 0.5f, seed + 9) - 0.5f) * 2.0f + 0.10f * (Ring_Noise(a, 15.0f, 0.5f, seed + 10) - 0.5f) * 2.0f;
	const float e = r / std::max(reach, 0.2f) + rough * 0.35f + little * 0.10f;
	// The middle: burnt to a crust, broken up, cracked.
	const float core = (1.0f - Step(0.16f, 0.72f, e)) * (0.72f + 0.28f * Step(0.35f, 0.6f, Noise(x * 9.0f + 3.0f, y * 9.0f + 3.0f, seed + 2)));
	float id = 0.0f;
	const float gap = Shards(x * 7.0f + 50.0f, y * 7.0f + 50.0f, seed + 3, id);
	const float crack = (1.0f - Step(0.0f, 0.05f, gap)) * Step(0.3f, 0.6f, core);
	const float grain = Noise(x * 40.0f + 7.0f, y * 40.0f + 7.0f, seed + 4);
	// Ash: pale grey patches in a ring around it.
	const float ash = Step(0.40f, 0.60f, e) * (1.0f - Step(0.75f, 0.95f, e)) * Step(0.58f, 0.82f, Noise(x * 8.0f + 9.0f, y * 8.0f + 9.0f, seed + 6) + little * 0.6f) * 0.8f;
	// Thin streaks thrown out, each of its own length.
	const float ray = Ring_Noise(a, 53.0f, 0.5f, seed + 13), length = 0.55f + 0.42f * Ring_Noise(a, 53.0f, 4.5f, seed + 14);
	const float streak = Step(0.74f, 0.92f, ray) * Step(0.30f, 0.50f, r) * (1.0f - Step(length * 0.5f, length, r)) * (0.5f + 0.5f * Noise(r * 20.0f, a * 8.0f, seed + 15));
	// Singed further out (brown in trace.frag: the colour factor 0.80..0.92 with little cover).
	const float singe = (1.0f - Step(0.80f, 1.25f, e)) * 0.6f;
	Texel t;
	float factor = Mix(0.78f, 0.11f + 0.16f * grain, core);
	factor *= 1.0f - 0.55f * crack;
	factor = Mix(factor, 0.45f, streak * (1.0f - core));
	factor = Mix(factor, 0.80f + 0.10f * little, ash * (1.0f - core));		// grey ash: lighter than the char, darker than sand
	t.Factor = factor;
	t.Cover = Clamp01(std::max(std::max(core * 0.95f, streak * 0.6f), std::max(ash * 0.75f, singe))) * (1.0f - Step(0.86f, 0.98f, r));
	t.Height = -0.5f * (1.0f - Step(0.0f, 0.45f, e)) + 0.35f * (grain - 0.5f) * core - 0.3f * crack;
	return t;
}

// A wall: the hit low in the picture, soot rising and fanning out above it (y up).
Texel Soot(float x, float y, int seed)
{
	const float hy = -0.42f, rise = Clamp01((y - hy) / 1.3f);
	const float rough = Fbm(x * 3.5f + 20.0f, y * 2.0f + 20.0f, seed) - 0.5f, little = Fbm(x * 12.0f + 40.0f, y * 8.0f + 40.0f, seed + 5) - 0.5f;
	const float width = 0.42f + 0.55f * std::sqrt(rise) + 0.14f * rough;
	const float plume = y > hy ? (1.0f - Step(0.35f, 1.0f, std::fabs(x + 0.12f * rough * rise) / std::max(width, 0.05f))) * (1.0f - Step(0.55f, 0.98f, y + rough * 0.25f)) : 0.0f;
	const float dx = x, dy = (y - hy) * 1.25f, d = std::sqrt(dx * dx + dy * dy);
	const float core = 1.0f - Step(0.16f, 0.55f, d + rough * 0.3f);
	const float tongues = Step(0.40f, 0.75f, Noise(x * 5.0f + 9.0f, y * 2.2f - 4.0f, seed + 7) + rough * 0.6f);
	const float soot = Clamp01(std::max(core, plume * (0.60f + 0.40f * tongues) * (1.0f - 0.45f * rise)));
	Texel t;
	t.Factor = Mix(0.88f, 0.14f + 0.12f * (little + 0.5f), soot);
	t.Cover = Clamp01(soot * 0.95f + (1.0f - Step(0.3f, 0.7f, d)) * 0.25f) * (1.0f - Step(0.85f, 0.98f, std::max(std::fabs(x), std::fabs(y))));
	t.Height = -0.6f * (1.0f - Step(0.0f, 0.25f, d)) + 0.15f * little * soot;
	return t;
}

Texel Stone(float x, float y, int seed)
{
	const float r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
	float id = 0.0f;
	const float gap = Shards(x * 4.2f + 30.0f, y * 4.2f + 30.0f, seed, id);
	const float wobble = Ring_Noise(a, 7.0f, 0.5f, seed + 3) - 0.5f, jag = Ring_Noise(a, 19.0f, 0.5f, seed + 4) - 0.5f;
	const float hole = 0.17f + 0.05f * wobble + 0.04f * jag, chip = 0.43f + 0.26f * wobble + 0.11f * jag + 0.16f * (id - 0.5f);
	const float in_hole = 1.0f - Step(hole - 0.05f, hole + 0.03f, r), in_chip = 1.0f - Step(chip - 0.035f, chip + 0.03f, r);
	const float grain = Noise(x * 38.0f + 60.0f, y * 38.0f + 60.0f, seed + 8) - 0.5f;
	// A few short cracks running out of it.
	float crack = 0.0f;
	for (int i = 0; i < 4; ++i) {
		const float at = (float(i) + Hash(i, 1, seed)) * 1.5708f + 0.25f * (Noise(r * 9.0f + 50.0f, float(i) * 3.7f, seed + 6) - 0.5f);
		const float off = std::fabs(std::sin((a - at) * 0.5f)) * 2.0f * r;
		const float length = chip + 0.08f + 0.34f * Hash(i, 2, seed);
		crack = std::max(crack, (1.0f - Step(0.004f, 0.020f, off)) * (1.0f - Step(length - 0.15f, length, r)));
	}
	crack *= 1.0f - in_chip;
	Texel t;
	const float slope = Clamp01((chip - r) / std::max(chip - hole, 0.05f));
	t.Height = -in_chip * (0.18f + 0.40f * slope + 0.20f * (id - 0.5f) + 0.12f * grain) - 0.9f * in_hole - 0.25f * crack;
	t.Factor = Mix(1.13f + 0.22f * (id - 0.5f) + 0.22f * grain - 0.12f * (1.0f - Step(0.0f, 0.10f, gap)), 0.15f, in_hole);
	t.Factor *= 1.0f - 0.35f * (1.0f - Step(hole, hole + 0.14f, r));
	const float dust = (1.0f - Step(chip, 0.92f, r)) * 0.4f * (0.6f + grain);
	if (in_chip < 0.5f) {
		t.Factor = crack > 0.2f ? 0.45f : 1.06f;
	}
	t.Cover = Clamp01(std::max(std::max(in_chip, crack * 0.9f), dust));
	return t;
}

Texel Metal(float x, float y, int seed)
{
	const float r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
	const float wobble = Ring_Noise(a, 6.0f, 0.5f, seed) - 0.5f, jag = Ring_Noise(a, 17.0f, 0.5f, seed + 1) - 0.5f;
	const float hole = 0.15f + 0.04f * wobble + 0.02f * jag, bare = 0.31f + 0.14f * wobble + 0.09f * jag;
	const float in_hole = 1.0f - Step(hole - 0.03f, hole + 0.02f, r), in_bare = 1.0f - Step(bare - 0.02f, bare + 0.03f, r);
	const float scratch = Ring_Noise(a, 41.0f, r * 3.0f, seed + 2);
	const float spall = Step(0.80f, 0.92f, scratch) * (1.0f - Step(0.34f, 0.58f, r)) * 0.8f;
	Texel t;
	const float lip = Step(hole - 0.02f, hole + 0.04f, r) * (1.0f - Step(hole + 0.04f, hole + 0.13f, r));
	t.Height = -1.1f * in_hole + 0.45f * lip - 0.75f * (1.0f - Step(0.10f, 0.72f, r));
	t.Factor = Mix(Mix(0.78f, 1.42f + 0.45f * (scratch - 0.5f) - 0.30f * Step(0.16f, 0.34f, r), std::max(in_bare, spall)), 0.10f, in_hole);
	t.Cover = Clamp01(std::max(std::max(in_bare, in_hole), std::max(spall, (1.0f - Step(0.35f, 0.75f, r)) * 0.55f)));
	return t;
}

Texel Wood(float x, float y, int seed)
{
	// Splinters along the grain (y).
	const float r = std::sqrt(x * x * 1.3f + y * y * 0.8f);
	const float fibre = Noise(x * 17.0f + 30.0f, y * 1.4f + 5.0f, seed), fine = Noise(x * 46.0f + 30.0f, y * 2.5f + 5.0f, seed + 1);
	const float reach = (0.22f + 0.72f * Noise(x * 11.0f + 70.0f, y > 0.0f ? 1.5f : 7.5f, seed + 2)) * (1.0f - Step(0.16f, 0.46f, std::fabs(x)));
	const float torn = (1.0f - Step(reach - 0.10f, reach + 0.03f, std::fabs(y))) * Step(0.04f, 0.16f, reach);
	const float hole = 1.0f - Step(0.11f, 0.19f, r + (fibre - 0.5f) * 0.16f);
	Texel t;
	t.Height = -1.0f * hole - torn * (0.30f + 0.65f * (fibre - 0.3f) + 0.35f * (fine - 0.5f));
	t.Factor = Mix(1.22f + 0.60f * (fine - 0.5f) - 0.5f * Step(0.5f, 0.9f, 1.0f - fibre), 0.14f, hole);
	t.Cover = Clamp01(std::max(torn, hole));
	return t;
}

Texel Soil(float x, float y, int seed)
{
	// A shallow pit in the ground's own colour, a soft raised rim, a few crumbs thrown out.
	const float r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
	const float rough = Fbm(x * 6.0f + 30.0f, y * 6.0f + 30.0f, seed) - 0.5f, wobble = Ring_Noise(a, 5.0f, 0.5f, seed + 3) - 0.5f;
	const float e = r + rough * 0.14f + wobble * 0.16f;
	const float pit = 1.0f - Step(0.04f, 0.33f, e), rim = Step(0.20f, 0.33f, e) * (1.0f - Step(0.36f, 0.58f, e));
	const float crumb = Step(0.80f, 0.90f, Noise(x * 24.0f + 5.0f, y * 24.0f + 5.0f, seed + 6)) * Step(0.35f, 0.45f, r) * (1.0f - Step(0.55f, 0.85f, r));
	const float tone = Noise(x * 24.0f + 5.0f, y * 24.0f + 5.0f, seed + 8);
	Texel t;
	t.Height = -0.75f * pit * pit + 0.40f * rim * (1.0f + rough) + 0.30f * crumb;
	t.Factor = Mix(1.0f + 0.04f * rim + rough * 0.08f, 0.82f, pit) * (crumb > 0.1f ? Mix(0.92f, 1.08f, tone) : 1.0f);
	t.Cover = Clamp01(std::max((1.0f - Step(0.36f, 0.66f, e)) * 0.9f, crumb * 0.7f)) * (1.0f - Step(0.85f, 0.97f, r));
	return t;
}

Texel Burn(float x, float y, int seed)
{
	const float r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
	const float rough = Fbm(x * 5.0f + 30.0f, y * 5.0f + 30.0f, seed) - 0.5f, ragged = Ring_Noise(a, 13.0f, r * 2.0f, seed + 1) - 0.5f;
	const float e = r + rough * 0.30f + ragged * 0.16f;
	Texel t;
	const float core = 1.0f - Step(0.08f, 0.40f, e);
	t.Height = -0.45f * core + 0.2f * rough;
	t.Factor = Mix(0.50f, 0.12f, core);
	t.Cover = (1.0f - Step(0.22f, 0.86f, e)) * (1.0f - Step(0.80f, 0.97f, r));
	return t;
}

Texel Rubber(float x)
{
	Texel t;
	t.Height = 0.0f;
	t.Factor = 0.42f;
	t.Cover = Clamp01((1.0f - Step(0.62f, 0.92f, std::fabs(x))) * (0.25f + 0.60f * Noise(x * 9.0f + 20.0f, 0.5f, 77) + 0.35f * (Noise(x * 31.0f + 40.0f, 0.5f, 78) - 0.5f)));
	return t;
}

Texel Make(int kind, float x, float y)
{
	switch (RhiTraceKind(kind)) {
		case RhiTraceKind::TYRE: return Tyre(x, y);
		case RhiTraceKind::TRACK: return Track(x, y);
		case RhiTraceKind::BOOT: return Boot(x, y);
		case RhiTraceKind::SCORCH: return Scorch(x, y, 101);
		case RhiTraceKind::SCORCH_2: return Soot(x, y, 211);
		case RhiTraceKind::STONE: return Stone(x, y, 307);
		case RhiTraceKind::STONE_2: return Stone(x, y, 401);
		case RhiTraceKind::STONE_3: return Stone(x, y, 503);
		case RhiTraceKind::METAL: return Metal(x, y, 601);
		case RhiTraceKind::METAL_2: return Metal(x, y, 701);
		case RhiTraceKind::WOOD: return Wood(x, y, 809);
		case RhiTraceKind::WOOD_2: return Wood(x, y, 907);
		case RhiTraceKind::SOIL: return Soil(x, y, 1009);
		case RhiTraceKind::SOIL_2: return Soil(x, y, 1103);
		case RhiTraceKind::BURN: return Burn(x, y, 1201);
		default: return Rubber(x);
	}
}

uint32_t Byte(float v) { return uint32_t(Clamp01(v) * 255.0f + 0.5f); }

} // namespace

// All levels of the atlas (1024 x 1024 down to 32 x 32), for D3DFMT_A8R8G8B8.
void Make_Trace_Atlas(std::vector<std::vector<uint32_t>> &levels)
{
	const int size = TILE * 4;
	std::vector<uint32_t> base(size_t(size) * size);
	std::vector<Texel> tile(size_t(TILE) * TILE);
	for (int kind = 0; kind < 16; ++kind) {
		const bool strip = kind <= 1 || kind == 15;
		for (int row = 0; row < TILE; ++row) {
			for (int column = 0; column < TILE; ++column) {
				const float x = (float(column) + 0.5f) / float(TILE) * 2.0f - 1.0f, s = (float(row) + 0.5f) / float(TILE);
				tile[size_t(row) * TILE + column] = Make(kind, x, strip ? (s - 0.25f) * 2.0f + 4.0f : 1.0f - 2.0f * s);
			}
		}
		const float depth = kind <= 2 ? 7.0f : 10.0f;		// how steep
		const auto at = [&](int r, int c) {
			r = strip ? (r + TILE) % TILE : std::min(std::max(r, 0), TILE - 1);
			return tile[size_t(r) * TILE + std::min(std::max(c, 0), TILE - 1)].Height;
		};
		for (int row = 0; row < TILE; ++row) {
			for (int column = 0; column < TILE; ++column) {
				const float nx = (at(row, column - 1) - at(row, column + 1)) * 0.5f * depth;
				const float ny = (at(row - 1, column) - at(row + 1, column)) * (strip ? 0.5f : -0.5f) * depth;
				const float steep = std::sqrt(nx * nx + ny * ny), limit = steep > 1.0f ? 1.0f / steep : 1.0f;
				const Texel &t = tile[size_t(row) * TILE + column];
				const int px = (kind & 3) * TILE + column, py = (kind >> 2) * TILE + row;
				base[size_t(py) * size + px] = (Byte(t.Cover) << 24) | (Byte(nx * limit * 0.5f + 0.5f) << 16) | (Byte(ny * limit * 0.5f + 0.5f) << 8) | Byte(t.Factor * 0.5f);
			}
		}
	}
	levels.clear();
	levels.push_back(std::move(base));
	for (int level = 1, n = size / 2; level < 6; ++level, n /= 2) {
		const std::vector<uint32_t> &from = levels.back();
		std::vector<uint32_t> to(size_t(n) * n);
		for (int y = 0; y < n; ++y) {
			for (int x = 0; x < n; ++x) {
				const size_t first = size_t(y) * 2 * n * 2 + x * 2, second = first + size_t(n) * 2;
				uint32_t cover = 0, r = 0, g = 0, factor = 0;
				for (uint32_t c : { from[first], from[first + 1], from[second], from[second + 1] }) {
					cover += c >> 24;
					r += (c >> 16) & 0xFF;
					g += (c >> 8) & 0xFF;
					factor += (c & 0xFF) * ((c >> 24) + 1);		// what is not covered hardly counts
				}
				to[size_t(y) * n + x] = (((cover + 2) / 4) << 24) | (((r + 2) / 4) << 16) | (((g + 2) / 4) << 8) | (factor / (cover + 4));
			}
		}
		levels.push_back(std::move(to));
	}
}

} // namespace vkrhi
