/*
** Command & Conquer Renegade(tm)
** Copyright 2026 OpenW3D Contributors.
**
** This program is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 3 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

// NVIDIA Reflex Low Latency + PC Latency (PCL) markers through Streamline (vk_reflex.cpp). Low-latency
// mode only (no frame generation). Off by default; OPENW3D_REFLEX=0/1/2 (off / on / on + boost)
// overrides Reflex_Set_Mode. Only built with W3D_RHI_DLSS; without it, without the Streamline DLLs, or
// on a GPU/driver without Reflex every function is a quiet no-op.

#include "vk_common.h"

namespace vkrhi {

enum class ReflexMode
{
	Off = 0,
	On = 1,			// sl::ReflexMode::eLowLatency
	Boost = 2,		// sl::ReflexMode::eLowLatencyWithBoost
};

// Requested mode (applied at the next Reflex_Simulation_Start). Must be non-Off before the Vulkan
// instance is created for Streamline to load the Reflex plugin at all.
void Reflex_Set_Mode(ReflexMode mode);
ReflexMode Reflex_Get_Mode(void);		// effective request (environment override included)
bool Reflex_Requested(void);			// load Streamline + Reflex at instance creation?
bool Reflex_Available(void);			// Reflex low latency usable on this GPU/driver (for UI)

// Called from vk_dlss.cpp only.
void Reflex_Initialized(bool loaded);		// after slInit: were Reflex/PCL among the loaded features?
void Reflex_Check_Device(VkPhysicalDevice physical);
void Reflex_Release_Device(void);
void Reflex_Shutdown(void);
void *Reflex_Frame_Token(void);			// current sl::FrameToken *, or nullptr outside a Reflex frame

// Per-frame markers, in this order. Reflex_Simulation_Start also runs slReflexSleep (the low-latency
// wait) before the simulation-start marker, so call it right before input is sampled.
void Reflex_Simulation_Start(void);
void Reflex_Simulation_End(void);
void Reflex_Render_Submit_Start(void);
void Reflex_Render_Submit_End(void);
void Reflex_Present_Start(void);
void Reflex_Present_End(void);

} // namespace vkrhi
