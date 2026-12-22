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

// DLSS Super Resolution through NVIDIA Streamline (vk_dlss.cpp). Only built with W3D_RHI_DLSS; without
// it (or without the Streamline DLLs next to the executable) every function reports "not available".

#include "vk_common.h"

namespace vkrhi {

struct UpscaleFrame
{
	VkCommandBuffer Cmd;
	const GpuImage *Color;		// render res, jittered
	const GpuImage *Depth;		// render res
	const GpuImage *Motion;		// render res, RG16F, render pixels, current -> previous
	const GpuImage *Reactive;	// render res, R8: 1 = trust the current frame (blended effects)
	const GpuImage *Output;		// output res, storage
	D3DMATRIX View;				// unjittered, D3D layout
	D3DMATRIX Projection;
	D3DMATRIX ClipToPreviousClip;
	float JitterX;				// render pixels (render pixel p shows the unjittered point p - jitter)
	float JitterY;
	bool Reset;
	uint32_t FrameIndex;
};

// Before vkCreateInstance: loads sl.interposer.dll (signature-checked) and initialises Streamline with
// DLSS. Returns the vkGetInstanceProcAddr to load Vulkan with (SL's proxy), or nullptr if unavailable.
PFN_vkGetInstanceProcAddr Dlss_Initialize(void);
bool Dlss_Available(void);
// After device creation: is DLSS supported on this GPU/driver?
bool Dlss_Check_Device(VkPhysicalDevice physical);
// Render resolution DLSS wants for this output size and render scale (scale picks the mode).
bool Dlss_Render_Size(unsigned output_width, unsigned output_height, float scale, unsigned &width, unsigned &height);
bool Dlss_Evaluate(const UpscaleFrame &frame);
// Before a device is destroyed (frees the DLSS feature resources).
void Dlss_Release_Device(void);
// Before the instance is destroyed.
void Dlss_Shutdown(void);

} // namespace vkrhi
