#version 450
#extension GL_GOOGLE_include_directive : require

// Smooth silhouettes (PN triangles, Vlachos et al. 2001) for dynamically lit meshes: passes the vertex
// stage's outputs through and picks the tessellation levels. Each edge's level depends only on its two
// end points (view-space length over distance, in pixels), so neighbouring patches agree: no cracks.

#include "ffp_common.glsl"

layout(vertices = 3) out;

layout(location = 0) in vec4 in_diffuse[];
layout(location = 1) in vec4 in_specular[];
layout(location = 2) in vec4 in_tex0[];
layout(location = 3) in vec4 in_tex1[];
layout(location = 4) in vec3 in_view_position[];
layout(location = 5) in vec3 in_motion[];
layout(location = 6) in vec3 in_view_normal[];
layout(location = 7) in vec4 in_pn_normal[];		// view-space welded normal, w = smoothness weight

layout(location = 0) out vec4 out_diffuse[];
layout(location = 1) out vec4 out_specular[];
layout(location = 2) out vec4 out_tex0[];
layout(location = 3) out vec4 out_tex1[];
layout(location = 4) out vec3 out_view_position[];
layout(location = 5) out vec3 out_motion[];
layout(location = 6) out vec3 out_view_normal[];
layout(location = 7) out vec4 out_pn_normal[];

const float PIXELS_PER_SEGMENT = 10.0;
const float MAX_LEVEL = 8.0;

float Edge_Level(vec3 a, vec3 b)
{
	// stage_misc[1].w: viewport height (pixels); proj[1][1]: cot(fov_y / 2).
	float distance = max(0.5 * (abs(a.z) + abs(b.z)), 0.1);
	float pixels = length(a - b) / distance * proj[1][1] * 0.5 * float(stage_misc[1].w);
	return clamp(pixels / PIXELS_PER_SEGMENT, 1.0, MAX_LEVEL);
}

void main()
{
	out_diffuse[gl_InvocationID] = in_diffuse[gl_InvocationID];
	out_specular[gl_InvocationID] = in_specular[gl_InvocationID];
	out_tex0[gl_InvocationID] = in_tex0[gl_InvocationID];
	out_tex1[gl_InvocationID] = in_tex1[gl_InvocationID];
	out_view_position[gl_InvocationID] = in_view_position[gl_InvocationID];
	out_motion[gl_InvocationID] = in_motion[gl_InvocationID];
	out_view_normal[gl_InvocationID] = in_view_normal[gl_InvocationID];
	out_pn_normal[gl_InvocationID] = in_pn_normal[gl_InvocationID];
	if (gl_InvocationID == 0) {
		// Outer level i belongs to the edge opposite vertex i.
		vec3 p0 = in_view_position[0], p1 = in_view_position[1], p2 = in_view_position[2];
		float e0 = Edge_Level(p1, p2), e1 = Edge_Level(p2, p0), e2 = Edge_Level(p0, p1);
		// Flat patches (all weights 0) gain nothing.
		bool flat_patch = in_pn_normal[0].w + in_pn_normal[1].w + in_pn_normal[2].w < 0.01;
		if (flat_patch) {
			e0 = e1 = e2 = 1.0;
		}
		gl_TessLevelOuter[0] = e0;
		gl_TessLevelOuter[1] = e1;
		gl_TessLevelOuter[2] = e2;
		gl_TessLevelInner[0] = flat_patch ? 1.0 : max(e0, max(e1, e2));
	}
}
