// The cloud field shared by the sky (ffp.frag) and the shadows on the ground (rt_weather.comp); vk_weather.cpp has the
// same function on the CPU (is the sun behind a cloud?). Define CLOUD_NOISE as the noise picture before including.
// Noise (512 x 512, tiling; r, g, b spread evenly over 0..1): r broad masses, g billows, b streaks of high cloud, a fine grain.

const float CLOUD_BASE = 420.0;			// height of the clouds' flat undersides (m, world z)
const float CLOUD_THICK = 110.0;

float Cloud_Lod(float metres, float tile)	// the mip level whose texels are 'metres' wide
{
	return max(log2(max(metres, 0.01) * 512.0 / tile), 0.0);
}

// The grain in slices 'size' m thick, blended: each slice from another part of the picture, so that the clouds are
// billows and not pillars.
float Cloud_Grain(vec2 q, float z, float tile, float size, float footprint)
{
	float at = z / size, k = floor(at);
	vec2 step_uv = vec2(0.371, 0.713), uv = q / tile + step_uv * k;
	float lod = Cloud_Lod(footprint, tile);
	float f = smoothstep(0.0, 1.0, at - k);
	float here = textureLod(CLOUD_NOISE, uv, lod).a;
	return f > 0.0 ? mix(here, textureLod(CLOUD_NOISE, uv + step_uv, lod).a, f) : here;
}

// How much cloud there could be at q (m, moving with the air), z m above the undersides: about -0.3 .. 1.3, half of it
// above 0.5. 'fine': how much of the finest grain.
float Cloud_Field(vec2 q, float z, float time, float footprint, float fine)
{
	float a = textureLod(CLOUD_NOISE, q / 1700.0, Cloud_Lod(footprint, 1700.0)).r;
	float b = textureLod(CLOUD_NOISE, vec2(0.8 * q.x + 0.6 * q.y, 0.8 * q.y - 0.6 * q.x + time * 1.3) / 1070.0, Cloud_Lod(footprint, 1070.0)).r;
	float g = textureLod(CLOUD_NOISE, vec2(0.28 * q.x - 0.96 * q.y + time * 0.9 + z * 0.3, 0.96 * q.x + 0.28 * q.y) / 610.0, Cloud_Lod(footprint, 610.0)).g;
	float e = Cloud_Grain(vec2(0.94 * q.x + 0.34 * q.y, 0.94 * q.y - 0.34 * q.x + time * 0.8), z, 383.0, 46.0, footprint);
	float field = smoothstep(0.0, 1.0, a * 0.6 + b * 0.4) + (g - 0.5) * 0.36 + (e - 0.5) * 0.28;
	if (fine > 0.0) {
		field += (Cloud_Grain(vec2(0.6 * q.x + 0.8 * q.y - time * 1.1, 0.6 * q.y - 0.8 * q.x), z, 149.0, 22.0, footprint) - 0.5) * 0.20 * fine;
	}
	return field;
}

// Above this the field is cloud.
float Cloud_Threshold(float cover)
{
	float closed = cover * cover * cover * cover;
	return 1.15 - cover - 0.45 * closed * closed;
}

// The sun's way through the clouds: flatter than this it would stretch them endlessly.
vec2 Cloud_Slant(vec3 to_sun)
{
	return to_sun.xy / max(to_sun.z, 0.35);
}
