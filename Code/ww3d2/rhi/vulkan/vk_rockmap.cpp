// The relief of rock (vk_rocks.cpp, rock.glsl): two height maps, computed once and tiled over the world in metres.
// Plain C++ without Vulkan, so it can be compiled and looked at alone.
//   R: bedded rock, as walls show it (u along the wall, v upwards): beds of different hardness standing out or worn
//      back, joints that cut them into blocks, cracks, chipped faces
//   G: massive rock without a direction: tilted fracture faces of several sizes, cracks between them
// 1 = the outermost surface, 0 = the deepest recess.

#include "vk_rockmap.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace vkrhi
{

namespace
{

inline uint32_t Mix(uint32_t h)
{
	h ^= h >> 16; h *= 0x7feb352du;
	h ^= h >> 15; h *= 0x846ca68bu;
	return h ^ (h >> 16);
}

inline float Random(int x, int y, uint32_t seed)
{
	return float(Mix(uint32_t(x) * 73856093u ^ Mix(uint32_t(y) * 19349663u + seed * 83492791u)) & 0xFFFFFFu) / 16777216.0f;
}

inline int Wrap(int a, int n)
{
	a %= n;
	return a < 0 ? a + n : a;
}

inline float Smooth(float a, float b, float x)
{
	x = std::min(std::max((x - a) / (b - a), 0.0f), 1.0f);
	return x * x * (3.0f - 2.0f * x);
}

// Value noise with nx x ny cells over the tile (x, y in 0..1).
float Noise(float x, float y, int nx, int ny, uint32_t seed)
{
	x *= float(nx);
	y *= float(ny);
	const float cx = std::floor(x), cy = std::floor(y);
	float fx = x - cx, fy = y - cy;
	fx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
	fy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
	const int x0 = Wrap(int(cx), nx), y0 = Wrap(int(cy), ny), x1 = x0 + 1 == nx ? 0 : x0 + 1, y1 = y0 + 1 == ny ? 0 : y0 + 1;
	const float a = Random(x0, y0, seed), b = Random(x1, y0, seed), c = Random(x0, y1, seed), d = Random(x1, y1, seed);
	return (a + (b - a) * fx) * (1.0f - fy) + (c + (d - c) * fx) * fy;
}

float Fbm(float x, float y, int nx, int ny, int octaves, uint32_t seed)
{
	float sum = 0.0f, amount = 0.5f, total = 0.0f;
	for (int i = 0; i < octaves; ++i) {
		sum += Noise(x, y, nx << i, ny << i, seed + uint32_t(i) * 7u) * amount;
		total += amount;
		amount *= 0.5f;
	}
	return sum / total;
}

// Broken faces: every cell of a scattered pattern is a plane with its own tilt and height. 'border': distance to the
// next face (cells).
struct Face
{
	float height;		// about -0.5 .. 0.5
	float border;
	float id;
};

Face Faces(float x, float y, int nx, int ny, float tilt, uint32_t seed)
{
	x *= float(nx);
	y *= float(ny);
	const int cx = int(std::floor(x)), cy = int(std::floor(y));
	float best = 1e9f, second = 1e9f, bx = 0.0f, by = 0.0f;
	int bi = 0, bj = 0;
	for (int j = -1; j <= 1; ++j) {
		for (int i = -1; i <= 1; ++i) {
			const int wx = Wrap(cx + i, nx), wy = Wrap(cy + j, ny);
			const float dx = float(cx + i) + 0.08f + 0.84f * Random(wx, wy, seed) - x, dy = float(cy + j) + 0.08f + 0.84f * Random(wx, wy, seed + 1) - y;
			const float d = dx * dx + dy * dy;
			if (d < best) {
				second = best;
				best = d;
				bx = dx;
				by = dy;
				bi = wx;
				bj = wy;
			} else if (d < second) {
				second = d;
			}
		}
	}
	Face face;
	face.id = Random(bi, bj, seed + 2);
	const float angle = Random(bi, bj, seed + 3) * 6.2831853f;
	face.height = (face.id - 0.5f) * 0.6f - (bx * std::cos(angle) + by * std::sin(angle)) * tilt;
	face.border = std::sqrt(second) - std::sqrt(best);
	return face;
}

// Fractured surface without steps: the upper envelope of tilted, slightly domed faces. They meet in sharp, crooked creases.
// About 0 .. 1.
float Fracture(float x, float y, int nx, int ny, float tilt, uint32_t seed)
{
	x *= float(nx);
	y *= float(ny);
	const int cx = int(std::floor(x)), cy = int(std::floor(y));
	float best = -1e9f;
	for (int j = -2; j <= 2; ++j) {
		for (int i = -2; i <= 2; ++i) {
			const int wx = Wrap(cx + i, nx), wy = Wrap(cy + j, ny);
			const float dx = x - float(cx + i) - Random(wx, wy, seed), dy = y - float(cy + j) - Random(wx, wy, seed + 1);
			const float angle = Random(wx, wy, seed + 3) * 6.2831853f;
			best = std::max(best, Random(wx, wy, seed + 2) * 0.7f + (dx * std::cos(angle) + dy * std::sin(angle)) * tilt - (dx * dx + dy * dy) * 0.5f);
		}
	}
	return best;
}

// Sharp ridges: noise folded at its middle. 0 .. 1.
float Ridged(float x, float y, int nx, int ny, int octaves, uint32_t seed)
{
	float sum = 0.0f, amount = 0.5f, total = 0.0f, weight = 1.0f;
	for (int i = 0; i < octaves; ++i) {
		float r = 1.0f - std::fabs(Noise(x, y, nx << i, ny << i, seed + uint32_t(i) * 7u) * 2.0f - 1.0f);
		r *= r;
		sum += r * amount * weight;
		total += amount;
		weight = 0.35f + 0.65f * r;
		amount *= 0.5f;
	}
	return sum / total;
}

// The beds from bottom to top: thickness (share of the tile) and hardness. The last one ends where the first begins.
const int BEDS = 9;
struct Bed
{
	float top, thick, hard;
};

void Make_Beds(Bed *beds)
{
	float total = 0.0f;
	for (int i = 0; i < BEDS; ++i) {
		const float r = Random(i, 5, 901);
		beds[i].thick = 0.30f + 2.2f * r * r;
		// Soft and hard beds take turns, some more than others.
		beds[i].hard = (i & 1) ? 0.62f + 0.38f * Random(i, 6, 901) : 0.12f + 0.45f * Random(i, 7, 901);
		total += beds[i].thick;
	}
	float top = 0.0f;
	for (int i = 0; i < BEDS; ++i) {
		beds[i].thick /= total;
		top += beds[i].thick;
		beds[i].top = top;
	}
	beds[BEDS - 1].top = 1.0f;
}

float Bedded(float u, float v, const Bed *beds)
{
	// Crooked, broken edges.
	const float wu = u + (Fbm(u, v, 5, 5, 4, 11) - 0.5f) * 0.10f + (Fbm(u, v, 40, 40, 3, 12) - 0.5f) * 0.010f;
	const float wv = v + (Fbm(u, v, 2, 3, 4, 13) - 0.5f) * 0.24f + (Fbm(u, v, 24, 30, 4, 14) - 0.5f) * 0.026f;
	const float at = wv - std::floor(wv);
	int i = 0;
	while (i < BEDS - 1 && at > beds[i].top) {
		++i;
	}
	const Bed &bed = beds[i];
	const Bed &above = beds[(i + 1) % BEDS], &below = beds[(i + BEDS - 1) % BEDS];
	const float from_top = bed.top - at, from_bottom = bed.thick - from_top;		// shares of the tile
	// Blocks: joints at their own distances in every bed, the thick ones have long blocks; they lean and bend.
	const int blocks = bed.thick > 0.085f ? 3 : bed.thick > 0.05f ? 5 : 8;
	const float lean = (Random(i, 2, 77) - 0.5f) * 0.9f * from_bottom + (Fbm(u, v, 12, 12, 3, 17) - 0.5f) * 0.05f;
	const float along = (wu + lean + Random(i, 1, 77)) * float(blocks);
	const float cell = std::floor(along);
	float left = -1.0f, right = 1.0f, block = 0.0f;
	for (int k = -1; k <= 1; ++k) {		// the joint before and the one after
		const int id = Wrap(int(cell) + k, blocks);
		const float joint = cell + float(k) + 0.05f + 0.9f * Random(id, i, 78);
		if (joint <= along) {
			left = joint - along;
			block = float(id);
		} else {
			right = std::min(right, joint - along);
		}
	}
	const float to_joint = std::min(-left, right) / float(blocks);		// share of the tile
	const float block_random = Random(int(block), i, 79);

	// In places the beds have grown together.
	const float clear = Smooth(0.36f, 0.60f, Fbm(u, v, 3, 4, 3, 19));
	float height = 0.62f + (bed.hard - 0.62f) * (0.25f + 0.75f * clear) + (block_random - 0.5f) * 0.42f;
	// Worn edges: the top recedes a little, the foot is undercut where the bed below is softer.
	const float round = 0.016f;
	height -= 0.16f * clear * (1.0f - Smooth(0.0f, round, from_top)) * (above.hard < bed.hard ? 1.0f : 0.2f);
	height -= 0.20f * clear * (1.0f - Smooth(0.0f, round * 1.2f, from_bottom)) * (below.hard < bed.hard ? 1.0f : 0.2f);
	// Thin layers inside the softer beds.
	const float thin = Noise(u, wv, 4, 110, 15) * 0.6f + Noise(u, wv, 7, 230, 16) * 0.4f;
	height += (thin - 0.5f) * 0.20f * clear * (1.0f - bed.hard * 0.75f);
	// Joints: some open, most only a line, in places filled up.
	const float r = Random(int(block), i, 80), gape = 0.0006f + 0.0042f * r * r * r;
	height -= 0.40f * (1.0f - Smooth(gape * 0.4f, gape * 1.8f + 0.0015f, to_joint)) * Smooth(0.42f, 0.62f, Fbm(u, v, 9, 7, 3, 18)) * (0.4f + 0.6f * bed.hard);
	// Broken faces: more of them where the rock is hard.
	const float broken = Smooth(0.35f, 0.7f, Fbm(u, v, 6, 6, 3, 41));
	height += (Fracture(wu, wv, 5, 9, 0.75f, 20) - 0.6f) * (0.42f + 0.25f * bed.hard);
	height += (Fracture(wu + height * 0.02f, wv, 17, 28, 0.85f, 30) - 0.6f) * (0.06f + 0.16f * broken * bed.hard);
	height += (Fracture(wu, wv, 59, 83, 0.9f, 40) - 0.6f) * (0.02f + 0.05f * broken);
	// A few long cracks across the beds.
	const Face crack = Faces(u + (Fbm(u, v, 7, 7, 5, 50) - 0.5f) * 0.20f, v + (Fbm(u, v, 7, 7, 5, 51) - 0.5f) * 0.20f, 3, 2, 0.0f, 52);
	height -= 0.30f * (1.0f - Smooth(0.002f, 0.022f, crack.border)) * Smooth(0.45f, 0.62f, Fbm(u, v, 5, 5, 3, 53));
	height += (Fbm(u, v, 48, 64, 5, 60) - 0.5f) * 0.16f;
	return height;
}

float Massive(float u, float v)
{
	const float wu = u + (Fbm(u, v, 6, 6, 5, 111) - 0.5f) * 0.10f, wv = v + (Fbm(u, v, 6, 6, 5, 112) - 0.5f) * 0.10f;
	float height = Fracture(wu, wv, 4, 4, 0.8f, 120) * 0.50f;
	height += Fracture(wu + height * 0.06f, wv, 9, 11, 0.85f, 130) * 0.26f;
	const float broken = Smooth(0.32f, 0.68f, Fbm(u, v, 5, 5, 3, 141));
	height += Fracture(wu, wv + height * 0.03f, 27, 23, 0.95f, 140) * (0.05f + 0.10f * broken);
	height += Fracture(wu, wv, 71, 79, 0.95f, 150) * (0.02f + 0.035f * broken);
	height += Ridged(wu, wv, 5, 5, 6, 170) * 0.24f;
	const float cu = u + (Fbm(u, v, 5, 5, 6, 113) - 0.5f) * 0.26f, cv = v + (Fbm(u, v, 5, 5, 6, 114) - 0.5f) * 0.26f;
	const Face crack = Faces(cu, cv, 4, 3, 0.0f, 152), fine = Faces(cu + 0.3f, cv, 9, 10, 0.0f, 155);
	height -= 0.30f * (1.0f - Smooth(0.003f, 0.035f, crack.border)) * Smooth(0.42f, 0.62f, Fbm(u, v, 5, 5, 2, 153));
	height -= 0.12f * (1.0f - Smooth(0.004f, 0.040f, fine.border)) * Smooth(0.50f, 0.66f, Fbm(u, v, 7, 7, 2, 154));
	height += (Fbm(u, v, 40, 40, 5, 160) - 0.5f) * 0.14f;
	return height;
}

void Normalise(std::vector<float> &map)
{
	// 1st and 99th hundredths to 0.03 .. 0.97: single extremes must not flatten the rest.
	std::vector<float> sample;
	for (size_t i = 0; i < map.size(); i += 61) {
		sample.push_back(map[i]);
	}
	const size_t lo_at = sample.size() / 100, hi_at = sample.size() - 1 - lo_at;
	std::nth_element(sample.begin(), sample.begin() + lo_at, sample.end());
	const float lo = sample[lo_at];
	std::nth_element(sample.begin(), sample.begin() + hi_at, sample.end());
	const float scale = 0.94f / std::max(sample[hi_at] - lo, 1e-4f);
	for (float &h : map) {
		h = std::min(std::max((h - lo) * scale + 0.03f, 0.0f), 1.0f);
	}
}

} // namespace

void Make_Rock_Relief(unsigned size, std::vector<std::vector<uint16_t>> &levels)
{
	std::vector<float> bedded(size_t(size) * size), massive(size_t(size) * size);
	Bed beds[BEDS];
	Make_Beds(beds);
	const unsigned count = std::min(std::max(std::thread::hardware_concurrency(), 1u), 16u);
	std::vector<std::thread> threads;
	for (unsigned t = 0; t < count; ++t) {
		threads.emplace_back([&, t]() {
			for (unsigned y = t; y < size; y += count) {
				for (unsigned x = 0; x < size; ++x) {
					const float u = (float(x) + 0.5f) / float(size), v = (float(y) + 0.5f) / float(size);
					bedded[size_t(y) * size + x] = Bedded(u, v, beds);
					massive[size_t(y) * size + x] = Massive(u, v);
				}
			}
		});
	}
	for (std::thread &thread : threads) {
		thread.join();
	}
	Normalise(bedded);
	Normalise(massive);

	levels.clear();
	for (unsigned s = size;; s /= 2) {
		std::vector<uint16_t> level(size_t(s) * s * 2);
		for (size_t i = 0; i < size_t(s) * s; ++i) {
			level[i * 2] = uint16_t(bedded[i] * 65535.0f + 0.5f);
			level[i * 2 + 1] = uint16_t(massive[i] * 65535.0f + 0.5f);
		}
		levels.push_back(std::move(level));
		if (s == 1) {
			break;
		}
		const unsigned h = s / 2;
		for (std::vector<float> *map : { &bedded, &massive }) {
			for (unsigned y = 0; y < h; ++y) {
				for (unsigned x = 0; x < h; ++x) {
					const float *a = map->data() + size_t(y) * 2 * s + x * 2;
					(*map)[size_t(y) * h + x] = (a[0] + a[1] + a[s] + a[s + 1]) * 0.25f;
				}
			}
		}
	}
}

} // namespace vkrhi
