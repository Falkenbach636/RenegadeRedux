// Natural rock: cliffs, mountains and caves of the levels (ffp.frag compiled with ROCK, vk_rocks.cpp). Their pictures are stretched over
// 15 to 60 metres. They keep giving the colour and the large shapes; what is finer comes from the sides, in metres
// on the world: the same picture much smaller, and a relief (normal_map = vk_rockmap.cpp: r bedded, g massive rock) with
// parallax, cracks, worn ledges. Everything depends on the place in the world alone, so neighbouring meshes, and a mesh
// and the layer blended over it, fit together.
// fall[0]: x -1 rock, -2 soil lying on rock; y 1 = rt_relight.comp lights the relief (its normal goes out with the motion),
// z how bedded (0..1), w depth (m). fall[1]: x snow on it, y 1 = soil lies on it by the vertices' alpha, z 1 = this is a
// layer over ground of another kind.

const float ROCK_TILE = 11.0;			// metres
const float ROCK_TEXELS = 2048.0;

struct RockPlane			// one side the world is looked at from
{
	vec3 ax, ay;			// its directions
	vec2 p;					// metres on it
	vec2 px, py;			// and per pixel
	vec2 slant;				// how far the view moves over it per metre into the rock
	vec2 shift_a, shift_b;	// two places in the relief (tiles), mixed so that nothing repeats
	float mixed;
	float bedded;
};

float Rock_Height(RockPlane s, vec2 p, float lod)
{
	vec2 a = textureLod(normal_map, p / ROCK_TILE + s.shift_a, lod).rg;
	if (s.mixed > 0.001) {
		a = mix(a, textureLod(normal_map, p / ROCK_TILE + s.shift_b, lod).rg, s.mixed);
	}
	return mix(a.g, a.r, s.bedded);
}

// The level's picture on this side, 'tile' metres wide: its light and dark against its own surroundings.
vec3 Rock_Grain(RockPlane s, vec2 p, float tile, float top)
{
	vec2 ux = s.px / tile, uy = s.py / tile;
	vec2 uv = vec2(p.x, -p.y) / tile + s.shift_a * 3.7;
	ux.y = -ux.y;
	uy.y = -uy.y;
	vec3 fine = textureGrad(tex0, uv, ux, uy).rgb / max(textureLod(tex0, uv, top - 3.0).rgb, vec3(0.04));
	if (s.mixed > 0.001) {
		uv += (s.shift_b - s.shift_a) * 3.7;
		fine = mix(fine, textureGrad(tex0, uv, ux, uy).rgb / max(textureLod(tex0, uv, top - 3.0).rgb, vec3(0.04)), s.mixed);
	}
	return fine;
}

struct RockSide
{
	vec3 slope;			// world: how the surface rises
	float height;
	float recess;		// lower than around it: > 0, higher: < 0 (share of the depth)
	float sun;			// 1 lit, 0 in the shade of the relief itself
	vec3 grain;
	float broad;		// the height without its details: which bed
};

RockSide Rock_Side(RockPlane s, float depth, vec3 to_sun, vec3 n, float near, float top)
{
	float pixel = sqrt(max(length(s.px) * length(s.py), 1e-12));
	float coarse = min(pixel * 2.0, max(length(s.px), length(s.py)));
	float lod = log2(max(coarse * ROCK_TEXELS / ROCK_TILE, 1e-4));
	vec2 p = s.p;
	if (near > 0.0) {
		// Into the relief along the view until it is met.
		int steps = int(mix(4.0, 8.0, near) + 0.5);
		float at = 0.0, layer = 1.0 / float(steps), before = 1.0, depth_at = 0.0, march = max(lod + 0.7, 0.0);
		vec2 move = s.slant * depth * near;
		for (int i = 0; i <= steps; ++i) {
			depth_at = float(i) * layer;
			float gap = (1.0 - Rock_Height(s, s.p + move * depth_at, march)) - depth_at;		// how far below the view
			if (gap <= 0.0) {
				at = i == 0 ? 0.0 : depth_at + layer * gap / max(before - gap, 1e-4);		// (gap is negative: back a little)
				break;
			}
			before = gap;
			at = depth_at;
		}
		p += move * clamp(at, 0.0, 1.0);
	}
	RockSide side;
	lod = max(lod, 0.0);
	float e = exp2(lod) * ROCK_TILE / ROCK_TEXELS * 0.75;
	float hx = Rock_Height(s, p + vec2(e, 0.0), lod) - Rock_Height(s, p - vec2(e, 0.0), lod);
	float hy = Rock_Height(s, p + vec2(0.0, e), lod) - Rock_Height(s, p - vec2(0.0, e), lod);
	vec2 rise = vec2(hx, hy) * depth / (2.0 * e);
	rise *= 1.0 / max(1.0, length(rise) / 2.2);
	side.slope = s.ax * rise.x + s.ay * rise.y;
	side.height = Rock_Height(s, p, lod);
	float around = Rock_Height(s, p, max(lod, 5.0) + 0.5), wide = Rock_Height(s, p, max(lod, 7.2));
	side.recess = (around - side.height) * 0.7 + (wide - around) * 0.5;
	side.broad = wide;
	side.sun = 1.0;
	float into = dot(to_sun, n);
	if (near > 0.0 && into > 0.02) {
		vec2 toward = vec2(dot(to_sun, s.ax), dot(to_sun, s.ay)) / max(into, 0.25) * depth;		// per whole depth upwards
		float shade = 0.0;
		for (int i = 1; i <= 3; ++i) {
			float up = float(i) * 0.11;
			shade = max(shade, (Rock_Height(s, p + toward * up, lod + 0.5) - side.height - up) * 7.0 / (1.0 + float(i) * 0.5));
		}
		side.sun = 1.0 - clamp(shade, 0.0, 1.0) * near;
	}
	side.grain = Rock_Grain(s, p, 5.3, top);
	float close = 1.0 - smoothstep(0.004, 0.014, pixel);
	if (close > 0.0) {
		// Chips and roughness finer than the relief's texels: the relief once more, small.
		vec2 q = p.yx * vec2(4.3, -4.3) + 2.9;
		float fine_lod = max(lod + 2.1, 0.0);
		float fe = exp2(fine_lod) * ROCK_TILE / ROCK_TEXELS * 0.75;
		RockPlane f = s;
		f.bedded = 0.0;
		float fx = Rock_Height(f, q + vec2(fe, 0.0), fine_lod) - Rock_Height(f, q - vec2(fe, 0.0), fine_lod);
		float fy = Rock_Height(f, q + vec2(0.0, fe), fine_lod) - Rock_Height(f, q - vec2(0.0, fe), fine_lod);
		vec2 chips = vec2(-fy, fx) * depth / (2.0 * fe) * 0.8 * close;		// (q is turned)
		chips *= 1.0 / max(1.0, length(chips) / 1.2);
		side.slope += s.ax * chips.x + s.ay * chips.y;
		side.recess += (Rock_Height(f, q, max(fine_lod, 5.5)) - Rock_Height(f, q, fine_lod)) * 0.35 * close;
	}
	if (pixel < 0.008) {
		vec2 uv = p.yx / 1.37 + s.shift_a * 3.7;
		float texels = top + log2(max(coarse / 1.37, 1e-6));
		vec3 fine = textureLod(tex0, uv, max(texels, 0.0)).rgb / max(textureLod(tex0, uv, top - 3.0).rgb, vec3(0.04));
		side.grain *= mix(vec3(1.0), fine, 0.7 * (1.0 - smoothstep(0.003, 0.008, pixel)));
	}
	return side;
}

struct Rock
{
	vec3 color;		// instead of the picture
	float light;	// on it
	vec3 normal;	// world
	float sun;
	float alpha;	// of a blended layer
	bool lit_later;
};

// Where a layer ends on rock it does not fade but fills the recesses first (or the rock's edges stand out first).
float Rock_Layer_Edge(float alpha, float height)
{
	float room = min(alpha, 1.0 - alpha) * 2.0;
	return mix(alpha, smoothstep(0.22, 0.78, alpha + height * room * 1.5), smoothstep(0.0, 0.1, room));
}

Rock Rock_Surface(vec2 uv)
{
	Rock rock;
	vec3 world = (inverse_view * vec4(in_view_position, 1.0)).xyz;
	vec3 wx = dFdx(world), wy = dFdy(world);
	vec2 ux = dFdx(uv), uy = dFdy(uv);
	float lod_uv = textureQueryLod(tex0, uv).y;
	vec3 to_eye = normalize((inverse_view * vec4(-in_view_position, 0.0)).xyz);
	vec3 flat_normal = cross(wx, wy);
	float length_2 = dot(flat_normal, flat_normal);
	flat_normal = length_2 > 1e-24 ? flat_normal * inversesqrt(length_2) : to_eye;
	if (dot(flat_normal, to_eye) < 0.0) {
		flat_normal = -flat_normal;
	}
	// The light falls on the flat triangles; a smooth normal decides from where the relief is laid on.
	vec3 n = flat_normal;
	vec3 smoothed = (inverse_view * vec4(in_rock_normal.xyz, 0.0)).xyz;
	length_2 = dot(smoothed, smoothed);
	smoothed = length_2 > 1e-4 ? smoothed * inversesqrt(length_2) : n;
	float distance = length(in_view_position);
	bool cover = fall[0].x < -1.5;		// soil lying on rock: only where it ends
	float depth = fall[0].w;

	// The place decides which parts of the relief are used, the same from all sides.
	float region = Value_Noise(world.xy / 13.0 + world.z * 0.031) * 7.0;
	float index = floor(region), part = region - index;
	float mixed = smoothstep(0.42, 0.58, part);
	vec2 shift_a = vec2(Hash_2(vec2(index, 3.0)), (Hash_2(vec2(index, 9.0)) - 0.5) * 0.10);
	vec2 shift_b = vec2(Hash_2(vec2(index + 1.0, 3.0)), (Hash_2(vec2(index + 1.0, 9.0)) - 0.5) * 0.10);
	float lift = ((Value_Noise(world.xy / 24.0 + 5.0) - 0.5) * 2.6 + (Value_Noise(vec2(world.z / 15.0, 2.5)) - 0.5) * 5.0) / ROCK_TILE;
	shift_a.y += lift;
	shift_b.y += lift;
	float patches = Value_Noise(world.xy / 17.0 + vec2(world.z * 0.10, 31.0)) * 0.65 + Value_Noise(world.xy / 6.0 + vec2(7.0, world.z * 0.23)) * 0.35;
	float bedded = fall[0].z * smoothstep(0.30, 0.65, patches);

	// The two sides that see it best.
	vec3 weight = pow(abs(smoothed), vec3(5.0)) * smoothstep(vec3(0.14), vec3(0.34), abs(n)) + 1e-5 * pow(abs(n), vec3(5.0));
	weight = max(weight / max(weight.x + weight.y + weight.z, 1e-6) - 0.06, vec3(0.0));
	int first = weight.x >= weight.y && weight.x >= weight.z ? 0 : weight.y >= weight.z ? 1 : 2;
	int second = first == 0 ? (weight.y >= weight.z ? 1 : 2) : first == 1 ? (weight.x >= weight.z ? 0 : 2) : (weight.x >= weight.y ? 0 : 1);
	float share = weight[second] / max(weight[first] + weight[second], 1e-6);
	float near = cover ? 0.0 : 1.0 - smoothstep(14.0, 30.0, distance);
	float top = log2(float(max(textureSize(tex0, 0).x, textureSize(tex0, 0).y)));
	vec3 to_sun = particle_sun.w > 0.5 ? particle_sun.xyz : vec3(0.0, 0.0, 1.0);

	float facing = dot(to_eye, smoothed);
	vec3 view_along = (to_eye - smoothed * facing) / max(facing, 0.40);		// (by the smooth normal: no jump from triangle to triangle)

	RockSide sides[2];
	for (int i = 0; i < 2; ++i) {
		int axis = i == 0 ? first : second;
		if (i == 1 && share < 0.175) {		// (too little to show in the blend below)
			sides[1] = sides[0];
			break;
		}
		RockPlane s;
		s.ax = axis == 0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
		s.ay = axis == 2 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
		s.p = vec2(dot(world, s.ax), dot(world, s.ay));
		s.px = vec2(dot(wx, s.ax), dot(wx, s.ay));
		s.py = vec2(dot(wy, s.ax), dot(wy, s.ay));
		s.slant = -vec2(dot(view_along, s.ax), dot(view_along, s.ay));
		s.shift_a = shift_a + vec2(float(axis) * 0.37, 0.0);
		s.shift_b = shift_b + vec2(float(axis) * 0.37, 0.0);
		s.mixed = mixed;
		s.bedded = axis == 2 ? 0.0 : bedded;		// seen from above there are no beds
		sides[i] = Rock_Side(s, depth, to_sun, n, near, top);
	}
	// Where two sides meet, the one that stands out further wins.
	float blend = smoothstep(0.35, 0.65, clamp(share + (sides[1].height - sides[0].height) * min(share, 1.0 - share), 0.0, 1.0));
	vec3 slope = mix(sides[0].slope, sides[1].slope, blend);
	float height = mix(sides[0].height, sides[1].height, blend), recess = mix(sides[0].recess, sides[1].recess, blend);
	float broad = mix(sides[0].broad, sides[1].broad, blend);
	vec3 grain = mix(sides[0].grain, sides[1].grain, blend);
	rock.sun = mix(sides[0].sun, sides[1].sun, blend);

	rock.alpha = 1.0;
	if (cover) {
		rock.alpha = Rock_Layer_Edge(in_diffuse.a, 0.5 - height);
	} else if (fall[1].z > 0.5) {
		rock.alpha = Rock_Layer_Edge(in_diffuse.a, height - 0.5);
	}
	rock.color = vec3(1.0);
	rock.light = 1.0;
	rock.normal = n;
	rock.lit_later = false;
	if (cover) {
		return rock;
	}

	// The picture as the level has it, without the smears: no finer than its own texels are long where it is stretched most.
	vec2 size = vec2(textureSize(tex0, 0));
	vec3 t = wx - n * dot(wx, n);
	t = dot(t, t) > 1e-20 ? normalize(t) : normalize(cross(n, vec3(0.3, 0.5, 0.81)));
	vec3 b = cross(n, t);
	float m00 = dot(wx, t), m10 = dot(wy, t), m11 = dot(wy, b), m01 = dot(wx, b), det = m00 * m11 - m01 * m10;
	float stretch = 1.0;
	if (abs(det) > 1e-14) {
		vec2 gu = (ux * m11 - uy * m01) / det * size, gv = (uy * m00 - ux * m10) / det * size;		// texels per metre along t and b
		float sum = dot(gu, gu) + dot(gv, gv), area = abs(gu.x * gv.y - gu.y * gv.x);
		float root = sqrt(max(sum * sum * 0.25 - area * area, 0.0));
		stretch = clamp(sqrt((sum * 0.5 + root) / max(sum * 0.5 - root, 1e-9)), 1.0, 12.0);
	}
	// The picture's own height: what is bright in it stands out.
	vec3 painted = vec3(0.0);
	if (abs(det) > 1e-14) {
		float step_lod = max(max(lod_uv, top - 6.5), 0.0);
		vec2 e = exp2(step_lod) / size;
		vec2 rise = vec2(Luma(textureLod(tex0, uv + vec2(e.x, 0.0), step_lod).rgb) - Luma(textureLod(tex0, uv - vec2(e.x, 0.0), step_lod).rgb),
			Luma(textureLod(tex0, uv + vec2(0.0, e.y), step_lod).rgb) - Luma(textureLod(tex0, uv - vec2(0.0, e.y), step_lod).rgb)) / (2.0 * e);
		vec2 along = vec2(dot(rise, ux), dot(rise, uy));		// per pixel
		along = vec2(along.x * m11 - along.y * m01, along.y * m00 - along.x * m10) / det;		// per metre
		painted = (t * along.x + b * along.y) * 0.5;
		painted *= 1.0 / max(1.0, length(painted) / 0.45);
	}
	float smear = log2(stretch) * 2.2 - 0.6 - max(10.0 - top, 0.0);		// (where it is hardly stretched it stays as it is)
	vec3 picture = smear > lod_uv ? textureLod(tex0, uv, max(smear, 0.0)).rgb : textureGrad(tex0, uv, ux, uy).rgb;
	vec3 mean = textureLod(tex0, uv, max(top - 4.0, 0.0)).rgb;

	// Snow and plants are no rock: hardly any cracks in them.
	float bright = Luma(picture);
	float snow = fall[1].x * smoothstep(0.50, 0.72, bright);
	float green = smoothstep(0.02, 0.12, (picture.g - max(picture.r, picture.b)) / max(bright, 0.05));
	float soil = fall[1].y > 0.5 ? smoothstep(0.35, 0.95, in_diffuse.a) : 0.0;
	float bare = (1.0 - snow * 0.75) * (1.0 - green * 0.45) * mix(1.0, 0.45, smoothstep(30.0, 160.0, distance));		// from afar the painted shapes count

	grain = clamp(mix(vec3(Luma(grain)), grain, 0.6), vec3(0.35), vec3(1.5));
	grain = mix(vec3(1.0), grain, 0.85 * mix(1.0, 0.4, snow));
	vec3 color = picture * grain;
	// Beds of different rock; what stands out is worn lighter, recesses are dark.
	color *= 1.0 + (broad - 0.5) * 0.18 * bare;
	float hollow = recess > 0.0 ? 1.0 / (1.0 + recess * 4.0 * bare) : 1.0 - recess * 0.30 * bare;
	color *= hollow;
	slope = (slope * mix(0.2, 1.0, bare) + painted) * (1.0 - soil);
	rock.normal = normalize(n - (slope - n * dot(n, slope)));
	// Dust, or snow, on what faces up.
	float ledge = smoothstep(0.35, 0.8, rock.normal.z - max(n.z, 0.0) * 0.6) * (1.0 - green);
	vec3 dust = fall[1].x > 0.5 ? vec3(max(max(mean.r, mean.g), mean.b) * 1.5) : mix(mean, vec3(Luma(mean)), 0.15) * 1.18;
	color = mix(color, dust, ledge * (fall[1].x > 0.5 ? 0.45 : 0.35));

	// The sky's light comes from above.
	rock.light = clamp(1.0 + (rock.normal.z - n.z) * 0.38, 0.5, 1.2);
	rock.lit_later = fall[0].y > 0.5;
	if (!rock.lit_later && particle_sun.w > 0.5) {
		// Not lit by rays: the sun here, as far as the baked light says it is there.
		float sunny = smoothstep(0.25, 0.75, Luma(in_diffuse.rgb)), ambient = 0.55;
		float before = max(dot(n, to_sun), 0.0), now = max(dot(rock.normal, to_sun), 0.0) * rock.sun;
		rock.light *= mix(1.0, clamp((now + ambient) / (before + ambient), 0.45, 1.6), 0.3 + 0.7 * sunny);
	}
	rock.color = color;
	if (any(isnan(rock.color)) || any(isinf(rock.color)) || any(isnan(rock.normal)) || isnan(rock.light) || isnan(rock.alpha) || isnan(rock.sun)) {
		rock.color = texture(tex0, uv).rgb;
		rock.light = 1.0;
		rock.normal = flat_normal;
		rock.alpha = 1.0;
		rock.sun = 1.0;
	}
	return rock;
}
