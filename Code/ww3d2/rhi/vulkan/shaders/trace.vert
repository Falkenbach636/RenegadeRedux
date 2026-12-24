#version 460

// Traces (vk_traces.cpp): the box around one mark. trace.frag finds the surface in it from the depth buffer.

struct Trace
{
	vec4 start;			// middle of the first cross-section, half the width
	vec4 end;			// ... of the last one, half the thickness
	vec4 start_side;	// unit vector across, pattern coordinate along
	vec4 end_side;
	vec4 start_normal;	// w: strength
	vec4 end_normal;
	vec4 look;			// kind, ground, life (s), mirrored
	vec4 state;			// when it was made, a random number
};

layout(set = 0, binding = 0, std140) uniform Frame
{
	mat4 view;
	mat4 proj;
	vec4 eye;			// w: time
	vec4 screen;		// pixel offset of the draws (NDC), size of a pixel 1 m away, 1 = object motion valid
	vec4 render;		// width, height, jitter (pixels)
	vec4 fog;			// start, end, density, mode (+ 4 by range)
	vec4 sun;			// w: 1 = valid
	ivec4 rings[4];		// first, size, next, used: tracks, footprints, scorch marks, holes
	vec4 reach[4];		// fade out from x to y (m)
	vec4 extra;			// 1 = grass height valid
};
layout(set = 0, binding = 1, std430) readonly buffer Traces { Trace traces[]; };
layout(push_constant) uniform Push { int embers; } pc;

layout(location = 0) flat out int out_trace;
layout(location = 1) flat out vec4 out_start;		// plane of the first cross-section, relative to the eye
layout(location = 2) flat out vec4 out_end;
layout(location = 3) flat out float out_strength;

void main()
{
	const int i = gl_InstanceIndex;
	Trace t = traces[i];
	out_trace = i;
	int ring = i < rings[1].x ? 0 : i < rings[2].x ? 1 : i < rings[3].x ? 2 : 3;
	float age = eye.w - t.state.x;
	float strength = 1.0 - smoothstep(0.7, 1.0, age / max(t.look.z, 0.1));
	if (rings[ring].w >= rings[ring].y) {		// full: the oldest ones fade before they are written over
		float rank = float((rings[ring].z - 1 - (i - rings[ring].x) + rings[ring].y) % rings[ring].y) / float(rings[ring].y);
		strength *= 1.0 - smoothstep(0.85, 0.97, rank);
	}
	vec3 a = t.start.xyz - eye.xyz, b = t.end.xyz - eye.xyz;
	vec3 nearest = a + (b - a) * clamp(-dot(a, b - a) / max(dot(b - a, b - a), 1e-6), 0.0, 1.0);
	strength *= 1.0 - smoothstep(reach[ring].x, reach[ring].y, length(nearest));
	vec3 pa = normalize(cross(t.start_side.xyz, t.start_normal.xyz)), pb = normalize(cross(t.end_side.xyz, t.end_normal.xyz));
	if (dot(pa, b - a) < 0.0) pa = -pa;
	if (dot(pb, b - a) < 0.0) pb = -pb;
	out_start = vec4(pa, -dot(pa, a));
	out_end = vec4(-pb, dot(pb, b));
	out_strength = strength;
	if (strength < 0.004 || (pc.embers != 0 && (age > 16.0 || (t.look.x != 3.0 && t.look.x != 4.0)))) {
		gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
		return;
	}

	// A unit cube: x across, y from start to end, z along the normal; only its far sides are drawn (cull mode).
	const ivec3 CORNERS[36] = ivec3[](
		ivec3(0,0,0), ivec3(1,1,0), ivec3(1,0,0), ivec3(0,0,0), ivec3(0,1,0), ivec3(1,1,0),
		ivec3(0,0,1), ivec3(1,0,1), ivec3(1,1,1), ivec3(0,0,1), ivec3(1,1,1), ivec3(0,1,1),
		ivec3(0,0,0), ivec3(1,0,0), ivec3(1,0,1), ivec3(0,0,0), ivec3(1,0,1), ivec3(0,0,1),
		ivec3(0,1,0), ivec3(1,1,1), ivec3(1,1,0), ivec3(0,1,0), ivec3(0,1,1), ivec3(1,1,1),
		ivec3(0,0,0), ivec3(0,0,1), ivec3(0,1,1), ivec3(0,0,0), ivec3(0,1,1), ivec3(0,1,0),
		ivec3(1,0,0), ivec3(1,1,0), ivec3(1,1,1), ivec3(1,0,0), ivec3(1,1,1), ivec3(1,0,1));
	vec3 c = vec3(CORNERS[gl_VertexIndex]) * 2.0 - 1.0;
	bool last = c.y > 0.0;
	vec3 side = last ? t.end_side.xyz : t.start_side.xyz, normal = last ? t.end_normal.xyz : t.start_normal.xyz;
	// The box must be right-handed for the culling, whichever way "side" points.
	if (dot(cross(side, b - a), normal) < 0.0) {
		side = -side;
	}
	float tall = t.end.w + (t.look.x < 2.5 ? 0.0 : 0.0);
	vec3 p = (last ? b : a) + side * (c.x * (t.start.w * 1.04 + 0.01)) + normal * (c.z * tall * 1.1) + (last ? pb : -pa) * 0.02;
	if (extra.x > 0.5 && c.z > 0.0) {
		p += normal * 0.7;		// up to the tips of the grass
	}
	vec3 v = mat3(view) * p;
	gl_Position = proj * vec4(v, 1.0);
	gl_Position.xy += screen.xy * gl_Position.w;
	gl_Position.z = clamp(gl_Position.z, 0.0, max(gl_Position.w, 0.0));		// no far plane
}
