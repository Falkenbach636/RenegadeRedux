#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

// Sparks and chunks of explosions (rt_sparks.comp), six vertices each; and (mode 1) soft discs over the fire
// particles of the smoke pass, for the upscalers' reactive mask alone.

struct Spark
{
	vec4 position;
	vec4 velocity;
	vec4 look;
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Sparks { Spark sparks[]; };
struct Fire			// rt_smoke.comp SmokeParticle
{
	vec4 sphere, color, sun_light, light, fire;
};
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Fires
{
	vec4 header[4];
	Fire fires[];
};

layout(push_constant) uniform Constants
{
	mat4 view_projection;	// D3D layout
	vec4 eye;				// w = height of a pixel at 1 m
	vec4 screen;			// NDC offset (pixel centre + jitter), mode, brightness of the surroundings
	uvec2 address;
} pc;

layout(location = 0) out vec2 out_at;
layout(location = 1) flat out vec4 out_light;		// rgb, kind: 0 spark, 1 chunk, 2 mask
layout(location = 2) flat out float out_seed;

const vec2 CORNERS[6] = { vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(1.0, 1.0) };

void main()
{
	uint i = uint(gl_VertexIndex) / 6u;
	vec2 corner = CORNERS[uint(gl_VertexIndex) % 6u];
	gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
	out_at = corner;
	out_light = vec4(0.0);
	out_seed = float(i);
	if (pc.screen.z > 0.5) {
		Fire f = Fires(pc.address).fires[i];
		if (f.fire.x < 0.5 || f.fire.x > 3.5) {
			return;
		}
		vec3 to_eye = pc.eye.xyz - f.sphere.xyz;
		float distance = length(to_eye);
		vec3 middle = f.sphere.xyz + to_eye / max(distance, 1e-3) * min(f.sphere.w, distance * 0.7);
		vec3 right = normalize(cross(to_eye, vec3(0.0, 0.0, 1.0)) + vec3(1e-4, 0.0, 0.0));
		vec3 up = normalize(cross(right, to_eye));
		gl_Position = pc.view_projection * vec4(middle + (right * corner.x + up * corner.y) * f.sphere.w, 1.0);
		gl_Position.xy += pc.screen.xy * gl_Position.w;
		out_light = vec4(vec3(f.color.a), 2.0);
		return;
	}
	Spark s = Sparks(pc.address).sparks[i];
	if (s.position.w <= 0.0 || s.velocity.w <= 0.0) {
		return;
	}
	vec3 to_eye = pc.eye.xyz - s.position.xyz;
	float distance = length(to_eye);
	float fade = (1.0 - smoothstep(60.0, 90.0, distance)) * (s.look.y > 0.5 ? smoothstep(1.5, 4.0, distance) : smoothstep(0.4, 1.5, distance));
	if (fade <= 0.0) {
		return;
	}
	to_eye /= max(distance, 1e-3);
	float left = s.position.w / s.velocity.w;
	float pixel = distance * pc.eye.w;
	bool chunk = s.look.y > 0.5;
	float width = max(s.look.x, pixel * (chunk ? 0.6 : 0.75));
	float coverage = min(s.look.x / (pixel * (chunk ? 0.6 : 0.75)), 1.0);
	vec3 along, across;
	float half_length;
	if (chunk) {
		float turn = float(i) * 2.4 + s.position.w * (7.0 + float(i % 5u)) * (1.0 - s.look.w);
		vec3 right = normalize(cross(to_eye, vec3(0.0, 0.0, 1.0)) + vec3(1e-4, 0.0, 0.0));
		vec3 up = cross(right, to_eye);
		along = right * cos(turn) + up * sin(turn);
		half_length = width * 1.3;
		// It glows at first, then it is a dark bit of metal.
		float heat = smoothstep(0.72, 1.0, left);
		out_light = vec4(vec3(0.05, 0.045, 0.04) * pc.screen.w + vec3(1.0, 0.33, 0.06) * heat * heat, 1.0);
		coverage *= smoothstep(0.0, 0.15, left);
	} else {
		float speed = length(s.velocity.xyz);
		along = speed > 0.3 ? s.velocity.xyz / speed : vec3(0.0, 0.0, 1.0);
		half_length = max(width, min(speed * 0.016, 0.45));
		float heat = left * 1.15;
		out_light = vec4(vec3(3.0, 1.9, 0.9) * vec3(smoothstep(0.0, 0.35, heat), smoothstep(0.05, 0.9, heat), smoothstep(0.4, 1.2, heat)) * s.look.z, 0.0);
		out_light.rgb *= coverage;
	}
	across = cross(along, to_eye);
	across = normalize(dot(across, across) > 1e-6 ? across : vec3(1.0, 0.0, 0.0));
	vec3 centre = s.position.xyz - (chunk ? vec3(0.0) : along * half_length) + vec3(0.0, 0.0, chunk ? s.look.x * 0.5 : 0.01);
	gl_Position = pc.view_projection * vec4(centre + along * corner.y * half_length + across * corner.x * width, 1.0);
	gl_Position.xy += pc.screen.xy * gl_Position.w;
	out_seed = fade * (chunk ? coverage : 1.0);
}
