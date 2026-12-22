#ifndef CRYSTAL_GLSL
#define CRYSTAL_GLSL
// Tiberium crystal: a facet of a clear green body. The view ray is bent into the crystal and meets clouds and
// inner faces there (they shift against the surface as one moves), light soaks in from the far side, the edges
// and the facets that face the light glint, and the tips glow. No screen or ray lookups.
// Used by the planted shards (tiberium.frag) and the level's own crystal meshes (ffp.frag).

float Crystal_Hash(vec3 p)
{
	p = fract(p * vec3(0.1031, 0.1030, 0.0973));
	p += dot(p, p.yzx + 33.33);
	return fract((p.x + p.y) * p.z);
}

float Crystal_Noise(vec3 p)
{
	vec3 c = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	const vec2 o = vec2(0.0, 1.0);
	return mix(
		mix(mix(Crystal_Hash(c), Crystal_Hash(c + o.yxx), f.x), mix(Crystal_Hash(c + o.xyx), Crystal_Hash(c + o.yyx), f.x), f.y),
		mix(mix(Crystal_Hash(c + o.xxy), Crystal_Hash(c + o.yxy), f.x), mix(Crystal_Hash(c + o.xyy), Crystal_Hash(c + o.yyy), f.x), f.y), f.z);
}

// n: facet, towards the eye; v: to the eye; p: point (m), fixed to the crystal; size: its thickness (m);
// h: 0 base .. 1 tip; edge: 1 on an edge between facets; light: what falls on the ground here (baked);
// sun: direction, w = valid; sky: what the facets mirror; tint: -1 .. 1, yellowish to bluish green.
vec3 Crystal_Shade(vec3 n, vec3 v, vec3 p, float size, float h, float edge, vec3 light, vec4 sun, vec3 sky, float tint)
{
	float nv = clamp(dot(n, v), 0.0, 1.0);
	vec3 inside = refract(-v, n, 0.64);
	vec3 q = (p + inside * size * 0.55) / max(size, 0.01);
	float fine = 1.0 - smoothstep(0.25, 0.9, length(fwidth(p)) / max(size, 0.01) * 2.2);		// before it would shimmer
	float cloud = mix(0.5, Crystal_Noise(q * 2.1 + 7.0), fine);
	// Faces at the back, seen through the body: flat patches of different brightness with hard borders.
	vec3 cell = floor(vec3(dot(q, vec3(1.21, 0.43, 0.31)), dot(q, vec3(-0.52, 1.13, 0.27)), dot(inside, vec3(1.9, 2.3, 2.7))));
	float back = mix(0.5, Crystal_Hash(cell + 41.0), fine);

	const vec3 deep = vec3(0.002, 0.085, 0.038);
	vec3 body_color = vec3(0.035, 0.480, 0.185) + tint * vec3(-0.015, 0.06, 0.050);
	const vec3 hot = vec3(0.46, 1.00, 0.66);
	float s = 0.16 + 0.50 * h + (back - 0.5) * 0.70 + (cloud - 0.5) * 0.95 + (1.0 - nv) * 0.12;
	vec3 body = mix(deep, body_color, smoothstep(0.0, 0.62, s));
	body = mix(body, hot, smoothstep(0.62, 1.15, s) * 0.75);

	float amount = dot(light, vec3(0.299, 0.587, 0.114));
	vec3 to_sun = sun.w > 0.5 ? sun.xyz : vec3(0.40, 0.28, 0.872);
	float strength = sun.w > 0.5 ? 1.0 : 0.5;
	float facing = max(dot(n, to_sun), 0.0);
	float through = pow(clamp(dot(-v, to_sun) * 0.5 + 0.5, 0.0, 1.0), 3.0) * (0.35 + 0.65 * h);
	vec3 lit = light * (0.42 + strength * (0.80 * facing + 0.75 * through));
	float glow = 0.17 + 0.34 * h * h;
	vec3 color = body * (lit + glow);

	// Surface: mirrored sky above, green field below; glints.
	float fresnel = 0.05 + 0.95 * pow(1.0 - nv, 5.0);
	vec3 mirrored = reflect(-v, n);
	vec3 around = mix(vec3(0.02, 0.10, 0.03) * (amount + 0.15), sky, smoothstep(-0.15, 0.45, mirrored.z));
	color += around * fresnel * 0.65;
	float glint = pow(max(dot(mirrored, to_sun), 0.0), 90.0) * 1.5 + pow(max(dot(mirrored, to_sun), 0.0), 12.0) * 0.13;
	color += vec3(0.85, 1.0, 0.85) * glint * strength * (amount + 0.06);
	color += (body * 0.7 + vec3(0.10, 0.22, 0.10)) * edge * (amount * 0.55 + 0.12) * (0.25 + 0.75 * cloud + 0.8 * facing);
	if (any(isnan(color)) || any(isinf(color))) {
		return body_color * 0.3;
	}
	return clamp(color, 0.0, 1.8);
}

#endif
