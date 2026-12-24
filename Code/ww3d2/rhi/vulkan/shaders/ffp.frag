#version 450
#extension GL_GOOGLE_include_directive : require

// Direct3D 9 fixed-function pixel pipeline: texture stages (colour/alpha ops), specular add,
// fog and alpha test.

#include "ffp_common.glsl"
#include "crystal.glsl"
#include "cracks.glsl"

layout(set = 0, binding = 1) uniform sampler2D tex0;
layout(set = 0, binding = 2) uniform sampler2D tex1;
layout(set = 0, binding = 3) uniform sampler2D normal_map;	// stage 0's generated normal map (stage_misc[0].z)
layout(set = 0, binding = 4) uniform sampler2D particle_depth;	// soft particles: the world depth before blended draws

layout(location = 0) in vec4 in_diffuse;
layout(location = 1) in vec4 in_specular;
layout(location = 2) in vec4 in_tex0;
layout(location = 3) in vec4 in_tex1;
layout(location = 4) in vec3 in_view_position;
layout(location = 5) in vec3 in_motion;
layout(location = 6) in vec3 in_view_normal;

layout(location = 0) out vec4 out_color;
// World pass only (second attachment, write-masked off for non-opaque draws): object motion for the
// motion-vector pass. Static geometry writes 0, so it also hides moving objects behind it.
layout(location = 1) out vec4 out_motion;
// World pass only: reactive mask for the upscalers (blended effects; MAX-blended, opaque draws write 0).
layout(location = 2) out vec4 out_reactive;

// D3DTA_*
const int TA_DIFFUSE = 0;
const int TA_CURRENT = 1;
const int TA_TEXTURE = 2;
const int TA_TFACTOR = 3;
const int TA_SPECULAR = 4;
const int TA_TEMP = 5;
const int TA_COMPLEMENT = 0x10;
const int TA_ALPHAREPLICATE = 0x20;

vec4 g_current;
vec4 g_temp;
vec4 g_texture;

vec4 Arg(int arg)
{
	vec4 v;
	switch (arg & 0xF) {
		case TA_DIFFUSE: v = in_diffuse; break;
		case TA_CURRENT: v = g_current; break;
		case TA_TEXTURE: v = g_texture; break;
		case TA_TFACTOR: v = tfactor; break;
		case TA_SPECULAR: v = in_specular; break;
		case TA_TEMP: v = g_temp; break;
		default: v = vec4(1.0); break;
	}
	if ((arg & TA_COMPLEMENT) != 0) v = 1.0 - v;
	if ((arg & TA_ALPHAREPLICATE) != 0) v = vec4(v.a);
	return v;
}

// One D3DTOP_* operation (on vec4; the caller picks rgb or a).
vec4 Op(int op, vec4 a1, vec4 a2, vec4 a0)
{
	switch (op) {
		case 2: return a1;											// SELECTARG1
		case 3: return a2;											// SELECTARG2
		case 4: return a1 * a2;										// MODULATE
		case 5: return a1 * a2 * 2.0;								// MODULATE2X
		case 6: return a1 * a2 * 4.0;								// MODULATE4X
		case 7: return a1 + a2;										// ADD
		case 8: return a1 + a2 - 0.5;								// ADDSIGNED
		case 9: return (a1 + a2 - 0.5) * 2.0;						// ADDSIGNED2X
		case 10: return a1 - a2;									// SUBTRACT
		case 11: return a1 + a2 - a1 * a2;							// ADDSMOOTH
		case 12: return mix(a2, a1, in_diffuse.a);					// BLENDDIFFUSEALPHA
		case 13: return mix(a2, a1, g_texture.a);					// BLENDTEXTUREALPHA
		case 14: return mix(a2, a1, tfactor.a);						// BLENDFACTORALPHA
		case 15: return a1 + a2 * (1.0 - g_texture.a);				// BLENDTEXTUREALPHAPM
		case 16: return mix(a2, a1, g_current.a);					// BLENDCURRENTALPHA
		case 17: return a1;											// PREMODULATE (approximation)
		case 18: return vec4(a1.rgb + a1.a * a2.rgb, a1.a);			// MODULATEALPHA_ADDCOLOR
		case 19: return vec4(a1.rgb * a2.rgb + a1.a, a1.a);			// MODULATECOLOR_ADDALPHA
		case 20: return vec4(a1.rgb + (1.0 - a1.a) * a2.rgb, a1.a);	// MODULATEINVALPHA_ADDCOLOR
		case 21: return vec4((1.0 - a1.rgb) * a2.rgb + a1.a, a1.a);	// MODULATEINVCOLOR_ADDALPHA
		case 24: {													// DOTPRODUCT3
			float d = clamp(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4.0, 0.0, 1.0);
			return vec4(d);
		}
		case 25: return a0 + a1 * a2;								// MULTIPLYADD
		case 26: return mix(a2, a1, a0);							// LERP
		default: return a1;
	}
}

vec2 Projected(vec4 coords, int flags)
{
	if ((flags & 256) != 0) {	// D3DTTFF_PROJECTED: divide by the last used component
		int count = flags & 0xFF;
		float q = count == 4 ? coords.w : count == 3 ? coords.z : coords.y;
		return coords.xy / q;
	}
	return coords.xy;
}

// D3D9 "vertex" fog as the reference driver evaluates it: per pixel, on the interpolated camera-space
// position (range or depth). Interpolating a per-vertex range fogs the inside of large triangles too much.
float Fog_Factor()
{
	if ((vs_flags.x & VS_FOG) == 0) {
		return 1.0;
	}
	float d = ((vs_flags.x & VS_RANGE_FOG) != 0) ? length(in_view_position) : abs(in_view_position.z);
	float fog = 1.0;
	if (vs_flags.y == 3) {			// D3DFOG_LINEAR
		fog = (fog_params.y - d) / max(fog_params.y - fog_params.x, 1e-6);
	} else if (vs_flags.y == 1) {	// D3DFOG_EXP
		fog = exp(-fog_params.z * d);
	} else if (vs_flags.y == 2) {	// D3DFOG_EXP2
		fog = exp(-(fog_params.z * d) * (fog_params.z * d));
	}
	return clamp(fog, 0.0, 1.0);
}

float Luma(vec3 c)
{
	return dot(c, vec3(0.299, 0.587, 0.114));
}

// Generated normal maps: the vertex lighting's diffuse share recomputed per pixel with the smooth and the
// bumped normal (the draw's lights, as ffp.vert); the colour is scaled by their ratio. Tangents come from
// screen derivatives of position and UV (cotangent frame), so no tangent data is needed.
float Bump_Factor(vec2 uv)
{
	vec3 p = in_view_position;
	vec3 n = normalize(in_view_normal);
	vec3 dp1 = dFdx(p), dp2 = dFdy(p);
	vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
	vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
	vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
	vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
	float scale = max(dot(t, t), dot(b, b));
	if (scale < 1e-20) {
		return 1.0;
	}
	scale = inversesqrt(scale);
	vec3 m = texture(normal_map, uv).xyz * 2.0 - 1.0;
	vec3 bumped = normalize(t * scale * m.x + b * scale * m.y + n * m.z);
	float smooth_light = 0.0, bumped_light = 0.0;
	float ambient = Luma(global_ambient.rgb) + Luma(mat_emissive.rgb) + 0.02;
	for (int i = 0; i < vs_flags.z; ++i) {
		Light light = lights[i];
		vec3 l;
		float attenuation = 1.0;
		int type = int(light.position.w);
		if (type == 3) {
			l = -light.direction.xyz;
		} else {
			vec3 delta = light.position.xyz - p;
			float d = length(delta);
			if (d > light.direction.w) {
				continue;
			}
			l = delta / max(d, 1e-6);
			attenuation = 1.0 / max(light.attenuation.x + light.attenuation.y * d + light.attenuation.z * d * d, 1e-6);
			if (type == 2) {
				float rho = dot(-l, light.direction.xyz);
				attenuation *= rho > light.spot.x ? 1.0 : (rho <= light.spot.y ? 0.0 :
					pow((rho - light.spot.y) / max(light.spot.x - light.spot.y, 1e-6), light.attenuation.w));
			}
		}
		float c = attenuation * Luma(light.diffuse.rgb);
		ambient += attenuation * Luma(light.ambient.rgb);
		smooth_light += c * max(dot(n, l), 0.0);
		bumped_light += c * max(dot(bumped, l), 0.0);
	}
	return clamp((bumped_light + ambient) / (smooth_light + ambient), 0.5, 1.6);
}

// Ground textures stretch one picture over many metres: up close its texels are as big as a hand. The same
// picture, much finer and turned, supplies the missing grain: its brightness against its own surroundings.
float Ground_Layer(vec2 uv, float scale, float angle, float texels)
{
	float c = cos(angle), s = sin(angle);
	vec2 fine = mat2(c, s, -s, c) * uv * scale;
	float near = textureQueryLod(tex0, uv).y + log2(scale);		// this layer's mip level: fades out before it blurs
	float strength = 1.0 - smoothstep(0.5, 3.0, near);
	if (strength <= 0.0) {
		return 1.0;
	}
	float around = Luma(textureLod(tex0, fine, max(texels - 4.5, 0.0)).rgb);
	float grain = Luma(texture(tex0, fine).rgb) / max(around, 0.03);
	return mix(1.0, clamp(grain, 0.45, 1.7), strength);
}

float Ground_Detail(vec2 uv)
{
	float texels = log2(float(textureSize(tex0, 0).x));
	float close = 1.0 - smoothstep(-0.5, 1.0, textureQueryLod(tex0, uv).y);		// only where the picture itself runs out
	float detail = Ground_Layer(uv, 5.3, 0.7, texels) * mix(1.0, Ground_Layer(uv, 21.7, 2.1, texels), 0.8);
	return mix(1.0, detail, motion_misc.w * mix(0.35, 1.0, close));
}

float Hash_2(vec2 p)
{
	p = fract(p * vec2(0.1031, 0.1030));
	p += dot(p, p.yx + 33.33);
	return fract((p.x + p.y) * p.x);
}

float Value_Noise(vec2 p)
{
	vec2 c = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(Hash_2(c), Hash_2(c + vec2(1.0, 0.0)), f.x), mix(Hash_2(c + vec2(0.0, 1.0)), Hash_2(c + vec2(1.0, 1.0)), f.x), f.y);
}

// Concrete, brick, metal: grain finer than the picture's texels, each octave gone before it would shimmer.
float Grain(vec2 uv)
{
	vec2 texel = uv * vec2(textureSize(tex0, 0));
	float width = max(length(dFdx(texel)), length(dFdy(texel)));		// texels per pixel
	float sum = 0.0;
	float size = 5.0, amount = 0.16;
	for (int k = 0; k < 4; ++k) {
		sum += (Value_Noise(texel / size + float(k) * 17.3) - 0.5) * amount * (1.0 - smoothstep(0.25, 0.6, width / size));
		size *= 0.42;
		amount *= 0.9;
	}
	return 1.0 - sum * motion_misc.w * 1.6;
}

bool Alpha_Test(float alpha)
{
	float a = floor(alpha * 255.0 + 0.5);
	float ref = misc.y;
	switch (ps_flags.x) {
		case 1: return false;		// NEVER
		case 2: return a < ref;		// LESS
		case 3: return a == ref;	// EQUAL
		case 4: return a <= ref;	// LESSEQUAL
		case 5: return a > ref;		// GREATER
		case 6: return a != ref;	// NOTEQUAL
		case 7: return a >= ref;	// GREATEREQUAL
		default: return true;		// ALWAYS / off
	}
}

// Waterfalls (vk_water.cpp; fall[] in ffp_common.glsl). The game scrolls one picture over a sheet at one speed. Here
// streaks and clots of several sizes fall at their own speeds, together with the same picture drawn out along the
// fall, and decide where the sheet is white foam and where it is thin, see-through water.

// Streaks of 'size' metres (across, along), or their mean where they get finer than the pixels.
float Streaks(vec2 p, vec2 size, vec2 footprint, float seed)
{
	float finest = max(footprint.x / size.x, footprint.y / size.y);
	return mix(Value_Noise(p / size + seed), 0.5, smoothstep(0.35, 1.0, finest));
}

vec4 Fogged(vec4 color)
{
	if (ps_flags.y != 0) {
		color.rgb = mix(fog_color.rgb, color.rgb, Fog_Factor());
	}
	return color;
}

// How far behind this fragment the opaque world is (m, along the view axis).
float Behind(void)
{
	float d = texelFetch(particle_depth, ivec2(gl_FragCoord.xy), 0).r;
	return proj[3][2] / max(d - proj[2][2], 1e-6) - in_view_position.z;
}

vec3 Fall_Light(vec3 baked)
{
	return max(baked, particle_ambient.rgb * 0.35);		// the bake leaves some vertices black
}

vec4 Fall_Sheet(void)
{
	bool creek = fall[0].x > 1.5;
	float time = fall[0].y;
	vec2 uv = in_tex0.xy - fall[2].zw;		// without the game's scrolling
	if (fall[0].z < 0.5) {
		uv = uv.yx;
	}
	vec2 p = vec2(uv.x * fall[1].z, uv.y * fall[0].w * fall[1].w);		// metres across, downstream
	vec2 footprint = vec2(length(vec2(dFdx(p.x), dFdy(p.x))), length(vec2(dFdx(p.y), dFdy(p.y))));
	float width = (fall[1].y - fall[1].x) * fall[1].z;
	float scale = clamp(width / 9.0, 0.4, 1.4);		// a spout's streaks are finer than a river's
	float speed = (creek ? 3.6 : 7.5) * mix(0.6, 1.0, clamp(scale, 0.0, 1.0));
	float stretch = creek ? 0.45 : 1.0;
	float z = (inverse_view * vec4(in_view_position, 1.0)).z;
	float above = z - fall[2].x;									// the pool
	float drop = clamp((fall[2].y - z) / max(fall[2].y - fall[2].x, 1.0), 0.0, 1.0);

	vec2 q = p;
	q.x += (Value_Noise(vec2(p.x * 0.6, (p.y - time * speed * 0.8) * 0.22) / scale) - 0.5) * 0.8 * scale;
	float sheet = Streaks(q - vec2(0.0, time * speed * 0.78), vec2(1.5, 9.0 * stretch) * scale, footprint, 3.1);
	vec2 strand_size = vec2(0.42, 4.2 * stretch) * scale;
	vec2 strand_at = q - vec2(0.0, time * speed);
	float strand = Streaks(strand_at, strand_size, footprint, 17.7);
	float thread = Streaks(q - vec2(0.0, time * speed * 1.28), vec2(0.13, 1.7 * stretch) * scale, footprint, 41.3);
	float clot = Streaks(q - vec2(0.0, time * speed * 1.1), vec2(0.34, 0.75) * scale, footprint, 71.9);

	// The game's own picture: its foam drawn out along the fall, twice.
	vec2 unit = vec2(fall[1].z, fall[1].w * fall[0].w);
	vec2 first = vec2(q.x, (q.y - time * speed) * (creek ? 0.8 : 0.5)) / unit;
	vec2 second = vec2(q.x * 1.7 + 3.1, (q.y - time * speed * 1.27) * (creek ? 1.1 : 0.8)) / unit;
	if (fall[0].z < 0.5) {
		first = first.yx;
		second = second.yx;
	}
	vec3 picture = texture(tex0, first).rgb * 0.55 + texture(tex0, second).rgb * 0.45;
	vec3 mean = textureLod(tex0, vec2(0.5), 16.0).rgb;
	float lace = clamp((Luma(picture) - Luma(mean)) * 2.2 + 0.5, 0.0, 1.0);

	float behind = Behind();
	float contact = creek ? 0.0 : 1.0 - smoothstep(0.1, 1.2, behind);					// water running over rock
	float splash = (1.0 - smoothstep(0.0, 2.6 * scale, above)) * smoothstep(-5.0, -2.5, above);				// about to hit the pool
	float f = lace * 0.40 + sheet * 0.16 + strand * 0.26 + thread * 0.26 + clot * 0.14;		// 0.6 on average
	f += (creek ? 0.13 + (lace - 0.5) * 0.3 : 0.06) + drop * 0.10 + contact * 0.04 + splash * 0.22;
	float foam = smoothstep(0.52, 0.98, f);

	// Relief: the strands catch the light on one side.
	float side = strand - Streaks(strand_at + vec2(0.1 * scale, 0.0), strand_size, footprint, 17.7);
	float relief = clamp(1.0 + side * 0.9 + (thread - 0.5) * 0.25, 0.6, 1.4);
	vec3 light = Fall_Light(in_diffuse.rgb);
	vec3 water = mean * vec3(0.68, 0.79, 0.81) * (0.75 + 0.5 * lace);
	vec3 white = mix(vec3(0.80, 0.86, 0.91), picture / max(Luma(picture), 0.05), 0.25);
	vec3 color = mix(water, white, foam) * light * relief;
	// Glints where the baked light says the sun gets there.
	if (particle_sun.w > 0.5) {
		float glint = thread * clot;
		color += light * light * smoothstep(0.5, 0.8, glint + side * 0.5) * 0.14;
	}

	// As see-through as the game's sheet on the whole: some falls hide a cave.
	float cover = textureLod(tex0, vec2(0.5), 16.0).a;
	float alpha = mix(clamp(cover * (creek ? 0.95 : 0.8) + (sheet - 0.5) * 0.35, 0.3, 0.95), 0.98, foam);
	if (!creek) {
		// Ragged sides instead of the picture's straight border.
		float from_side = min(uv.x - fall[1].x, fall[1].y - uv.x) * fall[1].z;
		float left = uv.x - fall[1].x < fall[1].y - uv.x ? 0.0 : 37.0;
		float rag = Value_Noise(vec2(left, (p.y - time * speed) / (2.6 * scale))) * 0.6 + Value_Noise(vec2(left + 9.0, (p.y - time * speed * 1.15) / (0.8 * scale))) * 0.4;
		float inset = rag * 1.3 * scale * mix(1.0, 0.35, splash);
		alpha *= smoothstep(inset * 0.5, inset + 0.55 * scale, from_side + (thread - 0.5) * 0.3 * scale);
	}
	alpha *= clamp(behind / 0.3, 0.0, 1.0);			// no hard line where rocks cut through
	alpha *= in_diffuse.a;
	return vec4(clamp(color, 0.0, 1.5), clamp(alpha, 0.0, 1.0));
}

vec4 Fall_Mist(void)
{
	float r2 = dot(in_tex0.xy, in_tex0.xy);
	float time = fall[0].y;
	vec2 n = in_tex0.xy * 1.3 + in_tex0.z;
	float noise = Value_Noise(n * 1.2 - vec2(0.0, time * 0.35)) * 0.6 + Value_Noise(n * 2.9 + vec2(7.0, -time * 0.6)) * 0.4;
	float body = clamp(1.0 - r2, 0.0, 1.0);
	float alpha = in_diffuse.a * body * body * smoothstep(0.15, 0.85, noise + body * 0.25) * 1.5;
	alpha *= clamp(Behind() / 1.2, 0.0, 1.0);
	return Fogged(vec4(Fall_Light(in_diffuse.rgb) * vec3(0.88, 0.93, 0.97), clamp(alpha, 0.0, 1.0)));
}

vec4 Fall_Foam(void)
{
	float time = fall[0].y;
	vec2 p = in_tex0.xy, half_size = in_tex0.zw;
	vec2 r = p / max(half_size, vec2(0.01));
	float mask = 1.0 - smoothstep(0.25, 1.0, length(r));
	vec2 drift = vec2(p.x - sign(p.x) * time * 0.25, p.y - time * 0.9);		// carried away from the fall
	float footprint = max(length(dFdx(p)), length(dFdy(p)));
	float noise = Streaks(drift, vec2(0.9), vec2(footprint), 5.0) * 0.5 + Streaks(drift * mat2(0.8, 0.6, -0.6, 0.8) + time * 0.2, vec2(0.33), vec2(footprint), 11.0) * 0.3 +
		Streaks(drift, vec2(0.12), vec2(footprint), 23.0) * 0.2;
	float foam = smoothstep(0.62, 0.95, noise + mask * 0.5) * smoothstep(0.0, 0.2, mask);
	return Fogged(vec4(Fall_Light(in_diffuse.rgb) * vec3(0.86, 0.92, 0.96), foam * 0.8));
}

// The level's own tiberium crystals: a few large triangles with a painted picture. The picture says where the
// crystal is bright (and, on "tiber_02", what is crystal at all: green); each triangle is cut into smaller facets.
vec4 Crystal_Mesh(void)
{
	vec3 world = (inverse_view * vec4(in_view_position, 1.0)).xyz;
	vec3 to_eye = normalize((inverse_view * vec4(-in_view_position, 0.0)).xyz);
	vec3 n = cross(dFdx(world), dFdy(world));
	float length_2 = dot(n, n);
	n = length_2 > 1e-24 ? n * inversesqrt(length_2) : to_eye;
	if (dot(n, to_eye) < 0.0) {
		n = -n;
	}
	// Facets: the nearest of a few points scattered around, each with its own tilt; a line between two of them.
	const float size = 0.19;
	vec3 at = world / size, c = floor(at);
	float first = 1e9, second = 1e9;
	vec3 tilt = vec3(0.0);
	for (int i = 0; i < 27; ++i) {
		vec3 cell = c + vec3(i % 3, (i / 3) % 3, i / 9) - 1.0;
		vec3 r = vec3(Crystal_Hash(cell + 3.0), Crystal_Hash(cell + 59.0), Crystal_Hash(cell + 113.0));
		vec3 delta = (cell + r - at) * vec3(1.0, 1.0, 0.13);		// tall and narrow
		float d = dot(delta, delta);
		if (d < first) {
			second = first;
			first = d;
			tilt = (r * 2.0 - 1.0) * vec3(1.0, 1.0, 0.6);
		} else if (d < second) {
			second = d;
		}
	}
	float footprint = length(fwidth(world)) / size;
	float fine = 1.0 - smoothstep(0.15, 0.6, footprint);
	vec3 facet = normalize(n + tilt * 0.42 * fine);
	if (dot(facet, to_eye) < 0.02) {
		facet = n;
	}
	float line = (1.0 - smoothstep(0.0, 1.6, (sqrt(second) - sqrt(first)) / max(footprint, 1e-4))) * fine;
	vec3 picture = texture(tex0, in_tex0.xy).rgb;
	vec3 broad = textureLod(tex0, in_tex0.xy, log2(float(textureSize(tex0, 0).x)) - 4.0).rgb;
	float bright = clamp(0.22 + Luma(broad) * 1.0 + (Luma(picture) - Luma(broad)) * 0.4, 0.0, 1.0);
	float green = fall[0].y > 0.5 ? 1.0 : smoothstep(0.35, 0.8, (picture.g - (picture.r + picture.b) * 0.5) / max(Luma(picture), 0.04));
	vec3 crystal = Crystal_Shade(facet, to_eye, world, 0.26, bright, line * 0.16, in_diffuse.rgb, particle_sun, fog_color.rgb, tilt.x * 0.3);
	return vec4(crystal, green);
}

// One crack: 'd' metres from its middle, which lies towards 'e'; 'width' half its width, 'depth' how deep (m); 'eye' the way
// the view moves over the ground per metre it goes down. x: open (share of the pixel), y: its bottom seen, z: its walls
// seen, w: the raised edge beside it.
vec4 Crack_Profile(float d, vec2 e, float width, float depth, vec2 eye, float pixel)
{
	if (width < 0.0015) {
		return vec4(0.0);
	}
	float share = min(1.0, 2.0 * width / pixel);
	float open = (1.0 - smoothstep(max(width - pixel * 0.7, 0.0), width + pixel * 0.7, d)) * share;
	// Looking in at a slant, the near edge hides the bottom and the far wall shows.
	float deep = abs(d - dot(e, eye) * depth);
	float bottom = 1.0 - smoothstep(width * 0.15, max(width * 1.05, width * 0.15 + pixel), deep);
	bottom = mix(bottom, 0.5, clamp(pixel / width - 1.0, 0.0, 1.0));
	float rim = smoothstep(width * 0.9, width + 0.015, d) * (1.0 - smoothstep(width + 0.015, width + 0.05 + width * 1.5, d));
	return vec4(open, open * bottom, open * (1.0 - bottom), rim);
}

// Dried-out tiberium soil: the picture of the ground around the field (tex1), laid the same way, a little darker, dry
// and cracked, with the light of the crystal clusters standing on it. rgb what the light falls on; 'glow' gives light.
vec3 Cracked_Soil(out vec3 glow, out float field)
{
	vec3 world = (inverse_view * vec4(in_view_position, 1.0)).xyz;
	vec3 n = cross(dFdx(world), dFdy(world));
	float length_2 = dot(n, n);
	n = length_2 > 1e-24 ? n * inversesqrt(length_2) : vec3(0.0, 0.0, 1.0);
	// On the ground plane; steep banks from the side.
	bool flat_ground = abs(n.z) > 0.45;
	vec3 ax = flat_ground || abs(n.x) <= abs(n.y) ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
	vec3 ay = flat_ground ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
	vec2 p = vec2(dot(world, ax), dot(world, ay));
	vec2 px = dFdx(p), py = dFdy(p);
	float long_side = max(length(px), length(py)), short_side = min(length(px), length(py));
	float pixel = max(max(sqrt(long_side * short_side) * 1.2, long_side * 0.4), 1e-5);		// metres

	vec2 uv = vec2(dot(fall[1].xy, p) + fall[2].x, dot(fall[1].zw, p) + fall[2].y);
	vec2 ux = vec2(dot(fall[1].xy, px), dot(fall[1].zw, px)), uy = vec2(dot(fall[1].xy, py), dot(fall[1].zw, py));
	bool known = fall[0].z > 0.5;
	vec3 around = known ? textureGrad(tex1, uv, ux, uy).rgb : vec3(0.46, 0.39, 0.30);
	vec3 mean = known ? textureLod(tex1, uv, max(log2(float(textureSize(tex1, 0).x)) - 2.0, 0.0)).rgb : around;

	field = 1.0;
	vec2 q = Crack_Warp(p);
	TibGround ground = TibGround(0.0, 0.0, 0.0, vec2(1.0, 0.0), 9.0, 0.0);
	if (fall[0].w > 0.5 && flat_ground) {
		float ragged = Crack_Noise(p * 1.3 + 70.0) * 0.65 + Crack_Noise(p * 4.1 + 15.0) * 0.35;
		field = smoothstep(0.02, 0.75, Tib_Field(normal_map, p) + (ragged - 0.5) * 0.35);
		ground = Tib_Clusters(normal_map, p, q);
	}
	vec3 ray = -normalize((inverse_view * vec4(-in_view_position, 0.0)).xyz);		// from the eye
	vec3 az = cross(ax, ay);
	vec2 slant = vec2(dot(ray, ax), dot(ray, ay)) / max(abs(dot(ray, az)), 0.40);

	// One network: the borders of the mud plates, the finer pieces these break into, and the cracks out of the
	// clusters' feet. Near a cluster they are wide, deep and lit from inside, further away narrow, dry and dark.
	float heat = ground.heat;
	vec4 plate = Crack_Border(q / CRACK_PLATE);
	float far = smoothstep(0.10, 0.45, pixel / CRACK_PLATE);
	float width = mix(0.005, 0.018, smoothstep(0.25, 0.80, Crack_Noise(p * 0.9 + 3.3))) + 0.024 * heat * heat;
	vec4 crack = Crack_Profile(plate.z * CRACK_PLATE, plate.xy, width, width * 1.1, slant, pixel);
	vec2 tilt = plate.xy * crack.w;				// edges curl up: their outer side falls towards the crack
	if (ground.root < 1.0) {
		vec4 root = Crack_Profile(ground.root, ground.to_root, ground.root_width, ground.root_width * 1.2, slant, pixel);
		tilt = mix(tilt, ground.to_root * root.w, step(crack.w, root.w));
		crack = max(crack, root);
	}
	float near = 1.0 - smoothstep(0.08, 0.35, pixel / CRACK_PIECE), tone = plate.w;
	if (near > 0.0) {
		vec4 piece = Crack_Border((q + 11.3) / CRACK_PIECE);
		float fine_width = 0.0055 * smoothstep(0.30, 0.60, Crack_Noise(p * 1.1 + 51.0)) + 0.0095 * smoothstep(0.15, 0.9, heat);	// not every plate is breaking up
		vec4 fine = Crack_Profile(piece.z * CRACK_PIECE, piece.xy, fine_width, fine_width * 1.2, slant, pixel) * near;
		tilt += piece.xy * fine.w * 0.6 * (1.0 - crack.w);
		crack.xyz = max(crack.xyz, fine.xyz);
		crack.w = max(crack.w, fine.w * 0.6);
		tone = mix(tone, piece.w, 0.4 * near);
	}
	tilt *= 1.0 - far;
	crack = mix(crack, vec4(0.05, 0.02, 0.03, 0.0), far);
	float open = clamp(crack.x, 0.0, 1.0);

	// Dry: the picture with less colour and contrast, warmer, darker.
	vec3 dry = mix(around, mean, 0.15);
	dry = mix(dry, Luma(dry) * vec3(1.10, 0.99, 0.82), 0.45) * 0.80 * mix(0.90, 1.10, tone);
	vec3 to_sun = particle_sun.w > 0.5 ? particle_sun.xyz : vec3(0.45, 0.30, 0.84);
	float relief = (1.0 + 0.20 * crack.w) * clamp(1.0 + dot(tilt, vec2(dot(to_sun, ax), dot(to_sun, ay))) * 0.75, 0.45, 1.6);
	dry *= relief * mix(1.0, 0.14, open);
	// A greenish cast inside, and from afar, where single clusters no longer show.
	float afar = smoothstep(25.0, 90.0, length(in_view_position));
	dry = mix(dry, Luma(dry) * vec3(0.80, 1.22, 0.62), 0.18 + 0.34 * afar);
	dry *= mix(1.0, 0.16, ground.shade);
	vec3 soil = mix(around, dry, field);

	// The level's baked light is strongly green over the fields: the ground shows it only a little.
	vec3 light = max(in_diffuse.rgb, vec3(0.02));
	soil *= mix(vec3(1.0), clamp(Luma(light) / light, 0.3, 2.5), 0.7 * field);
	soil *= min(1.0, 0.66 / Luma(light));		// and it was made brighter than around it, for a dark picture

	// Light out of the cracks: their bottom, less on the walls, a little on the edges above.
	float lit = heat * (0.35 + 0.65 * heat);
	float inside = (crack.y * 1.35 + crack.z * 0.14) * lit * (1.0 - ground.shade * 0.5);
	inside += crack.w * (1.0 - open) * lit * 0.16;
	// The pools lie on the plates: grain, relief and cracks stay in them.
	float grain = clamp(Luma(around) / max(Luma(mean), 0.05), 0.5, 1.6);
	float pool = ground.pool * (1.0 - ground.shade * 0.7) * mix(0.55, 1.0, grain - 0.3) * relief * (1.0 - open * 0.92) * 0.95;
	glow = (mix(vec3(0.14, 0.74, 0.20), vec3(0.66, 1.00, 0.62), clamp(inside * 0.8, 0.0, 1.0)) * inside +
		mix(vec3(0.20, 0.72, 0.22), vec3(0.72, 1.00, 0.66), clamp(pool * 0.9, 0.0, 1.0)) * pool) * field;
	if (any(isnan(soil)) || any(isinf(soil)) || any(isnan(glow)) || any(isinf(glow)) || isnan(field)) {
		field = 0.0;
		glow = vec3(0.0);
		return vec3(0.35, 0.30, 0.23);
	}
	glow = min(glow, vec3(1.6));
	return soil;
}

// Tiberium ground that is not soil (the meteorite on Complex): the green veins give a soft light to the soil around them.
vec3 Tiberium_Ground(vec3 color)
{
	float top = log2(float(textureSize(tex0, 0).x));
	vec3 near = textureLod(tex0, in_tex0.xy, max(top - 6.0, 0.0)).rgb, wide = textureLod(tex0, in_tex0.xy, max(top - 4.4, 0.0)).rgb;
	float vein = max(near.g - max(near.r, near.b), 0.0) * 0.6 + max(wide.g - max(wide.r, wide.b), 0.0) * 0.8;
	// The painted specks are as bright as the crystals themselves: deeper green, so that those stand out.
	float speck = clamp((color.g - max(color.r, color.b)) * 1.6, 0.0, 1.0);
	color *= mix(vec3(1.0), vec3(0.36, 0.50, 0.46), speck);
	return color + vec3(0.015, 0.20, 0.035) * smoothstep(0.02, 0.5, vein);
}

#ifdef ROCK
layout(location = 7) in vec4 in_rock_normal;		// smooth (vk_rocks.cpp)
#include "rock.glsl"
#endif
#include "sky_clouds.glsl"

void main()
{
	if (fall[0].x > 6.5 && fall[0].x < 7.5) {
		out_color = Sky_Clouds();
		out_motion = vec4(0.0);
		out_reactive = vec4(0.0);
		return;
	}
	vec4 slope_water = vec4(0.0);
	float slope = 0.0;			// creeks: how much of the fall's look, by how steep the surface is
	if (fall[0].x > 1.5 && fall[0].x < 2.5) {
		float up = dot(in_view_normal, vec3(inverse_view[0][2], inverse_view[1][2], inverse_view[2][2])) / max(length(in_view_normal), 1e-4);
		slope = 1.0 - smoothstep(0.70, 0.93, abs(up));
		slope_water = Fall_Sheet();
		if (any(isnan(slope_water)) || any(isinf(slope_water)) || isnan(slope)) {
			slope = 0.0;
			slope_water = vec4(0.0);
		}
	} else if (fall[0].x > 0.5 && fall[0].x < 4.5) {
		vec4 water = fall[0].x < 1.5 ? Fogged(Fall_Sheet()) : fall[0].x < 3.5 ? Fall_Mist() : Fall_Foam();
		if (any(isnan(water)) || any(isinf(water))) {
			water = vec4(0.0);
		}
		out_color = water;
		out_motion = vec4(0.0);
		out_reactive = vec4(clamp(water.a * motion_misc.y, 0.0, 1.0));
		return;
	}
	if (ps_flags.w != 0) {	// debug draw
		out_color = vec4(1.0, 0.0, 1.0, 1.0);
		out_motion = vec4(0.0);
		out_reactive = vec4(0.0);
		return;
	}
	// Before any branching: derivatives need the whole quad.
	float bump = stage_misc[0].z != 0 ? Bump_Factor(Projected(in_tex0, tex_gen[0].z)) : 1.0;
	bool crystal = fall[0].x > 4.5 && fall[0].x < 5.5;
	vec4 crystal_color = crystal ? Crystal_Mesh() : vec4(0.0);
	float ground = motion_misc.w > 0.0 ? Ground_Detail(Projected(in_tex0, tex_gen[0].z)) :
		motion_misc.w < 0.0 ? Grain(Projected(in_tex0, tex_gen[0].z)) : 1.0;
	g_current = in_diffuse;
	g_temp = vec4(0.0);
	vec2 bump_offset = vec2(0.0);
	float luminance = 1.0;

	bool cracked = fall[0].x > 5.5 && fall[0].x < 6.5 && fall[0].y > 0.5;
	vec3 soil_glow = vec3(0.0);
	float soil_field = 0.0;
	vec3 soil = cracked ? Cracked_Soil(soil_glow, soil_field) : vec3(0.0);

#ifdef ROCK
	Rock rock = Rock_Surface(Projected(in_tex0, tex_gen[0].z));
#endif

	for (int stage = 0; stage < 2; ++stage) {
		ivec4 color = stage_color[stage];
		ivec4 alpha = stage_alpha[stage];
		if (color.x <= 1) {		// D3DTOP_DISABLE ends the cascade
			break;
		}

		vec4 coords = stage == 0 ? in_tex0 : in_tex1;
		vec2 uv = Projected(coords, tex_gen[stage].z) + bump_offset;
		if (stage_misc[stage].y != 0) {
			g_texture = stage == 0 ? texture(tex0, uv) : texture(tex1, uv);
			if (stage == 0 && cracked) {
				g_texture.rgb = soil;
			} else if (stage == 0 && motion_misc.w != 0.0) {
				g_texture.rgb *= ground;
			}
#ifdef ROCK
			if (stage == 0 && fall[0].x > -1.5) {
				g_texture.rgb = rock.color;
			}
#endif
		} else {
			g_texture = vec4(0.0, 0.0, 0.0, 1.0);
		}

		if (color.x == 22 || color.x == 23) {
			// BUMPENVMAP(LUMINANCE): this stage's texture perturbs the next stage's coordinates.
			vec4 m = bump_matrix[stage];
			vec2 duv = g_texture.xy;
			bump_offset = vec2(m.x * duv.x + m.z * duv.y, m.y * duv.x + m.w * duv.y);
			if (color.x == 23) {
				luminance = clamp(g_texture.z * bump_luminance[stage].x + bump_luminance[stage].y, 0.0, 1.0);
			}
			continue;
		}
		bump_offset = vec2(0.0);

		vec4 result_color = Op(color.x, Arg(color.y), Arg(color.z), Arg(color.w));
		vec4 result_alpha = alpha.x <= 1 ? g_current : Op(alpha.x, Arg(alpha.y), Arg(alpha.z), Arg(alpha.w));
		vec4 result = clamp(vec4(result_color.rgb, color.x == 24 ? result_color.a : result_alpha.a), 0.0, 1.0);
		if (stage_misc[stage].x == TA_TEMP) {
			g_temp = result;
		} else {
			g_current = result;
		}
	}

	vec4 color = g_current;
	color.rgb *= luminance * bump;
#ifdef ROCK
	color = vec4(color.rgb * rock.light, rock.alpha < 1.0 ? rock.alpha : color.a);
#endif
	if (ps_flags.z != 0) {
		color.rgb = clamp(color.rgb + in_specular.rgb, 0.0, 1.0);
	}
	slope_water.a = max(slope_water.a, color.a * 0.97);
	color = mix(color, slope_water, slope);
	if (crystal) {
		color.rgb = mix(color.rgb, crystal_color.rgb, crystal_color.a);
	} else if (cracked) {
		color.rgb = max(color.rgb, color.rgb + soil_glow * max(vec3(1.0) - color.rgb * 0.85, vec3(0.12)));		// (in the sun there is less room above the ground)
	} else if (fall[0].x > 7.5) {
		color.rgb *= fall[0].y;		// the sun behind clouds (vk_weather.cpp)
	} else if (fall[0].x > 5.5) {
		color.rgb = Tiberium_Ground(color.rgb);
	}
	if (ps_flags.y != 0) {
		color.rgb = mix(fog_color.rgb, color.rgb, Fog_Factor());
	}
	if (ps_flags.x != 0 && !Alpha_Test(color.a)) {
		discard;
	}
	// Soft particles: fade where the particle comes close to the geometry behind it.
	if (particle_params.x > 0.0) {
		float d = texelFetch(particle_depth, ivec2(gl_FragCoord.xy), 0).r;
		float scene_z = proj[3][2] / max(d - proj[2][2], 1e-6);	// D3D projection: d = p22 + p32 / z
		float fade = clamp((scene_z - in_view_position.z) / particle_params.x, 0.0, 1.0);
		if (particle_params.y > 1.5) {
			color.rgb *= fade;
		} else {
			color.a *= fade;
		}
	}
	out_color = color;
	out_motion = vec4(in_motion, vs_flags.w != 0 ? 0.75 : 1.0);		// (0.75: a thing that moves, no traces on it)
#ifdef ROCK
	if (rock.lit_later) {
		out_motion = vec4(rock.normal, 2.0 + clamp(rock.sun, 0.0, 1.0));		// rt_relight.comp; motion.comp knows it stands still
	}
#endif
	float reactive = 0.0;
	if (motion_misc.x == 1.0) {
		reactive = color.a;
	} else if (motion_misc.x == 2.0) {
		reactive = max(color.r, max(color.g, color.b));
	} else if (cracked) {
		reactive = clamp(Luma(soil_glow), 0.0, 0.5);		// the glow does not follow the relit ground
	} else if (crystal) {
		reactive = crystal_color.a * 0.45;		// glints; and its own light does not follow the relit ground
	}
	out_reactive = vec4(clamp(reactive * motion_misc.y, 0.0, 1.0));
}
