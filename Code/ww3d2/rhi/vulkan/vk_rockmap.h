#pragma once

#include <cstdint>
#include <vector>

namespace vkrhi
{
// The relief of rock for ffp.frag / rock.glsl: 'size' (a power of two) texels square, all mip levels, two 16 bit heights per
// texel (bedded, massive).
void Make_Rock_Relief(unsigned size, std::vector<std::vector<uint16_t>> &levels);
}
