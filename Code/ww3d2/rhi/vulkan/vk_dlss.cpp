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
** DLSS Super Resolution through NVIDIA Streamline (SDK 2.x, Vulkan).
**
** Integration (Streamline programming guide, "Vulkan"): sl.interposer.dll is loaded at run time, and
** volk takes its vkGetInstanceProcAddr. SL's proxies of vkCreateInstance/vkCreateDevice then add the
** extensions, features and queues DLSS needs, and its vkQueuePresentKHR hook runs SL's per-frame
** bookkeeping; every other function comes straight from vulkan-1.dll. The SL API itself (slInit,
** slEvaluateFeature, ...) is forwarded to the DLL by the small shims below, so the game still starts
** when the Streamline DLLs are absent; DLSS is then simply unavailable.
**
** Streamline and DLSS are NVIDIA proprietary software (see the SDK licence) and are not part of this
** GPLv3 code base: the SDK headers are only used at build time, the DLLs are loaded if present.
*/

#ifdef W3D_RHI_DLSS
// sl_security.h uses the Windows 8 WinTrust signature API; this file only (the game targets Windows 7+,
// and verifyEmbeddedSignature is only reached when the DLSS DLLs are present, i.e. on Windows 10+).
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "vk_dlss.h"
#include "vk_reflex.h"

#ifdef W3D_RHI_DLSS

#include <sl.h>
#include <sl_dlss.h>
#include <sl_helpers_vk.h>
#include <sl_security.h>

#include <cmath>
#include <cstring>
#include <string>

namespace {

HMODULE g_Interposer = nullptr;
bool g_Initialized = false;
bool g_Supported = false;
PFN_vkGetInstanceProcAddr g_GetInstanceProcAddr = nullptr;

template <typename T>
T *Proc(const char *name)
{
	return g_Interposer ? reinterpret_cast<T *>(GetProcAddress(g_Interposer, name)) : nullptr;
}

std::wstring Exe_Directory(void)
{
	wchar_t path[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	std::wstring dir(path);
	const size_t slash = dir.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring(L".") : dir.substr(0, slash);
}

void Sl_Log(sl::LogType type, const char *message)
{
	if (type != sl::LogType::eInfo) {
		vkrhi::Log("streamline: %s", message);
	}
}

} // namespace

/*
** SL API shims (sl_core_api.h declares these extern "C"; the SDK's inline helpers call them).
*/
#define SL_FORWARD(name, signature, call_args)                                        \
	extern "C" sl::Result name signature                                              \
	{                                                                                 \
		static auto *fn = Proc<PFun_##name>(#name);                                   \
		return fn ? fn call_args : sl::Result::eErrorNotInitialized;                  \
	}

SL_FORWARD(slInit, (const sl::Preferences &pref, uint64_t sdk_version), (pref, sdk_version))
SL_FORWARD(slShutdown, (), ())
SL_FORWARD(slIsFeatureSupported, (sl::Feature feature, const sl::AdapterInfo &info), (feature, info))
SL_FORWARD(slSetTagForFrame, (const sl::FrameToken &frame, const sl::ViewportHandle &viewport, const sl::ResourceTag *tags, uint32_t count, sl::CommandBuffer *cmd), (frame, viewport, tags, count, cmd))
SL_FORWARD(slSetConstants, (const sl::Constants &values, const sl::FrameToken &frame, const sl::ViewportHandle &viewport), (values, frame, viewport))
SL_FORWARD(slEvaluateFeature, (sl::Feature feature, const sl::FrameToken &frame, const sl::BaseStructure **inputs, uint32_t count, sl::CommandBuffer *cmd), (feature, frame, inputs, count, cmd))
SL_FORWARD(slFreeResources, (sl::Feature feature, const sl::ViewportHandle &viewport), (feature, viewport))
SL_FORWARD(slGetFeatureFunction, (sl::Feature feature, const char *function_name, void *&function), (feature, function_name, function))
SL_FORWARD(slGetNewFrameToken, (sl::FrameToken *&token, const uint32_t *frame_index), (token, frame_index))

namespace vkrhi {

namespace {

const sl::ViewportHandle kViewport(0);
unsigned g_OutputWidth = 0;
unsigned g_OutputHeight = 0;
sl::DLSSMode g_Mode = sl::DLSSMode::eOff;

sl::DLSSMode Mode_For_Scale(float scale)
{
	if (scale >= 0.99f) return sl::DLSSMode::eDLAA;
	if (scale >= 0.66f) return sl::DLSSMode::eMaxQuality;
	if (scale >= 0.58f) return sl::DLSSMode::eBalanced;
	if (scale >= 0.49f) return sl::DLSSMode::eMaxPerformance;
	return sl::DLSSMode::eUltraPerformance;
}

sl::DLSSOptions Options(unsigned width, unsigned height, sl::DLSSMode mode)
{
	sl::DLSSOptions options;
	options.mode = mode;
	options.outputWidth = width;
	options.outputHeight = height;
	options.colorBuffersHDR = sl::Boolean::eFalse;	// the fixed-function world is LDR
	return options;
}

void To_Sl(const D3DMATRIX &in, sl::float4x4 &out)
{
	static_assert(sizeof(sl::float4x4) == sizeof(D3DMATRIX), "matrix layout");
	memcpy(&out, &in, sizeof(out));		// both row-major, row-vector convention
}

bool Invert(const D3DMATRIX &in, D3DMATRIX &out)
{
	double a[4][8];
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) {
			a[i][j] = in.m[i][j];
			a[i][j + 4] = i == j ? 1.0 : 0.0;
		}
	}
	for (int c = 0; c < 4; ++c) {
		int p = c;
		for (int r = c + 1; r < 4; ++r) {
			if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
		}
		if (std::fabs(a[p][c]) < 1e-30) return false;
		for (int j = 0; j < 8; ++j) std::swap(a[p][j], a[c][j]);
		const double s = 1.0 / a[c][c];
		for (int j = 0; j < 8; ++j) a[c][j] *= s;
		for (int r = 0; r < 4; ++r) {
			if (r != c) {
				const double f = a[r][c];
				for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j];
			}
		}
	}
	for (int i = 0; i < 4; ++i) {
		for (int j = 0; j < 4; ++j) out.m[i][j] = float(a[i][j + 4]);
	}
	return true;
}

sl::Resource Resource_Of(const GpuImage &image, VkImageUsageFlags usage)
{
	sl::Resource r(sl::ResourceType::eTex2d, (void *)image.Image, nullptr, (void *)image.View, VK_IMAGE_LAYOUT_GENERAL);
	r.width = image.Width;
	r.height = image.Height;
	r.nativeFormat = uint32_t(image.Format);
	r.mipLevels = 1;
	r.arrayLayers = 1;
	r.flags = 0;
	r.usage = usage;
	return r;
}

} // namespace

PFN_vkGetInstanceProcAddr Dlss_Initialize(void)
{
	if (g_Initialized) {
		return g_GetInstanceProcAddr;
	}
	const std::wstring dir = Exe_Directory();
	const std::wstring interposer = dir + L"\\sl.interposer.dll";
	if (GetFileAttributesW(interposer.c_str()) == INVALID_FILE_ATTRIBUTES) {
		Log("DLSS: sl.interposer.dll not found next to the executable%c", 10);
		return nullptr;
	}
	// Only load an NVIDIA-signed interposer (it is loaded into the game process).
	if (!sl::security::verifyEmbeddedSignature(interposer.c_str())) {
		Log("DLSS: sl.interposer.dll has no valid NVIDIA signature, not loading it%c", 10);
		return nullptr;
	}
	g_Interposer = LoadLibraryW(interposer.c_str());
	if (g_Interposer == nullptr) {
		Log("DLSS: sl.interposer.dll could not be loaded%c", 10);
		return nullptr;
	}

	const wchar_t *paths[] = { dir.c_str() };
	// Reflex low latency (vk_reflex.cpp) only when requested; never frame generation.
	const bool reflex = Reflex_Requested();
	const sl::Feature features[] = { sl::kFeatureDLSS, sl::kFeatureReflex, sl::kFeaturePCL };
	sl::Preferences prefs;
	prefs.showConsole = false;
	prefs.logLevel = sl::LogLevel::eDefault;
	prefs.pathsToPlugins = paths;
	prefs.numPathsToPlugins = 1;
	prefs.logMessageCallback = Sl_Log;
	// No over-the-air updates or downloaded plugins: only the DLLs shipped next to the game are used.
	prefs.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
	prefs.featuresToLoad = features;
	prefs.numFeaturesToLoad = reflex ? 3 : 1;
	prefs.engine = sl::EngineType::eCustom;
	prefs.engineVersion = "OpenW3D";
	prefs.projectId = "6c2c4d8e-3f1a-4f6b-9b5e-2a7d0e9c1b42";
	prefs.renderAPI = sl::RenderAPI::eVulkan;
	const sl::Result result = slInit(prefs, sl::kSDKVersion);
	if (result != sl::Result::eOk) {
		Log("DLSS: slInit failed (%d)%c", int(result), 10);
		FreeLibrary(g_Interposer);
		g_Interposer = nullptr;
		return nullptr;
	}
	g_GetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(g_Interposer, "vkGetInstanceProcAddr"));
	if (g_GetInstanceProcAddr == nullptr) {
		slShutdown();
		FreeLibrary(g_Interposer);
		g_Interposer = nullptr;
		return nullptr;
	}
	g_Initialized = true;
	Reflex_Initialized(reflex);
	Log("DLSS: Streamline initialised%s%c", reflex ? " (with Reflex)" : "", 10);
	return g_GetInstanceProcAddr;
}

bool Dlss_Available(void)
{
	return g_Initialized && g_Supported;
}

bool Dlss_Check_Device(VkPhysicalDevice physical)
{
	if (!g_Initialized) {
		return false;
	}
	sl::AdapterInfo adapter;
	adapter.vkPhysicalDevice = physical;
	const sl::Result result = slIsFeatureSupported(sl::kFeatureDLSS, adapter);
	g_Supported = result == sl::Result::eOk;
	Log("DLSS: %s (%d)%c", g_Supported ? "supported" : "not supported", int(result), 10);
	Reflex_Check_Device(physical);
	return g_Supported;
}

bool Dlss_Render_Size(unsigned output_width, unsigned output_height, float scale, unsigned &width, unsigned &height)
{
	if (!Dlss_Available()) {
		return false;
	}
	const sl::DLSSMode mode = Mode_For_Scale(scale);
	sl::DLSSOptimalSettings settings;
	if (slDLSSGetOptimalSettings(Options(output_width, output_height, mode), settings) != sl::Result::eOk ||
		settings.optimalRenderWidth == 0 || settings.optimalRenderHeight == 0) {
		return false;
	}
	width = settings.optimalRenderWidth;
	height = settings.optimalRenderHeight;
	if (output_width != g_OutputWidth || output_height != g_OutputHeight || mode != g_Mode) {
		g_OutputWidth = output_width;
		g_OutputHeight = output_height;
		g_Mode = mode;
		slDLSSSetOptions(kViewport, Options(output_width, output_height, mode));
		Log("DLSS: mode %d, %ux%u -> %ux%u%c", int(mode), width, height, output_width, output_height, 10);
	}
	return true;
}

bool Dlss_Evaluate(const UpscaleFrame &frame)
{
	if (!Dlss_Available() || g_Mode == sl::DLSSMode::eOff) {
		return false;
	}
	// With Reflex active, DLSS shares the frame's Reflex/PCL token (one token per frame).
	sl::FrameToken *token = static_cast<sl::FrameToken *>(Reflex_Frame_Token());
	if (token == nullptr && (slGetNewFrameToken(token, &frame.FrameIndex) != sl::Result::eOk || token == nullptr)) {
		return false;
	}

	sl::Constants c;
	D3DMATRIX inverse_projection, previous_to_current, inverse_view;
	Invert(frame.Projection, inverse_projection);
	Invert(frame.ClipToPreviousClip, previous_to_current);
	Invert(frame.View, inverse_view);
	To_Sl(frame.Projection, c.cameraViewToClip);
	To_Sl(inverse_projection, c.clipToCameraView);
	const D3DMATRIX identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	To_Sl(identity, c.clipToLensClip);
	To_Sl(frame.ClipToPreviousClip, c.clipToPrevClip);
	To_Sl(previous_to_current, c.prevClipToClip);
	// SL takes the jitter as applied to the projection (clip += 2 * jitter / size, y flipped), like FSR.
	// Measured on C&C_Field at scale 0.5: +jitter 1.40 worst mean error vs native, -jitter 2.16.
	// OPENW3D_DLSS_JITTER_SIGN=-1 flips it for testing.
	static const float sign = getenv("OPENW3D_DLSS_JITTER_SIGN") && atof(getenv("OPENW3D_DLSS_JITTER_SIGN")) < 0 ? -1.0f : 1.0f;
	c.jitterOffset = { sign * frame.JitterX, sign * frame.JitterY };
	c.mvecScale = { 1.0f / float(frame.Color->Width), 1.0f / float(frame.Color->Height) };
	c.cameraPinholeOffset = { 0.0f, 0.0f };
	// Camera basis from the inverse view (D3D rows: right, up, forward, position).
	c.cameraRight = { inverse_view._11, inverse_view._12, inverse_view._13 };
	c.cameraUp = { inverse_view._21, inverse_view._22, inverse_view._23 };
	c.cameraFwd = { inverse_view._31, inverse_view._32, inverse_view._33 };
	c.cameraPos = { inverse_view._41, inverse_view._42, inverse_view._43 };
	// D3D perspective: _33 = f / (f - n), _43 = -n f / (f - n)
	const D3DMATRIX &p = frame.Projection;
	if (std::fabs(p._33) > 1e-6f && std::fabs(1.0f - p._33) > 1e-6f) {
		c.cameraNear = -p._43 / p._33;
		c.cameraFar = p._43 / (1.0f - p._33);
	}
	c.cameraFOV = 2.0f * std::atan(1.0f / std::max(1e-6f, p._22));
	c.cameraAspectRatio = p._22 / std::max(1e-6f, p._11);
	c.depthInverted = sl::Boolean::eFalse;
	c.cameraMotionIncluded = sl::Boolean::eTrue;
	c.motionVectors3D = sl::Boolean::eFalse;
	c.reset = frame.Reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
	c.orthographicProjection = sl::Boolean::eFalse;
	c.motionVectorsDilated = sl::Boolean::eFalse;
	c.motionVectorsJittered = sl::Boolean::eFalse;
	if (slSetConstants(c, *token, kViewport) != sl::Result::eOk) {
		return false;
	}

	sl::Resource color = Resource_Of(*frame.Color, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	sl::Resource depth = Resource_Of(*frame.Depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	sl::Resource motion = Resource_Of(*frame.Motion, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	sl::Resource output = Resource_Of(*frame.Output, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	sl::Resource reactive = Resource_Of(*frame.Reactive, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	const sl::Extent render_extent = { 0, 0, frame.Color->Width, frame.Color->Height };
	const sl::Extent output_extent = { 0, 0, frame.Output->Width, frame.Output->Height };
	const sl::ResourceTag tags[] = {
		sl::ResourceTag(&color, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilPresent, &render_extent),
		sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &render_extent),
		sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &render_extent),
		sl::ResourceTag(&output, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilPresent, &output_extent),
		// Blended effects: lerp(history, current, bias), 1 = reject history.
		sl::ResourceTag(&reactive, sl::kBufferTypeBiasCurrentColorHint, sl::ResourceLifecycle::eValidUntilPresent, &render_extent),
	};
	sl::CommandBuffer *cmd = reinterpret_cast<sl::CommandBuffer *>(frame.Cmd);
	if (slSetTagForFrame(*token, kViewport, tags, uint32_t(sizeof(tags) / sizeof(tags[0])), cmd) != sl::Result::eOk) {
		return false;
	}
	const sl::BaseStructure *inputs[] = { &kViewport };
	const sl::Result result = slEvaluateFeature(sl::kFeatureDLSS, *token, inputs, 1, cmd);
	if (result != sl::Result::eOk) {
		static unsigned logged = 0;
		if (logged++ < 3) {
			Log("DLSS: slEvaluateFeature failed (%d)%c", int(result), 10);
		}
		return false;
	}
	return true;
}

void Dlss_Release_Device(void)
{
	Reflex_Release_Device();
	if (g_Initialized && g_Mode != sl::DLSSMode::eOff) {
		slFreeResources(sl::kFeatureDLSS, kViewport);
	}
	g_Mode = sl::DLSSMode::eOff;
	g_OutputWidth = g_OutputHeight = 0;
}

void Dlss_Shutdown(void)
{
	if (!g_Initialized) {
		return;
	}
	Dlss_Release_Device();
	Reflex_Shutdown();
	slShutdown();
	g_Initialized = false;
	g_Supported = false;
	// The interposer stays loaded: Vulkan entry points obtained through it remain in use until exit.
}

} // namespace vkrhi

#else // !W3D_RHI_DLSS

namespace vkrhi {

PFN_vkGetInstanceProcAddr Dlss_Initialize(void) { return nullptr; }
bool Dlss_Available(void) { return false; }
bool Dlss_Check_Device(VkPhysicalDevice) { return false; }
bool Dlss_Render_Size(unsigned, unsigned, float, unsigned &, unsigned &) { return false; }
bool Dlss_Evaluate(const UpscaleFrame &) { return false; }
void Dlss_Release_Device(void) {}
void Dlss_Shutdown(void) {}

} // namespace vkrhi

#endif
