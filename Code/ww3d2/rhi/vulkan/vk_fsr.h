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

// AMD FidelityFX Super Resolution through the FidelityFX API (vk_fsr.cpp). Only built with W3D_RHI_FSR;
// the FidelityFX DLLs are loaded from the executable's directory at run time.

#include "vk_dlss.h"	// UpscaleFrame

namespace vkrhi {

// After device creation. Loads the FidelityFX loader DLL; false if unavailable.
bool Fsr_Initialize(VkDevice device, VkPhysicalDevice physical);
bool Fsr_Available(void);
// Creates or re-creates the upscaler context for this output size, then records the dispatch.
bool Fsr_Evaluate(const UpscaleFrame &frame);
// Before the device is destroyed (the GPU must be idle).
void Fsr_Shutdown(void);

} // namespace vkrhi
