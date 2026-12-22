#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_ray_query : require

// The fixed-function vertex stage for blended particles (soft particles option, ray tracing on): their
// colour is scaled by the light at the vertex, relative to an unshadowed sunlit spot (the look they were
// authored for): sky (global ambient) + the sun with one shadow ray against this slot's TLAS (built two
// frames ago) + the level's lights from the light grid (no shadows).

#define LIT_PARTICLES 1

layout(set = 1, binding = 0) uniform accelerationStructureEXT particle_scene;

struct RtLight
{
	vec4 position;	// xyz world, w = attenuation start
	vec4 color;		// rgb diffuse, w = attenuation end
	vec4 spot;		// xyz direction, w = cos half angle (-2: point light)
};
layout(set = 1, binding = 1, std430) readonly buffer RtLights	// vk_raytrace.cpp header (144 bytes) + lights
{
	vec4 rt_lights_header;	// x = count, z = grid cell size
	vec4 rt_grid_lo;
	ivec4 rt_grid_dims;
	mat4 rt_previous_vp;
	vec4 rt_previous_eye;
	vec4 rt_sun_color;
	RtLight rt_lights[];
};
layout(set = 1, binding = 2, std430) readonly buffer RtLightGrid { uint rt_light_grid[]; };

#include "ffp_common.glsl"

float Particle_Luma(vec3 c)
{
	return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 Particle_Light(vec3 view_position)
{
	vec3 world = (inverse_view * vec4(view_position, 1.0)).xyz;
	vec3 sky = particle_ambient.rgb;
	vec3 reference = sky + (particle_sun.w > 0.5 ? rt_sun_color.rgb : vec3(0.0));
	vec3 light = sky;
	if (particle_sun.w > 0.5) {
		rayQueryEXT q;
		rayQueryInitializeEXT(q, particle_scene, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT, 0xF7u, world, 0.05,
			particle_sun.xyz, 10000.0);
		while (rayQueryProceedEXT(q)) {
		}
		if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) {
			light += rt_sun_color.rgb;
		}
	}
	if (rt_grid_dims.x > 0) {
		ivec3 c = ivec3(floor((world - rt_grid_lo.xyz) / rt_lights_header.z));
		if (all(greaterThanEqual(c, ivec3(0))) && all(lessThan(c, rt_grid_dims.xyz))) {
			uint cell = uint((c.z * rt_grid_dims.y + c.y) * rt_grid_dims.x + c.x);
			for (uint e = rt_light_grid[cell]; e < rt_light_grid[cell + 1u]; ++e) {
				RtLight l = rt_lights[rt_light_grid[e]];
				vec3 to_light = l.position.xyz - world;
				float d = length(to_light);
				if (d >= l.color.w) {
					continue;
				}
				float atten = clamp((l.color.w - d) / max(l.color.w - l.position.w, 1e-3), 0.0, 1.0);
				if (l.spot.w > -1.5) {
					atten *= clamp((dot(l.spot.xyz, -to_light / max(d, 1e-3)) - l.spot.w) / max(1.0 - l.spot.w, 1e-3), 0.0, 1.0);
				}
				light += l.color.rgb * atten;
			}
		}
	}
	float base = clamp(Particle_Luma(light) / max(Particle_Luma(reference), 0.05), 0.25, 1.5);
	// Dynamic lights (muzzle flashes, explosions; after the level's lights, unshadowed): coloured,
	// relative to the same reference, so a blast lights the smoke around it.
	vec3 flash = vec3(0.0);
	int first = int(rt_lights_header.x);
	int count = int(rt_previous_eye.w);
	for (int k = 0; k < count; ++k) {
		RtLight l = rt_lights[first + k];
		float d = length(l.position.xyz - world);
		if (d < l.color.w) {
			flash += l.color.rgb * clamp((l.color.w - d) / max(l.color.w - l.position.w, 1e-3), 0.0, 1.0);
		}
	}
	return min(vec3(base) + flash / max(Particle_Luma(reference), 0.05), vec3(max(base, 1.35)));
}

#include "ffp_vert_body.glsl"
