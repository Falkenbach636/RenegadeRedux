// Trees and bushes (tree.vert / tree.frag). Must match vkrhi::TreeConstants in vk_trees.cpp (std140).

layout(set = 0, binding = 0, std140) uniform Tree
{
	mat4 view;			// D3D layout
	mat4 proj;
	mat4 world;			// with the tree's sway
	mat4 world_before;
	vec4 eye;			// w = time (s)
	vec4 previous;		// x = last frame's time, y = motion wanted, z = branch sway (m, at the tips), w = leaf flutter (m)
	vec4 screen;		// NDC offset, how much of the sun a shadow takes away, 1 a snowy conifer / 2 a green one
	vec4 fog_color;
	vec4 fog;			// start, end, density, mode (+ 4 by range)
	vec4 sun;			// towards the sun, w = 1: the engine lights this tree with it
	vec4 sun_color;		// rgb, w = how much light comes through the leaves
	vec4 ambient;		// rgb, w = the alpha test's reference (0..1)
	vec4 light_position[3];		// world position, or the direction towards a directional light; w = 0 none, 1 point, 3 directional
	vec4 light_color[3];		// w = range
	vec4 light_attenuation[3];
	vec4 tint;			// material colour
	vec4 cover[2];		// per mip: factor on its alpha, so that leaves do not get thin in the distance
};
