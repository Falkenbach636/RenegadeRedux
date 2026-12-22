#version 460

// Tiberium (vk_grass.cpp, Tib_Rebuild): one instance is a cluster, a rosette of up to 17 chunky crystals that fan out
// and up from one foot: six-sided, wider at the top, with a skewed point. Every facet has its own vertices.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;		// rgb the ground's vertex colour, a = size (m)
layout(location = 4) in uvec2 in_random;	// rank in the cell's drawing order, seed

layout(set = 0, binding = 0, std140) uniform Frame		// as grass.vert
{
	mat4 view;
	mat4 proj;
	vec4 eye;
	vec4 previous;		// z = distance limit, w = full density distance
	vec4 screen;		// NDC offset, height of a pixel at 1 m
	vec4 fog_color;
	vec4 fog;
	vec4 sun;
};
layout(set = 0, binding = 1) uniform sampler2D ground;

layout(push_constant) uniform Push
{
	vec4 shape;			// height
	vec4 tint;
};

layout(location = 0) out vec4 out_light;	// baked light, w = fog factor
layout(location = 1) flat out vec3 out_normal;
layout(location = 2) out vec4 out_point;	// on the crystal (m), w = 0 base .. 1 tip
layout(location = 3) out float out_height;	// above the ground's plane
layout(location = 4) out vec3 out_to_eye;
layout(location = 5) out vec3 out_edge;		// 0 on each edge of the facet
layout(location = 6) flat out vec2 out_shape;	// thickness (m), tint

uint g_state;

float rnd()
{
	g_state = g_state * 747796405u + 2891336453u;
	uint word = ((g_state >> ((g_state >> 28u) + 4u)) ^ g_state) * 277803737u;
	return float((word >> 22u) ^ word) * (1.0 / 4294967296.0);
}

void main()
{
	// 42 vertices per shard: 6 facets of 4 (side) + 3 (point).
	const uint shard = uint(gl_VertexIndex) / 42u;
	const uint facet = (uint(gl_VertexIndex) % 42u) / 7u;
	const uint corner = (uint(gl_VertexIndex) % 42u) % 7u;

	gl_Position = vec4(2.0, 2.0, 2.0, 1.0);		// nothing: outside the view
	out_light = vec4(0.0);
	out_normal = vec3(0.0, 0.0, 1.0);
	out_point = vec4(0.0);
	out_height = 0.0;
	out_to_eye = vec3(0.0, 0.0, 1.0);
	out_edge = vec3(1.0);
	out_shape = vec2(0.1, 0.0);

	float distance = length(in_position - eye.xyz);
	float keep = distance <= previous.w ? 1.0 : pow(previous.w / distance, 1.35);
	keep *= 1.0 - smoothstep(previous.z * 0.7, previous.z, distance);
	float rank = float(in_random.x) / 65535.0;
	float grow = clamp((keep * 1.15 - rank) / 0.15, 0.0, 1.0);
	if (grow <= 0.0 || in_color.a < 0.1) {
		return;
	}

	float near = length(in_position - eye.xyz);
	float size = in_color.a * grow * smoothstep(1.0, 4.0, in_color.a / max(near * screen.z, 1e-5));		// gone before it is smaller than pixels
	// Outer shards end before the simpler version of the cluster takes over (SHARD_LODS in vk_grass.cpp).
	float present = shard >= 10u ? 1.0 - smoothstep(11.0, 15.5, near) : shard >= 5u ? 1.0 - smoothstep(28.0, 39.0, near) : 1.0;
	float stout = 1.0 + 0.35 * smoothstep(28.0, 39.0, near);
	if (!(size * present > 0.004)) {
		return;
	}
	g_state = in_random.y * 7919u + 17u;
	rnd();

	float cluster_turn = rnd() * 6.2831853;
	float hue = rnd() * 2.0 - 1.0;
	g_state = in_random.y * 104729u + shard * 1299709u + 11u;
	rnd();
	vec3 ground_normal = normalize(in_normal.xyz);
	vec3 up = normalize(mix(vec3(0.0, 0.0, 1.0), ground_normal, 0.5));
	float angle = cluster_turn + float(shard) * 2.39996 + 0.5 * (rnd() - 0.5);
	vec3 away = vec3(cos(angle), sin(angle), 0.0);
	float lean = shard == 0u ? 0.15 * rnd() : shard < 5u ? mix(0.25, 0.62, rnd()) : shard < 10u ? mix(0.55, 1.05, rnd()) : mix(1.05, 1.95, rnd());
	vec3 axis = normalize(up + away * lean);
	float tall = shard < 5u ? mix(0.78, 1.0, rnd()) : shard < 10u ? mix(0.62, 0.90, rnd()) : mix(0.42, 0.68, rnd());
	float height = size * tall * present;
	float radius = height * mix(0.135, 0.205, rnd()) * stout;
	float spread = size * mix(0.02, 0.13, rnd());
	vec3 root = in_position + away * spread;
	root.z -= dot(ground_normal.xy, away.xy) * spread / max(ground_normal.z, 0.3);		// stay on the slope
	root -= axis * (radius * 0.6 + 0.02);			// the foot is in the ground, whichever way it leans
	height += radius * 0.6 + 0.02;

	vec3 side = normalize(cross(axis, abs(axis.x) < 0.8 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)));
	vec3 front = cross(axis, side);
	float turn = rnd() * 6.2831853;
	float shoulder = 0.70 + 0.14 * rnd();
	vec2 skew = (vec2(rnd(), rnd()) - 0.5) * 1.1;
	float widths[6];
	float shoulders[6];
	for (int i = 0; i < 6; ++i) {
		widths[i] = 0.72 + 0.46 * rnd();
		shoulders[i] = shoulder + 0.13 * (rnd() - 0.5);
	}
	uint k0 = facet, k1 = (facet + 1u) % 6u;
	float a0 = turn + float(k0) * 1.0471976, a1 = turn + float(k0 + 1u) * 1.0471976;
	front *= 0.72;			// rather blades than rods
	vec3 d0 = (side * cos(a0) + front * sin(a0)) * radius * widths[k0];
	vec3 d1 = (side * cos(a1) + front * sin(a1)) * radius * widths[k1];
	vec3 foot0 = d0 * 0.50, foot1 = d1 * 0.50;
	vec3 top0 = d0 + axis * height * shoulders[k0], top1 = d1 + axis * height * shoulders[k1];
	vec3 apex = axis * height + (side * skew.x + front * skew.y) * radius;

	vec3 point, normal;
	if (corner < 4u) {
		point = corner == 0u ? foot0 : corner == 1u ? foot1 : corner == 2u ? top0 : top1;
		normal = cross(foot1 - foot0, (top0 + top1) * 0.5 - foot0);
		float across = float(corner & 1u);
		out_edge = vec3(across, 1.0 - across, corner < 2u ? 1.0 : 0.0);
	} else {
		point = corner == 4u ? top0 : corner == 5u ? top1 : apex;
		normal = cross(top1 - top0, apex - top0);
		out_edge = vec3(corner == 5u ? 1.0 : 0.0, corner == 4u ? 1.0 : 0.0, corner == 6u ? 1.0 : 0.0);
	}
	float length_2 = dot(normal, normal);
	normal = length_2 > 1e-20 ? normal * inversesqrt(length_2) : axis;
	if (dot(normal, point - axis * dot(point, axis)) < 0.0) {
		normal = -normal;
	}
	float along = clamp(dot(point, axis) / max(height, 1e-4), 0.0, 1.0);
	vec3 crystal_point = vec3(dot(point, side), dot(point, front), dot(point, axis)) + float(in_random.y & 63u) + float(shard) * 0.37;
	point += root;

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

	gl_Position = proj * vec4(view_position, 1.0);
	gl_Position.xy += screen.xy * gl_Position.w;
	out_light = vec4(in_color.rgb, clamp(clear, 0.0, 1.0));
	out_normal = normal;
	out_point = vec4(crystal_point, along);
	out_height = max(dot(point - in_position, ground_normal) / max(ground_normal.z, 0.3), 0.004);
	out_to_eye = eye.xyz - point;
	out_shape = vec2(radius * 2.0, hue * 0.7 + 0.5 * (rnd() * 2.0 - 1.0));
}
