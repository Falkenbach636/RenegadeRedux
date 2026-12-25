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

#include "vk_common.h"

#include <chrono>
#include <mutex>
#include <list>
#include <array>
#include <unordered_map>
#include <unordered_set>

namespace vkrhi {

// Push constants of every RT compute pass (128 bytes, the guaranteed minimum).
struct RtPassConstants
{
	D3DMATRIX inverse_vp;
	float eye[4];		// w: debug mode (rt_debug), noise seed (rt_lighting), a-trous step (rt_denoise)
	float render[4];	// width, height, jitter
	float sun[4];		// towards the sun, w: shadow strength
	float params[4];	// x: shadow mode, y: shadow debug view, z: AO strength, w: AO radius
};
static_assert(sizeof(RtPassConstants) == 128, "push constant budget");

class Texture;
struct RockState;		// vk_rocks.cpp
struct RockKind { bool Rock = false; float Bedded = 0.0f, Depth = 0.0f, Snow = 0.0f; };	// what a picture of rock shows (by its name)
bool Rock_Kind(const std::string &name, RockKind &kind);
struct RockDrawData { float Params[2][4] = {}; };		// rock.glsl fall[0], fall[1]

// Moves a new image from UNDEFINED to GENERAL (once).
void Init_Layout(VkCommandBuffer cmd, GpuImage &image);

/*
** Surface: a standalone surface (offscreen plain, render target, back buffer, depth buffer) or one
** mip level of a Texture. Level surfaces share the texture's reference count, like in D3D9.
*/
class Surface final : public RhiSurface
{
public:
	// Standalone surface. gpu_only: render target / depth surface without CPU storage.
	Surface(Device *device, const D3DSURFACE_DESC &desc, bool gpu_only, bool owned_by_device = false);
	// Mip level of a texture.
	Surface(Texture *parent, UINT level, const D3DSURFACE_DESC &desc);

	ULONG AddRef(void) override;
	ULONG Release(void) override;

	HRESULT GetDesc(D3DSURFACE_DESC *desc) override { *desc = Desc; return D3D_OK; }
	HRESULT LockRect(D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags) override;
	HRESULT UnlockRect(void) override;

	// CPU view of the contents (nullptr for GPU-only surfaces).
	bool Get_Cpu_Image(CpuImage &out);
	// GPU image backing this surface (render targets, depth buffers, render-target texture levels).
	GpuImage *Get_Gpu_Image(void);
	unsigned Get_Gpu_Level(void) const { return Parent ? Level : 0; }
	bool Is_Gpu_Only(void) const;
	void Mark_Cpu_Dirty(void);

	// Recreates the GPU image (back buffer / depth buffer after Reset).
	void Resize_Gpu(const D3DSURFACE_DESC &desc);

	D3DSURFACE_DESC Desc;

private:
	friend class Texture;
	~Surface();

	Device *Dev;
	Texture *Parent = nullptr;
	UINT Level = 0;
	std::atomic<ULONG> Refs{1};
	std::vector<uint8_t> Cpu;
	unsigned Pitch = 0;
	GpuImage Gpu;	// standalone GPU surfaces only
	bool GpuOnly = false;
	bool OwnedByDevice = false;	// back buffer / auto depth: no device reference (avoids a cycle)
};

class Texture final : public RhiTexture
{
public:
	Texture(Device *device, UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool);

	ULONG AddRef(void) override { return ++Refs; }
	ULONG Release(void) override;

	D3DRESOURCETYPE GetType(void) override { return D3DRTYPE_TEXTURE; }
	DWORD GetLevelCount(void) override { return Levels; }
	DWORD SetLOD(DWORD lod) override { DWORD old = LOD; LOD = lod; return old; }
	DWORD GetLOD(void) override { return LOD; }
	DWORD SetPriority(DWORD priority) override { DWORD old = Priority; Priority = priority; return old; }
	DWORD GetPriority(void) override { return Priority; }

	HRESULT GetLevelDesc(UINT level, D3DSURFACE_DESC *desc) override;
	HRESULT GetSurfaceLevel(UINT level, RhiSurface **surface) override;
	HRESULT LockRect(UINT level, D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags) override;
	HRESULT UnlockRect(UINT level) override;

	bool Is_Render_Target(void) const { return (Usage & D3DUSAGE_RENDERTARGET) != 0; }
	bool Get_Level_Image(UINT level, CpuImage &out);
	GpuImage *Get_Gpu_Image(void) { return &Gpu; }
	void Mark_Dirty(void) { Dirty = true; }
	uint32_t SurfaceClass = 0;	// RT_SURFACE_* from the file name (SetTextureName): glossy reflections

	// Makes sure the GPU image exists and holds the current CPU contents (main thread, outside rendering).
	void Prepare_For_Sampling(void);
	// Generated normal map (surface detail, OPENW3D_BUMP): the texture's luminance as a height map, made
	// once on first use. Null if the texture has none (render targets, glass, tiny, no CPU copy).
	GpuImage *Get_Normal_Map(float strength);
	// Average colour of the brightest quarter of the texels (emissive light colour); false if unknown.
	bool Get_Glow_Color(float rgb[3]);
	std::string Name;		// file name, lower case (SetTextureName)
	bool Halo = false;		// name says halo or flare: a glow that sits on its lamp, not a particle
	bool Water = false;		// name says water: never tessellated (its open edges would leave the shore)
	bool Fall = false;		// name says waterfall (vk_water.cpp, ffp.frag Fall_Sheet)
	int Sky = 0;			// 1 the sky's scrolling cloud picture, 2 the sun's disc (vk_weather.cpp)
	bool Crystal = false;	// tiberium crystals: the picture of the level's crystal meshes (ffp.frag Crystal_Mesh)
	int Tree = 0;			// foliage (vk_trees.cpp Tree_Kind): 0 none, > 0 leaves, -1 a tree's trunk
	bool Tiberium = false;	// tiberium ground (ffp.frag); crystals grow on it (vk_grass.cpp)
	bool Cracked = false;	// and it is soil: dried out, with glimmering cracks (ffp.frag Cracked_Soil)
	bool Creek = false;		// name says creek: a waterfall where it scrolls down a steep surface
	bool Concrete = false;	// concrete: the bake's violet tint is taken out (Rt_Relight_On)
	bool SelfLit = false;	// control panels, terminals: painted bright as if lit from within, not relit
	float Detail = 0.0f;	// fine detail up close (ffp.frag): > 0 soil and rock, the picture itself repeated finer;
							// < 0 concrete, brick, metal: plain grain (joints and panel lines must not repeat)
	RockKind Rock;			// natural rock: gets a relief (vk_rocks.cpp)
	float BumpScale = 1.0f;	// surface detail from the picture: photographs of rock and soil hold their own shading
	bool Glow = false;		// name says it glows (lamp, screen, neon...): a light source when drawn unlit

	D3DFORMAT Format;
	UINT Width;
	UINT Height;
	UINT Levels;
	DWORD Usage;
	D3DPOOL Pool;

private:
	~Texture();

	Device *Dev;
	std::atomic<ULONG> Refs{1};
	std::vector<std::vector<uint8_t>> CpuLevels;
	std::vector<Surface *> LevelSurfaces;
	GpuImage Gpu;
	GpuImage NormalGpu;
	int NormalState = 0;	// 0 not tried, 1 made, -1 none
	int GlowState = 0;		// 0 not tried, 1 known, -1 none
	float GlowColor[3] = {};
	std::atomic<bool> Dirty{true};
	DWORD LOD = 0;
	DWORD Priority = 0;
};

class Buffer
{
public:
	Buffer(UINT length) : Data(length), Id(++NextId) {}
	HRESULT Lock(UINT offset, UINT size, void **data);
	HRESULT Unlock(void) { return D3D_OK; }
	std::vector<uint8_t> Data;
	uint64_t Version = 0;	// bumped on every lock (GPU copy refreshed when it changes)
	const uint64_t Id;		// unique per buffer (caches keyed by address must not outlive it)
	static inline uint64_t NextId = 0;
};

class VertexBuffer final : public RhiVertexBuffer
{
public:
	VertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool) : Storage(length) { Desc = { D3DFMT_VERTEXDATA, D3DRTYPE_VERTEXBUFFER, usage, pool, length, fvf }; }
	ULONG AddRef(void) override { return ++Refs; }
	ULONG Release(void) override { const ULONG r = --Refs; if (r == 0) delete this; return r; }
	HRESULT Lock(UINT offset, UINT size, void **data, DWORD) override { return Storage.Lock(offset, size, data); }
	HRESULT Unlock(void) override { return Storage.Unlock(); }
	HRESULT GetDesc(D3DVERTEXBUFFER_DESC *desc) override { *desc = Desc; return D3D_OK; }
	Buffer Storage;
	D3DVERTEXBUFFER_DESC Desc;
private:
	std::atomic<ULONG> Refs{1};
};

class IndexBuffer final : public RhiIndexBuffer
{
public:
	IndexBuffer(UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool) : Storage(length) { Desc = { format, D3DRTYPE_INDEXBUFFER, usage, pool, length }; }
	ULONG AddRef(void) override { return ++Refs; }
	ULONG Release(void) override { const ULONG r = --Refs; if (r == 0) delete this; return r; }
	HRESULT Lock(UINT offset, UINT size, void **data, DWORD) override { return Storage.Lock(offset, size, data); }
	HRESULT Unlock(void) override { return Storage.Unlock(); }
	HRESULT GetDesc(D3DINDEXBUFFER_DESC *desc) override { *desc = Desc; return D3D_OK; }
	Buffer Storage;
	D3DINDEXBUFFER_DESC Desc;
private:
	std::atomic<ULONG> Refs{1};
};

/*
** Vulkan instance + physical device, shared by the interface and the device.
*/
struct Context
{
	VkInstance Instance = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT Messenger = VK_NULL_HANDLE;
	VkPhysicalDevice Physical = VK_NULL_HANDLE;
	VkPhysicalDeviceProperties Properties = {};
	uint32_t QueueFamily = 0;

	bool Create(void);
	void Destroy(void);
};

/*
** The device.
*/
class Device final : public RhiDevice
{
public:
	Device(Context *context, HWND window, D3DPRESENT_PARAMETERS *params, HRESULT *result);

	ULONG AddRef(void) override { return ++Refs; }
	ULONG Release(void) override;

	HRESULT TestCooperativeLevel(void) override { return DeviceLost ? D3DERR_DEVICELOST : D3D_OK; }
	bool DeviceLost = false;		// for good: the driver was reset, or refused a frame (Check_Lost)
	bool Check_Lost(VkResult result, const char *where);
	HRESULT Reset(D3DPRESENT_PARAMETERS *params) override;
	HRESULT Present(const RECT *src, const RECT *dst, HWND dest_window, const RGNDATA *dirty) override;
	HRESULT BeginScene(void) override { return D3D_OK; }
	HRESULT EndScene(void) override { return D3D_OK; }
	HRESULT Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override;
	HRESULT SetViewport(const D3DVIEWPORT9 *viewport) override { Viewport = *viewport; return D3D_OK; }
	void SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP *ramp) override { GammaRamp = *ramp; }
	HRESULT GetDisplayMode(UINT swap_chain, D3DDISPLAYMODE *mode) override;
	HRESULT GetDeviceCaps(D3DCAPS9 *caps) override { *caps = Reference_Caps(); return D3D_OK; }
	UINT GetAvailableTextureMem(void) override;
	HRESULT EvictManagedResources(void) override { return D3D_OK; }
	HRESULT ValidateDevice(DWORD *num_passes) override { *num_passes = 1; return D3D_OK; }

	HRESULT CreateTexture(UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiTexture **texture, HANDLE *shared_handle) override;
	HRESULT CreateVertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool, RhiVertexBuffer **buffer, HANDLE *shared_handle) override;
	HRESULT CreateIndexBuffer(UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiIndexBuffer **buffer, HANDLE *shared_handle) override;
	HRESULT CreateRenderTarget(UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL lockable, RhiSurface **surface, HANDLE *shared_handle) override;
	HRESULT CreateOffscreenPlainSurface(UINT width, UINT height, D3DFORMAT format, D3DPOOL pool, RhiSurface **surface, HANDLE *shared_handle) override;
	HRESULT CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS *, RhiSwapChain **swap_chain) override { *swap_chain = nullptr; return D3DERR_NOTAVAILABLE; }

	HRESULT UpdateTexture(RhiBaseTexture *src, RhiBaseTexture *dst) override;
	HRESULT UpdateSurface(RhiSurface *src, const RECT *src_rect, RhiSurface *dst, const POINT *dst_point) override;
	HRESULT GetRenderTargetData(RhiSurface *render_target, RhiSurface *dst) override;
	HRESULT GetFrontBufferData(UINT swap_chain, RhiSurface *dst) override;
	HRESULT StretchRect(RhiSurface *src, const RECT *src_rect, RhiSurface *dst, const RECT *dst_rect, D3DTEXTUREFILTERTYPE filter) override;

	HRESULT GetBackBuffer(UINT swap_chain, UINT index, D3DBACKBUFFER_TYPE type, RhiSurface **surface) override;
	HRESULT GetRenderTarget(DWORD index, RhiSurface **surface) override;
	HRESULT SetRenderTarget(DWORD index, RhiSurface *surface) override;
	HRESULT GetDepthStencilSurface(RhiSurface **surface) override;
	HRESULT SetDepthStencilSurface(RhiSurface *surface) override;

	HRESULT SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *matrix) override;
	HRESULT GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX *matrix) override;
	HRESULT SetMaterial(const D3DMATERIAL9 *material) override { Material = *material; return D3D_OK; }
	HRESULT SetLight(DWORD index, const D3DLIGHT9 *light) override;
	HRESULT LightEnable(DWORD index, BOOL enable) override;
	HRESULT SetRenderState(D3DRENDERSTATETYPE state, DWORD value) override;
	HRESULT SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override;
	HRESULT SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value) override;
	HRESULT SetTexture(DWORD stage, RhiBaseTexture *texture) override;
	HRESULT SetNPatchMode(float) override { return D3D_OK; }
	HRESULT SetSoftwareVertexProcessing(BOOL) override { return D3D_OK; }

	HRESULT SetFVF(DWORD fvf) override { FVF = fvf; return D3D_OK; }
	HRESULT SetVertexShader(void *) override { return D3D_OK; }
	HRESULT SetStreamSource(UINT stream, RhiVertexBuffer *buffer, UINT offset, UINT stride) override;
	HRESULT SetIndices(RhiIndexBuffer *buffer) override;
	HRESULT DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base_vertex, UINT min_index, UINT num_vertices, UINT start_index, UINT prim_count) override;

	HRESULT LoadSurfaceFromSurface(RhiSurface *dst, const RECT *dst_rect, RhiSurface *src, const RECT *src_rect, DWORD filter, D3DCOLOR color_key) override;
	HRESULT SaveSurfaceToFile(const char *path, RhiImageFileFormat format, RhiSurface *surface) override;
	HRESULT CreateTextureChecked(UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, RhiTexture **texture) override;
	HRESULT CreateTextureFromFile(const char *, UINT, RhiTexture **texture) override { *texture = nullptr; return D3DERR_NOTAVAILABLE; }
	HRESULT FilterTexture(RhiBaseTexture *texture, UINT src_level, DWORD filter) override;

	void SetRenderPhase(RhiRenderPhase phase) override;
	void SetWorldCamera(const D3DMATRIX &view, const D3DMATRIX &projection) override;
	void SetMotionObject(const void *key, const D3DMATRIX *transform) override;
	void SetVertexMotion(UINT first_vertex, UINT count, const float *xyz) override;
	void SetSunLight(const float *toward_sun) override;
	void SetSunColor(const float *rgb) override;
	void SetDrawLighting(RhiDrawLighting lighting) override;
	void SetLightSources(UINT count, const RhiLightSource *sources) override;
	void SetSceneLights(UINT count, const RhiLightSource *lights) override;
	void SetDynamicLights(UINT count, const RhiLightSource *lights) override;
	void SetTextureName(RhiBaseTexture *texture, const char *name) override;
	bool HasRayTracedShadows() const override { return RtEnabled && RtShadowMode != 0; }
	void OpaqueWorldDone(void) override;
	void SetTraceMode(RhiTraceMode mode) override { TraceMode = mode; }
	void LevelChanged(void) override;
	bool WantsVolumeParticles(const D3DMATRIX &view) const override;
	void AddVolumeParticles(RhiBaseTexture *texture, UINT count, const RhiVolumeParticle *particles) override;
	int WantsWeather(void) const override;
	void SetWeather(const RhiWeather &weather) override;
	float GetSunThroughClouds(const float *eye) const override;
	bool WantsFireParticles(const D3DMATRIX &view) const override;
	void AddBlast(const RhiBlast &blast) override;
	void SetEffectTime(float seconds) override;
	bool Rt_Lighting_On(void) const { return RtShadowMode != 0 || RtAoStrength > 0.0f; }
	bool Rt_Reflections_On(void) const { return RtReflectStrength > 0.0f; }
	bool Rt_Gi_On(void) const { return RtGiStrength > 0.0f; }
	// Relighting, or its surface detail alone (bump maps on prelit level geometry).
	bool Rt_Relight_On(void) const { return RtRelightStrength > 0.0f || RtRelightBump > 0.0f; }

	/*
	** Backend internals (used by resources)
	*/
	VkDevice Get_Device(void) const { return Dev; }
	VmaAllocator Get_Allocator(void) const { return Allocator; }
	bool Create_Image(GpuImage &image, VkFormat format, unsigned width, unsigned height, unsigned levels, VkImageUsageFlags usage);
	void Destroy_Image_Deferred(GpuImage &image);
	// Copies CPU data into a GPU image level (recorded into the upload command buffer).
	void Upload_Level(GpuImage &image, unsigned level, D3DFORMAT format, const uint8_t *bits, unsigned pitch, unsigned width, unsigned height);
	bool Is_Main_Thread(void) const;

private:
	~Device();

	struct Frame
	{
		VkCommandPool Pool = VK_NULL_HANDLE;
		VkCommandBuffer Upload = VK_NULL_HANDLE;
		VkCommandBuffer Main = VK_NULL_HANDLE;
		VkFence Fence = VK_NULL_HANDLE;
		VkSemaphore Acquired = VK_NULL_HANDLE;
		VkBuffer Staging = VK_NULL_HANDLE;
		VmaAllocation StagingAllocation = nullptr;
		uint8_t *StagingPtr = nullptr;
		VkDeviceSize StagingUsed = 0;
		bool HasUploads = false;
		// Per-frame ring for vertices, indices and draw constants (host-visible).
		VkBuffer Ring = VK_NULL_HANDLE;
		VmaAllocation RingAllocation = nullptr;
		uint8_t *RingPtr = nullptr;
		VkDeviceSize RingUsed = 0;
		std::vector<GpuImage> DeferredImages;
		std::vector<std::pair<VkBuffer, VmaAllocation>> DeferredBuffers;
	};
	static const unsigned FRAME_COUNT = 2;
	static const VkDeviceSize STAGING_SIZE = 64ull << 20;
	static const VkDeviceSize RING_SIZE = 64ull << 20;

	bool Create_Device_Objects(void);
	void Set_Default_State(void);
	bool Create_Swapchain(void);
	void Destroy_Swapchain(void);
	bool Create_Default_Targets(void);
	void Begin_Frame(void);
	void Submit_Frame(VkSemaphore wait, VkSemaphore signal);
	void Flush_And_Wait(void);
	void Release_Deferred(Frame &frame);

	// Staging memory in the current frame. May flush the GPU if the ring is full.
	uint8_t *Allocate_Staging(VkDeviceSize size, VkBuffer &buffer, VkDeviceSize &offset);

	void Begin_Rendering(void);
	void End_Rendering(void);
	void Barrier_All(VkCommandBuffer cmd);
	HRESULT Read_Gpu_Surface(Surface *surface, std::vector<uint32_t> &argb);

	/*
	** World pass (vk_scene.cpp): while the world phase renders to the back buffer, it renders into
	** SceneColor/SceneDepth at the render resolution instead; leaving the phase composes them into
	** the back buffer.
	*/
	bool World_Redirect(void) const;
	GpuImage *Color_Target(void);
	GpuImage *Depth_Target(void);
	void Target_Scale(float &x, float &y) const;
	D3DVIEWPORT9 Effective_Viewport(void) const;
	bool Ensure_Scene_Targets(void);
	void Copy_Image(VkCommandBuffer cmd, GpuImage &src, GpuImage &dst);

	RhiRenderPhase Phase = RhiRenderPhase::DEFAULT;
	GpuImage SceneColor;
	GpuImage SceneDepth;

	/*
	** Temporal upscaling (vk_upscale.cpp): jitter, camera motion vectors, built-in TAAU.
	*/
	bool Temporal_Active(void) const;
	bool Create_Upscale_Resources(void);
	void Destroy_Upscale_Resources(void);
	void Begin_World_Frame(void);				// picks this frame's jitter
	bool Run_Temporal_Upscaler(VkCommandBuffer cmd);	// scene targets -> back buffer; false: not run
	GpuImage *Apply_Gamma(VkCommandBuffer cmd, GpuImage &back);	// gamma ramp pass; returns the image to present
	VkPipeline GammaPipeline = VK_NULL_HANDLE;
	GpuImage GammaOutput;		// back buffer size, RGBA8: back buffer through the gamma ramp
	// HDR world image, tone mapping, bloom (vk_hdr.cpp, --hdr / OPENW3D_HDR).
	static const int HDR_BLOOM_LEVELS = 6;
	bool HdrOn = false;
	float HdrBloomStrength = 2.0f;		// OPENW3D_BLOOM
	float HdrBloomThreshold = 0.8f;		// OPENW3D_BLOOM_THRESHOLD: light above this blooms
	float HdrShoulder = 0.9f;			// OPENW3D_HDR_SHOULDER: tone curve is the identity below this
	float HdrExposure = 1.0f;			// OPENW3D_HDR_EXPOSURE
	VkPipeline BloomDownPipeline = VK_NULL_HANDLE, BloomUpPipeline = VK_NULL_HANDLE, TonemapPipeline = VK_NULL_HANDLE;
	GpuImage BloomDown[HDR_BLOOM_LEVELS], BloomUp[HDR_BLOOM_LEVELS], HdrOutput;
	bool Create_Hdr_Resources(void);
	void Destroy_Hdr_Resources(void);
	bool Hdr_Ensure(GpuImage &image, unsigned width, unsigned height);
	void Hdr_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, GpuImage &input, VkSampler sampler, GpuImage *second, GpuImage &output,
		const float size[4], const float params[4]);
	void Hdr_Resolve(VkCommandBuffer cmd);
	// Motion blur and depth of field (vk_post.cpp, --motion-blur / --depth-of-field).
	VkPipeline PostFocusPipeline = VK_NULL_HANDLE, PostDofPipeline = VK_NULL_HANDLE, PostBlurPipeline = VK_NULL_HANDLE;
	GpuImage PostColor[2], PostFocus;	// output size RGBA16F ping-pong; 1x1 focus distance
	D3DMATRIX PostPreviousViewProjection = {}, PostPreviousView = {};
	bool PostHavePrevious = false, PostFocusValid = false, PostHaveTime = false;
	std::chrono::steady_clock::time_point PostLastTime;
	bool Create_Post_Resources(void);
	void Destroy_Post_Resources(void);
	void Post_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, GpuImage &input, GpuImage *motion, GpuImage &output,
		const void *constants, unsigned width, unsigned height);
	GpuImage &Post_Process(VkCommandBuffer cmd, GpuImage &input, bool motion_valid);

	VkDescriptorSetLayout ComputeSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout ComputeLayout = VK_NULL_HANDLE;
	VkPipeline MotionPipeline = VK_NULL_HANDLE;
	VkPipeline TaauPipeline = VK_NULL_HANDLE;
	VkSampler PointClamp = VK_NULL_HANDLE;
	VkSampler LinearClamp = VK_NULL_HANDLE;
	// Per-object motion (vk_upscale.cpp): world draws write each pixel's world-space object motion
	// (previous - current) into ObjectMotion; motion.comp adds it to the camera reprojection.
	struct MotionObjectState
	{
		D3DMATRIX Current;
		D3DMATRIX Previous;
		uint32_t Frame = 0;
		bool Moved = false;		// ever (traces)
	};
	bool MotionHasMoved = false;
	std::unordered_map<const void *, MotionObjectState> MotionObjects;
	uint32_t MotionFrame = 2;
	uint32_t MotionLogged = 0;
	bool MotionMoving = false;
	D3DMATRIX MotionDelta = {};		// inverse(current) * previous - identity, for the current object
	std::vector<float> VertexMotion;	// per-vertex world motion (xyz) of buffer vertices from VertexMotionFirst
	UINT VertexMotionFirst = 0;
	bool VertexMotionDraw = false;
	bool RayTracingSupported = false;	// VK_KHR_acceleration_structure + VK_KHR_ray_query enabled (Phase 4)

	// Ray tracing scene (vk_raytrace.cpp)
	struct RtBuffer
	{
		VkBuffer Buffer = VK_NULL_HANDLE;
		VmaAllocation Allocation = nullptr;
		VkDeviceSize Size = 0;
		VkDeviceAddress Address = 0;
		uint8_t *Mapped = nullptr;
	};
	struct RtBlas
	{
		VkAccelerationStructureKHR As = VK_NULL_HANDLE;
		RtBuffer Storage;
		VkDeviceAddress Address = 0;
		uint32_t Triangles = 0;
		uint32_t LastFrame = 0;
		bool Transient = false;		// dynamic vertex buffer: built for one frame only
		bool Alpha = false;			// alpha-tested: not opaque (the any-hit test reads its UVs)
		RtBuffer Attributes;		// positions, indices (uint32), UVs (float2), colours (D3DCOLOR): hit shading
		VkDeviceSize IndexOffset = 0, UvOffset = 0, ColorOffset = 0, NormalOffset = 0;
		bool HasUv = false, HasColor = false, HasNormal = false;
		float Lo[3] = {}, Hi[3] = {};	// object-space bounds
	};
	struct RtPendingBuild
	{
		uint64_t Key = 0;
		std::vector<float> Positions;
		std::vector<uint32_t> Indices;
		std::vector<float> Uvs;		// stage 0 texture coordinates (if the draw has plain ones)
		std::vector<uint32_t> Colors;	// diffuse vertex colours (if the vertices have them)
		std::vector<float> Normals;		// object-space vertex normals (if the vertices have them)
	};
	struct RtInstanceRecord
	{
		const void *Object = nullptr;	// the mesh it belongs to
		bool SelfLit = false;			// has a self-lit panel's texture
		uint64_t Key = 0;
		VkTransformMatrixKHR Transform = {};
		uint32_t Flags = 0;		// VkGeometryInstanceFlagsKHR: facing as the raster culls it
		uint32_t Mask = 1;		// RT_MASK_*
		uint32_t Custom = 0;		// RT_CUSTOM_* bits (instanceCustomIndex)
		VkImageView Texture = VK_NULL_HANDLE;	// stage 0 texture (hit shading; alpha-tested: its alpha test)
		bool Alpha = false;
		uint32_t AlphaFunc = 0;
		float AlphaRef = 0.0f;
		uint32_t Reflect = 0;		// RT_REFLECT_*: reflective surface kind
		uint32_t Surface = 0;		// RT_SURFACE_* (RT_REFLECT_GLOSSY)
		uint64_t ReflectKey = 0;	// geometry + transform: matches the surface's environment-map pass
		bool Relight = false;		// prelit, colour = texture x vertex colour (baked light): level relighting receiver
		bool Gi = false;			// dynamically lit with the FFP ambient term ray traced indirect lighting replaces
		uint32_t GiFlags = 0;		// RT_MATERIAL_*_VERTEX: material colours taken from the vertex colour
		float BumpScale = 1.0f;
		float SunRatio = 0.0f;		// sunlit dynamic draws: sun diffuse / the rest of the draw's light
		float Diffuse[3] = {}, Ambient[3] = {};	// FFP material diffuse, ambient term (global ambient x material ambient)
	};
	struct RtFrameData
	{
		VkAccelerationStructureKHR Tlas = VK_NULL_HANDLE;
		RtBuffer TlasStorage;
		RtBuffer Scratch;
		RtBuffer Instances;
		RtBuffer Materials;		// RtMaterial per instance (set 1, binding 0)
		RtBuffer Lights;			// header + RtLight per local light (set 1, binding 2)
		RtBuffer LightGrid;		// RtLightGrid (set 1, binding 3)
		RtBuffer Stats;			// relighting exposure sums (set 1, binding 4)
		RtBuffer StatsRead;		// a copy of them for the CPU, read when the slot comes round
		RtBuffer Smoke;			// volumetric smoke particles (rt_smoke.comp, by device address)
		VkDescriptorSet MaterialSet = VK_NULL_HANDLE;
		bool TlasBuilt = false;	// the TLAS holds a scene (lit particles read it until the next rebuild)
		std::vector<std::pair<VkAccelerationStructureKHR, RtBuffer>> DeferredAs;	// freed when this slot comes round again
	};
	struct RtFrameStats
	{
		uint32_t Instances = 0, Triangles = 0, BuiltBlases = 0, BuiltTriangles = 0, AlphaTested = 0, Dynamic = 0, BadTransforms = 0, BadVertices = 0, OtherCamera = 0, Transient = 0, Persistent = 0, Sunlit = 0, AlphaInstances = 0, AlphaTextures = 0, EnvDraws = 0, EnvMarked = 0, EnvSkipped = 0, Water = 0, Reflective = 0, Textures = 0, GiInstances = 0, Lights = 0, Emissive = 0;
	};
	bool RtEnabled = false;
	int RtDebugView = 0;			// OPENW3D_RT_DEBUG: 1 colour check, 2 numbers
	bool RtTlasValid = false;
	uint32_t RtFrameCounter = 0;
	VkDeviceSize RtScratchAlignment = 256;
	std::unordered_map<uint64_t, RtBlas> RtBlases;
	std::vector<RtPendingBuild> RtPending;
	std::vector<RtInstanceRecord> RtFrameInstances;
	std::unordered_set<uint64_t> RtInstanceKeys;
	RtFrameData RtFrames[FRAME_COUNT];
	RtFrameStats RtStats;
	GpuImage RtOutput;
	VkDescriptorSetLayout RtSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout RtLayout = VK_NULL_HANDLE;
	VkPipeline RtDebugPipeline = VK_NULL_HANDLE;
	VkPipeline RtLightingPipeline = VK_NULL_HANDLE;	// rt_lighting.comp: shadow + AO rays -> RtMask[0]
	VkPipeline RtDenoisePipeline = VK_NULL_HANDLE;	// rt_denoise.comp: depth-aware a-trous filter of the mask
	VkPipeline RtCompositePipeline = VK_NULL_HANDLE;	// rt_composite.comp: world colour x mask
	VkDescriptorSetLayout RtMaterialSetLayout = VK_NULL_HANDLE;	// set 1: materials + alpha textures
	VkDescriptorPool RtMaterialPool = VK_NULL_HANDLE;
	VkSampler RtTextureSampler = VK_NULL_HANDLE;	// trilinear, repeat: alpha tests and hit shading
	VkPipeline RtReflectPipeline = VK_NULL_HANDLE;	// rt_reflect.comp: mirror reflections of flagged surfaces
	VkPipeline RtGiPipeline = VK_NULL_HANDLE;		// rt_gi.comp: indirect light on dynamically lit surfaces -> RtGi[0], RtGiTexture
	VkPipeline RtGiDenoisePipeline = VK_NULL_HANDLE;	// rt_denoise.comp in GI mode
	VkPipeline RtGiApplyPipeline = VK_NULL_HANDLE;	// rt_gi_apply.comp: colour + texture x (indirect - ambient)
	GpuImage RtGi[2];				// render res, RGBA16F: rgb indirect - ambient (demodulated), a view distance (-1: none)
	GpuImage RtGiTexture;			// render res, RGBA16F: the surface's texture colour (remodulation)
	float RtGiStrength = 0.0f;		// OPENW3D_RT_GI: indirect lighting strength (0 = off)
	int RtGiSamples = 4;			// OPENW3D_RT_GI_SAMPLES: rays per pixel
	float RtGiRange = 30.0f;		// OPENW3D_RT_GI_RANGE: ray length (metres)
	int RtGiDebug = 0;				// OPENW3D_RT_GI_DEBUG=1: show the indirect term
	uint32_t RtGlobalAmbient = 0;	// D3DCOLOR of this frame's global ambient (sky radiance of GI misses)
	// Ray traced level lighting (vk_raytrace.cpp, rt_relight.comp): the light on prelit level geometry is
	// recomputed (sun, level lights, one bounce) and the pixel rescaled by new / baked light.
	VkPipeline RtRelightPipeline = VK_NULL_HANDLE;		// rt_relight.comp -> RtRelight[0] (light), RtRelightBaked
	VkPipeline RtRelightApplyPipeline = VK_NULL_HANDLE;	// rt_relight_apply.comp
	GpuImage RtRelight[2];			// render res, RGBA16F: rgb light (FFP units), a view distance (-1: not relit)
	GpuImage RtRelightBaked;		// render res, RGBA16F: rgb baked light (vertex colour)
	float RtRelightStrength = 0.0f;	// OPENW3D_RT_RELIGHT: 0 off, 1 full replacement of the bake
	int RtRelightSamples = 4;		// OPENW3D_RT_RELIGHT_SAMPLES: bounce rays per pixel (2 with a temporal upscaler)
	float RtRelightBump = 8.0f;		// OPENW3D_RT_RELIGHT_BUMP: surface detail from the textures (0 off)
	int RtRelightDebug = 0;			// OPENW3D_RT_RELIGHT_DEBUG: 1 light, 2 new / baked ratio
	float SunColor[3] = { 1.0f, 1.0f, 1.0f };	// SetSunColor
	// Volumetric fog (vk_volumetric.cpp, --volumetric-fog / OPENW3D_VOLUMETRIC).
	VkPipeline RtVolumetricPipeline = VK_NULL_HANDLE;
	bool VolumetricOn = false;
	float VolumetricDensity = 0.0f;		// extinction per metre (from the level's fog each frame)
	float VolumetricStrength = 2.0f;	// OPENW3D_VOLUMETRIC_STRENGTH
	uint32_t VolumetricFogColor = 0;
	int VolumetricFogQuality = 2;	// 1 low, 2 medium, 3 high
	float VolumetricMaxDistance = 300.0f;
	float RtFogStart = 0.0f, RtFogEnd = 0.0f;	// this frame's world fog range
	bool Create_Volumetric_Pipeline(void);
	void Destroy_Volumetric_Pipeline(void);
	void Rt_Volumetric_Pass(VkCommandBuffer cmd);
	void Update_Volumetric_Medium(void);
	// Volumetric smoke (vk_smoke.cpp, --volumetric-smoke / OPENW3D_SMOKE): smoke / dust particles as volumes.
	VkPipeline RtSmokePipeline = VK_NULL_HANDLE;
	bool SmokeOn = false;
	float SmokeDensity = 3.5f;		// OPENW3D_SMOKE_DENSITY: extinction scale (a view ray crosses fewer particles than stacked sprites)
	float SmokeAlbedo = 0.85f;		// OPENW3D_SMOKE_ALBEDO
	float SmokeSunG = 0.35f;		// OPENW3D_SMOKE_SUN_G: forward scattering of sunlight
	float SmokeNoiseScale = 1.1f;	// OPENW3D_SMOKE_NOISE_SCALE: billow frequency per metre
	float SmokeCoverage = 1.5f;		// OPENW3D_SMOKE_COVERAGE: how fast the plume turns solid inwards
	float SmokeErosion = 1.0f;		// OPENW3D_SMOKE_EROSION: how much the noise eats into it
	float SmokeContrast = 0.9f;		// OPENW3D_SMOKE_CONTRAST: density / brightness variation of the billows
	uint32_t SmokeFrames = 0;
	std::vector<RhiVolumeParticle> RtSmokeParticles;	// this frame's, from AddVolumeParticles
	GpuImage RtFogHalf;				// volumetric fog: in-scatter, transmittance (a) in the top left quarter
	bool Create_Smoke_Pipeline(void);
	void Destroy_Smoke_Pipeline(void);
	void Rt_Smoke_Pass(VkCommandBuffer cmd);
	// Fire, sparks, dust rings, heat shimmer (vk_fire.cpp, with --hdr / OPENW3D_FIRE).
	struct FireRing { RhiBlast Blast; float Born; uint32_t Seed; };
	bool FireOn = false;
	float FireTime = 0.0f;			// game time (s)
	float FireSparkTime = 0.0f;		// the sparks have moved up to here
	float FireSparksUntil = 0.0f;	// some may be alive until then
	float FireShimmer = 1.0f;		// OPENW3D_FIRE_SHIMMER
	uint32_t FireNextSpark = 0, FireSeed = 0;
	uint32_t FireParticles = 0;		// in this frame's smoke buffer, if any of them is fire
	std::vector<FireRing> FireRings;
	std::vector<RhiBlast> FireBlasts;	// new ones, waiting for their sparks
	RtBuffer FireNoise;					// value noise lattice (rt_smoke.comp NoiseRef)
	RtBuffer FireSparks;				// the sparks' state (rt_sparks.comp)
	RtBuffer FireSpawns[FRAME_COUNT];	// this frame's new ones
	VkPipeline FireSparkSim = VK_NULL_HANDLE;
	VkPipelineLayout FireLayout = VK_NULL_HANDLE;
	std::unordered_map<uint64_t, VkPipeline> FirePipelines;
	VkQueryPool FireQueries = VK_NULL_HANDLE;	// OPENW3D_RT_LOG: GPU time of the smoke and fire passes
	bool FireQueryWritten[FRAME_COUNT] = {};
	void Fire_Timestamp(VkCommandBuffer cmd, bool end);
	void Create_Fire(void);
	void Destroy_Fire(void);
	void Fire_Add_Dust(void);
	bool Fire_Fills_View(const float *eye) const;
	VkPipeline Fire_Spark_Pipeline(void);
	void Fire_Sparks_Pass(VkCommandBuffer cmd);
	// Grass (vk_grass.cpp, --grass / OPENW3D_GRASS).
	struct GrassDraw			// a static level draw of this frame
	{
		uint64_t Key;			// its geometry and place: layers of one surface share it
		uint64_t Shape;			// its geometry alone
		bool Blend, Wide;
		int Type;				// GRASS_TYPES index, -1: neither grass nor tiberium
		Texture *Ground;
		const Buffer *Vertices, *Indices;
		uint32_t Stride, FirstVertex, NumVertices, MinIndex, StartIndex, IndexCount;
		uint32_t ColorOffset, UvOffset;		// 0: none
		D3DMATRIX World;
	};
public:
	struct GrassTuft			// grass.vert, tiberium.vert inputs
	{
		float position[3];
		int8_t normal[4];
		float uv[2];
		uint32_t color;		// ground vertex colour (D3DCOLOR), alpha = how much grass grows here (tiberium: size)
		uint16_t rank;		// place in its cell's drawing order: distance thins out the last ones
		uint16_t seed;
	};
private:
	struct GrassCell { float Centre[3]; float Radius; uint32_t First, Count; };
	struct GrassPatch			// the tufts of one grass layer
	{
		VkBuffer Buffer = VK_NULL_HANDLE;
		VmaAllocation Allocation = nullptr;
		uint8_t *Mapped = nullptr;	// write only
		bool Crystal = false;		// tiberium shards, not grass
		bool Touched = false;		// written since the last flush
		float Lo[2] = {}, Hi[2] = {};
		std::vector<GrassCell> Cells;
		std::vector<float> Roots;	// positions, for geometry that turns up later and covers them
		std::vector<uint8_t> Alive;
	};
	struct GrassTriangle { float P[9]; };
	bool GrassOn = false;
	float GroundDetail = 0.0f;		// OPENW3D_GROUND_DETAIL: strength of the fine detail on soil and rock up close
	float GrassDensity = 30.0f;		// OPENW3D_GRASS_DENSITY: tufts per square metre
	float GrassDistance = 110.0f;	// OPENW3D_GRASS_DISTANCE (m)
	float GrassHeightScale = 1.0f;	// OPENW3D_GRASS_HEIGHT
	std::vector<GrassDraw> GrassDraws;
	std::unordered_map<uint64_t, GrassPatch> GrassPatches;
	std::unordered_set<uint64_t> GrassSeen;			// cover draws already added
	std::unordered_map<uint64_t, uint32_t> GrassPlaces;	// how many places each cover geometry was seen at
	std::vector<GrassTriangle> GrassCover;
	std::unordered_map<int64_t, std::vector<uint32_t>> GrassCoverCells;
	size_t GrassTufts = 0;

	// Tiberium fields (vk_grass.cpp): every piece of ground seen so far, and what is made from all of them.
	struct TibTriangle { float P[9]; float Color[9]; float Weight[3]; float N[3]; };
	struct TibSoil { Texture *Image = nullptr; std::string Name; float Map[6] = {}; };	// Map: world xy -> its uv
	struct TibPiece
	{
		std::vector<TibTriangle> Triangles;
		float Lo[3], Hi[3];
		bool Opaque, Cracked;
		int Base = -1, Soil = -1;		// TibSoils: the layer painted under this piece; what the field is made of
		bool Sure = false;				// that is settled
	};
	struct TibCluster { float Position[3]; float Strength; };
	std::vector<TibPiece> TibPieces;
	std::unordered_map<uint64_t, size_t> TibPieceOf;	// by Tib_Piece_Key
	std::vector<TibSoil> TibSoils;
	std::vector<TibCluster> TibClusters;
	std::vector<uint32_t> TibCells;		// one texel per cell of the cluster grid, wrapping around
	GpuImage TibMap;
	bool TibDirty = false, TibMapValid = false;
	uint64_t TibSoilFrame = 0;
	uint32_t TibSoilTries = 0;
	float ShardDistance = 45.0f;	// further away clusters thin out (m); shrinks when there are too many triangles
	// Trees and bushes (vk_trees.cpp, with the Grass option; OPENW3D_TREES).
	static int Tree_Kind(const std::string &name);
	struct TreeMesh				// the fuller crown made from one draw's cards (a trunk: only its box)
	{
		VkBuffer Buffer = VK_NULL_HANDLE;
		VmaAllocation Allocation = nullptr;
		VkDeviceSize IndexOffset = 0;
		uint32_t IndexCount = 0;
		float Lo[3] = {}, Hi[3] = {};
		float Color[3] = { 1.0f, 1.0f, 1.0f };		// average vertex colour
		float Branch = 0.0f;		// movement of the branch tips (m)
		float Cover[8] = {};		// per mip of the picture (Tree_Coverage)
		const Texture *CoverOf = nullptr;
		UINT CoverSize = 0;
		bool Built = false;
		std::vector<float> Positions, Normals, Uvs;		// for the ray traced scene
		std::vector<uint32_t> Indices;
	};
	struct TreeSite { float X = 0.0f, Y = 0.0f, Foot = 1e30f, Sway = 0.0f; bool Leaves = false; };	// one standing tree
	struct TreeDraw				// leaves of this frame
	{
		uint64_t Mesh = 0;
		Texture *Image = nullptr;
		VkSampler Sampler = VK_NULL_HANDLE;
		D3DVIEWPORT9 Viewport = {};
		std::vector<uint8_t> Constants;
	};
	struct TreeInstance			// a tree's part in the ray traced scene, kept while it is out of view
	{
		RtInstanceRecord Record;
		D3DMATRIX World = {};
		TreeSite Site;
		uint32_t LastFrame = 0;
	};
	class TreeSway				// leans a trunk's draw with the wind while it lives
	{
	public:
		TreeSway(Device &device, UINT first_vertex, UINT num_vertices);
		~TreeSway();
	private:
		Device &Dev;
		TreeSite *Site = nullptr;
		D3DMATRIX World, Delta;
		bool Moving = false;
		size_t Instances = 0;
	};
	bool TreesOn = false;
	std::unordered_map<uint64_t, TreeMesh> TreeMeshes;
	std::unordered_map<uint64_t, TreeSite> TreeSites;
	std::unordered_map<uint64_t, TreeInstance> TreeKept;
	std::vector<TreeDraw> TreeDraws;
	float TreeTime = -100.0f, TreeTimeBefore = 0.0f;
	uint64_t TreeTimeFrame = ~0ull, TreeQueryFrame = ~0ull;
	VkDescriptorSetLayout TreeSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout TreeLayout = VK_NULL_HANDLE;
	std::unordered_map<uint64_t, VkPipeline> TreePipelines;
	VkQueryPool TreeQueries = VK_NULL_HANDLE;	// GPU time of the pass (OPENW3D_TREES_LOG)
	bool TreeQueryWritten[FRAME_COUNT] = {};
	bool Create_Tree_Resources(void);
	void Destroy_Tree_Resources(void);
	void Tree_Clear(void);
	void Tree_Lean(const TreeSite &site, float now[2], float before[2]);
	TreeSite &Tree_Find_Site(const D3DMATRIX &world, const float lo[3], const float hi[3]);
	static void Tree_Coverage(Texture &texture, uint32_t ref, float cover[8]);
	void Tree_Build(TreeMesh &mesh, const uint8_t *vertices, uint32_t stride, uint32_t uv_offset, uint32_t count, const uint8_t *indices,
		bool wide, uint32_t index_count, uint32_t min_index, int kind);
	bool Tree_Draw(UINT first_vertex, UINT num_vertices, UINT min_index, UINT start_index, UINT index_count);
	void Tree_Keep(uint64_t key, const RtInstanceRecord &record, const D3DMATRIX &world, const TreeSite &site);
	void Tree_Trace(void);
	void Tree_Forget_View(VkImageView view);
	VkPipeline Tree_Pipeline(bool motion);
	void Tree_Draw_All(void);
	uint64_t Grass_Draw_Key(uint32_t start_index, uint32_t index_count) const;
	static uint64_t Tib_Piece_Key(uint64_t draw_key, bool blend) { return draw_key * 31u + (blend ? 1u : 0u); }
	void Tib_Add_Piece(const GrassDraw &draw, const std::vector<const GrassDraw *> &later, const GrassDraw *base);
	int Tib_Add_Soil(const GrassDraw &draw, const float p[9], const uint8_t *const vertex_of[3]);
	void Tib_Open_Edges(std::vector<std::array<float, 5>> &edges) const;
	void Tib_Find_Soils(void);
	void Tib_Rebuild(void);
	void Tib_Add_Lights(const float eye[3]);
	void Tib_Clear(void);
	float GrassTime = -100.0f, GrassTimePrevious = 0.0f;
	uint64_t GrassTimeFrame = ~0ull;
	D3DMATRIX GrassProjection = {};
	D3DVIEWPORT9 GrassViewport = {};
	DWORD GrassFogColor = 0;
	float GrassFog[4] = {};
	GpuImage GrassHeight;			// render res, R16F: a blade pixel's height above the ground (0: no grass)
	uint64_t GrassHeightFrame = ~0ull;	// the frame it was written in
	VkDescriptorSetLayout GrassSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout GrassLayout = VK_NULL_HANDLE;
	VkSampler GrassSampler = VK_NULL_HANDLE;
	VkBuffer GrassIndices = VK_NULL_HANDLE;
	VmaAllocation GrassIndicesAllocation = nullptr;
	uint32_t GrassFirstIndex[6] = {}, GrassIndexCount[6] = {};	// grass, tiberium: three levels of detail each
	std::unordered_map<uint64_t, VkPipeline> GrassPipelines;
	VkQueryPool GrassQueries = VK_NULL_HANDLE;	// GPU time of the pass (OPENW3D_GRASS_LOG)
	bool GrassQueryWritten[FRAME_COUNT] = {};
	bool Create_Grass_Resources(void);
	void Destroy_Grass_Resources(void);
	bool Grass_Create_Buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buffer, VmaAllocation &allocation, uint8_t *&mapped);
	void Grass_Clear(void);
	void Grass_Record_Draw(UINT first_vertex, UINT num_vertices, UINT min_index, UINT start_index, UINT index_count);
	void Grass_Add_Cover(const GrassDraw &draw);
	void Grass_Store(GrassPatch &patch, std::vector<GrassTuft> &tufts, uint32_t random);
	void Grass_Plant(GrassPatch &patch, const GrassDraw &draw, const std::vector<const GrassDraw *> &later);
	void Grass_Draw(void);

	// Traces: tracks, footprints, scorch marks, bullet holes (vk_traces.cpp; the "Bump maps" option, OPENW3D_TRACES).
	bool HasTraces(void) const override { return TracesOn; }
	int AddTrace(const RhiTrace &trace, int id) override;
	bool TracesOn = false;
	struct TracesState;
	TracesState *TraceData = nullptr;
	void Create_Traces(void);
	void Destroy_Traces(void);
	void Traces_Clear(void);
	void Traces_Draw(void);
	void Traces_Trample_Upload(void);
	GpuImage *Traces_Trample(void);		// grass pressed flat by tracks and feet (grass.vert); nullptr: none
	VkPipeline Trace_Pipeline(bool embers);

	VkPipeline Grass_Pipeline(int kind);		// 0 grass, 1 tiberium, 2 its mist
	// Dynamic lights (vk_dynlight.cpp, --dynamic-lights / OPENW3D_DYNAMIC_LIGHTS): muzzle flashes, explosions.
	VkPipeline RtDynLightPipeline = VK_NULL_HANDLE;
	bool DynamicLightsOn = false;
	float DynamicLightStrength = 1.0f;		// OPENW3D_DYNAMIC_LIGHT_STRENGTH
	uint32_t RtFrameDynamicLights = 0;		// how many follow the level's lights in this frame's light buffer
	// Emissive surfaces as lights (--emissive-lights / OPENW3D_EMISSIVE_LIGHTS): self-lit draws (emissive
	// material or vertex colour) and unlit draws of glowing textures, one light each at their centre,
	// the strongest near the camera go with the dynamic lights.
	struct RtEmissiveCandidate
	{
		float Position[3];
		float Color[3];
		float Radius;
		float Axes[3];		// the surface's two longest half axes, packed (rt_dynlight.comp)
	};
	bool EmissiveLightsOn = false;
	float EmissiveStrength = 0.4f;			// OPENW3D_EMISSIVE_STRENGTH
	std::vector<RtEmissiveCandidate> RtEmissive;	// this frame's
	const void *DrawObject = nullptr;	// mesh being drawn (SetMotionObject)
	void Rt_Add_Emissive(Texture *texture, const D3DMATRIX &world, const float lo[3], const float hi[3], const float tint[3]);
	// Water (vk_water.cpp, --water / OPENW3D_WATER).
	VkPipeline RtWaterPipeline = VK_NULL_HANDLE;
	bool WaterOn = false;
	float WaterWaves = 1.0f;		// OPENW3D_WATER_WAVES
	float WaterClarity = 4.0f;		// OPENW3D_WATER_CLARITY (m)
	bool Create_Water_Pipeline(void);
	void Destroy_Water_Pipeline(void);
	void Rt_Water_Pass(VkCommandBuffer cmd);
	// Sky and weather (vk_weather.cpp): clouds with VolumetricOn (OPENW3D_CLOUDS), wet ground with WaterOn (OPENW3D_WET).
	VkDescriptorSetLayout WeatherSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout WeatherLayout = VK_NULL_HANDLE;
	VkPipeline WeatherPipeline = VK_NULL_HANDLE;
	RtBuffer WeatherBuffers[FRAME_COUNT];
	GpuImage CloudNoise;
	std::vector<uint8_t> CloudCoarse;	// a small copy of it for GetSunThroughClouds
	RhiWeather Weather;
	bool CloudsOn = false, WetOn = false, WeatherValid = false;
	uint64_t CloudDrawFrame = ~0ull;
	bool Create_Weather(void);
	void Destroy_Weather(void);
	int Weather_Sky_Draw(const Texture *texture);
	void Weather_Sky_Constants(int kind, const float eye[3], float fall[12], float toward[4], float away[4]) const;
	void Rt_Weather_Pass(VkCommandBuffer cmd);
	// Waterfalls (vk_water.cpp): what the sheet's shading, its mist and its foam need to know of a mesh.
	static const unsigned FALL_LINES = 5;
	struct FallMesh
	{
		bool Steep = false;				// falls (not a flat stretch of creek)
		bool Moving = false;			// its texture scrolls (some windows use the creek picture too)
		bool FlowV = true;				// the texture axis it flows along
		float Sign = 1.0f;				// +1: that coordinate grows downstream
		float CrossLo = 0.0f, CrossHi = 1.0f, CrossMetres = 1.0f, FlowMetres = 1.0f;	// range and metres per unit
		float Lo[3] = {}, Hi[3] = {};	// world bounds
		float Outward[2] = {};			// horizontal direction it falls towards
		float Light[3] = { 1.0f, 1.0f, 1.0f };	// baked light of its lower part
		std::vector<float> Lines;		// per segment of the lines down the sheet: ends (6), line
		bool Found[FALL_LINES] = {};	// where each line meets the pool or the ground
		bool FoundWater[FALL_LINES] = {};
		int Quality[FALL_LINES] = {};	// of that: 1 the end of a creek's slope, 2 just in front of the sheet, 3 on it
		float Base[FALL_LINES][3] = {};
		std::unordered_set<uint64_t> Tested;	// ground draws already compared with the lines
		unsigned WaterTests = 0;		// the same for sorted draws (new buffers every frame): a few times
		bool Creek = false;
		std::vector<float> Triangles;	// FALL_TRIANGLE floats each: three times position, texture coordinates, colour
		std::unordered_set<uint64_t> Known;	// their hashes: the sorting renderer hands the mesh over in changing pieces
		uint32_t LastFrame = 0, SprayFrame = ~0u;
	};
	struct FallVertex { float Position[3]; uint32_t Color; float Tex[4]; };
	static const unsigned FALL_TRIANGLE = 18;
	std::list<FallMesh> Falls;
public:
	struct FallGeometry	// a draw's triangles
	{
		const uint8_t *Vertices; UINT Stride; UINT Count;		// Count vertices
		const uint8_t *Indices; UINT IndexSize; UINT IndexCount; UINT MinIndex;
		const D3DMATRIX *World;
		int Uv, Color;	// offsets, -1 none
	};
private:
	FallMesh *Fall_Find(const FallGeometry &geometry, bool creek);
	void Fall_Measure(FallMesh &fall);
	void Fall_Test_Ground(uint64_t key, const FallGeometry &geometry, bool water);	// key 0: a sorted draw
	void Fall_Build_Spray(const FallMesh &fall, std::vector<FallVertex> &out, size_t &foam_vertices) const;
	std::vector<FallVertex> FallSpray;		// scratch
	// Mist and foam follow the last piece of their sheet: drawn before the next other draw.
	FallMesh *FallPending = nullptr;
	std::vector<uint8_t> FallPendingConstants;
	std::vector<DWORD> FallPendingStates;
	void Fall_Draw_Spray(void);
	float Rt_Wave_Time(void) const;
	bool Create_Dynlight_Pipeline(void);
	void Destroy_Dynlight_Pipeline(void);
	void Rt_Dynamic_Light_Pass(VkCommandBuffer cmd);
	float RtRelightExposure = 1.0f;	// baked / new light over the screen (measured, smoothed): keeps the level's brightness
	float RtReflectStrength = 0.0f;	// OPENW3D_RT_REFLECTIONS: reflection strength (0 = off)
	bool RtGlossy = true;			// OPENW3D_RT_GLOSSY: glossy reflections on metal / polished surfaces (material pass)
	int RtReflectDebug = 0;			// OPENW3D_RT_REFLECT_DEBUG=1: colour-coded reflection sources
	std::unordered_set<uint64_t> RtFrameBaseKeys;	// ReflectKeys of this frame's opaque draws
	std::unordered_set<uint64_t> RtEnvMarks;		// ReflectKeys of this frame's environment-map passes
	std::unordered_set<VkImageView> RtPersistentViews;	// textures kept prelit instances refer to
	std::vector<VkImageView> RtDeadViews;			// views of images being destroyed (DeferredMutex)
	bool RtReflectionsInFrame = false;
	uint32_t RtFogColor = 0;		// D3DCOLOR of this frame's world fog (reflection misses with no sky on screen)
	bool RtFogValid = false;
	void Rt_Mark(VkCommandBuffer cmd, const char *name, bool step = false);	// OPENW3D_RT_PROFILE (vk_profile.cpp)
	VkQueryPool RtMarkPool = VK_NULL_HANDLE;
	std::vector<const char *> RtMarks[FRAME_COUNT];
	VkQueryPool RtQueryPool = VK_NULL_HANDLE;	// GPU timestamps around the RT work, 2 per frame slot
	bool RtQueryWritten[FRAME_COUNT] = {};
	float RtTimestampPeriod = 1.0f;		// ns per tick
	double RtGpuMsSum = 0.0;
	uint32_t RtGpuMsCount = 0;
	GpuImage RtMask[2];			// render res, RGBA16F: r shadow darkening, g AO factor, b view distance, a surface found
	float RtAoStrength = 0.0f;		// OPENW3D_RT_AO: how much an occluded pixel darkens (0 = AO off)
	float RtAoRadius = 2.0f;		// OPENW3D_RT_AO_RADIUS (metres)
	int RtShadowSamples = 1;		// OPENW3D_RT_SHADOW_SAMPLES: shadow rays per pixel (sun disc)
	int RtAoSamples = 4;			// OPENW3D_RT_AO_SAMPLES: AO rays per pixel
	int RtDenoisePasses = 3;		// OPENW3D_RT_DENOISE: a-trous passes (0 = raw)
	float RtSunAngle = 0.02f;		// OPENW3D_RT_SUN_ANGLE: angular radius of the sun disc (radians): penumbra width
	int RtShadowMode = 0;			// OPENW3D_RT_SHADOWS: 0 off, 1 sun shadows (prelit receivers: dynamic casters only), 2 all casters on all
	float RtShadowStrength = 0.5f;	// OPENW3D_RT_SHADOW_STRENGTH: how much of the colour a shadow removes
	float RtLocalShadowStrength = 0.6f;	// OPENW3D_RT_LOCAL_SHADOWS: shadows of dynamic objects from the level's point/spot lights (0 off)
	struct RtLight		// rt_common.glsl RtLight
	{
		float position[3], atten_start;
		float color[3], atten_end;
		float spot[3], spot_cos;	// spot_cos -2: point light
	};
	std::vector<RtLight> RtFrameLights;	// this frame's local lights: the level's (SetSceneLights), else those dynamic objects were lit with
	std::vector<RtLight> RtSceneLights;	// SetSceneLights
	bool RtSceneLightsValid = false;
	std::vector<RtLight> RtDynamicLights;	// SetDynamicLights (this frame's)
	// World grid over the local lights (set 1, binding 3): per cell the lights whose range reaches it.
	std::vector<uint32_t> RtLightGrid;	// cells + 1 offsets, then light indices
	float RtGridLo[3] = {}, RtGridCell = 4.0f;
	int RtGridDims[3] = {};
	uint64_t RtGridHash = 0;			// of the lights the grid was built for
	bool RtLightsChanged = true;		// this frame's lights differ from the last frame's: no temporal reuse
	GpuImage RtReservoir[2];			// render res, RGBA16F: ReSTIR reservoir (light, W, M, view distance)
	unsigned RtReservoirIndex = 0;
	bool RtReservoirValid = false;
	void Rt_Build_Light_Grid(void);
	std::vector<uint64_t> RtTransientKeys;
	// The surface each pixel shows and the tiles with work for each pass (vk_surface.cpp, rt_surface.comp)
	enum RtTileList { RT_TILES_LIGHT, RT_TILES_GI, RT_TILES_REFLECT, RT_TILES_WATER, RT_TILE_LISTS };	// rt_tiles.glsl
	GpuImage RtSurface;				// render res, RGBA32UI
	RtBuffer RtTiles;				// indirect dispatches, tiles
	uint32_t RtTilesRoom = 0;		// tiles per list
	bool SceneStorage = false;		// SceneColor was made with storage usage
	VkPipeline RtSurfacePipeline = VK_NULL_HANDLE, RtGiTilesPipeline = VK_NULL_HANDLE, RtCompositeInPlace = VK_NULL_HANDLE,
		RtGiApplyInPlace = VK_NULL_HANDLE, RtRelightApplyInPlace = VK_NULL_HANDLE, RtReflectTilesPipeline = VK_NULL_HANDLE, RtWaterTilesPipeline = VK_NULL_HANDLE,
		RtDynLightInPlace = VK_NULL_HANDLE, RtCopyReflectTiles = VK_NULL_HANDLE, RtCopyWaterTiles = VK_NULL_HANDLE;
	bool Create_Surface_Pipelines(void);
	void Destroy_Surface_Pipelines(void);
	bool Rt_Ensure_Surface(void);
	bool Rt_In_Place(void) const;
	bool Rt_Surface_Pass(VkCommandBuffer cmd);
	void Rt_Dispatch_And_Copy(VkCommandBuffer cmd, VkPipeline whole, VkPipeline tiles, VkPipeline copy, const RtPassConstants &constants, int list, bool all);
	struct GeometryName { uint64_t Key = 0; uint32_t LastFrame = 0; };	// vk_geometry.cpp
	std::unordered_map<uint64_t, GeometryName> GeometryNames;			// per buffer version and range: the hash of its contents
	uint64_t Geometry_Key(size_t vertex_begin, UINT num_vertices, UINT min_index, UINT start_index, UINT index_count);
	void Forget_Old_Geometry(void);
	struct RtPersistentInstance
	{
		RtInstanceRecord Record;
		uint32_t LastFrame = 0;
	};
	// Prelit (level) instances stay in the scene for a while after they were last drawn, so geometry
	// outside the view (the roof overhead) still blocks the sun.
	std::unordered_map<uint64_t, RtPersistentInstance> RtPersistent;
	int RtShadowDebug = 0;			// OPENW3D_RT_SHADOW_DEBUG=1: show the shadow pass's classification
	RhiDrawLighting DrawLighting = RhiDrawLighting::UNKNOWN;
	RhiTraceMode TraceMode = RhiTraceMode::NORMAL;
	bool SunValid = false;
	float SunDirection[3] = { 0.0f, 0.0f, 1.0f };
	VkDeviceAddress Rt_Address(VkBuffer buffer) const;
	bool Rt_Create_Buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, VkDeviceSize alignment, RtBuffer &out);
	void Rt_Destroy_Buffer(RtBuffer &buffer, bool deferred);
	bool Create_Rt_Resources(void);
	void Destroy_Rt_Resources(void);
	bool Rt_Record_Draw(D3DPRIMITIVETYPE type, INT base_vertex, UINT min_index, UINT num_vertices, UINT start_index, UINT prim_count);
	void Rt_Begin_Frame(void);
	void Rt_End_World(VkCommandBuffer cmd);
	void Rt_Debug_Pass(VkCommandBuffer cmd);
	void Rt_Lighting_Passes(VkCommandBuffer cmd);
	void Rt_Gather_Lights(void);
	void Rt_Reflection_Pass(VkCommandBuffer cmd);
	void Rt_Gi_Passes(VkCommandBuffer cmd);
	void Rt_Relight_Passes(VkCommandBuffer cmd);
	void Rt_Forget_Dead_Views(void);
	bool Rt_Ensure_Image(GpuImage &image);
	void Rt_Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, const void *constants, GpuImage &output, GpuImage &input_a, GpuImage &input_b, GpuImage *extra = nullptr, int tiles = -1);
	bool Rt_Constants(RtPassConstants &constants);
	void Rt_Write_Materials(std::vector<RtInstanceRecord> &records, std::vector<uint32_t> &material_of_record);
	GpuImage ObjectMotion;			// render res, RGBA16F (rgb world delta, a = written)
	// A level surface's further layers (ground painted over ground: the geometry was drawn opaque earlier this
	// frame) belong to it: not transparent things for the reactive mask.
	std::unordered_set<uint64_t> OpaqueShapes;
	bool SurfaceLayerDraw = false;
	uint64_t SurfaceShape = 0;		// this draw's geometry, the same for all its layers (0: not a level surface)
	// Cliffs and caves (vk_rocks.cpp, rock.glsl).
	RockState *Rocks = nullptr;
	bool RockDrawOn = false;		// this draw (Get_Pipeline key)
	void Create_Rock_Resources(void);
	void Destroy_Rock_Resources(void);
	VkShaderModule Rock_Shader(void) const;
	GpuImage *Rock_Map(void);
	bool Rock_Draw(D3DPRIMITIVETYPE type, RockDrawData &data);
	const float *Rock_Normals(size_t vertex_begin, UINT num_vertices, UINT min_index, size_t index_begin, unsigned index_size, UINT index_count);
	GpuImage Reactive;				// render res, RGBA8, mask in r (upscaler reactive mask; R8 is not taken by Streamline)
	int Reactive_Mode(void) const;	// 0 none, 1 alpha blend, 2 additive (see ffp.frag)
	bool Object_Motion_Attached(void) const;
	bool Writes_Object_Motion(void) const;
	GpuImage MotionVectors;		// render res, RG16F, render pixels (current -> previous)
	GpuImage History[2];		// output res, RGBA16F
	unsigned HistoryIndex = 0;
	bool HistoryValid = false;
	D3DMATRIX WorldViewProjection = {};
	D3DMATRIX WorldView = {};
	D3DMATRIX PreviousView = {};
	D3DMATRIX WorldProjection = {};
	uint32_t ExternalFrameIndex = 0;
	D3DMATRIX PreviousViewProjection = {};
	bool HaveWorldCamera = false;
	bool HavePreviousCamera = false;
	float JitterX = 0.0f;		// render pixels, applied to world draws
	float JitterY = 0.0f;
	uint32_t JitterIndex = 0;

	/*
	** Draw path (vk_draw.cpp)
	*/
	bool Create_Draw_Resources(void);
	void Destroy_Draw_Resources(void);
	// Space in the current frame's ring. May flush the GPU (and end rendering) if the ring is full.
	uint8_t *Allocate_Ring(VkDeviceSize size, VkDeviceSize alignment, VkDeviceSize &offset);
	VkPipeline Get_Pipeline(D3DPRIMITIVETYPE type);
	VkSampler Get_Sampler(unsigned stage);
	void Prepare_Textures(void);

	VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
	VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
	VkShaderModule VertexShader = VK_NULL_HANDLE;
	VkShaderModule FragmentShader = VK_NULL_HANDLE;
	VkShaderModule PnControlShader = VK_NULL_HANDLE;	// ffp_pn.tesc / .tese: smooth silhouettes
	VkShaderModule PnEvalShader = VK_NULL_HANDLE;
	bool SmoothSilhouettes = false;	// --smooth-silhouettes / OPENW3D_PN
	bool PnDraw = false;			// this draw is tessellated (Get_Pipeline key)
	// Welded normals per vertex buffer (object space xyz, w = smoothness weight), rebuilt when the
	// buffer's version changes (skins: once per frame).
	struct WeldCache { uint64_t Id = 0, Version = 0; unsigned Stride = 0; std::vector<float> Normals; uint32_t LastFrame = 0; };
	std::unordered_map<const Buffer *, WeldCache> Welds;
	const float *Get_Welded_Normals(const Buffer &buffer, unsigned stride);
	VkPipelineCache PipelineCache = VK_NULL_HANDLE;
	unsigned PipelineBuilds = 0;		// graphics pipelines created this session
	double PipelineBuildMs = 0.0;		// time spent creating them
	unsigned PipelineBuildsSeen = 0, PipelineBuildsSaved = 0, PipelineQuietFrames = 0;
	void Save_Pipeline_Cache(void);
	std::unordered_map<uint64_t, VkPipeline> Pipelines;
	std::unordered_map<uint64_t, VkSampler> Samplers;
	VkBuffer DefaultAttributes = VK_NULL_HANDLE;
	VmaAllocation DefaultAttributesAllocation = nullptr;
	GpuImage DummyTexture;
	GpuImage FlatNormal;		// 1x1 (0, 0, 1) normal map for draws without one
	// Soft / lit particles (--soft-particles, OPENW3D_SOFT_PARTICLES, OPENW3D_PARTICLE_LIGHT=0).
	bool SoftParticles = false;
	bool LitParticles = false;			// particle lighting set up (needs ray tracing)
	bool ParticleLitDraw = false;		// this draw (Get_Pipeline key)
	bool RtWorldEnded = false;			// Rt_End_World ran this frame: the slot's TLAS is being rebuilt
	GpuImage ParticleDepth;				// world depth copied before the first blended draw
	uint64_t ParticleDepthFrame = ~0ull;
	VkShaderModule ParticleVertexShader = VK_NULL_HANDLE;	// ffp_particle.vert
	VkDescriptorSetLayout ParticleSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout ParticlePipelineLayout = VK_NULL_HANDLE;
	VkDescriptorPool ParticlePool = VK_NULL_HANDLE;
	VkDescriptorSet ParticleSets[FRAME_COUNT] = {};
	bool ParticleSetValid[FRAME_COUNT] = {};
	void Create_Particle_Lighting(void);
	void Destroy_Particle_Lighting(void);
	void Rt_Update_Particle_Set(void);
	GpuImage *DrawNormalMap = nullptr;	// this draw's (Prepare_Textures)
	float BumpStrength = 1.0f;	// OPENW3D_BUMP / --bump: generated normal maps on lit surfaces (0 off)
	VkDeviceSize UniformAlignment = 256;
	VkPipeline BoundPipeline = VK_NULL_HANDLE;
	unsigned DrawCalls = 0;
	unsigned DrawSkips[3] = {};	// no buffers / not rendering / no pipeline (diagnostics)

	Context *Ctx;
	VkDevice Dev = VK_NULL_HANDLE;
	VkQueue Queue = VK_NULL_HANDLE;
	VmaAllocator Allocator = nullptr;
	VkSurfaceKHR WindowSurface = VK_NULL_HANDLE;
	VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
	VkFormat SwapchainFormat = VK_FORMAT_UNDEFINED;
	VkExtent2D SwapchainExtent = {};
	std::vector<VkImage> SwapchainImages;
	std::vector<VkSemaphore> RenderDone;	// per swapchain image
	Frame Frames[FRAME_COUNT];
	std::mutex DeferredMutex;	// resources may be released on other threads
	unsigned FrameIndex = 0;
	uint64_t FrameNumber = 0;

	HWND Window;
	D3DPRESENT_PARAMETERS Params;
	unsigned long MainThread = 0;
	std::atomic<ULONG> Refs{1};

	Surface *BackBuffer = nullptr;
	Surface *AutoDepth = nullptr;
	Surface *RenderTarget = nullptr;
	Surface *DepthStencil = nullptr;
	bool Rendering = false;

	// Fixed-function state (consumed by the draw path)
	D3DVIEWPORT9 Viewport = {};
	D3DGAMMARAMP GammaRamp = {};
	D3DMATERIAL9 Material = {};
	D3DMATRIX Transforms[512];
	D3DLIGHT9 Lights[8] = {};
	BOOL LightEnabled[8] = {};
	RhiLightSource LightSources[8] = {};	// what light slot i stands in for (SetLightSources); type NONE: unknown / directional
	DWORD RenderStates[256] = {};
	DWORD StageStates[8][33] = {};
	DWORD SamplerStates[8][14] = {};
	RhiBaseTexture *Textures[8] = {};
	DWORD FVF = 0;
	VertexBuffer *Stream = nullptr;
	UINT StreamOffset = 0;
	UINT StreamStride = 0;
	IndexBuffer *Indices = nullptr;
};

} // namespace vkrhi
