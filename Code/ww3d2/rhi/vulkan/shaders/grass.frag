#version 460

// Grass blades (grass.vert). The colour already has the ground's baked light; the sun's direction only varies
// it: blades seen against the sun glow, those facing it catch a soft sheen.

layout(location = 0) in vec4 in_color;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec3 in_motion;
layout(location = 3) in float in_height;
layout(location = 4) in vec3 in_to_eye;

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
	vec3 color = in_color.rgb;
	if (sun.w > 0.5) {
		vec3 to_eye = normalize(in_to_eye);
		vec3 n = normalize(in_normal);
		if (dot(n, to_eye) < 0.0) {
			n = -n;
		}
		float facing = dot(n, sun.xyz);
		float through = pow(max(dot(to_eye, -sun.xyz), 0.0), 3.0);		// looking towards the sun
		float light = 0.82 + 0.30 * max(facing, 0.0) + 0.16 * max(-facing, 0.0) + 0.35 * through;
		float sheen = pow(max(dot(n, normalize(to_eye + sun.xyz)), 0.0), 24.0) * 0.18;
		color = color * light + vec3(sheen) * dot(color, vec3(0.333));
	}
	out_color = vec4(mix(fog_color.rgb, clamp(color, 0.0, 1.0), in_color.a), 1.0);
	out_height = in_height;
	out_motion = vec4(in_motion, 1.0);
	out_reactive = vec4(0.0);
}
