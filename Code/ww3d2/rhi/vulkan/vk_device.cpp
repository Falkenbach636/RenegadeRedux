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
** Vulkan backend device: instance/device setup, swapchain, frames, clears, presentation,
** copies and readback.
**
** Frame structure: each frame records two command buffers that are submitted together:
**   Upload: texture uploads collected during the frame (runs first)
**   Main:   clears, draws, copies, and the final blit of the back buffer to the swapchain image
** Both start and end with a full memory barrier; all our images live in VK_IMAGE_LAYOUT_GENERAL.
*/

#include "vk_device.h"
#include "vk_dlss.h"
#include "vk_fsr.h"
#include "vk_reflex.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace vkrhi {

// OPENW3D_PERF_LOG=1: every 300 frames, the average frame interval and the time Present spends
// waiting (fence, acquire, present) in ms.
static double Perf_Now(void)
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static const bool PerfLog = getenv("OPENW3D_PERF_LOG") != nullptr && getenv("OPENW3D_PERF_LOG")[0] != '0';
static double PerfLast = 0.0, PerfInterval = 0.0, PerfFence = 0.0, PerfAcquire = 0.0, PerfPresent = 0.0, PerfSubmit = 0.0;
static unsigned PerfFrames = 0;

/*
** Logging
*/
void Log(const char *format, ...)
{
	char buffer[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);

	static std::mutex mutex;
	std::lock_guard<std::mutex> lock(mutex);
	if (FILE *file = fopen("_vulkan.log", "a")) {
		fputs(buffer, file);
		fclose(file);
	}
#ifdef _WIN32
	OutputDebugStringA(buffer);
#endif
}

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL Debug_Callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
	const VkDebugUtilsMessengerCallbackDataEXT *data, void *)
{
	if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
		Log("[vulkan] %s\n", data->pMessage);
	}
	return VK_FALSE;
}

bool Validation_Requested(void)
{
	const char *value = getenv("OPENW3D_VK_VALIDATION");
	return value != nullptr && value[0] == '1';
}

bool Has_Layer(const char *name)
{
	uint32_t count = 0;
	vkEnumerateInstanceLayerProperties(&count, nullptr);
	std::vector<VkLayerProperties> layers(count);
	vkEnumerateInstanceLayerProperties(&count, layers.data());
	for (const VkLayerProperties &layer : layers) {
		if (strcmp(layer.layerName, name) == 0) {
			return true;
		}
	}
	return false;
}

VkClearColorValue To_Clear_Color(D3DCOLOR color)
{
	VkClearColorValue value;
	value.float32[0] = ((color >> 16) & 255) / 255.0f;
	value.float32[1] = ((color >> 8) & 255) / 255.0f;
	value.float32[2] = (color & 255) / 255.0f;
	value.float32[3] = (color >> 24) / 255.0f;
	return value;
}

VkImageAspectFlags Aspect_Of(VkFormat format)
{
	switch (format) {
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_D32_SFLOAT:
		case VK_FORMAT_X8_D24_UNORM_PACK32:
			return VK_IMAGE_ASPECT_DEPTH_BIT;
		case VK_FORMAT_D16_UNORM_S8_UINT:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		default:
			return VK_IMAGE_ASPECT_COLOR_BIT;
	}
}

} // namespace

VkPhysicalDevice g_Physical = VK_NULL_HANDLE;

VkFormat Get_Depth_Format(D3DFORMAT format)
{
	// Prefer the exact equivalent, fall back to what the device supports.
	VkFormat wanted;
	switch (format) {
		case D3DFMT_D16:
		case D3DFMT_D16_LOCKABLE: wanted = VK_FORMAT_D16_UNORM; break;
		case D3DFMT_D32: wanted = VK_FORMAT_D32_SFLOAT; break;
		case D3DFMT_D24X8: wanted = VK_FORMAT_X8_D24_UNORM_PACK32; break;
		default: wanted = VK_FORMAT_D24_UNORM_S8_UINT; break;
	}
	const VkFormat candidates[] = { wanted, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT };
	for (VkFormat candidate : candidates) {
		VkFormatProperties props;
		vkGetPhysicalDeviceFormatProperties(g_Physical, candidate, &props);
		if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
			return candidate;
		}
	}
	return VK_FORMAT_D32_SFLOAT;
}

/*
** Context
*/
bool Context::Create(void)
{
	// DLSS goes through Streamline, whose interposer must see instance/device creation and present:
	// all of Vulkan is loaded through its vkGetInstanceProcAddr when DLSS is requested and available.
	// Reflex also comes through Streamline, so it is loaded for either.
	PFN_vkGetInstanceProcAddr streamline = (Rhi_Get_Upscaler() == RhiUpscaler::DLSS || Reflex_Requested()) ? Dlss_Initialize() : nullptr;
	if (streamline != nullptr) {
		volkInitializeCustom(streamline);
	} else if (volkInitialize() != VK_SUCCESS) {
		Log("Vulkan loader not found\n");
		return false;
	}
	if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
		Log("Vulkan 1.3 is required\n");
		return false;
	}

	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "Renegade (OpenW3D)";
	app.pEngineName = "WW3D";
	app.apiVersion = VK_API_VERSION_1_3;

	std::vector<const char *> extensions = { VK_KHR_SURFACE_EXTENSION_NAME };
#ifdef _WIN32
	extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
	std::vector<const char *> layers;
	const bool validation = Validation_Requested() && Has_Layer("VK_LAYER_KHRONOS_validation");
	if (validation) {
		layers.push_back("VK_LAYER_KHRONOS_validation");
		extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}

	VkInstanceCreateInfo info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	info.pApplicationInfo = &app;
	info.enabledExtensionCount = uint32_t(extensions.size());
	info.ppEnabledExtensionNames = extensions.data();
	info.enabledLayerCount = uint32_t(layers.size());
	info.ppEnabledLayerNames = layers.data();
	if (vkCreateInstance(&info, nullptr, &Instance) != VK_SUCCESS) {
		Log("vkCreateInstance failed\n");
		return false;
	}
	volkLoadInstance(Instance);

	if (validation) {
		VkDebugUtilsMessengerCreateInfoEXT messenger = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
		messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		messenger.pfnUserCallback = Debug_Callback;
		vkCreateDebugUtilsMessengerEXT(Instance, &messenger, nullptr, &Messenger);
		Log("Vulkan validation enabled\n");
	}

	// Pick a device: discrete first, Vulkan 1.3, with a graphics queue.
	uint32_t count = 0;
	vkEnumeratePhysicalDevices(Instance, &count, nullptr);
	std::vector<VkPhysicalDevice> devices(count);
	vkEnumeratePhysicalDevices(Instance, &count, devices.data());
	int best_score = -1;
	for (VkPhysicalDevice device : devices) {
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(device, &props);
		if (props.apiVersion < VK_API_VERSION_1_3) {
			continue;
		}
		uint32_t family_count = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
		std::vector<VkQueueFamilyProperties> families(family_count);
		vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
		for (uint32_t family = 0; family < family_count; ++family) {
			if (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
				continue;
			}
			const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 :
				props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
			if (score > best_score) {
				best_score = score;
				Physical = device;
				Properties = props;
				QueueFamily = family;
			}
			break;
		}
	}
	if (Physical == VK_NULL_HANDLE) {
		Log("No Vulkan 1.3 device with a graphics queue\n");
		return false;
	}
	g_Physical = Physical;
	Dlss_Check_Device(Physical);
	Log("Vulkan device: %s (API %u.%u.%u)\n", Properties.deviceName, VK_API_VERSION_MAJOR(Properties.apiVersion),
		VK_API_VERSION_MINOR(Properties.apiVersion), VK_API_VERSION_PATCH(Properties.apiVersion));
	return true;
}

void Context::Destroy(void)
{
	Dlss_Shutdown();
	if (Messenger != VK_NULL_HANDLE) {
		vkDestroyDebugUtilsMessengerEXT(Instance, Messenger, nullptr);
		Messenger = VK_NULL_HANDLE;
	}
	if (Instance != VK_NULL_HANDLE) {
		vkDestroyInstance(Instance, nullptr);
		Instance = VK_NULL_HANDLE;
	}
}

/*
** Direct3D 9 default device state (as documented for IDirect3DDevice9; also restored by Reset).
*/
void Device::Set_Default_State(void)
{
	for (D3DMATRIX &m : Transforms) {
		memset(&m, 0, sizeof(m));
		m._11 = m._22 = m._33 = m._44 = 1.0f;
	}
	memset(RenderStates, 0, sizeof(RenderStates));
	const float one = 1.0f, sixty_four = 64.0f;
	DWORD one_bits, sixty_four_bits;
	memcpy(&one_bits, &one, 4);
	memcpy(&sixty_four_bits, &sixty_four, 4);
	RenderStates[D3DRS_ZENABLE] = Params.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
	RenderStates[D3DRS_FILLMODE] = D3DFILL_SOLID;
	RenderStates[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
	RenderStates[D3DRS_ZWRITEENABLE] = TRUE;
	RenderStates[D3DRS_LASTPIXEL] = TRUE;
	RenderStates[D3DRS_SRCBLEND] = D3DBLEND_ONE;
	RenderStates[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
	RenderStates[D3DRS_CULLMODE] = D3DCULL_CCW;
	RenderStates[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
	RenderStates[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
	RenderStates[D3DRS_FOGEND] = one_bits;
	RenderStates[D3DRS_FOGDENSITY] = one_bits;
	RenderStates[D3DRS_STENCILFAIL] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_STENCILZFAIL] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
	RenderStates[D3DRS_STENCILMASK] = 0xFFFFFFFF;
	RenderStates[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
	RenderStates[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
	RenderStates[D3DRS_LIGHTING] = TRUE;
	RenderStates[D3DRS_COLORVERTEX] = TRUE;
	RenderStates[D3DRS_LOCALVIEWER] = TRUE;
	RenderStates[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
	RenderStates[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
	RenderStates[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL;
	RenderStates[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
	RenderStates[D3DRS_POINTSIZE] = one_bits;
	RenderStates[D3DRS_POINTSIZE_MIN] = one_bits;
	RenderStates[D3DRS_POINTSCALE_A] = one_bits;
	RenderStates[D3DRS_POINTSIZE_MAX] = sixty_four_bits;
	RenderStates[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
	RenderStates[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
	RenderStates[D3DRS_COLORWRITEENABLE] = 0xF;
	RenderStates[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
	RenderStates[D3DRS_CCW_STENCILFAIL] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_CCW_STENCILZFAIL] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
	RenderStates[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
	RenderStates[D3DRS_COLORWRITEENABLE1] = 0xF;
	RenderStates[D3DRS_COLORWRITEENABLE2] = 0xF;
	RenderStates[D3DRS_COLORWRITEENABLE3] = 0xF;
	RenderStates[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
	RenderStates[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
	RenderStates[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
	RenderStates[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;

	memset(StageStates, 0, sizeof(StageStates));
	for (DWORD stage = 0; stage < 8; ++stage) {
		DWORD *ts = StageStates[stage];
		ts[D3DTSS_COLOROP] = stage == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
		ts[D3DTSS_COLORARG1] = D3DTA_TEXTURE;
		ts[D3DTSS_COLORARG2] = D3DTA_CURRENT;
		ts[D3DTSS_ALPHAOP] = stage == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
		ts[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
		ts[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
		ts[D3DTSS_TEXCOORDINDEX] = stage;
		ts[D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
		ts[D3DTSS_COLORARG0] = D3DTA_CURRENT;
		ts[D3DTSS_ALPHAARG0] = D3DTA_CURRENT;
		ts[D3DTSS_RESULTARG] = D3DTA_CURRENT;
	}
	memset(SamplerStates, 0, sizeof(SamplerStates));
	for (DWORD sampler = 0; sampler < 8; ++sampler) {
		DWORD *ss = SamplerStates[sampler];
		ss[D3DSAMP_ADDRESSU] = D3DTADDRESS_WRAP;
		ss[D3DSAMP_ADDRESSV] = D3DTADDRESS_WRAP;
		ss[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
		ss[D3DSAMP_MAGFILTER] = D3DTEXF_POINT;
		ss[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
		ss[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
		ss[D3DSAMP_MAXANISOTROPY] = 1;
	}
	memset(&Material, 0, sizeof(Material));
	memset(Lights, 0, sizeof(Lights));
	memset(LightEnabled, 0, sizeof(LightEnabled));
}

/*
** Device: creation / destruction
*/
Device::Device(Context *context, HWND window, D3DPRESENT_PARAMETERS *params, HRESULT *result) :
	Ctx(context),
	Window(params->hDeviceWindow ? params->hDeviceWindow : window),
	Params(*params)
{
#ifdef _WIN32
	MainThread = GetCurrentThreadId();
#endif
	Set_Default_State();
	*result = Create_Device_Objects() ? D3D_OK : D3DERR_NOTAVAILABLE;
	if (SUCCEEDED(*result)) {
		*params = Params;	// D3D9 fills in the actual back buffer size
	}
}

bool Device::Create_Device_Objects(void)
{
	// Window surface
#ifdef _WIN32
	VkWin32SurfaceCreateInfoKHR surface_info = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
	surface_info.hinstance = GetModuleHandle(nullptr);
	surface_info.hwnd = Window;
	if (vkCreateWin32SurfaceKHR(Ctx->Instance, &surface_info, nullptr, &WindowSurface) != VK_SUCCESS) {
		Log("vkCreateWin32SurfaceKHR failed\n");
		return false;
	}
#endif
	VkBool32 present_supported = VK_FALSE;
	vkGetPhysicalDeviceSurfaceSupportKHR(Ctx->Physical, Ctx->QueueFamily, WindowSurface, &present_supported);
	if (!present_supported) {
		Log("The graphics queue cannot present to the window\n");
		return false;
	}

	// Logical device
	const float priority = 1.0f;
	VkDeviceQueueCreateInfo queue_info = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	queue_info.queueFamilyIndex = Ctx->QueueFamily;
	queue_info.queueCount = 1;
	queue_info.pQueuePriorities = &priority;

	VkPhysicalDeviceVulkan13Features features13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
	features13.dynamicRendering = VK_TRUE;
	features13.synchronization2 = VK_TRUE;
	features13.shaderDemoteToHelperInvocation = VK_TRUE;	// glslang turns 'discard' into demote for Vulkan 1.3
	features13.privateData = VK_TRUE;	// used by Streamline / DLSS
	VkPhysicalDeviceVulkan12Features features12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
	features12.pNext = &features13;
	VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	features.pNext = &features12;
	features.features.samplerAnisotropy = VK_TRUE;
	features.features.textureCompressionBC = VK_TRUE;
	features.features.fillModeNonSolid = VK_TRUE;
	features.features.tessellationShader = VK_TRUE;	// smooth silhouettes (PN triangles)
	features.features.depthBiasClamp = VK_TRUE;
	features.features.independentBlend = VK_TRUE;	// motion / reactive attachments blend differently from colour
	VkPhysicalDeviceFeatures supported = {};
	vkGetPhysicalDeviceFeatures(Ctx->Physical, &supported);
	features.features.shaderInt16 = supported.shaderInt16;	// used by FSR's shaders

	std::vector<const char *> extensions = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };

	// Ray tracing (Phase 4): acceleration structures + ray queries, when the GPU has them.
	// OPENW3D_RT=0 keeps them off.
	VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
	VkPhysicalDeviceRayQueryFeaturesKHR rq_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
	{
		const char *rt_env = getenv("OPENW3D_RT");
		const bool wanted = rt_env == nullptr || atoi(rt_env) != 0;
		uint32_t count = 0;
		vkEnumerateDeviceExtensionProperties(Ctx->Physical, nullptr, &count, nullptr);
		std::vector<VkExtensionProperties> available(count);
		vkEnumerateDeviceExtensionProperties(Ctx->Physical, nullptr, &count, available.data());
		auto has = [&](const char *name) {
			for (const VkExtensionProperties &e : available) {
				if (strcmp(e.extensionName, name) == 0) return true;
			}
			return false;
		};
		VkPhysicalDeviceAccelerationStructureFeaturesKHR as_query = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
		VkPhysicalDeviceRayQueryFeaturesKHR rq_query = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceVulkan12Features f12_query = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		rq_query.pNext = &as_query;
		f12_query.pNext = &rq_query;
		VkPhysicalDeviceFeatures2 query = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		query.pNext = &f12_query;
		vkGetPhysicalDeviceFeatures2(Ctx->Physical, &query);
		RayTracingSupported = wanted && has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) && has(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
			has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) && as_query.accelerationStructure && rq_query.rayQuery &&
			f12_query.bufferDeviceAddress && f12_query.shaderSampledImageArrayNonUniformIndexing;
		if (RayTracingSupported) {
			extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
			extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
			extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
			as_features.accelerationStructure = VK_TRUE;
			rq_features.rayQuery = VK_TRUE;
			rq_features.pNext = &as_features;
			features13.pNext = &rq_features;
			features12.bufferDeviceAddress = VK_TRUE;
			features12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;	// alpha-tested textures in ray queries
		}
		Log("Ray tracing: %s%c", RayTracingSupported ? "acceleration structures + ray queries" : (wanted ? "not supported" : "off (OPENW3D_RT=0)"), 10);
	}

	VkDeviceCreateInfo device_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	device_info.pNext = &features;
	device_info.queueCreateInfoCount = 1;
	device_info.pQueueCreateInfos = &queue_info;
	device_info.enabledExtensionCount = uint32_t(extensions.size());
	device_info.ppEnabledExtensionNames = extensions.data();
	if (vkCreateDevice(Ctx->Physical, &device_info, nullptr, &Dev) != VK_SUCCESS) {
		Log("vkCreateDevice failed\n");
		return false;
	}
	volkLoadDevice(Dev);
	if (Rhi_Get_Upscaler() == RhiUpscaler::FSR) {
		Fsr_Initialize(Dev, Ctx->Physical);
	}
	vkGetDeviceQueue(Dev, Ctx->QueueFamily, 0, &Queue);

	VmaVulkanFunctions functions = {};
	functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
	functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
	VmaAllocatorCreateInfo allocator_info = {};
	allocator_info.flags = VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
	allocator_info.vulkanApiVersion = VK_API_VERSION_1_3;
	allocator_info.physicalDevice = Ctx->Physical;
	allocator_info.device = Dev;
	allocator_info.instance = Ctx->Instance;
	allocator_info.pVulkanFunctions = &functions;
	allocator_info.flags = RayTracingSupported ? VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT : 0;
	if (vmaCreateAllocator(&allocator_info, &Allocator) != VK_SUCCESS) {
		Log("vmaCreateAllocator failed\n");
		return false;
	}

	// Per-frame objects
	for (Frame &frame : Frames) {
		VkCommandPoolCreateInfo pool_info = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		pool_info.queueFamilyIndex = Ctx->QueueFamily;
		pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
		vkCreateCommandPool(Dev, &pool_info, nullptr, &frame.Pool);

		VkCommandBuffer buffers[2];
		VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		alloc.commandPool = frame.Pool;
		alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		alloc.commandBufferCount = 2;
		vkAllocateCommandBuffers(Dev, &alloc, buffers);
		frame.Upload = buffers[0];
		frame.Main = buffers[1];

		VkFenceCreateInfo fence_info = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		vkCreateFence(Dev, &fence_info, nullptr, &frame.Fence);
		VkSemaphoreCreateInfo semaphore_info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		vkCreateSemaphore(Dev, &semaphore_info, nullptr, &frame.Acquired);

		VkBufferCreateInfo buffer_info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		buffer_info.size = STAGING_SIZE;
		buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		VmaAllocationCreateInfo alloc_info = {};
		alloc_info.usage = VMA_MEMORY_USAGE_AUTO;
		alloc_info.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo info;
		if (vmaCreateBuffer(Allocator, &buffer_info, &alloc_info, &frame.Staging, &frame.StagingAllocation, &info) != VK_SUCCESS) {
			Log("Staging buffer allocation failed\n");
			return false;
		}
		frame.StagingPtr = static_cast<uint8_t *>(info.pMappedData);
	}

	if (!Create_Swapchain() || !Create_Default_Targets()) {
		return false;
	}
	Begin_Frame();
	if (!Create_Draw_Resources()) {
		Log("Draw resources could not be created%c", 10);
		return false;
	}
	Log("Vulkan device created: back buffer %ux%u, %s\n", Params.BackBufferWidth, Params.BackBufferHeight,
		Params.EnableAutoDepthStencil ? "auto depth" : "no depth");
	return true;
}

Device::~Device()
{
	if (Dev != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(Dev);
	}
	for (RhiBaseTexture *&texture : Textures) {
		if (texture) { texture->Release(); texture = nullptr; }
	}
	if (Stream) { Stream->Release(); Stream = nullptr; }
	if (Indices) { Indices->Release(); Indices = nullptr; }
	if (RenderTarget) { RenderTarget->Release(); RenderTarget = nullptr; }
	if (DepthStencil) { DepthStencil->Release(); DepthStencil = nullptr; }
	if (BackBuffer) { BackBuffer->Release(); BackBuffer = nullptr; }
	if (AutoDepth) { AutoDepth->Release(); AutoDepth = nullptr; }

	if (Dev != VK_NULL_HANDLE) {
		Destroy_Draw_Resources();
		for (Frame &frame : Frames) {
			Release_Deferred(frame);
			vmaDestroyBuffer(Allocator, frame.Staging, frame.StagingAllocation);
			vkDestroySemaphore(Dev, frame.Acquired, nullptr);
			vkDestroyFence(Dev, frame.Fence, nullptr);
			vkDestroyCommandPool(Dev, frame.Pool, nullptr);
		}
		Destroy_Swapchain();
		Dlss_Release_Device();	// DLSS / FSR resources live on Dev
		Fsr_Shutdown();
		if (Allocator) {
			vmaDestroyAllocator(Allocator);
		}
		vkDestroyDevice(Dev, nullptr);
	}
	if (WindowSurface != VK_NULL_HANDLE) {
		vkDestroySurfaceKHR(Ctx->Instance, WindowSurface, nullptr);
	}
}

ULONG Device::Release(void)
{
	const ULONG refs = --Refs;
	if (refs == 0) {
		delete this;
	}
	return refs;
}

bool Device::Is_Main_Thread(void) const
{
#ifdef _WIN32
	return GetCurrentThreadId() == MainThread;
#else
	return true;
#endif
}

/*
** Swapchain and default targets
*/
bool Device::Create_Swapchain(void)
{
	VkSurfaceCapabilitiesKHR caps = {};
	if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(Ctx->Physical, WindowSurface, &caps) != VK_SUCCESS) {
		return false;	// the window is gone
	}

	if (Params.BackBufferWidth == 0 || Params.BackBufferHeight == 0) {
#ifdef _WIN32
		RECT rect;
		GetClientRect(Window, &rect);
		Params.BackBufferWidth = std::max<LONG>(1, rect.right - rect.left);
		Params.BackBufferHeight = std::max<LONG>(1, rect.bottom - rect.top);
#endif
	}
	if (Params.BackBufferFormat == D3DFMT_UNKNOWN) {
		Params.BackBufferFormat = D3DFMT_X8R8G8B8;
	}
	if (Params.BackBufferCount == 0) {
		Params.BackBufferCount = 1;
	}

	VkExtent2D extent = caps.currentExtent;
	if (extent.width == 0xFFFFFFFFu) {
		extent = { Params.BackBufferWidth, Params.BackBufferHeight };
	}
	if (extent.width == 0 || extent.height == 0) {
		return true;	// minimised: no swapchain until the window has a size again
	}

	uint32_t format_count = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(Ctx->Physical, WindowSurface, &format_count, nullptr);
	std::vector<VkSurfaceFormatKHR> formats(format_count);
	vkGetPhysicalDeviceSurfaceFormatsKHR(Ctx->Physical, WindowSurface, &format_count, formats.data());
	VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : formats[0];
	for (const VkSurfaceFormatKHR &format : formats) {
		if (format.format == VK_FORMAT_B8G8R8A8_UNORM && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
			chosen = format;
		}
	}

	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	// OPENW3D_VSYNC=0 / 1 overrides the game's presentation interval (benchmarks).
	const char *vsync = getenv("OPENW3D_VSYNC");
	const bool immediate = vsync != nullptr ? vsync[0] == '0' : Params.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE;
	if (immediate) {
		uint32_t mode_count = 0;
		vkGetPhysicalDeviceSurfacePresentModesKHR(Ctx->Physical, WindowSurface, &mode_count, nullptr);
		std::vector<VkPresentModeKHR> modes(mode_count);
		vkGetPhysicalDeviceSurfacePresentModesKHR(Ctx->Physical, WindowSurface, &mode_count, modes.data());
		for (VkPresentModeKHR candidate : modes) {
			if (candidate == VK_PRESENT_MODE_IMMEDIATE_KHR) { mode = candidate; break; }
			if (candidate == VK_PRESENT_MODE_MAILBOX_KHR) { mode = candidate; }
		}
	}

	VkSwapchainCreateInfoKHR info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
	info.surface = WindowSurface;
	info.minImageCount = std::max(caps.minImageCount, 2u);
	if (caps.maxImageCount != 0) {
		info.minImageCount = std::min(info.minImageCount + 1, caps.maxImageCount);
	} else {
		info.minImageCount += 1;
	}
	info.imageFormat = chosen.format;
	info.imageColorSpace = chosen.colorSpace;
	info.imageExtent = extent;
	info.imageArrayLayers = 1;
	info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.preTransform = caps.currentTransform;
	info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	info.presentMode = mode;
	Log("Swapchain %ux%u, present mode %d (0 immediate, 1 mailbox, 2 fifo)%c", extent.width, extent.height, int(mode), 10);
	info.clipped = VK_TRUE;
	if (vkCreateSwapchainKHR(Dev, &info, nullptr, &Swapchain) != VK_SUCCESS) {
		Log("vkCreateSwapchainKHR failed\n");
		return false;
	}
	SwapchainFormat = chosen.format;
	SwapchainExtent = extent;

	uint32_t image_count = 0;
	vkGetSwapchainImagesKHR(Dev, Swapchain, &image_count, nullptr);
	SwapchainImages.resize(image_count);
	vkGetSwapchainImagesKHR(Dev, Swapchain, &image_count, SwapchainImages.data());
	RenderDone.resize(image_count);
	for (VkSemaphore &semaphore : RenderDone) {
		VkSemaphoreCreateInfo semaphore_info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		vkCreateSemaphore(Dev, &semaphore_info, nullptr, &semaphore);
	}
	return true;
}

void Device::Destroy_Swapchain(void)
{
	for (VkSemaphore semaphore : RenderDone) {
		vkDestroySemaphore(Dev, semaphore, nullptr);
	}
	RenderDone.clear();
	SwapchainImages.clear();
	if (Swapchain != VK_NULL_HANDLE) {
		vkDestroySwapchainKHR(Dev, Swapchain, nullptr);
		Swapchain = VK_NULL_HANDLE;
	}
}

bool Device::Create_Default_Targets(void)
{
	D3DSURFACE_DESC desc = {};
	desc.Format = Params.BackBufferFormat;
	desc.Type = D3DRTYPE_SURFACE;
	desc.Usage = D3DUSAGE_RENDERTARGET;
	desc.Pool = D3DPOOL_DEFAULT;
	desc.Width = Params.BackBufferWidth;
	desc.Height = Params.BackBufferHeight;
	if (BackBuffer) {
		BackBuffer->Resize_Gpu(desc);
	} else {
		BackBuffer = new Surface(this, desc, true, true);
	}

	if (Params.EnableAutoDepthStencil) {
		D3DSURFACE_DESC depth = desc;
		depth.Format = Params.AutoDepthStencilFormat;
		depth.Usage = D3DUSAGE_DEPTHSTENCIL;
		if (AutoDepth) {
			AutoDepth->Resize_Gpu(depth);
		} else {
			AutoDepth = new Surface(this, depth, true, true);
		}
	}

	// D3D9: after creation/reset the default targets are bound and the viewport covers them.
	SetRenderTarget(0, BackBuffer);
	SetDepthStencilSurface(AutoDepth);
	return BackBuffer->Get_Gpu_Image()->Image != VK_NULL_HANDLE;
}

HRESULT Device::Reset(D3DPRESENT_PARAMETERS *params)
{
	End_Rendering();
	Flush_And_Wait();
	vkDeviceWaitIdle(Dev);
	Destroy_Swapchain();
	Params = *params;
	Phase = RhiRenderPhase::DEFAULT;
	Destroy_Image_Deferred(SceneColor);
	Destroy_Image_Deferred(SceneDepth);
	Destroy_Image_Deferred(ObjectMotion);
	Destroy_Image_Deferred(Reactive);
	Destroy_Image_Deferred(MotionVectors);
	Destroy_Image_Deferred(History[0]);
	Destroy_Image_Deferred(History[1]);
	HistoryValid = false;
	Set_Default_State();
	if (!Create_Swapchain() || !Create_Default_Targets()) {
		return D3DERR_DEVICELOST;
	}
	*params = Params;
	return D3D_OK;
}

/*
** Frames
*/
// After a reset of the graphics driver nothing runs on this device any more. Nothing is submitted from then on,
// and Present tells the game, which shows a message and quits (Commando/mainloop.cpp).
bool Device::Check_Lost(VkResult result, const char *where)
{
	if (result == VK_ERROR_DEVICE_LOST && !DeviceLost) {
		DeviceLost = true;
		Log("%s: device lost, rendering stops%c", where, 10);
	}
	return DeviceLost;
}

void Device::Begin_Frame(void)
{
	Frame &frame = Frames[FrameIndex];
	const double fence_start = PerfLog ? Perf_Now() : 0.0;
	if (!DeviceLost) {
		Check_Lost(vkWaitForFences(Dev, 1, &frame.Fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
	}
	if (PerfLog) PerfFence += Perf_Now() - fence_start;
	Release_Deferred(frame);
	vkResetCommandPool(Dev, frame.Pool, 0);
	frame.StagingUsed = 0;
	frame.RingUsed = 0;
	frame.HasUploads = false;
	BoundPipeline = VK_NULL_HANDLE;

	VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(frame.Upload, &begin);
	vkBeginCommandBuffer(frame.Main, &begin);
	Barrier_All(frame.Upload);
}

void Device::Submit_Frame(VkSemaphore wait, VkSemaphore signal)
{
	Frame &frame = Frames[FrameIndex];
	Barrier_All(frame.Upload);
	Barrier_All(frame.Main);
	vkEndCommandBuffer(frame.Upload);
	vkEndCommandBuffer(frame.Main);
	if (DeviceLost) {
		return;
	}

	const VkCommandBuffer buffers[2] = { frame.Upload, frame.Main };
	const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.waitSemaphoreCount = wait ? 1 : 0;
	submit.pWaitSemaphores = &wait;
	submit.pWaitDstStageMask = &wait_stage;
	submit.commandBufferCount = 2;
	submit.pCommandBuffers = buffers;
	submit.signalSemaphoreCount = signal ? 1 : 0;
	submit.pSignalSemaphores = &signal;
	vkResetFences(Dev, 1, &frame.Fence);
	const VkResult submitted = vkQueueSubmit(Queue, 1, &submit, frame.Fence);
	if (submitted != VK_SUCCESS) {
		// Whatever the reason: this frame's fence is never signalled, waiting for it would hang the game.
		Log("vkQueueSubmit failed (%d), rendering stops%c", int(submitted), 10);
		DeviceLost = true;
	}
}

void Device::Flush_And_Wait(void)
{
	End_Rendering();
	Submit_Frame(VK_NULL_HANDLE, VK_NULL_HANDLE);
	// Begin_Frame waits for this frame's fence, then reopens the same frame.
	Begin_Frame();
}

void Device::Release_Deferred(Frame &frame)
{
	std::lock_guard<std::mutex> lock(DeferredMutex);
	for (GpuImage &image : frame.DeferredImages) {
		if (image.AttachmentView) vkDestroyImageView(Dev, image.AttachmentView, nullptr);
		if (image.View) vkDestroyImageView(Dev, image.View, nullptr);
		if (image.Image) vmaDestroyImage(Allocator, image.Image, image.Allocation);
	}
	frame.DeferredImages.clear();
	for (auto &buffer : frame.DeferredBuffers) {
		vmaDestroyBuffer(Allocator, buffer.first, buffer.second);
	}
	frame.DeferredBuffers.clear();
}

void Device::Barrier_All(VkCommandBuffer cmd)
{
	VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

uint8_t *Device::Allocate_Staging(VkDeviceSize size, VkBuffer &buffer, VkDeviceSize &offset)
{
	size = (size + 15) & ~VkDeviceSize(15);
	if (size > STAGING_SIZE) {
		// Oversized request: a dedicated buffer, freed with this frame.
		VkBufferCreateInfo buffer_info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		buffer_info.size = size;
		buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		VmaAllocationCreateInfo alloc_info = {};
		alloc_info.usage = VMA_MEMORY_USAGE_AUTO;
		alloc_info.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocation allocation;
		VmaAllocationInfo info;
		if (vmaCreateBuffer(Allocator, &buffer_info, &alloc_info, &buffer, &allocation, &info) != VK_SUCCESS) {
			return nullptr;
		}
		Frames[FrameIndex].DeferredBuffers.emplace_back(buffer, allocation);
		offset = 0;
		return static_cast<uint8_t *>(info.pMappedData);
	}
	Frame *frame = &Frames[FrameIndex];
	if (frame->StagingUsed + size > STAGING_SIZE) {
		Flush_And_Wait();
		frame = &Frames[FrameIndex];
	}
	buffer = frame->Staging;
	offset = frame->StagingUsed;
	frame->StagingUsed += size;
	return frame->StagingPtr + offset;
}

/*
** Images
*/
bool Device::Create_Image(GpuImage &image, VkFormat format, unsigned width, unsigned height, unsigned levels, VkImageUsageFlags usage)
{
	VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent = { std::max(1u, width), std::max(1u, height), 1 };
	info.mipLevels = levels;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VmaAllocationCreateInfo alloc = {};
	alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
	if (vmaCreateImage(Allocator, &info, &alloc, &image.Image, &image.Allocation, nullptr) != VK_SUCCESS) {
		Log("vmaCreateImage failed (%ux%u, %u levels, format %d)\n", width, height, levels, int(format));
		image = GpuImage();
		return false;
	}
	image.Format = format;
	image.Width = info.extent.width;
	image.Height = info.extent.height;
	image.Levels = levels;
	image.Aspect = Aspect_Of(format);
	image.Initialized = false;

	VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	view.image = image.Image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = format;
	view.subresourceRange = { image.Aspect & ~VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT), 0, levels, 0, 1 };
	if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) {
		vkCreateImageView(Dev, &view, nullptr, &image.View);
	}
	if (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		view.subresourceRange = { image.Aspect, 0, 1, 0, 1 };
		vkCreateImageView(Dev, &view, nullptr, &image.AttachmentView);
	}
	if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) && getenv("OPENW3D_VK_VALIDATION") != nullptr) {
		Log("image %p: %ux%u format %d usage 0x%x%c", (void *)image.Image, width, height, int(format), unsigned(usage), 10);
	}
	return true;
}

void Device::Destroy_Image_Deferred(GpuImage &image)
{
	if (image.Image != VK_NULL_HANDLE) {
		std::lock_guard<std::mutex> lock(DeferredMutex);
		Frames[FrameIndex].DeferredImages.push_back(image);
		if (RtEnabled && image.View != VK_NULL_HANDLE) {
			RtDeadViews.push_back(image.View);	// kept RT instances must stop using it
		}
	}
	image = GpuImage();
}

void Init_Layout(VkCommandBuffer cmd, GpuImage &image)
{
	if (image.Initialized || image.Image == VK_NULL_HANDLE) {
		return;
	}
	VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image.Image;
	barrier.subresourceRange = { image.Aspect, 0, image.Levels, 0, 1 };
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	image.Initialized = true;
}

void Device::Upload_Level(GpuImage &image, unsigned level, D3DFORMAT format, const uint8_t *bits, unsigned pitch, unsigned width, unsigned height)
{
	Frame &frame = Frames[FrameIndex];
	const FormatInfo info = Get_Format_Info(format);

	VkBufferImageCopy copy = {};
	copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
	copy.imageExtent = { width, height, 1 };

	VkBuffer buffer;
	VkDeviceSize offset;
	if (info.Compressed) {
		const unsigned row_bytes = Get_Pitch(format, width), rows = Get_Rows(format, height);
		uint8_t *dst = Allocate_Staging(VkDeviceSize(row_bytes) * rows, buffer, offset);
		if (!dst) return;
		for (unsigned y = 0; y < rows; ++y) {
			memcpy(dst + size_t(y) * row_bytes, bits + size_t(y) * pitch, row_bytes);
		}
		copy.bufferRowLength = ((width + 3) / 4) * 4;
		copy.bufferImageHeight = ((height + 3) / 4) * 4;
	} else {
		const unsigned texel = Get_Upload_Bytes(format);
		uint8_t *dst = Allocate_Staging(VkDeviceSize(width) * height * texel, buffer, offset);
		if (!dst) return;
		for (unsigned y = 0; y < height; ++y) {
			if (Convert_Bump_Row(format, bits + size_t(y) * pitch, dst + size_t(y) * width * texel, width)) {
				continue;
			}
			uint32_t *row = reinterpret_cast<uint32_t *>(dst + size_t(y) * width * 4);
			if (!Decode_Row(format, bits + size_t(y) * pitch, row, width)) {
				memset(row, 0xFF, size_t(width) * 4);	// unsupported format: opaque white
			}
		}
	}
	copy.bufferOffset = offset;

	// Allocate_Staging may have flushed; record into the (possibly reopened) current frame.
	VkCommandBuffer cmd = Frames[FrameIndex].Upload;
	Init_Layout(cmd, image);
	vkCmdCopyBufferToImage(cmd, buffer, image.Image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
	Frames[FrameIndex].HasUploads = true;
	(void)frame;
}

/*
** Rendering
*/
void Device::Begin_Rendering(void)
{
	if (Rendering || RenderTarget == nullptr) {
		return;
	}
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	GpuImage *color = Color_Target();
	GpuImage *depth = Depth_Target();
	if (color == nullptr || color->AttachmentView == VK_NULL_HANDLE) {
		return;
	}
	Init_Layout(cmd, *color);
	if (depth) {
		Init_Layout(cmd, *depth);
	}

	VkRenderingAttachmentInfo color_attachment = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	color_attachment.imageView = color->AttachmentView;
	color_attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

	VkRenderingAttachmentInfo depth_attachment = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	if (depth) {
		depth_attachment.imageView = depth->AttachmentView;
		depth_attachment.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	}

	// World pass with a temporal upscaler: second attachment for per-object motion.
	VkRenderingAttachmentInfo attachments[3] = { color_attachment, { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO },
		{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO } };
	const bool object_motion = Object_Motion_Attached();
	if (object_motion) {
		Init_Layout(cmd, ObjectMotion);
		attachments[1].imageView = ObjectMotion.AttachmentView;
		attachments[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		ObjectMotion.WrittenByGpu = true;
		Init_Layout(cmd, Reactive);
		attachments[2] = attachments[1];
		attachments[2].imageView = Reactive.AttachmentView;
		Reactive.WrittenByGpu = true;
	}

	VkRenderingInfo info = { VK_STRUCTURE_TYPE_RENDERING_INFO };
	info.renderArea = { { 0, 0 }, { color->Width, color->Height } };
	info.layerCount = 1;
	info.colorAttachmentCount = object_motion ? 3 : 1;
	info.pColorAttachments = attachments;
	if (depth) {
		info.pDepthAttachment = &depth_attachment;
		if (depth->Aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
			info.pStencilAttachment = &depth_attachment;
		}
	}
	vkCmdBeginRendering(cmd, &info);
	color->WrittenByGpu = true;
	if (depth) {
		depth->WrittenByGpu = true;
	}
	Rendering = true;
}

void Device::End_Rendering(void)
{
	if (!Rendering) {
		return;
	}
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	vkCmdEndRendering(cmd);
	Barrier_All(cmd);
	Rendering = false;
}

HRESULT Device::Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
	Begin_Rendering();
	if (!Rendering) {
		return D3D_OK;
	}
	GpuImage *target = Color_Target();
	GpuImage *depth = Depth_Target();
	const D3DVIEWPORT9 viewport = Effective_Viewport();
	float scale_x, scale_y;
	Target_Scale(scale_x, scale_y);

	VkClearAttachment attachments[2];
	uint32_t attachment_count = 0;
	if (flags & D3DCLEAR_TARGET) {
		attachments[attachment_count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		attachments[attachment_count].colorAttachment = 0;
		attachments[attachment_count].clearValue.color = To_Clear_Color(color);
		++attachment_count;
	}
	if (depth && (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))) {
		VkImageAspectFlags aspect = 0;
		if (flags & D3DCLEAR_ZBUFFER) aspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
		if ((flags & D3DCLEAR_STENCIL) && (depth->Aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
		attachments[attachment_count].aspectMask = aspect;
		attachments[attachment_count].colorAttachment = 0;
		attachments[attachment_count].clearValue.depthStencil = { z, stencil };
		++attachment_count;
	}
	if (attachment_count == 0) {
		return D3D_OK;
	}

	// D3D9 clears are limited to the viewport (and to the rects, if given).
	const LONG vx0 = LONG(viewport.X), vy0 = LONG(viewport.Y);
	const LONG vx1 = std::min<LONG>(LONG(viewport.X + viewport.Width), LONG(target->Width));
	const LONG vy1 = std::min<LONG>(LONG(viewport.Y + viewport.Height), LONG(target->Height));
	std::vector<VkClearRect> clear_rects;
	auto add = [&](LONG x0, LONG y0, LONG x1, LONG y1) {
		x0 = std::max(x0, vx0); y0 = std::max(y0, vy0); x1 = std::min(x1, vx1); y1 = std::min(y1, vy1);
		if (x1 > x0 && y1 > y0) {
			clear_rects.push_back({ { { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } }, 0, 1 });
		}
	};
	if (count == 0 || rects == nullptr) {
		add(vx0, vy0, vx1, vy1);
	} else {
		for (DWORD i = 0; i < count; ++i) {
			add(LONG(std::lround(rects[i].x1 * scale_x)), LONG(std::lround(rects[i].y1 * scale_y)),
				LONG(std::lround(rects[i].x2 * scale_x)), LONG(std::lround(rects[i].y2 * scale_y)));
		}
	}
	if (!clear_rects.empty()) {
		vkCmdClearAttachments(Frames[FrameIndex].Main, attachment_count, attachments, uint32_t(clear_rects.size()), clear_rects.data());
	}
	return D3D_OK;
}

HRESULT Device::Present(const RECT *, const RECT *, HWND, const RGNDATA *)
{
	if (FrameNumber < 5 || FrameNumber % 300 == 0) {
		Log("frame %llu: %u draws, skipped %u/%u/%u, %zu pipelines%c", (unsigned long long)FrameNumber, DrawCalls,
			DrawSkips[0], DrawSkips[1], DrawSkips[2], Pipelines.size(), 10);
	}
	DrawCalls = 0;
	DrawSkips[0] = DrawSkips[1] = DrawSkips[2] = 0;
	// Save the pipeline cache once new pipelines stop appearing (~3 s at 60 fps without a new
	// build). The game can exit without destroying the device, so shutdown alone is not enough.
	if (PipelineBuilds != PipelineBuildsSaved) {
		if (PipelineBuilds != PipelineBuildsSeen) {
			PipelineBuildsSeen = PipelineBuilds;
			PipelineQuietFrames = 0;
		} else if (++PipelineQuietFrames >= 180) {
			Save_Pipeline_Cache();
			PipelineBuildsSaved = PipelineBuilds;
		}
	}
	SetRenderPhase(RhiRenderPhase::DEFAULT);
	End_Rendering();
	if (DeviceLost) {
		Submit_Frame(VK_NULL_HANDLE, VK_NULL_HANDLE);	// only ends the command buffers
		Begin_Frame();
		return D3DERR_DEVICELOST;
	}
	Frame &frame = Frames[FrameIndex];

	if (Swapchain == VK_NULL_HANDLE) {
		Create_Swapchain();
	}

	uint32_t image_index = 0;
	VkResult acquired = VK_ERROR_OUT_OF_DATE_KHR;
	const double acquire_start = PerfLog ? Perf_Now() : 0.0;
	if (Swapchain != VK_NULL_HANDLE) {
		acquired = vkAcquireNextImageKHR(Dev, Swapchain, UINT64_MAX, frame.Acquired, VK_NULL_HANDLE, &image_index);
	}
	if (PerfLog) PerfAcquire += Perf_Now() - acquire_start;
	Check_Lost(acquired, "vkAcquireNextImageKHR");
	if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
		// Window resized or minimised: submit the work, rebuild the swapchain next frame.
		Submit_Frame(VK_NULL_HANDLE, VK_NULL_HANDLE);
		vkQueueWaitIdle(Queue);
		Destroy_Swapchain();
		FrameIndex = (FrameIndex + 1) % FRAME_COUNT;
		++FrameNumber;
		Begin_Frame();
		return DeviceLost ? D3DERR_DEVICELOST : D3D_OK;
	}

	// Blit the back buffer to the swapchain image.
	VkCommandBuffer cmd = frame.Main;
	GpuImage *back = BackBuffer->Get_Gpu_Image();
	Init_Layout(cmd, *back);
	Barrier_All(cmd);
	back = Apply_Gamma(cmd, *back);

	VkImageMemoryBarrier to_dst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	to_dst.srcAccessMask = 0;
	to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	to_dst.srcQueueFamilyIndex = to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_dst.image = SwapchainImages[image_index];
	to_dst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_dst);

	// Scale the back buffer to the window keeping its aspect ratio: a resolution of another shape
	// than the monitor (borderless fullscreen) is letterboxed / pillarboxed with black.
	int32_t dst_x = 0, dst_y = 0;
	int32_t dst_w = int32_t(SwapchainExtent.width), dst_h = int32_t(SwapchainExtent.height);
	{
		const double src_aspect = double(back->Width) / double(back->Height);
		const double dst_aspect = double(dst_w) / double(dst_h);
		if (src_aspect > dst_aspect * 1.01) {
			dst_h = int32_t(double(dst_w) / src_aspect + 0.5);
			dst_y = (int32_t(SwapchainExtent.height) - dst_h) / 2;
		} else if (src_aspect < dst_aspect / 1.01) {
			dst_w = int32_t(double(dst_h) * src_aspect + 0.5);
			dst_x = (int32_t(SwapchainExtent.width) - dst_w) / 2;
		}
		if (dst_x != 0 || dst_y != 0) {
			const VkClearColorValue black = {};
			const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			vkCmdClearColorImage(cmd, SwapchainImages[image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
			VkMemoryBarrier clear_done = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
			clear_done.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			clear_done.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &clear_done, 0, nullptr, 0, nullptr);
		}
	}

	VkImageBlit blit = {};
	blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	blit.srcOffsets[1] = { int32_t(back->Width), int32_t(back->Height), 1 };
	blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	blit.dstOffsets[0] = { dst_x, dst_y, 0 };
	blit.dstOffsets[1] = { dst_x + dst_w, dst_y + dst_h, 1 };
	vkCmdBlitImage(cmd, back->Image, VK_IMAGE_LAYOUT_GENERAL, SwapchainImages[image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &blit, VK_FILTER_LINEAR);

	VkImageMemoryBarrier to_present = to_dst;
	to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	to_present.dstAccessMask = 0;
	to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_present);

	const double submit_start = PerfLog ? Perf_Now() : 0.0;
	Submit_Frame(frame.Acquired, RenderDone[image_index]);
	Reflex_Render_Submit_End();
	const double present_start = PerfLog ? Perf_Now() : 0.0;
	if (PerfLog) PerfSubmit += present_start - submit_start;

	VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
	present.waitSemaphoreCount = 1;
	present.pWaitSemaphores = &RenderDone[image_index];
	present.swapchainCount = 1;
	present.pSwapchains = &Swapchain;
	present.pImageIndices = &image_index;
	Reflex_Present_Start();
	const VkResult presented = vkQueuePresentKHR(Queue, &present);
	Reflex_Present_End();
	Check_Lost(presented, "vkQueuePresentKHR");
	if (PerfLog) {
		const double now = Perf_Now();
		PerfPresent += now - present_start;
		if (PerfLast != 0.0) {
			PerfInterval += now - PerfLast;
			++PerfFrames;
		}
		PerfLast = now;
		if (PerfFrames == 300) {
			Log("perf: frame %.2f ms, waits: fence %.2f acquire %.2f submit %.2f present %.2f%c", PerfInterval / PerfFrames,
				PerfFence / PerfFrames, PerfAcquire / PerfFrames, PerfSubmit / PerfFrames, PerfPresent / PerfFrames, 10);
			PerfInterval = PerfFence = PerfAcquire = PerfPresent = PerfSubmit = 0.0;
			PerfFrames = 0;
		}
	}
	if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
		vkQueueWaitIdle(Queue);
		Destroy_Swapchain();
	}

	FrameIndex = (FrameIndex + 1) % FRAME_COUNT;
	++FrameNumber;
	Begin_Frame();
	return DeviceLost ? D3DERR_DEVICELOST : D3D_OK;
}

/*
** Readback and copies
*/
HRESULT Device::Read_Gpu_Surface(Surface *surface, std::vector<uint32_t> &argb)
{
	GpuImage *image = surface->Get_Gpu_Image();
	if (image == nullptr || image->Image == VK_NULL_HANDLE || (image->Aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0) {
		return D3DERR_INVALIDCALL;
	}
	const unsigned level = surface->Get_Gpu_Level();
	const unsigned width = std::max(1u, image->Width >> level), height = std::max(1u, image->Height >> level);

	End_Rendering();
	VkBuffer buffer;
	VkDeviceSize offset;
	uint8_t *mapped = Allocate_Staging(VkDeviceSize(width) * height * 4, buffer, offset);
	if (!mapped) {
		return D3DERR_OUTOFVIDEOMEMORY;
	}
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	Init_Layout(cmd, *image);
	Barrier_All(cmd);
	VkBufferImageCopy copy = {};
	copy.bufferOffset = offset;
	copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
	copy.imageExtent = { width, height, 1 };
	vkCmdCopyImageToBuffer(cmd, image->Image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);

	// Wait for the GPU. The staging memory stays valid: nothing reuses it before we copy it out.
	Flush_And_Wait();
	argb.resize(size_t(width) * height);
	memcpy(argb.data(), mapped, argb.size() * 4);	// B8G8R8A8 == 0xAARRGGBB little-endian
	return D3D_OK;
}

HRESULT Device::GetRenderTargetData(RhiSurface *render_target, RhiSurface *dst)
{
	Surface *src = static_cast<Surface *>(render_target);
	Surface *out = static_cast<Surface *>(dst);
	CpuImage dst_image;
	if (!out->Get_Cpu_Image(dst_image)) {
		return D3DERR_INVALIDCALL;
	}
	std::vector<uint32_t> argb;
	const HRESULT hr = Read_Gpu_Surface(src, argb);
	if (FAILED(hr)) {
		return hr;
	}
	const unsigned width = std::min(dst_image.Width, src->Desc.Width), height = std::min(dst_image.Height, src->Desc.Height);
	for (unsigned y = 0; y < height; ++y) {
		Encode_Row(dst_image.Format, argb.data() + size_t(y) * src->Desc.Width, dst_image.Bits + size_t(y) * dst_image.Pitch, width);
	}
	out->Mark_Cpu_Dirty();
	return D3D_OK;
}

HRESULT Device::GetFrontBufferData(UINT, RhiSurface *dst)
{
	return GetRenderTargetData(BackBuffer, dst);
}

HRESULT Device::StretchRect(RhiSurface *src_surface, const RECT *src_rect, RhiSurface *dst_surface, const RECT *dst_rect, D3DTEXTUREFILTERTYPE filter)
{
	Surface *src = static_cast<Surface *>(src_surface);
	Surface *dst = static_cast<Surface *>(dst_surface);
	GpuImage *src_image = src->Get_Gpu_Image();
	GpuImage *dst_image = dst->Get_Gpu_Image();
	if (src_image && dst_image) {
		End_Rendering();
		VkCommandBuffer cmd = Frames[FrameIndex].Main;
		Init_Layout(cmd, *src_image);
		Init_Layout(cmd, *dst_image);
		Barrier_All(cmd);
		VkImageBlit blit = {};
		blit.srcSubresource = { src_image->Aspect, src->Get_Gpu_Level(), 0, 1 };
		blit.dstSubresource = { dst_image->Aspect, dst->Get_Gpu_Level(), 0, 1 };
		blit.srcOffsets[0] = { src_rect ? src_rect->left : 0, src_rect ? src_rect->top : 0, 0 };
		blit.srcOffsets[1] = { src_rect ? src_rect->right : int32_t(src->Desc.Width), src_rect ? src_rect->bottom : int32_t(src->Desc.Height), 1 };
		blit.dstOffsets[0] = { dst_rect ? dst_rect->left : 0, dst_rect ? dst_rect->top : 0, 0 };
		blit.dstOffsets[1] = { dst_rect ? dst_rect->right : int32_t(dst->Desc.Width), dst_rect ? dst_rect->bottom : int32_t(dst->Desc.Height), 1 };
		vkCmdBlitImage(cmd, src_image->Image, VK_IMAGE_LAYOUT_GENERAL, dst_image->Image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
			filter == D3DTEXF_POINT || filter == D3DTEXF_NONE ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
		dst_image->WrittenByGpu = true;
		Barrier_All(cmd);
		return D3D_OK;
	}
	return LoadSurfaceFromSurface(dst_surface, dst_rect, src_surface, src_rect,
		filter == D3DTEXF_POINT ? RHI_FILTER_POINT : RHI_FILTER_LINEAR, 0);
}

HRESULT Device::UpdateSurface(RhiSurface *src_surface, const RECT *src_rect, RhiSurface *dst_surface, const POINT *dst_point)
{
	Surface *src = static_cast<Surface *>(src_surface);
	Surface *dst = static_cast<Surface *>(dst_surface);
	CpuImage s, d;
	if (!src->Get_Cpu_Image(s) || !dst->Get_Cpu_Image(d)) {
		return D3DERR_INVALIDCALL;
	}
	RECT sr = src_rect ? *src_rect : RECT{ 0, 0, LONG(s.Width), LONG(s.Height) };
	const LONG dx = dst_point ? dst_point->x : 0, dy = dst_point ? dst_point->y : 0;
	RECT dr = { dx, dy, dx + (sr.right - sr.left), dy + (sr.bottom - sr.top) };
	const HRESULT hr = Load_Image_From_Image(d, &dr, s, &sr, RHI_FILTER_NONE, 0);
	dst->Mark_Cpu_Dirty();
	return hr;
}

HRESULT Device::UpdateTexture(RhiBaseTexture *src_texture, RhiBaseTexture *dst_texture)
{
	Texture *src = static_cast<Texture *>(src_texture);
	Texture *dst = static_cast<Texture *>(dst_texture);
	const UINT levels = std::min(src->Levels, dst->Levels);
	for (UINT level = 0; level < levels; ++level) {
		CpuImage s, d;
		if (!src->Get_Level_Image(level, s) || !dst->Get_Level_Image(level, d)) {
			return D3DERR_INVALIDCALL;
		}
		Load_Image_From_Image(d, nullptr, s, nullptr, RHI_FILTER_NONE, 0);
	}
	dst->Mark_Dirty();
	return D3D_OK;
}

HRESULT Device::LoadSurfaceFromSurface(RhiSurface *dst_surface, const RECT *dst_rect, RhiSurface *src_surface, const RECT *src_rect, DWORD filter, D3DCOLOR color_key)
{
	Surface *src = static_cast<Surface *>(src_surface);
	Surface *dst = static_cast<Surface *>(dst_surface);
	CpuImage d;
	if (!dst->Get_Cpu_Image(d)) {
		Log("LoadSurfaceFromSurface into a GPU-only surface is not supported yet\n");
		return E_NOTIMPL;
	}
	CpuImage s;
	std::vector<uint32_t> readback;
	if (!src->Get_Cpu_Image(s)) {
		const HRESULT hr = Read_Gpu_Surface(src, readback);
		if (FAILED(hr)) {
			return hr;
		}
		s = { D3DFMT_A8R8G8B8, src->Desc.Width, src->Desc.Height, src->Desc.Width * 4, reinterpret_cast<uint8_t *>(readback.data()) };
	}
	const HRESULT hr = Load_Image_From_Image(d, dst_rect, s, src_rect, filter, color_key);
	dst->Mark_Cpu_Dirty();
	return hr;
}

HRESULT Device::SaveSurfaceToFile(const char *path, RhiImageFileFormat format, RhiSurface *surface_in)
{
	if (format != RHI_IFF_TGA) {
		return E_NOTIMPL;
	}
	Surface *surface = static_cast<Surface *>(surface_in);
	const unsigned width = surface->Desc.Width, height = surface->Desc.Height;
	std::vector<uint32_t> argb;
	CpuImage image;
	if (surface->Get_Cpu_Image(image)) {
		argb.resize(size_t(width) * height);
		if (!Decode_Image(image.Format, image.Bits, image.Pitch, width, height, argb.data())) {
			return E_NOTIMPL;
		}
	} else {
		const HRESULT hr = Read_Gpu_Surface(surface, argb);
		if (FAILED(hr)) {
			return hr;
		}
	}
	FILE *file = fopen(path, "wb");
	if (!file) {
		return E_FAIL;
	}
	uint8_t header[18] = {};
	header[2] = 2;	// uncompressed true colour
	header[12] = uint8_t(width); header[13] = uint8_t(width >> 8);
	header[14] = uint8_t(height); header[15] = uint8_t(height >> 8);
	header[16] = 32;
	header[17] = 0x28;	// top-left origin, 8 alpha bits
	fwrite(header, 1, sizeof(header), file);
	fwrite(argb.data(), 4, argb.size(), file);
	fclose(file);
	return D3D_OK;
}

/*
** Resource creation
*/
HRESULT Device::CreateTexture(UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiTexture **texture, HANDLE *)
{
	if (width == 0 || height == 0 || !Get_Format_Info(format).Known) {
		*texture = nullptr;
		return D3DERR_INVALIDCALL;
	}
	*texture = new Texture(this, width, height, levels, usage, format, pool);
	return D3D_OK;
}

HRESULT Device::CreateTextureChecked(UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiTexture **texture)
{
	// D3DXCreateTexture: fix up unsupported formats and sizes instead of failing.
	if (!Reference_Supports_Format(D3DFMT_X8R8G8B8, usage & D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, format)) {
		format = (usage & D3DUSAGE_RENDERTARGET) ? D3DFMT_X8R8G8B8 : D3DFMT_A8R8G8B8;
	}
	const D3DCAPS9 &caps = Reference_Caps();
	width = std::min<UINT>(std::max(1u, width), caps.MaxTextureWidth);
	height = std::min<UINT>(std::max(1u, height), caps.MaxTextureHeight);
	if (Get_Format_Info(format).Compressed) {
		width = (width + 3) & ~3u;
		height = (height + 3) & ~3u;
	}
	if (levels == RHI_DEFAULT) {
		levels = 0;
	}
	return CreateTexture(width, height, levels, usage, format, pool, texture, nullptr);
}

HRESULT Device::CreateVertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool, RhiVertexBuffer **buffer, HANDLE *)
{
	*buffer = new VertexBuffer(length, usage, fvf, pool);
	return D3D_OK;
}

HRESULT Device::CreateIndexBuffer(UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiIndexBuffer **buffer, HANDLE *)
{
	*buffer = new IndexBuffer(length, usage, format, pool);
	return D3D_OK;
}

HRESULT Device::CreateRenderTarget(UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE, DWORD, BOOL, RhiSurface **surface, HANDLE *)
{
	D3DSURFACE_DESC desc = {};
	desc.Format = format;
	desc.Type = D3DRTYPE_SURFACE;
	desc.Usage = D3DUSAGE_RENDERTARGET;
	desc.Pool = D3DPOOL_DEFAULT;
	desc.Width = width;
	desc.Height = height;
	*surface = new Surface(this, desc, true);
	return D3D_OK;
}

HRESULT Device::CreateOffscreenPlainSurface(UINT width, UINT height, D3DFORMAT format, D3DPOOL pool, RhiSurface **surface, HANDLE *)
{
	if (!Get_Format_Info(format).Known) {
		*surface = nullptr;
		return D3DERR_INVALIDCALL;
	}
	D3DSURFACE_DESC desc = {};
	desc.Format = format;
	desc.Type = D3DRTYPE_SURFACE;
	desc.Pool = pool;
	desc.Width = width;
	desc.Height = height;
	*surface = new Surface(this, desc, false);
	return D3D_OK;
}

HRESULT Device::FilterTexture(RhiBaseTexture *texture_in, UINT src_level, DWORD filter)
{
	Texture *texture = static_cast<Texture *>(texture_in);
	if (Get_Format_Info(texture->Format).Compressed) {
		return D3D_OK;	// keep the precomputed DXT mips
	}
	for (UINT level = src_level + 1; level < texture->Levels; ++level) {
		CpuImage src, dst;
		if (!texture->Get_Level_Image(level - 1, src) || !texture->Get_Level_Image(level, dst)) {
			return D3DERR_INVALIDCALL;
		}
		Load_Image_From_Image(dst, nullptr, src, nullptr, (filter & 0xFF) ? filter : RHI_FILTER_BOX, 0);
	}
	texture->Mark_Dirty();
	return D3D_OK;
}

/*
** Targets
*/
HRESULT Device::GetBackBuffer(UINT, UINT, D3DBACKBUFFER_TYPE, RhiSurface **surface)
{
	BackBuffer->AddRef();
	*surface = BackBuffer;
	return D3D_OK;
}

HRESULT Device::GetRenderTarget(DWORD index, RhiSurface **surface)
{
	if (index != 0 || RenderTarget == nullptr) {
		*surface = nullptr;
		return D3DERR_NOTFOUND;
	}
	RenderTarget->AddRef();
	*surface = RenderTarget;
	return D3D_OK;
}

HRESULT Device::SetRenderTarget(DWORD index, RhiSurface *surface_in)
{
	if (index != 0 || surface_in == nullptr) {
		return D3DERR_INVALIDCALL;
	}
	Surface *surface = static_cast<Surface *>(surface_in);
	if (surface != RenderTarget) {
		End_Rendering();
		surface->AddRef();
		if (RenderTarget) {
			RenderTarget->Release();
		}
		RenderTarget = surface;
	}
	// D3D9 resets the viewport to the whole new target.
	Viewport = { 0, 0, surface->Desc.Width, surface->Desc.Height, 0.0f, 1.0f };
	return D3D_OK;
}

HRESULT Device::GetDepthStencilSurface(RhiSurface **surface)
{
	if (DepthStencil == nullptr) {
		*surface = nullptr;
		return D3DERR_NOTFOUND;
	}
	DepthStencil->AddRef();
	*surface = DepthStencil;
	return D3D_OK;
}

HRESULT Device::SetDepthStencilSurface(RhiSurface *surface_in)
{
	Surface *surface = static_cast<Surface *>(surface_in);
	if (surface != DepthStencil) {
		End_Rendering();
		if (surface) {
			surface->AddRef();
		}
		if (DepthStencil) {
			DepthStencil->Release();
		}
		DepthStencil = surface;
	}
	return D3D_OK;
}

HRESULT Device::GetDisplayMode(UINT, D3DDISPLAYMODE *mode)
{
	mode->Width = Params.BackBufferWidth;
	mode->Height = Params.BackBufferHeight;
	mode->RefreshRate = 60;
	mode->Format = D3DFMT_X8R8G8B8;
	return D3D_OK;
}

UINT Device::GetAvailableTextureMem(void)
{
	VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
	vmaGetHeapBudgets(Allocator, budgets);
	const VkPhysicalDeviceMemoryProperties *props = nullptr;
	vmaGetMemoryProperties(Allocator, &props);
	uint64_t available = 0;
	for (uint32_t heap = 0; heap < props->memoryHeapCount; ++heap) {
		if (props->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
			available += budgets[heap].budget > budgets[heap].usage ? budgets[heap].budget - budgets[heap].usage : 0;
		}
	}
	return UINT(std::min<uint64_t>(available, 0xFFE00000ull));
}

/*
** Fixed-function state (recorded; consumed by the draw path)
*/
HRESULT Device::SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *matrix)
{
	if (unsigned(state) >= 512) {
		return D3DERR_INVALIDCALL;
	}
	Transforms[state] = *matrix;
	return D3D_OK;
}

HRESULT Device::GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX *matrix)
{
	if (unsigned(state) >= 512) {
		return D3DERR_INVALIDCALL;
	}
	*matrix = Transforms[state];
	return D3D_OK;
}

HRESULT Device::SetLight(DWORD index, const D3DLIGHT9 *light)
{
	if (index >= 8) {
		return D3DERR_INVALIDCALL;
	}
	Lights[index] = *light;
	return D3D_OK;
}

HRESULT Device::LightEnable(DWORD index, BOOL enable)
{
	if (index >= 8) {
		return D3DERR_INVALIDCALL;
	}
	LightEnabled[index] = enable;
	return D3D_OK;
}

HRESULT Device::SetRenderState(D3DRENDERSTATETYPE state, DWORD value)
{
	if (unsigned(state) >= 256) {
		return D3DERR_INVALIDCALL;
	}
	RenderStates[state] = value;
	return D3D_OK;
}

HRESULT Device::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value)
{
	if (stage >= 8 || unsigned(type) >= 33) {
		return D3DERR_INVALIDCALL;
	}
	StageStates[stage][type] = value;
	return D3D_OK;
}

HRESULT Device::SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value)
{
	if (sampler >= 8 || unsigned(type) >= 14) {
		return D3DERR_INVALIDCALL;
	}
	SamplerStates[sampler][type] = value;
	return D3D_OK;
}

HRESULT Device::SetTexture(DWORD stage, RhiBaseTexture *texture)
{
	if (stage >= 8) {
		return D3DERR_INVALIDCALL;
	}
	if (texture) {
		texture->AddRef();
	}
	if (Textures[stage]) {
		Textures[stage]->Release();
	}
	Textures[stage] = texture;
	return D3D_OK;
}

HRESULT Device::SetStreamSource(UINT stream, RhiVertexBuffer *buffer, UINT offset, UINT stride)
{
	if (stream != 0) {
		return D3DERR_INVALIDCALL;
	}
	VertexBuffer *vb = static_cast<VertexBuffer *>(buffer);
	if (vb) {
		vb->AddRef();
	}
	if (Stream) {
		Stream->Release();
	}
	Stream = vb;
	StreamOffset = offset;
	StreamStride = stride;
	return D3D_OK;
}

HRESULT Device::SetIndices(RhiIndexBuffer *buffer)
{
	IndexBuffer *ib = static_cast<IndexBuffer *>(buffer);
	if (ib) {
		ib->AddRef();
	}
	if (Indices) {
		Indices->Release();
	}
	Indices = ib;
	return D3D_OK;
}


} // namespace vkrhi
