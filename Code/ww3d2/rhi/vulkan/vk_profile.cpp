/*
**	Command & Conquer Renegade(tm)
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

/*
** OPENW3D_RT_PROFILE=1: GPU time of each ray traced pass, averaged over 60 frames, in _vulkan.log;
** =2: the steps of the larger passes too ("relight rays", "relight filter", ...).
*/

#include "vk_device.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace vkrhi {

// name nullptr: the start of the frame's passes; otherwise the end of the pass 'name' ('step': of a step inside a pass).
void Device::Rt_Mark(VkCommandBuffer cmd, const char *name, bool step)
{
	static const int level = getenv("OPENW3D_RT_PROFILE") != nullptr ? std::max(atoi(getenv("OPENW3D_RT_PROFILE")), 1) : 0;
	const uint32_t MARKS = 48;
	if (level < (step ? 2 : 1)) {
		return;
	}
	if (RtMarkPool == VK_NULL_HANDLE) {
		VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		info.queryType = VK_QUERY_TYPE_TIMESTAMP;
		info.queryCount = MARKS * FRAME_COUNT;
		if (vkCreateQueryPool(Dev, &info, nullptr, &RtMarkPool) != VK_SUCCESS) {
			RtMarkPool = VK_NULL_HANDLE;
			return;
		}
	}
	std::vector<const char *> &marks = RtMarks[FrameIndex];
	if (name == nullptr) {
		static std::map<std::string, double> sums;
		static int frames = 0;
		uint64_t ticks[MARKS] = {};
		if (marks.size() > 1 && vkGetQueryPoolResults(Dev, RtMarkPool, MARKS * FrameIndex, uint32_t(marks.size()), sizeof(ticks), ticks,
			sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			for (size_t i = 1; i < marks.size(); ++i) {
				sums[marks[i]] += ticks[i] > ticks[i - 1] ? double(ticks[i] - ticks[i - 1]) * RtTimestampPeriod * 1e-6 : 0.0;
			}
			if (++frames == 60) {
				std::string line;
				double total = 0.0;
				for (const auto &pass : sums) {
					char text[64];
					snprintf(text, sizeof(text), "%s %.2f, ", pass.first.c_str(), pass.second / frames);
					line += text;
					total += pass.second / frames;
				}
				Log("RT profile (ms): %stotal %.2f (%ux%u)%c", line.c_str(), total, SceneColor.Width, SceneColor.Height, 10);
				sums.clear();
				frames = 0;
			}
		}
		marks.clear();
		vkCmdResetQueryPool(cmd, RtMarkPool, MARKS * FrameIndex, MARKS);
	} else if (marks.empty() || marks.size() >= MARKS) {
		return;
	}
	vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, RtMarkPool, MARKS * FrameIndex + uint32_t(marks.size()));
	marks.push_back(name != nullptr ? name : "start");
}

} // namespace vkrhi
