// Body of the fixed-function vertex stage (ffp.vert, ffp_particle.vert).

// Direct3D 9 fixed-function vertex pipeline: transform, lighting, fog, texture coordinate
// generation and texture transforms.

#include "ffp_common.glsl"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec4 in_diffuse;	// D3DCOLOR read as B8G8R8A8_UNORM -> rgba
layout(location = 3) in vec4 in_specular;
layout(location = 4) in vec4 in_tex[4];		// missing components read as (0, 0, 0, 1)
layout(location = 8) in vec3 in_vertex_motion;	// per-vertex world motion (skins), else (0, 0, 0)
layout(location = 9) in vec4 in_welded_normal;	// smooth silhouettes: object-space welded normal, w = weight

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) out vec4 out_tex0;
layout(location = 3) out vec4 out_tex1;
layout(location = 4) out vec3 out_view_position;	// fog is evaluated per pixel
layout(location = 5) out vec3 out_motion;			// world-space object motion (previous - current)
layout(location = 6) out vec3 out_view_normal;		// generated normal maps (ffp.frag)
layout(location = 7) out vec4 out_pn_normal;		// smooth silhouettes (ffp_pn.tesc / .tese)

vec4 Material_Colour(int source, vec4 material)
{
	if ((vs_flags.x & VS_COLOR_VERTEX) != 0) {
		if (source == 1 && (vs_flags.x & VS_HAS_DIFFUSE) != 0) return in_diffuse;
		if (source == 2 && (vs_flags.x & VS_HAS_SPECULAR) != 0) return in_specular;
	}
	return material;
}

vec4 Input_Coords(int index, int count)
{
	vec4 t = in_tex[clamp(index, 0, 3)];
	// D3D pads fixed-function texture coordinates so that 2D coordinates pick up the
	// translation in the third matrix row: 1D (u,1,0,0), 2D (u,v,1,0), 3D (u,v,w,1).
	if (count == 1) return vec4(t.x, 1.0, 0.0, 0.0);
	if (count == 2) return vec4(t.xy, 1.0, 0.0);
	if (count == 3) return vec4(t.xyz, 1.0);
	return t;
}

vec4 Texture_Coords(int stage, vec3 position, vec3 normal)
{
	const ivec4 gen = tex_gen[stage];
	vec4 coords;
	if (gen.y == 1) {			// D3DTSS_TCI_CAMERASPACENORMAL
		coords = vec4(normal, 1.0);
	} else if (gen.y == 2) {	// D3DTSS_TCI_CAMERASPACEPOSITION
		coords = vec4(position, 1.0);
	} else if (gen.y == 3) {	// D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR
		coords = vec4(reflect(normalize(position), normal), 1.0);
	} else if (gen.y == 4) {	// D3DTSS_TCI_SPHEREMAP
		vec3 r = reflect(normalize(position), normal);
		float m = 2.0 * sqrt(r.x * r.x + r.y * r.y + (r.z + 1.0) * (r.z + 1.0));
		coords = vec4(r.x / m + 0.5, r.y / m + 0.5, 0.0, 1.0);
	} else {
		coords = Input_Coords(gen.x, gen.w);
	}
	if ((gen.z & 0xFF) != 0) {	// D3DTTFF_COUNTn: apply the texture matrix
		coords = tex_matrix[stage] * coords;
	}
	return coords;
}

void main()
{
	vec4 view_position = world_view * vec4(in_position, 1.0);
	vec3 position = view_position.xyz;
	vec3 normal = vec3(0.0);
	if ((vs_flags.x & VS_HAS_NORMAL) != 0) {
		normal = mat3(normal_matrix) * in_normal;
		if ((vs_flags.x & VS_NORMALIZE) != 0) {
			normal = normalize(normal);
		}
	}

	vec4 diffuse;
	vec4 specular;
	if ((vs_flags.x & VS_LIGHTING) != 0) {
		vec4 m_ambient = Material_Colour(mat_sources.x, mat_ambient);
		vec4 m_diffuse = Material_Colour(mat_sources.y, mat_diffuse);
		vec4 m_specular = Material_Colour(mat_sources.z, mat_specular);
		vec4 m_emissive = Material_Colour(mat_sources.w, mat_emissive);

		vec3 ambient_sum = vec3(0.0);
		vec3 diffuse_sum = vec3(0.0);
		vec3 specular_sum = vec3(0.0);
		vec3 n = normalize(normal);
		vec3 to_viewer = ((vs_flags.x & VS_LOCAL_VIEWER) != 0) ? normalize(-position) : vec3(0.0, 0.0, -1.0);

		for (int i = 0; i < vs_flags.z; ++i) {
			Light light = lights[i];
			vec3 l;
			float attenuation = 1.0;
			int type = int(light.position.w);
			if (type == 3) {
				l = -light.direction.xyz;
			} else {
				vec3 delta = light.position.xyz - position;
				float d = length(delta);
				if (d > light.direction.w) {
					continue;
				}
				l = delta / max(d, 1e-6);
				attenuation = 1.0 / max(light.attenuation.x + light.attenuation.y * d + light.attenuation.z * d * d, 1e-6);
				if (type == 2) {
					float rho = dot(-l, light.direction.xyz);
					float spot;
					if (rho > light.spot.x) {
						spot = 1.0;
					} else if (rho <= light.spot.y) {
						spot = 0.0;
					} else {
						spot = pow((rho - light.spot.y) / max(light.spot.x - light.spot.y, 1e-6), light.attenuation.w);
					}
					attenuation *= spot;
				}
			}
			float n_dot_l = max(dot(n, l), 0.0);
			ambient_sum += attenuation * light.ambient.rgb;
			diffuse_sum += attenuation * n_dot_l * light.diffuse.rgb;
			if ((vs_flags.x & VS_SPECULAR) != 0 && n_dot_l > 0.0) {
				vec3 h = normalize(l + to_viewer);
				specular_sum += attenuation * pow(max(dot(n, h), 0.0), misc.x) * light.specular.rgb;
			}
		}

		diffuse.rgb = m_emissive.rgb + m_ambient.rgb * (global_ambient.rgb + ambient_sum) + m_diffuse.rgb * diffuse_sum;
		diffuse.a = m_diffuse.a;
		specular = vec4(m_specular.rgb * specular_sum, 0.0);
		diffuse = clamp(diffuse, 0.0, 1.0);
		specular = clamp(specular, 0.0, 1.0);
	} else {
		diffuse = ((vs_flags.x & VS_HAS_DIFFUSE) != 0) ? in_diffuse : vec4(1.0);
		if (motion_misc.z > 0.5) {
			// Concrete whose baked sky light is strongly violet: nearly neutral, same brightness.
			float violet = smoothstep(0.03, 0.18, (diffuse.b - diffuse.g) / max(diffuse.b, 0.02));
			diffuse.rgb = mix(diffuse.rgb, dot(diffuse.rgb, vec3(0.299, 0.587, 0.114)) * vec3(0.95, 0.97, 1.14), 0.85 * violet);
		}
		specular = ((vs_flags.x & VS_HAS_SPECULAR) != 0) ? in_specular : vec4(0.0);
	}

#ifdef LIT_PARTICLES
	if (particle_params.z > 0.5) {
		diffuse.rgb *= Particle_Light(position);
	}
#endif
	out_diffuse = diffuse;
	out_specular = specular;
	out_tex0 = Texture_Coords(0, position, normal);
	out_tex1 = Texture_Coords(1, position, normal);
	out_view_position = position;
	out_view_normal = normal;
	vec3 welded = mat3(normal_matrix) * in_welded_normal.xyz;
	out_pn_normal = vec4(dot(welded, welded) > 1e-12 ? normalize(welded) : vec3(0.0), in_welded_normal.w);
	out_motion = (motion_delta * vec4(in_position, 1.0)).xyz + in_vertex_motion;

	vec4 clip = proj * view_position;
	// D3D9 samples at integer pixel coordinates, Vulkan at pixel centres: shift by half a pixel.
	clip.xy += misc.zw * clip.w;
	gl_Position = clip;
}
