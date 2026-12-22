#version 460
#extension GL_GOOGLE_include_directive : require

// Leaves of trees and bushes. The sun lights them softly from the crown's outside in, and shines through them when
// looking towards it. How much of a pixel's light is the sun's goes to the ray traced shadows (as a negative height
// in GrassHeight, see rt_leaf in rt_common.glsl), which take exactly that away where the sun is blocked.

#include "tree_common.glsl"

layout(set = 0, binding = 1) uniform sampler2D leaves;

layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec3 in_motion;
layout(location = 3) in vec4 in_light;
layout(location = 4) in vec3 in_to_eye;
layout(location = 5) in float in_clear;
layout(location = 6) in vec3 in_point;

layout(location = 0) out vec4 out_color;
layout(location = 1) out float out_height;
layout(location = 2) out vec4 out_motion;
layout(location = 3) out vec4 out_reactive;

float luma(vec3 c)
{
	return dot(c, vec3(0.299, 0.587, 0.114));
}

float noise(vec2 p)
{
	vec2 c = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	vec4 h = fract(sin(vec4(dot(c, vec2(12.99, 78.23)), dot(c + vec2(1.0, 0.0), vec2(12.99, 78.23)), dot(c + vec2(0.0, 1.0), vec2(12.99, 78.23)),
		dot(c + vec2(1.0, 1.0), vec2(12.99, 78.23)))) * 437.58);
	return mix(mix(h.x, h.y, f.x), mix(h.z, h.w, f.x), f.y);
}

// 0 in the middle of a stripe, 1 between two; 0.5 where they are too fine to see.
float stripes(float x)
{
	float w = fwidth(x);
	return mix(abs(fract(x) - 0.5) * 2.0, 0.5, smoothstep(0.25, 0.7, w));
}

// A conifer's bough: the picture is small and shows the bough as one smooth sheet. Twigs to both sides of it (it runs
// from the picture's lower left to its upper right) with needles; towards the edge of the sheet only they are left.
// x: > 0 something there, y: light or dark, z: how near the edge.
vec3 bough(vec2 uv)
{
	vec2 p = vec2(uv.x + 1.0 - uv.y, uv.x - 1.0 + uv.y) * 0.707;
	float bent = noise(uv * 6.0) + 0.5 * noise(uv * 17.0) - 0.75, side = abs(p.y);
	float twig = stripes((p.x - side * 0.9 + bent * 0.20) * 10.0 + (p.y < 0.0 ? 0.4 : 0.0));
	float needle = stripes((p.x + side * (0.7 + bent * 0.4) + bent * 0.05) * 60.0);
	float inside = smoothstep(0.35, 0.95, textureLod(leaves, uv, max(log2(float(textureSize(leaves, 0).x)) - 4.0, 0.0)).a);
	float clumps = noise(uv * 13.0 + 5.0) * 0.6 + noise(uv * 37.0) * 0.4;
	float cut = twig * 0.45 + needle * 0.40 + (clumps - 0.5) * 0.9;
	return vec3(mix(0.08, 0.86, inside) - cut, clamp(1.15 - 0.35 * twig - 0.25 * needle - 0.55 * clumps, 0.0, 1.0), 1.0 - inside);
}

void main()
{
	float lod = clamp(textureQueryLod(leaves, in_uv).x, 0.0, 6.99);
	int level = int(lod);
	float boost = mix(cover[level >> 2][level & 3], cover[(level + 1) >> 2][(level + 1) & 3], fract(lod));
	vec4 texel = texture(leaves, in_uv);
	// A card seen on edge is only streaks.
	vec3 card = cross(dFdx(in_point), dFdy(in_point));
	float card_length = length(card);
	vec3 to_eye = normalize(in_to_eye);
	card = card_length > 1e-12 ? card / card_length : to_eye;
	boost *= smoothstep(0.02, 0.22, abs(dot(card, to_eye)));
	vec3 needles = screen.w > 0.5 ? bough(in_uv) : vec3(1.0);
	if (!(texel.a * boost >= ambient.w) || needles.x < 0.0) {
		discard;
	}
	vec3 picture = texel.rgb;
	if (screen.w > 0.5) {
		// Snow lies on the boughs and hangs at their rims; from below they are darker and green.
		float above = smoothstep(-0.15, 0.25, dot(card.z < 0.0 ? -card : card, to_eye));
		vec3 wood = luma(picture) * (screen.w < 1.5 ? vec3(0.64, 0.72, 0.64) : vec3(0.60, 0.72, 0.48));
		vec3 top = screen.w < 1.5 ? mix(wood, picture * 1.2 + 0.06, smoothstep(0.15, 0.55, needles.y)) : picture * 1.2;
		vec3 below = mix(wood, picture * 1.05, 0.25 + 0.75 * needles.z * smoothstep(0.2, 0.6, needles.y));
		picture = mix(below, top, above) * (0.60 + 0.60 * needles.y);
	}
	vec3 color = picture * in_light.rgb;
	float share = 0.0;
	if (sun.w > 0.5) {
		// Round as the crown is, with some of the single branch in it.
		vec3 n = normalize(in_normal);
		n = normalize(n + card * (dot(card, n) < 0.0 ? -0.55 : 0.55));
		float facing = dot(n, sun.xyz);
		float lit = max((facing + 0.3) / 1.3, 0.0) * mix(0.45, 1.0, in_light.w);
		lit = screen.w > 0.5 ? mix(lit, 0.45 * in_light.w, 0.35) : lit;		// light goes round and through the needles
		// Through the leaf (not the wood): stronger colour, strongest with the sun behind it.
		float leaf = smoothstep(0.02, 0.13, picture.g - 0.5 * (picture.r + picture.b));
		float behind = max(dot(to_eye, -sun.xyz), 0.0);
		float through = (0.22 * max(-facing, 0.0) + 0.55 * behind * behind * behind) * leaf * sun_color.w;
		vec3 glow = max(mix(vec3(luma(picture)), picture, 1.35), vec3(0.0)) * vec3(1.10, 1.20, 0.70);
		vec3 sunlight = (picture * lit + glow * through) * sun_color.rgb * tint.rgb;
		color += sunlight;
		share = luma(sunlight) / max(luma(color), 1e-4);
	}
	out_color = vec4(mix(fog_color.rgb, clamp(color, 0.0, 1.0), in_clear), 1.0);
	out_height = -clamp(share * screen.z * in_clear, 0.004, 1.0);
	out_motion = vec4(in_motion, 1.0);
	out_reactive = vec4(0.0);
}
