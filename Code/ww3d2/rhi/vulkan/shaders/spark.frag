#version 460

// Sparks, chunks, and the reactive mask over fire (spark.vert). Premultiplied colour.

layout(location = 0) in vec2 in_at;
layout(location = 1) flat in vec4 in_light;
layout(location = 2) flat in float in_fade;

layout(location = 0) out vec4 out_color;
layout(location = 1) out vec4 out_motion;
layout(location = 2) out vec4 out_reactive;

void main()
{
	out_motion = vec4(0.0);
	float r2 = dot(in_at, in_at);
	if (in_light.w > 1.5) {
		out_color = vec4(0.0);
		out_reactive = vec4(clamp((1.0 - r2) * 2.0, 0.0, 1.0) * smoothstep(0.02, 0.3, in_light.r) * 0.85);
	} else if (in_light.w > 0.5) {
		// An angular chip.
		float edge = max(abs(in_at.x) + abs(in_at.y) * 0.45, abs(in_at.y) + abs(in_at.x) * 0.2);
		float alpha = (1.0 - smoothstep(0.75, 1.0, edge)) * in_fade;
		out_color = vec4(in_light.rgb * (0.7 + 0.6 * step(in_at.x, in_at.y * 0.4)) * alpha, alpha);
		out_reactive = vec4(alpha * 0.8);
	} else {
		// Brightest at its head, thinning out behind.
		float along = in_at.y * 0.5 + 0.5;
		float alpha = clamp(1.0 - in_at.x * in_at.x, 0.0, 1.0) * along * (1.0 - smoothstep(0.85, 1.0, along)) * in_fade;
		out_color = vec4(in_light.rgb * alpha * 1.5, 0.0);
		out_reactive = vec4(clamp(alpha * 1.5, 0.0, 1.0));
	}
}
