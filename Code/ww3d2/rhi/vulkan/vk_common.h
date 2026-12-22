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

/*
** Shared declarations of the Vulkan RHI backend.
**
** Model:
**  - Every resource keeps its contents in CPU memory in its D3D9 format, so Lock/Unlock and the
**    D3DX-style helpers behave exactly like D3D9. GPU copies are created/updated lazily when a
**    resource is used for drawing ("dirty" tracking), on the main thread.
**  - Render targets and depth buffers are GPU-only; reading them goes through explicit readback.
**  - All images we own stay in VK_IMAGE_LAYOUT_GENERAL; ordering is done with memory barriers.
*/

#ifdef _WIN32
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#endif

#include "../rhi.h"

#include <volk.h>

// VMA fetches Vulkan entry points at runtime (volk provides the loader).
#ifndef VMA_STATIC_VULKAN_FUNCTIONS
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#endif
#include <vk_mem_alloc.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace vkrhi {

class Device;

/*
** Formats (vk_format.cpp)
*/
struct FormatInfo
{
	unsigned BytesPerBlock;	// bytes per pixel, or per 4x4 block when Compressed
	bool Compressed;		// DXT1-5
	bool Depth;
	bool Known;
};

FormatInfo Get_Format_Info(D3DFORMAT format);
unsigned Get_Pitch(D3DFORMAT format, unsigned width);		// bytes per row (per block row when compressed)
unsigned Get_Rows(D3DFORMAT format, unsigned height);		// rows (block rows when compressed)
unsigned Get_Level_Size(D3DFORMAT format, unsigned width, unsigned height);

// The GPU format a D3D9 format is uploaded as. Uncompressed formats are converted to B8G8R8A8.
VkFormat Get_Upload_Format(D3DFORMAT format);
unsigned Get_Upload_Bytes(D3DFORMAT format);	// bytes per texel of Get_Upload_Format (uncompressed)
bool Convert_Bump_Row(D3DFORMAT format, const uint8_t *src, uint8_t *dst, unsigned width);	// bump formats -> SNORM upload

// Converts one row of 'width' pixels to/from 0xAARRGGBB (D3DCOLOR). False if unsupported.
bool Decode_Row(D3DFORMAT format, const uint8_t *src, uint32_t *dst, unsigned width);
bool Encode_Row(D3DFORMAT format, const uint32_t *src, uint8_t *dst, unsigned width);

// Decodes a full level (handles DXT) into 0xAARRGGBB. False if unsupported.
bool Decode_Image(D3DFORMAT format, const uint8_t *src, unsigned pitch, unsigned width, unsigned height, uint32_t *dst);
bool Encode_Image(D3DFORMAT format, const uint32_t *src, unsigned width, unsigned height, uint8_t *dst, unsigned pitch);

// D3DXLoadSurfaceFromSurface semantics on CPU memory.
struct CpuImage
{
	D3DFORMAT Format;
	unsigned Width;
	unsigned Height;
	unsigned Pitch;
	uint8_t *Bits;
};
HRESULT Load_Image_From_Image(const CpuImage &dst, const RECT *dst_rect, const CpuImage &src, const RECT *src_rect, DWORD filter, D3DCOLOR color_key);

/*
** Reference D3D9 profile (vk_interface.cpp)
*/
const D3DCAPS9 &Reference_Caps(void);
bool Reference_Supports_Format(D3DFORMAT display, DWORD usage, D3DRESOURCETYPE type, D3DFORMAT format);
bool Reference_Supports_Depth_Match(D3DFORMAT display, D3DFORMAT render_target, D3DFORMAT depth);

/*
** GPU image owned by a resource.
*/
struct GpuImage
{
	VkImage Image = VK_NULL_HANDLE;
	VmaAllocation Allocation = nullptr;
	VkImageView View = VK_NULL_HANDLE;				// all levels (sampling)
	VkImageView AttachmentView = VK_NULL_HANDLE;	// level 0 (render target / depth)
	VkFormat Format = VK_FORMAT_UNDEFINED;
	bool Initialized = false;						// transitioned UNDEFINED -> GENERAL
	unsigned Width = 0;
	unsigned Height = 0;
	unsigned Levels = 0;
	VkImageAspectFlags Aspect = 0;
	bool WrittenByGpu = false;	// written as attachment / transfer since the last read barrier
};

/*
** Logging
*/
void Log(const char *format, ...);

} // namespace vkrhi
