// Shared by the ray-tracing compute passes: per-instance materials, the any-hit alpha test of
// alpha-tested instances, and surface attributes at a hit (hit shading).
//
// instanceCustomIndex: bits 0-1 lighting class, bits 2-23 material + 1 (0 = none). Opaque instances are
// FORCE_OPAQUE, so queries only report candidates for alpha-tested geometry; RT_PROCEED confirms a
// candidate when its texel passes the draw's alpha test (D3DRS_ALPHAFUNC / ALPHAREF), at the draw's UVs
// interpolated with the hit's barycentrics.

#extension GL_EXT_ray_query : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_nonuniform_qualifier : require

#ifndef RT_TILES_ACCESS
#define RT_TILES_ACCESS readonly
#endif
#include "rt_tiles.glsl"

const uint RT_MATERIAL_ALPHA = 1u;
const uint RT_MATERIAL_UV = 2u;
const uint RT_MATERIAL_COLOR = 4u;
const uint RT_MATERIAL_DYNAMIC = 8u;
const uint RT_MATERIAL_NORMAL = 16u;
const uint RT_MATERIAL_GI = 32u;			// dynamically lit: diffuse / ambient below are the FFP material
const uint RT_MATERIAL_DIFFUSE_VERTEX = 64u;	// FFP diffuse material = vertex colour
const uint RT_MATERIAL_AMBIENT_VERTEX = 128u;	// FFP ambient material = vertex colour (ambient = term x colour)
const uint RT_MATERIAL_CONTAINS_EYE = 256u;	// dynamic instance around the camera (own body in first person): not a primary hit
const uint RT_MATERIAL_RELIGHT = 512u;		// prelit, colour = texture x vertex colour: level relighting receiver
const uint RT_MATERIAL_VIEW_MODEL = 1024u;	// the weapon in first person: not shaded by the player's own body
// Instance masks: 1 level, 2 dynamic, 4 the player's body in first person (not drawn), 8 the weapon held then.
const uint RT_SEEN = 0xFBu;		// what is on screen: rays from the eye
const uint RT_CASTS = 0xF7u;	// what casts shadows and shows in reflections
const uint RT_REFLECT_WATER = 1u;
const uint RT_REFLECT_ENV = 2u;
const uint RT_REFLECT_GLOSSY = 3u;	// material pass (texture name): metal / polished floor / glass
const uint RT_SURFACE_METAL = 1u;
const uint RT_SURFACE_POLISHED = 2u;
const uint RT_SURFACE_GLASS = 3u;
const uint RT_SURFACE_CLASS_MASK = 0xFFu;	// RtMaterial.surface bits 0-7: RT_SURFACE_*
// OPENW3D_RT_MATERIALS: a generated material (hdtex/build_materials.py) packed into RtMaterial.surface:
// bit 31 set, bits 8-15 roughness, 16-23 metalness, 24-30 ambient occlusion (unorm). Without the bit,
// only the class (the texture name heuristic) is known.
const uint RT_SURFACE_MATERIAL = 0x80000000u;

bool rt_surface_material(uint surface, out float roughness, out float metalness, out float ao)
{
	roughness = float((surface >> 8) & 0xFFu) / 255.0;
	metalness = float((surface >> 16) & 0xFFu) / 255.0;
	ao = float((surface >> 24) & 0x7Fu) / 127.0;
	return (surface & RT_SURFACE_MATERIAL) != 0u;
}

struct RtMaterial	// vk_raytrace.cpp RtMaterial
{
	uvec2 positions;	// device addresses: float3 position per vertex,
	uvec2 indices;		// uint32 indices,
	uvec2 uvs;			// float2 stage 0 UV per vertex (RT_MATERIAL_UV),
	uvec2 colors;		// D3DCOLOR diffuse per vertex (RT_MATERIAL_COLOR),
	uvec2 normals;		// float3 normal per vertex (RT_MATERIAL_NORMAL)
	uint texture;		// slot in rt_textures[] (0: white)
	float alpha_ref;
	uint alpha_func;	// D3DCMP_*
	uint flags;			// RT_MATERIAL_*
	uint reflect;		// RT_REFLECT_*
	float diffuse_r, diffuse_g, diffuse_b;	// FFP material diffuse (RT_MATERIAL_GI)
	float ambient_r, ambient_g, ambient_b;	// FFP ambient term: global ambient x material ambient
	uint surface;		// RT_SURFACE_* (RT_REFLECT_GLOSSY), + RT_SURFACE_MATERIAL data
	float sun_ratio;	// sunlit dynamic draws: sun diffuse / the rest of the draw's light (0: unknown)
	float bump_scale;	// prelit: strength of the surface detail
	vec4 to_world[3];	// the instance's transform, by rows
};

// Grass blades (vk_grass.cpp) are not in the scene: their pixels are lit like the ground below them.
layout(set = 0, binding = 6) uniform sampler2D grass_height;	// above the ground (m), 0 = no grass; 1x1 without any

// Moves a grass pixel's surface point down to the ground. False: not a grass pixel.
bool rt_grass_to_ground(ivec2 p, inout vec3 world)
{
	ivec2 size = textureSize(grass_height, 0);
	if (size.x <= 1 || any(greaterThanEqual(p, size))) {
		return false;
	}
	float height = max(texelFetch(grass_height, p, 0).r, 0.0);		// (< 0: leaves, rt_leaf)
	world.z -= height;
	return height > 0.0;
}

// Leaves of trees (vk_trees.cpp) move with the wind, the scene's copies of them only with their tree: their pixels are
// not looked up there. Returns the sun's share of such a pixel's light (> 0), 0 for anything else.
float rt_leaf(ivec2 p)
{
	ivec2 size = textureSize(grass_height, 0);
	if (size.x <= 1 || any(greaterThanEqual(p, size))) {
		return 0.0;
	}
	return clamp(-texelFetch(grass_height, p, 0).r, 0.0, 1.0);
}

// The ray that finds a pixel's surface: from the eye, or for grass (its point moved to the ground) straight
// down from a little above it. Along the view, whoever stands in front of that ground point would be hit
// instead: grass around a soldier in the shade kept its old, bright light.
const float RT_GRASS_ABOVE = 0.3;
#define RT_PRIMARY(query, grass, world, eye, view_dir, distance) \
	rayQueryInitializeEXT(query, scene, gl_RayFlagsCullBackFacingTrianglesEXT, (grass) ? 1u : RT_SEEN, \
		(grass) ? (world) + vec3(0.0, 0.0, RT_GRASS_ABOVE) : (eye), 0.01, (grass) ? vec3(0.0, 0.0, -1.0) : (view_dir), \
		(grass) ? RT_GRASS_ABOVE * 3.0 : (distance) * 1.05 + 0.5)

layout(set = 1, binding = 0, std430) readonly buffer RtMaterials { RtMaterial rt_materials[]; };
layout(set = 1, binding = 1) uniform sampler2D rt_textures[1024];

struct RtLight		// vk_device.h RtLight: a point or spot light of the level that lit a dynamic object this frame
{
	vec4 position;	// xyz world, w = attenuation start (full intensity up to here)
	vec4 color;		// rgb unattenuated diffuse, w = attenuation end (zero from here)
	vec4 spot;		// xyz direction the spot shines in, w = cosine of its half angle (-2: point light)
};
layout(set = 1, binding = 2, std430) readonly buffer RtLights	// vk_raytrace.cpp header (144 bytes) + lights
{
	vec4 rt_lights_header;	// x = count, y = local shadow strength (0 off), z = grid cell size, w = temporal reuse (1)
	vec4 rt_grid_lo;			// world origin of the light grid
	ivec4 rt_grid_dims;		// cells in x, y, z
	mat4 rt_previous_vp;		// last frame's view-projection (D3D layout, like inverse_vp)
	vec4 rt_previous_eye;		// w = dynamic lights following the level's: rt_lights[x .. x + w) (rt_dynlight.comp)
	vec4 rt_sun_color;		// rgb the sun's diffuse, w = level relighting strength (0 off)
	RtLight rt_lights[];
};
// Per grid cell the lights whose range touches it: rt_light_grid[cell] .. rt_light_grid[cell + 1] index
// into the same array, where the light indices follow the cells + 1 offsets.
layout(set = 1, binding = 3, std430) readonly buffer RtLightGrid { uint rt_light_grid[]; };

// Range [first, last) of rt_light_grid entries for the cell around 'world' (empty outside the grid).
void rt_light_cell(vec3 world, out uint first, out uint last)
{
	first = 0u;
	last = 0u;
	if (rt_grid_dims.x <= 0) {
		return;
	}
	ivec3 c = ivec3(floor((world - rt_grid_lo.xyz) / rt_lights_header.z));
	if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, rt_grid_dims.xyz))) {
		return;
	}
	uint cell = uint((c.z * rt_grid_dims.y + c.y) * rt_grid_dims.x + c.x);
	first = rt_light_grid[cell];
	last = rt_light_grid[cell + 1u];
}

// How much light i sends to a surface at 'world' with normal 'n' (W3D's linear fall-off, spot cone, N.L).
float rt_light_weight(int i, vec3 world, vec3 n)
{
	RtLight light = rt_lights[i];
	vec3 to_light = light.position.xyz - world;
	float d = length(to_light);
	if (d >= light.color.w || d < 1e-3) {
		return 0.0;
	}
	vec3 l = to_light / d;
	float atten = clamp((light.color.w - d) / max(light.color.w - light.position.w, 1e-3), 0.0, 1.0);
	if (light.spot.w > -1.5) {
		atten *= clamp((dot(light.spot.xyz, -l) - light.spot.w) / max(1.0 - light.spot.w, 1e-3), 0.0, 1.0);
	}
	return dot(light.color.rgb, vec3(0.299, 0.587, 0.114)) * atten * max(dot(n, l), 0.0);
}

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtIndexRef { uint v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtPositionRef { float v[]; };
layout(buffer_reference, std430, buffer_reference_align = 8) readonly buffer RtUvRef { vec2 v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtColorRef { uint v[]; };

int rt_material_index(int custom)
{
	return (custom >> 2) - 1;
}

// As rayQueryGetIntersectionObjectToWorldEXT returns it.
mat4x3 rt_to_world(RtMaterial m)
{
	return transpose(mat3x4(m.to_world[0], m.to_world[1], m.to_world[2]));
}

// The surface a pixel shows, found once per frame by rt_surface.comp. Grass: the ground below it.
struct RtSurface
{
	bool found;			// false: nothing in the scene matches the pixel's depth
	int custom;			// instanceCustomIndex
	int primitive;
	vec2 barycentrics;
	float t;			// distance along the ray from the eye (grass: along its own ray)
};
layout(set = 1, binding = 6) uniform usampler2D rt_surfaces;

uvec4 rt_pack_surface(int custom, int primitive, vec2 barycentrics, float t)
{
	uvec2 b = uvec2(clamp(barycentrics, 0.0, 1.0) * 16777215.0 + 0.5);
	uint i = uint(primitive);
	return uvec4(b.x | (i << 24), b.y | (((i >> 8) & 0xFFu) << 24), (uint(custom) & 0x7FFFFFu) | 0x800000u | ((i >> 16) << 24), floatBitsToUint(t));
}

RtSurface rt_surface(ivec2 p)
{
	uvec4 v = texelFetch(rt_surfaces, p, 0);
	RtSurface s;
	s.found = (v.z & 0x800000u) != 0u;
	s.custom = int(v.z & 0x7FFFFFu);
	s.primitive = int((v.x >> 24) | ((v.y >> 24) << 8) | ((v.z >> 24) << 16));
	s.barycentrics = vec2(v.xy & 0xFFFFFFu) / 16777215.0;
	s.t = uintBitsToFloat(v.w);
	return s;
}

uvec3 rt_triangle(RtMaterial m, int primitive)
{
	RtIndexRef indices = RtIndexRef(m.indices);
	return uvec3(indices.v[primitive * 3 + 0], indices.v[primitive * 3 + 1], indices.v[primitive * 3 + 2]);
}

vec3 rt_weights(vec2 barycentrics)
{
	return vec3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
}

vec2 rt_uv(RtMaterial m, uvec3 tri, vec3 w)
{
	RtUvRef uvs = RtUvRef(m.uvs);
	return uvs.v[tri.x] * w.x + uvs.v[tri.y] * w.y + uvs.v[tri.z] * w.z;
}

// Diffuse vertex colour (D3DCOLOR is BGRA in memory), RGBA.
vec4 rt_color(RtMaterial m, uvec3 tri, vec3 w)
{
	RtColorRef colors = RtColorRef(m.colors);
	vec4 c = unpackUnorm4x8(colors.v[tri.x]) * w.x + unpackUnorm4x8(colors.v[tri.y]) * w.y + unpackUnorm4x8(colors.v[tri.z]) * w.z;
	return c.zyxw;
}

vec3 rt_position(RtMaterial m, uint index)
{
	RtPositionRef p = RtPositionRef(m.positions);
	return vec3(p.v[index * 3u], p.v[index * 3u + 1u], p.v[index * 3u + 2u]);
}

// Interpolated object-space vertex normal (RT_MATERIAL_NORMAL), unnormalised.
vec3 rt_vertex_normal(RtMaterial m, uvec3 tri, vec3 w)
{
	RtPositionRef n = RtPositionRef(m.normals);
	return vec3(n.v[tri.x * 3u], n.v[tri.x * 3u + 1u], n.v[tri.x * 3u + 2u]) * w.x +
		   vec3(n.v[tri.y * 3u], n.v[tri.y * 3u + 1u], n.v[tri.y * 3u + 2u]) * w.y +
		   vec3(n.v[tri.z * 3u], n.v[tri.z * 3u + 1u], n.v[tri.z * 3u + 2u]) * w.z;
}

// Object-space geometric normal (winding order: unnormalised, unoriented).
vec3 rt_object_normal(RtMaterial m, uvec3 tri)
{
	vec3 a = rt_position(m, tri.x);
	return cross(rt_position(m, tri.y) - a, rt_position(m, tri.z) - a);
}

bool rt_alpha_compare(uint func, float a, float ref)
{
	switch (func) {
		case 1u: return false;			// NEVER
		case 2u: return a < ref;		// LESS
		case 3u: return a == ref;		// EQUAL
		case 4u: return a <= ref;		// LESSEQUAL
		case 5u: return a > ref;		// GREATER
		case 6u: return a != ref;		// NOTEQUAL
		case 7u: return a >= ref;		// GREATEREQUAL
		default: return true;			// ALWAYS
	}
}

// True if the candidate triangle hit is a real hit (passes the alpha test).
bool rt_alpha_hit(int custom, int primitive, vec2 barycentrics)
{
	int material_index = rt_material_index(custom);
	if (material_index < 0) {
		return true;
	}
	RtMaterial m = rt_materials[material_index];
	if ((m.flags & RT_MATERIAL_ALPHA) == 0u) {
		return true;
	}
	vec2 uv = rt_uv(m, rt_triangle(m, primitive), rt_weights(barycentrics));
	float a = textureLod(rt_textures[nonuniformEXT(m.texture)], uv, 0.0).a;
	// D3D compares the 8-bit alpha with ALPHAREF.
	return rt_alpha_compare(m.alpha_func, floor(a * 255.0 + 0.5) / 255.0, m.alpha_ref);
}

#define RT_PROCEED(q) \
	while (rayQueryProceedEXT(q)) { \
		if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT && \
			rt_alpha_hit(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false), rayQueryGetIntersectionPrimitiveIndexEXT(q, false), \
				rayQueryGetIntersectionBarycentricsEXT(q, false))) { \
			rayQueryConfirmIntersectionEXT(q); \
		} \
	}
