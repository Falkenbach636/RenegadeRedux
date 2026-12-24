#ifndef FFP_COMMON_GLSL
#define FFP_COMMON_GLSL
// Shared declarations of the fixed-function emulation shaders (ffp.vert / ffp.frag).
// Must match vkrhi::DrawConstants in vk_draw.cpp (std140).
//
// Matrices are uploaded in D3D memory order (row-major, row vectors). Read as GLSL column-major
// matrices, D3D's "v * M" becomes "M * v".

struct Light
{
	vec4 diffuse;
	vec4 specular;
	vec4 ambient;
	vec4 position;		// camera space xyz, w = D3DLIGHTTYPE (1 point, 2 spot, 3 directional)
	vec4 direction;		// camera space xyz (normalised), w = range
	vec4 attenuation;	// a0, a1, a2, falloff
	vec4 spot;			// cos(theta / 2), cos(phi / 2), 0, 0
};

layout(set = 0, binding = 0, std140) uniform DrawState
{
	mat4 world_view;
	mat4 proj;
	mat4 normal_matrix;		// inverse transpose of world_view (upper 3x3)
	mat4 tex_matrix[2];

	vec4 mat_diffuse;
	vec4 mat_ambient;
	vec4 mat_specular;
	vec4 mat_emissive;
	vec4 global_ambient;
	vec4 fog_params;		// start, end, density, 0
	vec4 fog_color;
	vec4 tfactor;
	vec4 misc;				// specular power, alpha ref (0..255), pixel offset x, pixel offset y (NDC)
	vec4 bump_matrix[2];	// m00, m01, m10, m11
	vec4 bump_luminance[2];	// scale, offset

	ivec4 vs_flags;			// x: VS_* bits, y: fog vertex mode, z: light count, w: 1 = a thing that moves or has moved (vk_traces.cpp)
	ivec4 mat_sources;		// ambient, diffuse, specular, emissive (D3DMCS_*)
	ivec4 tex_gen[2];		// coord index, TCI mode (>> 16), transform flags (D3DTTFF_*), input component count
	ivec4 stage_color[2];	// op, arg1, arg2, arg0
	ivec4 stage_alpha[2];	// op, arg1, arg2, arg0
	ivec4 stage_misc[2];	// result arg, texture bound, [0] generated normal map bound / [1] smooth silhouettes, [1] viewport height
	ivec4 ps_flags;			// x: alpha func (0 = test off), y: fog on, z: specular add, w: 0

	Light lights[4];

	mat4 motion_delta;		// object space -> world-space motion since last frame (previous - current)
	vec4 motion_misc;		// x: reactive mode (0 none, 1 alpha, 2 additive), y: reactive scale, z: 1 = take violet out of the baked light,
							// w: strength of the fine ground detail

	// Soft / lit particles (vk_draw.cpp)
	mat4 inverse_view;		// camera space -> world (D3D layout)
	vec4 particle_sun;		// world direction towards the sun, w = 1 valid
	vec4 particle_params;	// x: soft fade distance (m, 0 off), y: 1 fade alpha / 2 fade colour, z: 1 lit, w: 0
	vec4 particle_ambient;	// rgb sky light (global ambient)

	// Waterfalls (vk_water.cpp): x: 0 none, 1 fall, 2 steep creek, 3 mist, 4 foam on the pool; y: time (s), z: 1 = flows along v (else u), w: 1 = that
	// coordinate grows downstream, -1 = shrinks | range across, metres per unit across and along | z of the pool, z of the top, texture scroll
	// Tiberium: x = 5: a crystal mesh (y = 1: crystal all over, 0: where its picture is green), 6: the ground it grows on (y = 1: soil, dried out and cracked; z = 1: tex1 is the
	// ground around the field, at uv = fall[1].xy * world.xy + fall[2].x, .zw and .y for v; w = 1: normal_map is TibMap); inverse_view and particle_sun are valid.
	vec4 fall[3];
};

// vs_flags.x bits
const int VS_LIGHTING = 1;
const int VS_NORMALIZE = 2;
const int VS_LOCAL_VIEWER = 4;
const int VS_SPECULAR = 8;
const int VS_COLOR_VERTEX = 16;
const int VS_RANGE_FOG = 32;
const int VS_HAS_NORMAL = 64;
const int VS_HAS_DIFFUSE = 128;
const int VS_HAS_SPECULAR = 256;
const int VS_FOG = 512;

#endif
