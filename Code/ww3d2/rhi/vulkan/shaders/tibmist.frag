#version 460
#extension GL_GOOGLE_include_directive : require

// Mist and sparkles over tiberium (tibmist.vert). Premultiplied colour.

#include "cracks.glsl"

layout(location = 0) in vec4 in_light;
layout(location = 1) in vec2 in_at;
layout(location = 2) in vec3 in_point;
layout(location = 3) flat in vec2 in_kind;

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
	vec4 color;
	float r2 = dot(in_at, in_at);
	if (in_kind.x > 0.5) {
		float spark = exp(-r2 * 4.0) * clamp(1.0 - r2, 0.0, 1.0) * in_light.w;
		color = vec4(vec3(0.72, 1.00, 0.80) * spark * 1.3, spark * 0.5);
	} else {
		float time = eye.w;
		vec2 p = in_point.xy + in_point.z * vec2(0.7, -0.4);
		float noise = Crack_Noise(p * 0.8 + vec2(time * 0.10, time * 0.06)) * 0.55 + Crack_Noise(p * 2.1 - vec2(time * 0.13, -time * 0.05)) * 0.30 +
			Crack_Noise(p * 5.0 + time * 0.2) * 0.15;
		float body = clamp(1.0 - r2, 0.0, 1.0);
		float alpha = body * body * smoothstep(0.32, 0.80, noise) * in_light.w * 0.22;
		alpha *= smoothstep(0.0, 0.30, in_point.z - in_kind.y);			// no line where it meets the ground
		vec3 light = vec3(0.30, 0.62, 0.30) + vec3(0.30, 0.38, 0.26) * dot(in_light.rgb, vec3(0.299, 0.587, 0.114));
		color = vec4(light * alpha, alpha);
	}
	if (any(isnan(color)) || any(isinf(color))) {
		color = vec4(0.0);
	}
	out_color = color;
	out_height = 0.0;
	out_motion = vec4(0.0);
	out_reactive = vec4(clamp(color.a * 1.2, 0.0, 1.0));
}
