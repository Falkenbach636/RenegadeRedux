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
** NVIDIA Reflex Low Latency and PC Latency (PCL) Stats through Streamline (SDK 2.x, Vulkan).
**
** Streamline itself (sl.interposer.dll, slInit, the SL API shims) is set up by vk_dlss.cpp; when Reflex
** is requested, Dlss_Initialize adds sl::kFeatureReflex and sl::kFeaturePCL to the features it loads,
** and the interposer then enables VK_NV_low_latency2 on the device and hooks the swapchain/present.
** Per frame (Streamline Reflex/PCL programming guides): a new frame token and slReflexSleep right
** before input is sampled, then the PCL markers simulation start/end, render submit start/end and
** present start/end on that token. slReflexSleep and the markers are sent whenever the plugins are
** loaded and supported, also with the mode Off (PCL stats). Frame generation is not used.
**
** Without Streamline, without the Reflex DLLs (sl.reflex.dll, sl.pcl.dll) or on a non-NVIDIA GPU
** everything here stays quietly off.
*/

#include "vk_reflex.h"

#include <cstdlib>

#ifdef W3D_RHI_DLSS

#include <type_traits>
#include <sl.h>
#include <sl_pcl.h>
#include <sl_reflex.h>

namespace vkrhi {

namespace {

ReflexMode g_RequestedMode = ReflexMode::Off;
bool g_Loaded = false;			// slInit loaded the Reflex + PCL plugins
bool g_InitDone = false;		// Streamline start-up has happened (with or without Reflex)
bool g_ReflexSupported = false;	// slIsFeatureSupported(kFeatureReflex)
bool g_PclSupported = false;	// slIsFeatureSupported(kFeaturePCL)
bool g_LowLatencyAvailable = false;
bool g_OptionsDirty = true;
ReflexMode g_AppliedMode = ReflexMode::Off;
unsigned g_OptionFailures = 0;
uint32_t g_FrameIndex = 0;
sl::FrameToken *g_Token = nullptr;	// valid from Reflex_Simulation_Start to Reflex_Present_End

// OPENW3D_REFLEX=0/1/2 -> off / on / on + boost; -1 when unset or invalid.
int Env_Mode(void)
{
	const char *value = getenv("OPENW3D_REFLEX");
	if (value == nullptr || value[0] < '0' || value[0] > '2' || value[1] != 0) {
		return -1;
	}
	return value[0] - '0';
}

bool Active(void)
{
	return g_Loaded && (g_ReflexSupported || g_PclSupported);
}

sl::ReflexMode To_Sl(ReflexMode mode)
{
	switch (mode) {
		case ReflexMode::On: return sl::ReflexMode::eLowLatency;
		case ReflexMode::Boost: return sl::ReflexMode::eLowLatencyWithBoost;
		default: return sl::ReflexMode::eOff;
	}
}

// slReflexSetOptions needs the device, so it is applied lazily at the start of a frame.
void Apply_Options(void)
{
	if (!g_ReflexSupported) {
		g_OptionsDirty = false;
		return;
	}
	const ReflexMode mode = Reflex_Get_Mode();
	if (!g_OptionsDirty && mode == g_AppliedMode) {
		return;
	}
	sl::ReflexOptions options;
	options.mode = To_Sl(mode);
	options.frameLimitUs = 0;
	options.useMarkersToOptimize = false;	// single-threaded loop, markers are coarse
	const sl::Result result = slReflexSetOptions(options);
	if (result != sl::Result::eOk) {
		if (g_OptionFailures++ < 3) {
			Log("Reflex: slReflexSetOptions failed (%d)%c", int(result), 10);
		}
		return;		// retried next frame
	}
	g_OptionsDirty = false;
	g_AppliedMode = mode;

	sl::ReflexState state;
	g_LowLatencyAvailable = slReflexGetState(state) == sl::Result::eOk && state.lowLatencyAvailable;
	Log("Reflex: mode %d (%s)%s%c", int(mode), mode == ReflexMode::Off ? "off" : mode == ReflexMode::On ? "on" : "on + boost",
		g_LowLatencyAvailable ? "" : ", low latency not available on this GPU/driver", 10);
}

void Marker(sl::PCLMarker marker)
{
	if (g_Token != nullptr && g_PclSupported) {
		slPCLSetMarker(marker, *g_Token);
	}
}

} // namespace

void Reflex_Set_Mode(ReflexMode mode)
{
	if (mode != g_RequestedMode) {
		g_RequestedMode = mode;
		g_OptionsDirty = true;
		if (mode != ReflexMode::Off && g_InitDone && !g_Loaded && Env_Mode() < 0) {
			Log("Reflex: requested, but Streamline/Reflex was not loaded at startup (takes effect after a restart)%c", 10);
		}
	}
}

ReflexMode Reflex_Get_Mode(void)
{
	const int env = Env_Mode();
	return env >= 0 ? ReflexMode(env) : g_RequestedMode;
}

bool Reflex_Requested(void)
{
	return Reflex_Get_Mode() != ReflexMode::Off;
}

bool Reflex_Available(void)
{
	return g_Loaded && g_ReflexSupported && g_LowLatencyAvailable;
}

void Reflex_Initialized(bool loaded)
{
	g_Loaded = loaded;
	g_InitDone = true;
	g_OptionsDirty = true;
}

void Reflex_Check_Device(VkPhysicalDevice physical)
{
	g_ReflexSupported = g_PclSupported = false;
	if (!g_Loaded) {
		return;
	}
	sl::AdapterInfo adapter;
	adapter.vkPhysicalDevice = physical;
	const sl::Result reflex = slIsFeatureSupported(sl::kFeatureReflex, adapter);
	const sl::Result pcl = slIsFeatureSupported(sl::kFeaturePCL, adapter);
	g_ReflexSupported = reflex == sl::Result::eOk;
	g_PclSupported = pcl == sl::Result::eOk;
	g_OptionsDirty = true;
	Log("Reflex: %s (%d), PCL %s (%d)%c", g_ReflexSupported ? "supported" : "not supported", int(reflex),
		g_PclSupported ? "supported" : "not supported", int(pcl), 10);
}

void Reflex_Release_Device(void)
{
	g_Token = nullptr;
	g_OptionsDirty = true;		// re-apply on the next device
}

void Reflex_Shutdown(void)
{
	g_Token = nullptr;
	g_Loaded = false;
	g_ReflexSupported = g_PclSupported = false;
	g_LowLatencyAvailable = false;
	g_OptionsDirty = true;
	g_AppliedMode = ReflexMode::Off;
}

void *Reflex_Frame_Token(void)
{
	return Active() ? g_Token : nullptr;
}

void Reflex_Simulation_Start(void)
{
	if (!Active()) {
		return;
	}
	Apply_Options();
	sl::FrameToken *token = nullptr;
	const uint32_t index = ++g_FrameIndex;
	if (slGetNewFrameToken(token, &index) != sl::Result::eOk || token == nullptr) {
		g_Token = nullptr;
		return;
	}
	g_Token = token;
	if (g_ReflexSupported) {
		slReflexSleep(*g_Token);	// the low-latency wait; a no-op with the mode Off
	}
	Marker(sl::PCLMarker::eSimulationStart);
}

void Reflex_Simulation_End(void)
{
	Marker(sl::PCLMarker::eSimulationEnd);
}

void Reflex_Render_Submit_Start(void)
{
	Marker(sl::PCLMarker::eRenderSubmitStart);
}

void Reflex_Render_Submit_End(void)
{
	Marker(sl::PCLMarker::eRenderSubmitEnd);
}

void Reflex_Present_Start(void)
{
	Marker(sl::PCLMarker::ePresentStart);
}

void Reflex_Present_End(void)
{
	Marker(sl::PCLMarker::ePresentEnd);
	g_Token = nullptr;		// presents outside the game loop (loading screens) get no markers
}

} // namespace vkrhi

#else // !W3D_RHI_DLSS

namespace vkrhi {

void Reflex_Set_Mode(ReflexMode) {}
ReflexMode Reflex_Get_Mode(void) { return ReflexMode::Off; }
bool Reflex_Requested(void) { return false; }
bool Reflex_Available(void) { return false; }
void Reflex_Initialized(bool) {}
void Reflex_Check_Device(VkPhysicalDevice) {}
void Reflex_Release_Device(void) {}
void Reflex_Shutdown(void) {}
void *Reflex_Frame_Token(void) { return nullptr; }
void Reflex_Simulation_Start(void) {}
void Reflex_Simulation_End(void) {}
void Reflex_Render_Submit_Start(void) {}
void Reflex_Render_Submit_End(void) {}
void Reflex_Present_Start(void) {}
void Reflex_Present_End(void) {}

} // namespace vkrhi

#endif
