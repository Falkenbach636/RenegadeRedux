#version 460

// Grass (vk_grass.cpp): one instance is a tuft of 8 blades. A blade is a bent strip of 'segments' joints and
// a tip; everything about it comes from the tuft's random seed. The tuft takes its colour (and whether it
// grows at all) from the ground texture at its root, and the level's baked light from the ground's vertices.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;		// rgb the ground's vertex colour, a = how much grass
layout(location = 4) in uvec2 in_random;	// rank in the cell's drawing order, seed

layout(set = 0, binding = 0, std140) uniform Frame
{
	mat4 view;			// D3D layout
	mat4 proj;
	vec4 eye;			// w = time
	vec4 previous;		// x = last frame's time, y = motion wanted, z = distance limit, w = full density distance
	vec4 screen;		// NDC offset, height of a pixel at 1 m
	vec4 fog_color;
	vec4 fog;			// start, end, density, mode (+ 4 by range)
	vec4 sun;			// towards the sun, w = 1 valid
};
layout(set = 0, binding = 1) uniform sampler2D ground;
layout(set = 0, binding = 2) uniform sampler2D trample;	// screen.w = 1: pressed flat by tracks and feet, 0.5 m a texel, repeating every 256 m (vk_traces.cpp)

layout(push_constant) uniform Push
{
	vec4 shape;			// height, segments, green low, green high
	vec4 tint;
};

layout(location = 0) out vec4 out_color;	// w = fog factor
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec3 out_motion;
layout(location = 3) out float out_height;	// above the ground's plane
layout(location = 4) out vec3 out_to_eye;

uint g_state;

float rnd()
{
	g_state = g_state * 747796405u + 2891336453u;
	uint word = ((g_state >> ((g_state >> 28u) + 4u)) ^ g_state) * 277803737u;
	return float((word >> 22u) ^ word) * (1.0 / 4294967296.0);
}

float luma(vec3 c)
{
	return dot(c, vec3(0.299, 0.587, 0.114));
}

// Horizontal push of the wind on a blade tip: gusts that travel over the field, and flutter.
vec2 wind(vec2 at, float t, float phase)
{
	const vec2 dir = vec2(0.83, 0.56);
	float along = dot(at, dir), across = dot(at, vec2(-dir.y, dir.x));
	float gust = sin(along * 0.35 - t * 1.5 + sin(across * 0.21 + t * 0.3) * 1.4) * 0.5 + 0.5;
	gust *= 0.6 + 0.4 * sin(along * 0.11 - t * 0.6);
	float flutter = sin(t * (3.1 + phase) + phase * 40.0);
	return dir * (0.10 + 0.38 * gust) + vec2(-dir.y, dir.x) * flutter * 0.06 + dir * flutter * 0.05;
}

void main()
{
	const uint blade = uint(gl_VertexIndex) / 16u;
	const uint corner = uint(gl_VertexIndex) % 16u;
	const float segments = shape.y;
	const float t = float(corner / 2u) / segments;				// 0 root .. 1 tip
	const float side = t >= 1.0 ? 0.0 : ((corner & 1u) != 0u ? 1.0 : -1.0);

	gl_Position = vec4(2.0, 2.0, 2.0, 1.0);		// nothing: outside the view
	out_color = vec4(0.0);
	out_normal = vec3(0.0, 0.0, 1.0);
	out_motion = vec3(0.0);
	out_height = 0.0;
	out_to_eye = vec3(0.0, 0.0, 1.0);

	float distance = length(in_position - eye.xyz);
	float keep = distance <= previous.w ? 1.0 : pow(previous.w / distance, 1.35);
	keep *= 1.0 - smoothstep(previous.z * 0.7, previous.z, distance);
	float rank = float(in_random.x) / 65535.0;
	float grow = clamp((keep * 1.15 - rank) / 0.15, 0.0, 1.0);
	if (grow <= 0.0 || in_color.a < 0.1) {
		return;
	}

	// The ground here: about 48 texels across the texture.
	float lod = max(log2(float(textureSize(ground, 0).x)) - 5.6, 0.0);
	vec3 soil = textureLod(ground, in_uv, lod).rgb;
	float brightness = max(luma(soil), 0.02);
	float green = (soil.g - (soil.r + soil.b) * 0.5) / brightness;
	float amount = smoothstep(shape.z, shape.w, green) * smoothstep(0.3, 0.8, in_color.a);
	g_state = in_random.y * 7919u + 17u;
	if (amount < rnd()) {
		return;
	}
	grow *= 0.55 + 0.45 * amount;

	g_state = in_random.y * 104729u + blade * 1299709u + 11u;
	rnd();
	vec3 normal = normalize(in_normal.xyz);
	float angle = (float(blade) + rnd()) * (6.2831853 / 8.0) + float(in_random.y & 1023u) * 0.0061;
	vec2 out_dir = vec2(cos(angle), sin(angle));
	float spread = sqrt(rnd()) * 0.19;
	vec3 root = in_position + vec3(out_dir * spread, 0.0);
	root.z -= (normal.x * out_dir.x + normal.y * out_dir.y) * spread / max(normal.z, 0.3);	// stay on the slope
	root.z -= 0.015;

	// Patches of taller and shorter grass, then every blade its own length.
	float patches = sin(in_position.x * 0.9 + sin(in_position.y * 0.7) * 1.7) * sin(in_position.y * 0.8 + sin(in_position.x * 0.5) * 1.3);
	float tall = rnd();
	float height = shape.x * grow * (0.55 + 0.75 * tall * tall + 0.3 * rnd()) * (1.0 + 0.28 * patches);
	float lean = (0.25 + 0.75 * rnd()) * (0.5 + 0.5 * tall);
	if (screen.w > 0.5 && dot(in_position.xy - eye.xy, in_position.xy - eye.xy) < 120.0 * 120.0) {
		float pressed = textureLod(trample, in_position.xy / 256.0, 0.0).r;
		height *= mix(1.0, 0.12, smoothstep(0.0, 0.7, pressed));
		lean += 2.5 * smoothstep(0.0, 0.7, pressed);
	}

	float bend_angle = angle + (rnd() - 0.5) * 2.2;
	vec2 bend = vec2(cos(bend_angle), sin(bend_angle)) * lean;
	float phase = rnd();
	vec3 up = normalize(mix(vec3(0.0, 0.0, 1.0), normal, 0.35));
	vec2 now = bend + wind(root.xy, eye.w, phase);
	vec2 before = bend + wind(root.xy, previous.x, phase);

	// Quadratic arch; leaning further lowers the tip so the blade keeps its length.
	float curve = t * t;
	float drop = 1.0 / sqrt(1.0 + dot(now, now) * 0.8);
	float drop_before = 1.0 / sqrt(1.0 + dot(before, before) * 0.8);
	vec3 offset = up * (height * (t - 0.22 * lean * curve) * drop) + vec3(now * height * curve, 0.0);
	vec3 offset_before = up * (height * (t - 0.22 * lean * curve) * drop_before) + vec3(before * height * curve, 0.0);
	vec3 point = root + offset;

	// Width: across the bend, turned a little towards the viewer; never thinner than about a pixel,
	// and wider where distance has thinned out the tufts.
	vec3 tangent = normalize(up * ((1.0 - 0.44 * lean * t) * drop) + vec3(now * 2.0 * t, 0.0) + vec3(0.0, 0.0, 1e-3));
	vec3 to_eye = normalize(eye.xyz - point);
	vec3 across = normalize(vec3(-now.y, now.x, 0.0) + vec3(1e-4, 0.0, 0.0));
	vec3 facing = cross(tangent, to_eye);
	facing = dot(facing, facing) > 1e-6 ? normalize(facing) : across;
	if (dot(facing, across) < 0.0) {
		facing = -facing;
	}
	across = normalize(mix(across, facing, 0.45));
	float half_width = (0.0055 + 0.0045 * rnd()) * (0.7 + 0.3 * shape.x / 0.3) * min(1.0 / sqrt(max(keep, 0.05)), 3.2);
	half_width = max(half_width, distance * screen.z * 0.55);
	half_width *= (1.0 - 0.75 * t * t) * min(grow * 2.0, 1.0);
	point += across * side * half_width;

	// Colour: the ground's hue pulled towards green, dark at the root where blades shade each other.
	vec3 fresh = tint.rgb * brightness;
	vec3 base = mix(soil, fresh, 0.68);
	float dry = smoothstep(0.88, 1.0, rnd());
	base = mix(base, vec3(1.25, 1.05, 0.55) * brightness, dry * 0.6);
	base *= 0.85 + 0.35 * rnd();
	float shade = mix(0.40, 1.65, pow(t, 0.8));
	shade = mix(shade, 1.1, smoothstep(0.35, 0.95, distance / previous.z));	// far away: the ground's own brightness
	vec3 color = base * in_color.rgb * shade;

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
	out_color = vec4(color, clamp(clear, 0.0, 1.0));
	out_normal = normalize(cross(across, tangent) + across * side * 0.5);
	out_motion = previous.y > 0.5 ? offset_before - offset : vec3(0.0);
	out_height = max(dot(point - in_position, normal) / max(normal.z, 0.3), 0.004);
	out_to_eye = to_eye;
}
