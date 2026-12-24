// Lists of the 8 x 8 pixel tiles that have work for a pass, made by rt_surface.comp (vk_surface.cpp): a pass with TILE_LIST set is
// dispatched indirectly, one workgroup per tile of its list, and leaves the rest of its images as they were cleared.

const int RT_TILES_LIGHT = 0;		// surfaces that get the shadow / AO mask (not relit ones)
const int RT_TILES_GI = 1;			// dynamically lit surfaces (rt_gi.comp)
const int RT_TILES_REFLECT = 2;		// reflective ones
const int RT_TILES_WATER = 3;

layout(constant_id = 10) const int TILE_LIST = -1;	// -1: the whole screen
layout(constant_id = 11) const int IN_PLACE = 0;	// 1: 'result' is the world image itself; pixels that keep their colour need no write

layout(set = 1, binding = 5, std430) RT_TILES_ACCESS buffer RtTiles
{
	uvec4 rt_tile_args[4];	// VkDispatchIndirectCommand per list; w: its room (tiles)
	mat4 rt_vp;				// this frame's view-projection (the inverse of inverse_vp)
	uint rt_tiles[];		// tile x, y (16 bits each)
};

ivec2 rt_pixel()
{
	if (TILE_LIST < 0) {
		return ivec2(gl_GlobalInvocationID.xy);
	}
	uint tile = rt_tiles[uint(TILE_LIST) * rt_tile_args[0].w + gl_WorkGroupID.x];
	return ivec2(tile & 0xFFFFu, tile >> 16) * 8 + ivec2(gl_LocalInvocationID.xy);
}
