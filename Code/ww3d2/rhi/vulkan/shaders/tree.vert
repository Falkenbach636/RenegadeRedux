#version 460
#extension GL_GOOGLE_include_directive : require

// Leaves of trees and bushes (vk_trees.cpp): the level's own leaf cards, made fuller. The whole tree's sway is in
// 'world' (the ray traced scene has it too); here the branches and leaves move a little on top of it.

#include "tree_common.glsl"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_normal;		// away from the middle of the crown
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_shape;		// how open to the sky, branch's phase, how far out on the branch, 0

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec3 out_motion;
layout(location = 3) out vec4 out_light;	// ambient and lamps; w = how much sun gets this deep into the crown
layout(location = 4) out vec3 out_to_eye;
layout(location = 5) out float out_clear;	// fog
layout(location = 6) out vec3 out_point;	// from the eye

// The grass's gusts (grass.vert), slower for something bigger.
float gust(vec2 at, float t)
{
	const vec2 dir = vec2(0.83, 0.56);
	float along = dot(at, dir), across = dot(at, vec2(-dir.y, dir.x));
	float g = sin(along * 0.35 - t * 1.5 + sin(across * 0.21 + t * 0.3) * 1.4) * 0.5 + 0.5;
	return g * (0.6 + 0.4 * sin(along * 0.11 - t * 0.6));
}

vec3 move(vec3 at, vec3 n, float t, float phase, float far, float near)
{
	float g = gust(at.xy, t);
	float beat = t * (1.1 + phase * 0.7) + phase * 40.0;
	vec3 branch = vec3(0.83, 0.56, 0.0) * (g - 0.35) * 0.7 + vec3(0.0, 0.0, 1.0) * sin(beat) * (0.25 + 0.55 * g) +
		vec3(-0.56, 0.83, 0.0) * sin(beat * 0.83 + 1.7) * 0.3;
	float shiver = sin(t * (6.0 + phase * 2.5) + dot(at, vec3(3.1, 2.7, 3.7))) * (0.35 + 0.65 * g);
	return branch * previous.z * far * far + n * shiver * previous.w * far * near;
}

void main()
{
	vec3 at = (world * vec4(in_position, 1.0)).xyz;
	vec3 at_before = (world_before * vec4(in_position, 1.0)).xyz;
	vec3 n = normalize(mat3(world) * in_normal.xyz + vec3(0.0, 0.0, 1e-4));
	float near = 1.0 - smoothstep(35.0, 70.0, length(at - eye.xyz));
	vec3 point = at + move(at, n, eye.w, in_shape.y, in_shape.z, near);
	vec3 before = at_before + move(at, n, previous.x, in_shape.y, in_shape.z, near);

	vec3 to_eye = eye.xyz - point;
	to_eye /= max(length(to_eye), 1e-3);
	float open = in_shape.x;
	vec3 light = ambient.rgb * open * (0.85 + 0.25 * n.z);
	for (int i = 0; i < 3; ++i) {
		int type = int(light_position[i].w + 0.5);
		if (type == 0) {
			continue;
		}
		vec3 l = light_position[i].xyz;
		float reach = 1.0;
		if (type != 3) {
			l -= point;
			float d = length(l);
			if (d > light_color[i].w) {
				continue;
			}
			l /= max(d, 1e-4);
			reach = 1.0 / max(light_attenuation[i].x + light_attenuation[i].y * d + light_attenuation[i].z * d * d, 1e-3);
		}
		float through = pow(max(dot(to_eye, -l), 0.0), 4.0) * sun_color.w * 0.6;
		light += light_color[i].rgb * min(reach, 1.0) * (max((dot(n, l) + 0.35) / 1.35, 0.0) * open + through);
	}
	out_light = vec4(light * tint.rgb, open);

	vec3 view_position = (view * vec4(point, 1.0)).xyz;
	float d = fog.w >= 4.0 ? length(view_position) : abs(view_position.z);
	int mode = int(fog.w + 0.5) & 3;
	float clear = 1.0;
	if (mode == 3) {
		clear = (fog.y - d) / max(fog.y - fog.x, 1e-6);
	} else if (mode == 1) {
		clear = exp(-fog.z * d);
	} else if (mode == 2) {
		clear = exp(-(fog.z * d) * (fog.z * d));
	}
	out_clear = clamp(clear, 0.0, 1.0);
	out_uv = in_uv;
	out_normal = n;
	out_to_eye = to_eye;
	out_point = point - eye.xyz;
	out_motion = previous.y > 0.5 ? before - point : vec3(0.0);
	gl_Position = proj * vec4(view_position, 1.0);
	gl_Position.xy += screen.xy * gl_Position.w;
}
