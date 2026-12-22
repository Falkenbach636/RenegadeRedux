#ifndef CRACKS_GLSL
#define CRACKS_GLSL
// Dried-out tiberium ground: the crack pattern, in metres on the ground (no picture, so nothing repeats).
// The ground (ffp.frag) paints it, the crystals (tiberium.vert) stand on its wide cracks.

const float CRACK_PLATE = 1.25;			// size of the mud plates (m)
const float CRACK_PIECE = 0.37;			// and of the pieces these are breaking into

vec2 Crack_Hash2(vec2 p)
{
	vec3 q = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
	q += dot(q, q.yzx + 33.33);
	return fract((q.xx + q.yz) * q.zy);
}

float Crack_Noise(vec2 p)
{
	vec2 c = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	const vec2 o = vec2(0.0, 1.0);
	return mix(mix(Crack_Hash2(c).x, Crack_Hash2(c + o.yx).x, f.x), mix(Crack_Hash2(c + o.xy).x, Crack_Hash2(c + o.yy).x, f.x), f.y);
}

// The nearest border between cells around scattered points: xy the direction to it, z the distance (cells), w the
// cell's random number.
vec4 Crack_Border(vec2 x)
{
	vec2 n = floor(x), f = fract(x), nearest = vec2(0.0), to_nearest = vec2(0.0);
	float best = 1e9;
	for (int j = -1; j <= 1; ++j) {
		for (int i = -1; i <= 1; ++i) {
			vec2 g = vec2(float(i), float(j));
			vec2 r = g + 0.12 + 0.76 * Crack_Hash2(n + g) - f;
			float d = dot(r, r);
			if (d < best) {
				best = d;
				to_nearest = r;
				nearest = g;
			}
		}
	}
	vec4 border = vec4(1.0, 0.0, 8.0, Crack_Hash2(n + nearest + 71.0).x);
	for (int j = -1; j <= 1; ++j) {
		for (int i = -1; i <= 1; ++i) {
			if (i == 0 && j == 0) {
				continue;
			}
			vec2 g = nearest + vec2(float(i), float(j));
			vec2 r = g + 0.12 + 0.76 * Crack_Hash2(n + g) - f;
			vec2 across = normalize(r - to_nearest);		// (two points are never closer than 0.24 cells)
			float d = dot(0.5 * (to_nearest + r), across);
			if (d < border.z) {
				border.xyz = vec3(across, d);
			}
		}
	}
	return border;
}

// Bends the straight borders.
vec2 Crack_Warp(vec2 p)
{
	return p + (vec2(Crack_Noise(p * 0.9), Crack_Noise(p * 0.9 + 19.7)) - 0.5) * 0.75 +
		(vec2(Crack_Noise(p * 4.3 + 5.1), Crack_Noise(p * 4.3 + 37.3)) - 0.5) * 0.13 +
		(abs(fract(p.yx * 6.1 + p * 1.7) - 0.5) - 0.25) * 0.085;		// corners
}

const float TIB_CELL = 1.9;			// SHARD_CELL, SHARD_MAP in vk_grass.cpp
const int TIB_MAP = 256;

// How much the ground at p belongs to the field: 0 at its edge .. 1 (TibMap's alpha, smoothed).
float Tib_Field(sampler2D map, vec2 p)
{
	vec2 at = p / TIB_CELL - 0.5, c = floor(at), f = at - c;
	f = f * f * (3.0 - 2.0 * f);
	ivec2 i = ivec2(c);
	float a = texelFetch(map, i & (TIB_MAP - 1), 0).a, b = texelFetch(map, (i + ivec2(1, 0)) & (TIB_MAP - 1), 0).a;
	float d = texelFetch(map, (i + ivec2(0, 1)) & (TIB_MAP - 1), 0).a, e = texelFetch(map, (i + ivec2(1, 1)) & (TIB_MAP - 1), 0).a;
	return mix(mix(a, b, f.x), mix(d, e, f.x), f.y);
}

// What the clusters around p do to the ground.
struct TibGround
{
	float pool;			// light lying on it
	float heat;			// how wide and bright its cracks are: 1 at a cluster's foot .. 0
	float shade;		// under the crystals
	vec2 to_root;		// the nearest crack that runs out of a foot: direction,
	float root;			// distance (m)
	float root_width;	// and half width (m)
};

// q: p bent like the crack network (Crack_Warp), so that the cracks from the feet belong to it.
TibGround Tib_Clusters(sampler2D map, vec2 p, vec2 q)
{
	TibGround ground = TibGround(0.0, 0.0, 0.0, vec2(1.0, 0.0), 9.0, 0.0);
	ivec2 cell = ivec2(floor(p / TIB_CELL));
	float patches = Crack_Noise(p * 1.9 + 40.0) * 0.6 + Crack_Noise(p * 5.1 + 12.0) * 0.4;
	float nearest = 9.0;
	for (int j = -1; j <= 1; ++j) {
		for (int i = -1; i <= 1; ++i) {
			ivec2 c = cell + ivec2(i, j);
			vec4 texel = texelFetch(map, c & (TIB_MAP - 1), 0);
			float packed = floor(texel.r * 255.0 + 0.5);
			if (packed < 16.0) {
				continue;
			}
			float size = floor(packed / 16.0) / 15.0, seed = mod(packed, 16.0);
			vec2 r = p - (vec2(c) + texel.gb) * TIB_CELL;
			float d = length(r), reach = min(0.45 + 1.75 * size, 2.2);
			if (d > reach) {
				continue;
			}
			float strength = 0.45 + 0.55 * seed / 15.0;
			// The pool leans to one side, like light through a gap between the crystals.
			float side = seed * 2.1 + 0.7;
			float pool = max(1.0 - length(r - vec2(cos(side), sin(side)) * size * 0.35) / (reach * 0.62), 0.0);
			ground.pool += (pool * pool * 1.5 + 0.22 * pow(max(1.0 - d / reach, 0.0), 1.5)) * mix(0.45, 1.45, patches) * strength;
			float heat = (1.0 - smoothstep(size * 0.25, reach, d)) * (0.65 + 0.35 * strength);
			ground.heat = ground.heat + heat - ground.heat * heat;
			ground.shade = max(ground.shade, 1.0 - smoothstep(size * 0.14, size * 0.40, d));
			// Cracks straight out of the foot, until they are lost among the plates.
			vec2 bent = r + (q - p) * 0.55 * smoothstep(0.1, 0.5, d);
			float at = max(length(bent), 1e-3), turns = fract(atan(bent.y, bent.x) / 6.2831853 + seed * 0.13) * 8.0;
			float id = floor(turns);
			vec2 h = Crack_Hash2(vec2(id, seed + 5.0));
			float off = (turns - id - 0.5 - (h.y - 0.5) * 0.5) / 8.0 * 6.2831853 * at;		// metres beside it
			float ends = reach * mix(0.40, 0.90, h.x), along = clamp(at / ends, 0.0, 1.0);
			float width = 0.034 * size * (1.0 - along) + 0.004 * step(along, 0.99);
			if (along < 1.0 && abs(off) - width < nearest) {
				nearest = abs(off) - width;
				ground.root = abs(off);
				ground.root_width = width;
				ground.to_root = vec2(-bent.y, bent.x) / at * (off > 0.0 ? -1.0 : 1.0);
			}
		}
	}
	return ground;
}

#endif
