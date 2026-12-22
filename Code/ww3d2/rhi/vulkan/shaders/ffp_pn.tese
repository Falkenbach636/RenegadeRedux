#version 450
#extension GL_GOOGLE_include_directive : require

// Smooth silhouettes: evaluates the PN triangle's cubic patch (view space) from the corner positions
// and their welded normals (scaled by the smoothness weight: hard corners keep straight edges, and
// since both sides of an edge share positions and welded normals, the curved edges match). The other
// outputs are interpolated linearly, as the rasterizer would.

#include "ffp_common.glsl"

// cw: the generated triangles keep the input winding (D3D front faces, flipped viewport).
layout(triangles, fractional_odd_spacing, cw) in;

layout(location = 0) in vec4 in_diffuse[];
layout(location = 1) in vec4 in_specular[];
layout(location = 2) in vec4 in_tex0[];
layout(location = 3) in vec4 in_tex1[];
layout(location = 4) in vec3 in_view_position[];
layout(location = 5) in vec3 in_motion[];
layout(location = 6) in vec3 in_view_normal[];
layout(location = 7) in vec4 in_pn_normal[];

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) out vec4 out_tex0;
layout(location = 3) out vec4 out_tex1;
layout(location = 4) out vec3 out_view_position;
layout(location = 5) out vec3 out_motion;
layout(location = 6) out vec3 out_view_normal;

vec3 Control(vec3 pi, vec3 pj, vec3 ni)
{
	// Limited: the bow grows with the edge's length, so metres-long edges with slightly tilted end normals
	// (gun barrels) swelled into eggs. 0.08 m here lifts the middle of an edge by at most 2 cm. It depends
	// only on the edge's end points, so both patches at an edge still agree.
	float bow = clamp(dot(pj - pi, ni), -0.08, 0.08);
	return (2.0 * pi + pj - bow * ni) / 3.0;
}

void main()
{
	vec3 w = gl_TessCoord;
	#define LERP(a) (a[0] * w.x + a[1] * w.y + a[2] * w.z)
	out_diffuse = LERP(in_diffuse);
	out_specular = LERP(in_specular);
	out_tex0 = LERP(in_tex0);
	out_tex1 = LERP(in_tex1);
	out_motion = LERP(in_motion);
	out_view_normal = LERP(in_view_normal);

	vec3 p1 = in_view_position[0], p2 = in_view_position[1], p3 = in_view_position[2];
	vec3 n1 = in_pn_normal[0].xyz * in_pn_normal[0].w;
	vec3 n2 = in_pn_normal[1].xyz * in_pn_normal[1].w;
	vec3 n3 = in_pn_normal[2].xyz * in_pn_normal[2].w;
	vec3 b210 = Control(p1, p2, n1), b120 = Control(p2, p1, n2);
	vec3 b021 = Control(p2, p3, n2), b012 = Control(p3, p2, n3);
	vec3 b102 = Control(p3, p1, n3), b201 = Control(p1, p3, n1);
	vec3 e = (b210 + b120 + b021 + b012 + b102 + b201) / 6.0;
	vec3 v = (p1 + p2 + p3) / 3.0;
	vec3 b111 = e + (e - v) * 0.5;
	float u = w.x, vv = w.y, ww = w.z;
	vec3 position = p1 * u * u * u + p2 * vv * vv * vv + p3 * ww * ww * ww +
		b210 * 3.0 * u * u * vv + b120 * 3.0 * u * vv * vv + b201 * 3.0 * u * u * ww +
		b021 * 3.0 * vv * vv * ww + b102 * 3.0 * u * ww * ww + b012 * 3.0 * vv * ww * ww +
		b111 * 6.0 * u * vv * ww;
	out_view_position = position;

	vec4 clip = proj * vec4(position, 1.0);
	clip.xy += misc.zw * clip.w;
	gl_Position = clip;
}
