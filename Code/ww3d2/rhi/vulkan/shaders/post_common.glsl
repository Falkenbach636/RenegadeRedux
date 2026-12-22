// Shared by the depth of field and motion blur passes (vk_post.cpp).
//
// Push constants (PostConstants in vk_post.cpp):
//   reproject: current clip -> previous clip (inverse(VP) * VP_prev, D3D layout), camera motion
//   size:      x, y = output size (this pass), z, w = render size (depth / motion vectors)
//   params:    x = strength, y = motion vector image valid (1) / focus blend, z = proj _33 / _34, w = proj _43
//   extra:     x = max blur radius in output pixels, y = reset (focus), z, w unused
layout(push_constant) uniform Constants
{
	mat4 reproject;
	vec4 size;
	vec4 params;
	vec4 extra;
} pc;

// Closer than this (metres) is the first-person weapon or the player's own model: kept sharp and
// never smeared, since it moves with the camera.
const float NEAR_KEEP = 1.5;

// View distance (clip w) from a D3D depth value (perspective projection, row-vector layout, _34 = +-1):
// d = _33 / _34 + _43 / w, so w = _43 / (d - _33 / _34); params.z holds _33 / _34. Sky and cleared
// pixels (d = 1) give the far plane.
float linear_depth(float d)
{
	// The signs of _43 and the denominator flip together with the handedness; the result is positive.
	float denom = d - pc.params.z;
	float w = abs(denom) > 1e-9 ? pc.params.w / denom : 1e6;
	return w > 0.0 ? min(w, 1e6) : 1e6;
}
