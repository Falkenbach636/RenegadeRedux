#version 460
#extension GL_GOOGLE_include_directive : require

// Tiberium shards (tiberium.vert, vk_grass.cpp).

#include "crystal.glsl"

layout(location = 0) in vec4 in_light;
layout(location = 1) flat in vec3 in_normal;
layout(location = 2) in vec4 in_point;
layout(location = 3) in float in_height;
layout(location = 4) in vec3 in_to_eye;
layout(location = 5) in vec3 in_edge;
layout(location = 6) flat in vec2 in_shape;

layout(set = 0, binding = 0, std140) uniform Frame
{
	mat4 view;
	mat4 proj;
	vec4 eye;
	vec4 previous;
	vec4 screen;
	vec4 fog_color;
	vec4 fog;
	vec4 sun;
};

layout(location = 0) out vec4 out_color;
layout(location = 1) out float out_height;
layout(location = 2) out vec4 out_motion;
layout(location = 3) out vec4 out_reactive;

void main()
{
	vec3 v = normalize(in_to_eye);
	vec3 n = in_normal;
	if (dot(n, v) < 0.0) {
		n = -n;
	}
	// The bevel between facets: about a pixel and a half, weaker where the facets themselves are hardly larger.
	vec3 width = max(fwidth(in_edge), vec3(1e-5));
	vec3 near = 1.0 - smoothstep(vec3(0.3), vec3(1.6), in_edge / width);
	float edge = max(near.x, max(near.y, near.z)) * (1.0 - smoothstep(0.08, 0.35, max(width.x, width.y)));
	vec3 color = Crystal_Shade(n, v, in_point.xyz, in_shape.x, in_point.w, edge, in_light.rgb, sun, fog_color.rgb, in_shape.y);
	color *= mix(0.10, 1.0, smoothstep(0.0, 0.26, in_height)) * mix(0.55, 1.0, smoothstep(0.1, 0.6, in_point.w));		// the dark middle of the rosette
	out_color = vec4(mix(fog_color.rgb, color, in_light.a), 1.0);
	out_height = in_height;
	out_motion = vec4(0.0, 0.0, 0.0, 1.0);
	out_reactive = vec4(0.30 + 0.15 * in_point.w);		// glints; and (rt_relight_apply.comp) its own light does not follow the relit ground
}
