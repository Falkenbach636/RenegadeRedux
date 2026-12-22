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

/*
** FidelityFX Super Resolution through the FidelityFX API (SDK 2.x, Vulkan).
**
** amd_fidelityfx_loader_vk.dll is loaded at run time (it picks amd_fidelityfx_upscaler_vk.dll from the
** same directory), so the game runs without it. Inputs are the same as for DLSS: jittered colour,
** depth and camera motion vectors at render resolution, all in VK_IMAGE_LAYOUT_GENERAL, which the
** FidelityFX Vulkan backend calls the "unordered access" state.
*/

#include "vk_fsr.h"

#ifdef W3D_RHI_FSR

#ifndef _WINDOWS
#define _WINDOWS	// ffx_api_loader.h only resolves the entry points for Windows builds that define this
#endif
#include <ffx_api.h>
#include <ffx_api_loader.h>
#include <vk/ffx_api_vk.h>
#include <ffx_upscale.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace vkrhi {

namespace {

HMODULE g_Loader = nullptr;
ffxFunctions g_Ffx = {};
ffxContext g_Context = nullptr;
VkDevice g_Device = VK_NULL_HANDLE;
VkPhysicalDevice g_Physical = VK_NULL_HANDLE;
unsigned g_MaxRenderWidth = 0, g_MaxRenderHeight = 0, g_OutputWidth = 0, g_OutputHeight = 0;
LARGE_INTEGER g_LastTime = {};

void Ffx_Message(uint32_t type, const wchar_t *message)
{
	char buffer[512];
	WideCharToMultiByte(CP_UTF8, 0, message, -1, buffer, sizeof(buffer), nullptr, nullptr);
	Log("fidelityfx (%u): %s\n", type, buffer);
}

FfxApiResource Resource_Of(const GpuImage &image, bool storage)
{
	FfxApiResourceDescription desc = {};
	desc.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
	desc.format = ffxApiGetSurfaceFormatVK(image.Format);
	desc.width = image.Width;
	desc.height = image.Height;
	desc.depth = 1;
	desc.mipCount = 1;
	desc.flags = FFX_API_RESOURCE_FLAGS_NONE;
	desc.usage = FFX_API_RESOURCE_USAGE_READ_ONLY;
	if (ffxApiIsDepthFormat(image.Format)) desc.usage |= FFX_API_RESOURCE_USAGE_DEPTHTARGET;
	if (ffxApiIsStencilFormat(image.Format)) desc.usage |= FFX_API_RESOURCE_USAGE_STENCILTARGET;
	if (storage) desc.usage |= FFX_API_RESOURCE_USAGE_UAV;
	return ffxApiGetResourceVK((void *)image.Image, desc, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
}

void Destroy_Context(void)
{
	if (g_Context != nullptr) {
		g_Ffx.DestroyContext(&g_Context, nullptr);
		g_Context = nullptr;
	}
	g_MaxRenderWidth = g_MaxRenderHeight = g_OutputWidth = g_OutputHeight = 0;
}

bool Ensure_Context(unsigned render_width, unsigned render_height, unsigned output_width, unsigned output_height)
{
	if (g_Context != nullptr && output_width == g_OutputWidth && output_height == g_OutputHeight &&
		render_width <= g_MaxRenderWidth && render_height <= g_MaxRenderHeight) {
		return true;
	}
	Destroy_Context();

	ffxCreateBackendVKDesc backend = {};
	backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
	backend.deviceContext.vkDevice = g_Device;
	backend.deviceContext.vkPhysicalDevice = g_Physical;
	backend.deviceContext.vkDeviceProcAddr = vkGetDeviceProcAddr;

	ffxCreateContextDescUpscaleVersion version = {};
	version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
	version.header.pNext = &backend.header;
	version.version = FFX_UPSCALER_VERSION;

	ffxCreateContextDescUpscale create = {};
	create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	create.header.pNext = &version.header;
	// LDR, gamma-encoded colour; render size may change with --render-scale.
	create.flags = FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
	if (getenv("OPENW3D_FSR_DEBUG") != nullptr) {
		create.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
	}
	// Room for any render scale up to native.
	create.maxRenderSize = { output_width, output_height };
	create.maxUpscaleSize = { output_width, output_height };
	create.fpMessage = Ffx_Message;
	const ffxReturnCode_t result = g_Ffx.CreateContext(&g_Context, &create.header, nullptr);
	if (result != FFX_API_RETURN_OK) {
		Log("FSR: context creation failed (%u)\n", unsigned(result));
		g_Context = nullptr;
		return false;
	}
	g_MaxRenderWidth = output_width;
	g_MaxRenderHeight = output_height;
	g_OutputWidth = output_width;
	g_OutputHeight = output_height;

	uint64_t provider = 0;
	ffxQueryGetProviderVersion query = {};
	query.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
	if (g_Ffx.Query(&g_Context, &query.header) == FFX_API_RETURN_OK) {
		provider = query.versionId;
		Log("FSR: context %ux%u (%s)\n", output_width, output_height, query.versionName ? query.versionName : "?");
	}
	(void)provider;
	return true;
}

} // namespace

bool Fsr_Initialize(VkDevice device, VkPhysicalDevice physical)
{
	g_Device = device;
	g_Physical = physical;
	if (g_Loader != nullptr) {
		return true;
	}
	wchar_t path[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	std::wstring dll(path);
	const size_t slash = dll.find_last_of(L"\\/");
	dll = (slash == std::wstring::npos ? std::wstring(L".") : dll.substr(0, slash)) + L"\\amd_fidelityfx_loader_vk.dll";
	g_Loader = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (g_Loader == nullptr) {
		Log("FSR: amd_fidelityfx_loader_vk.dll not found next to the executable\n");
		return false;
	}
	ffxLoadFunctions(&g_Ffx, g_Loader);
	if (!g_Ffx.CreateContext || !g_Ffx.DestroyContext || !g_Ffx.Query || !g_Ffx.Dispatch) {
		Log("FSR: loader DLL is missing entry points\n");
		FreeLibrary(g_Loader);
		g_Loader = nullptr;
		return false;
	}
	QueryPerformanceCounter(&g_LastTime);
	Log("FSR: FidelityFX loader ready\n");
	return true;
}

bool Fsr_Available(void)
{
	return g_Loader != nullptr;
}

bool Fsr_Evaluate(const UpscaleFrame &frame)
{
	if (!Fsr_Available() ||
		!Ensure_Context(frame.Color->Width, frame.Color->Height, frame.Output->Width, frame.Output->Height)) {
		return false;
	}
	LARGE_INTEGER now, frequency;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&frequency);
	const float delta_ms = float(double(now.QuadPart - g_LastTime.QuadPart) * 1000.0 / double(frequency.QuadPart));
	g_LastTime = now;

	ffxDispatchDescUpscale d = {};
	d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
	d.commandList = (void *)frame.Cmd;
	d.color = Resource_Of(*frame.Color, false);
	d.depth = Resource_Of(*frame.Depth, false);
	d.motionVectors = Resource_Of(*frame.Motion, false);
	d.reactive = Resource_Of(*frame.Reactive, false);
	d.output = Resource_Of(*frame.Output, true);
	// FSR takes the projection jitter in render pixels with the same convention we use
	// (clip += 2 * jitter / size, y flipped), and pixel-space motion vectors current -> previous.
	d.jitterOffset = { frame.JitterX, frame.JitterY };
	d.motionVectorScale = { 1.0f, 1.0f };
	d.renderSize = { frame.Color->Width, frame.Color->Height };
	d.upscaleSize = { frame.Output->Width, frame.Output->Height };
	static const char *sharpness = getenv("OPENW3D_FSR_SHARPNESS");
	d.enableSharpening = sharpness != nullptr;
	d.sharpness = sharpness ? std::clamp(float(atof(sharpness)), 0.0f, 1.0f) : 0.0f;
	d.frameTimeDelta = std::clamp(delta_ms, 1.0f, 100.0f);
	d.preExposure = 1.0f;
	d.reset = frame.Reset;
	// D3D perspective: _33 = f / (f - n), _43 = -n f / (f - n)
	const D3DMATRIX &p = frame.Projection;
	float near_plane = 0.1f, far_plane = 1000.0f;
	if (std::fabs(p._33) > 1e-6f && std::fabs(1.0f - p._33) > 1e-6f) {
		near_plane = -p._43 / p._33;
		far_plane = p._43 / (1.0f - p._33);
	}
	d.cameraNear = near_plane;
	d.cameraFar = far_plane;
	d.cameraFovAngleVertical = 2.0f * std::atan(1.0f / std::max(1e-6f, p._22));
	d.viewSpaceToMetersFactor = 1.0f;	// W3D units are metres
	d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
	if (getenv("OPENW3D_FSR_DEBUG") != nullptr && atoi(getenv("OPENW3D_FSR_DEBUG")) > 1) {
		d.flags |= FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW;
	}
	const ffxReturnCode_t result = g_Ffx.Dispatch(&g_Context, &d.header);
	if (result != FFX_API_RETURN_OK) {
		static unsigned logged = 0;
		if (logged++ < 3) {
			Log("FSR: dispatch failed (%u)\n", unsigned(result));
		}
		return false;
	}
	return true;
}

void Fsr_Shutdown(void)
{
	if (g_Loader != nullptr) {
		Destroy_Context();
	}
	g_Device = VK_NULL_HANDLE;
	// The loader DLL stays loaded; a new device re-creates the context.
}

} // namespace vkrhi

#else // !W3D_RHI_FSR

namespace vkrhi {

bool Fsr_Initialize(VkDevice, VkPhysicalDevice) { return false; }
bool Fsr_Available(void) { return false; }
bool Fsr_Evaluate(const UpscaleFrame &) { return false; }
void Fsr_Shutdown(void) {}

} // namespace vkrhi

#endif
