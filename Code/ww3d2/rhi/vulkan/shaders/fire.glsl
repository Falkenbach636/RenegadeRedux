// Fireballs and flames as volumes, for rt_smoke.comp (which has value_noise). A fire particle: sphere = centre,
// radius; color.a = heat (1 fresh .. 0 gone); fire = kind (1 ball, 2 flame, 3 jet, 4 dust), seed, scale (m), 1 = without soot.

// Light of burning soot by its temperature, 0 .. ~1.3 (1 = white on screen; hardly more than that, or the tone
// mapping bleaches the orange to pink).
vec3 fire_color(float t)
{
	vec3 c = mix(vec3(0.0), vec3(0.42, 0.075, 0.012), smoothstep(0.08, 0.34, t));
	c = mix(c, vec3(0.98, 0.36, 0.055), smoothstep(0.28, 0.58, t));
	c = mix(c, vec3(1.12, 0.74, 0.22), smoothstep(0.55, 0.85, t));
	c = mix(c, vec3(1.22, 1.04, 0.60), smoothstep(0.85, 1.20, t));
	return mix(c, vec3(1.50, 1.26, 0.72), smoothstep(1.20, 1.65, t));		// the core of a fresh fireball: it blooms
}

// Turns the octaves against each other, so that the noise's lattice doesn't show.
const mat3 FIRE_TURN = mat3(0.00, 0.80, 0.60, -0.80, 0.36, -0.48, -0.60, -0.48, 0.64);

// Billows: rounded bumps with dark creases between them, 0..1 (mean ~0.6).
float billow_noise(vec3 p)
{
	p = FIRE_TURN * p;
	float a = 1.0 - abs(2.0 * value_noise(p) - 1.0);
	p = FIRE_TURN * p * 2.17 + 11.3;
	float b = 1.0 - abs(2.0 * value_noise(p) - 1.0);
	p = FIRE_TURN * p * 2.23 + 5.9;
	float c = 1.0 - abs(2.0 * value_noise(p) - 1.0);
	return 0.50 * a + 0.31 * b + 0.19 * c;
}

// A fireball at x: extinction per metre, temperature there. It is opaque and bright while hot; cooling, its
// billows turn to soot first, the creases between them glow on, and it thins out.
void fireball(vec3 x, vec4 sphere, float heat, vec4 fire, float time, out float sigma, out float temperature)
{
	sigma = 0.0;
	temperature = 0.0;
	vec3 d = (x - sphere.xyz) / sphere.w;
	float r = length(d);
	if (r >= 1.0) {
		return;
	}
	vec3 offset = vec3(fire.y * 7.13, fire.y * 3.71, fire.y * 1.93);
	float lobes = value_noise(FIRE_TURN * (d * 1.7 + offset * 1.31 - vec3(0.0, 0.0, time * 0.35)));
	float shape = 0.16 + 0.62 * lobes - r * (1.0 + 0.18 * max(-d.z, 0.0));
	if (shape <= -0.48) {
		return;		// outside, whatever the billows do
	}
	vec3 p = d * 3.1 + offset - vec3(0.0, 0.0, time * 0.6);
	float n = billow_noise(p);
	float depth = shape + 0.50 * n;		// inside the billows > 0
	float density = smoothstep(0.0, mix(0.32, 0.12, heat), depth);
	density *= smoothstep(0.0, 0.24, heat) * (1.0 - smoothstep(0.78, 1.0, r));
	sigma = density * mix(6.0, 7.0, heat) / sphere.w;
	float crease = 1.0 - n;
	if (fire.w > 0.5) {
		// A muzzle flash or a rocket's exhaust: burning gas without soot, it only fades.
		sigma = smoothstep(0.0, 0.55, depth) * heat * 2.6 / sphere.w;
		temperature = 0.46 + 1.45 * mix(0.6, 1.0, heat) * (1.0 - r * r) + 0.8 * (0.58 - n);
		return;
	}
	temperature = heat * (0.60 + 0.28 * heat * heat + 0.8 * clamp(depth, 0.0, 0.6)) + (crease - 0.41) * mix(1.35, 1.15, heat) * smoothstep(0.0, 0.35, heat);
	// The outside and the top go to soot first; the core, seen through a thinner outside, is yellow-white and shrinks.
	temperature -= (1.0 - heat) * (0.28 * r * r + 0.26 * d.z);
	float fresh = smoothstep(0.58, 0.95, heat);
	float core = smoothstep(0.0, 0.5, 0.40 + 0.48 * heat - r + 0.30 * (lobes - 0.5) + 0.22 * (crease - 0.4));
	temperature += core * fresh * 0.95;
	sigma *= mix(1.0, 0.22 + 0.78 * core, fresh);
}

// Dust blown along the ground: flat soft puffs under one noise field, so that they make one low cloud.
void dust(vec3 x, vec4 sphere, float opacity, vec4 fire, float time, out float sigma)
{
	vec3 d = (x - sphere.xyz) / sphere.w;
	d.z *= 2.1;
	float body = clamp(1.0 - dot(d, d), 0.0, 1.0);
	float n = 0.65 * value_noise(FIRE_TURN * x * 1.1 + fire.y + time * 0.15) + 0.35 * value_noise(FIRE_TURN * x * 2.9 - fire.y + time * 0.3);
	sigma = body * body * body * smoothstep(0.25, 1.0, n) * opacity / sphere.w;
}

// The jet of a flame thrower: many small soft puffs that run into each other. 'tint' is the authored colour: the gas
// burns blue at the nozzle.
void jet(vec3 x, vec4 sphere, vec3 tint, vec4 fire, float time, out float sigma, out vec3 light)
{
	vec3 d = (x - sphere.xyz) / sphere.w;
	float r2 = dot(d, d);
	float n = 0.6 * value_noise(x * 2.6 / max(fire.z, 0.2) + fire.y) + 0.4 * value_noise(x * 6.1 / max(fire.z, 0.2) - vec3(0.0, 0.0, time * 3.0));
	float density = clamp(1.0 - r2, 0.0, 1.0);
	density *= density * smoothstep(0.15, 0.75, n + 0.5 * density);
	sigma = density * 1.6 / sphere.w;
	float blue = smoothstep(0.1, 0.7, tint.b - tint.r);
	sigma *= 1.0 - 0.75 * blue;
	light = mix(fire_color(0.42 + 0.95 * (n - 0.25) + 0.15 * density), vec3(0.16, 0.22, 0.75), blue);
}

// Tongues of flame in a column around the particle; the noise lies in the world and rises, so that the particles
// of one fire burn as one (and share it: it is kept for the next particle of the same fire).
vec2 g_flame_key = vec2(-1.0);
vec4 g_flame_noise = vec4(0.0);		// bend, tongues, fine

void flame(vec3 x, vec4 sphere, float heat, vec4 fire, float time, bool fresh, out float sigma, out float temperature)
{
	sigma = 0.0;
	temperature = 0.0;
	vec3 d = (x - sphere.xyz) / sphere.w;
	float v = d.z * 0.5 + 0.5;
	if (v <= 0.0 || v >= 1.0 || dot(d.xy, d.xy) > 1.0) {
		return;
	}
	if (fresh || g_flame_key != fire.yz) {
		g_flame_key = fire.yz;
		float f = 1.0 / max(fire.z, 0.05);
		float rise = time * (0.9 + 2.1 * sqrt(fire.z)) * f;
		vec3 w = x * f + fire.y * vec3(3.1, 5.3, 0.7);
		vec3 slow = vec3(w.xy, w.z - rise * 0.6) * 1.3;
		g_flame_noise.xy = vec2(value_noise(slow + 31.7), value_noise(slow.yxz + 57.1)) - 0.5;
		w.xy += g_flame_noise.xy * 0.35;
		// (stretched upwards; the xy plane turned for each octave)
		vec3 a = vec3(w.x * 0.8 - w.y * 0.6, w.x * 0.6 + w.y * 0.8, w.z * 0.42 - rise * 0.42);
		g_flame_noise.z = 0.62 * value_noise(a * 3.6) + 0.38 * value_noise(vec3(a.y - a.x, a.x + a.y, a.z - rise * 0.10) * 5.9 + 3.3);
		g_flame_noise.w = value_noise(vec3(w.x * 1.3 + w.y, w.y * 1.3 - w.x, w.z * 0.5 - rise * 0.65) * 10.5);
	}
	vec2 side = d.xy / 0.64 + g_flame_noise.xy * 1.5 * v;
	float width = mix(0.95, 0.42, v) * smoothstep(0.0, 0.14, v);
	float n = g_flame_noise.z * 0.8 + g_flame_noise.w * 0.2;
	float body = 0.85 - length(side) / max(width, 0.02) + (n - 0.5) * mix(1.1, 4.2, v) - 0.35 * v;
	float density = smoothstep(0.0, 0.32, body) * (1.0 - smoothstep(0.7, 1.0, v));
	sigma = density * 2.6 * smoothstep(0.0, 0.4, heat) / sphere.w;
	temperature = (0.36 + 0.55 * clamp(body, 0.0, 1.0) + 0.8 * (g_flame_noise.w - 0.45) * smoothstep(0.0, 0.5, body) - 0.15 * v) *
		mix(0.75, 1.0, heat);
}
