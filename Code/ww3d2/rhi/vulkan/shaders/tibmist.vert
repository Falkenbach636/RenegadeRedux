#version 460

// Thin mist drifting over a tiberium field, and a few sparkles (vk_grass.cpp). Per cluster (the instances of
// tiberium.vert): one soft sheet facing the eye over every other one, and three tiny lights.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;		// rgb the ground's vertex colour, a = size (m)
layout(location = 4) in uvec2 in_random;

layout(set = 0, binding = 0, std140) uniform Frame		// as grass.vert
{
	mat4 view;
	mat4 proj;
	vec4 eye;			// w = time
	vec4 previous;
	vec4 screen;
	vec4 fog_color;
	vec4 fog;
	vec4 sun;
};

layout(location = 0) out vec4 out_light;	// rgb, w = strength
layout(location = 1) out vec2 out_at;		// -1 .. 1 across the quad
layout(location = 2) out vec3 out_point;
layout(location = 3) flat out vec2 out_kind;	// 0 mist, 1 sparkle; height of the ground

const vec2 CORNERS[6] = { vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(1.0, 1.0) };

float hash(uint n)
{
	n = n * 747796405u + 2891336453u;
	n = ((n >> ((n >> 28u) + 4u)) ^ n) * 277803737u;
	return float((n >> 22u) ^ n) * (1.0 / 4294967296.0);
}

void main()
{
	uint quad = uint(gl_VertexIndex) / 6u;
	vec2 corner = CORNERS[uint(gl_VertexIndex) % 6u];
	uint seed = in_random.y * 13u + quad * 7919u;
	gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
	out_light = vec4(0.0);
	out_at = corner;
	out_point = vec3(0.0);
	out_kind = vec2(quad == 0u ? 0.0 : 1.0, in_position.z);
	float time = eye.w;
	float distance = length(in_position - eye.xyz);
	float fade = (1.0 - smoothstep(quad == 0u ? 45.0 : 22.0, quad == 0u ? 78.0 : 35.0, distance));
	if (in_color.a < 0.1 || fade <= 0.0 || (quad == 0u && hash(seed + 5u) < 0.45)) {
		return;
	}
	vec3 middle = in_position, right, up = vec3(0.0, 0.0, 1.0);
	vec2 half_size;
	float strength;
	vec3 to_eye = eye.xyz - in_position;
	right = normalize(vec3(-to_eye.y, to_eye.x, 0.0) + vec3(1e-4, 0.0, 0.0));
	if (quad == 0u) {
		float phase = hash(seed) * 6.2831853;
		middle.xy += vec2(sin(time * 0.11 + phase), cos(time * 0.083 + phase * 1.7)) * 0.9;
		half_size = vec2(1.5 + 0.9 * hash(seed + 1u), 0.42 + 0.30 * hash(seed + 2u));
		middle.z += half_size.y * 0.80;
		up = normalize(mix(up, normalize(cross(to_eye, right) * sign(dot(cross(to_eye, right), up) + 1e-5)), 0.8));		// seen from above it lies down
		strength = (0.75 + 0.25 * sin(time * 0.23 + phase)) * smoothstep(2.0, 6.0, distance);		// never in the face
	} else {
		float phase = hash(seed) * 6.2831853, turn = hash(seed + 1u) * 6.2831853;
		float rise = fract(time * (0.035 + 0.03 * hash(seed + 2u)) + hash(seed + 3u));
		middle += vec3(cos(turn + time * 0.1), sin(turn + time * 0.1), 0.0) * in_color.a * (0.35 + 0.5 * hash(seed + 4u));
		middle.z += 0.08 + rise * (0.5 + in_color.a * 0.7);
		float pixel = distance * screen.z;
		float true_size = 0.016 + 0.014 * hash(seed + 6u);
		half_size = vec2(max(true_size, pixel * 1.3));
		up = normalize(cross(to_eye, right) + vec3(0.0, 0.0, 1e-4));
		strength = min(1.0, true_size / pixel) * smoothstep(0.0, 0.15, rise) * (1.0 - smoothstep(0.7, 1.0, rise)) * (0.55 + 0.45 * sin(time * 2.1 + phase));
	}
	vec3 point = middle + right * corner.x * half_size.x + up * corner.y * half_size.y;
	vec3 view_position = (view * vec4(point, 1.0)).xyz;
	float d = fog.w >= 4.0 ? length(view_position) : abs(view_position.z);
	int mode = int(fog.w + 0.5) & 3;
	float clear = mode == 3 ? (fog.y - d) / max(fog.y - fog.x, 1e-6) : mode == 1 ? exp(-fog.z * d) : mode == 2 ? exp(-(fog.z * d) * (fog.z * d)) : 1.0;
	gl_Position = proj * vec4(view_position, 1.0);
	gl_Position.xy += screen.xy * gl_Position.w;
	out_light = vec4(in_color.rgb, clamp(strength * fade * clamp(clear, 0.0, 1.0), 0.0, 1.0));
	out_point = point;
}
