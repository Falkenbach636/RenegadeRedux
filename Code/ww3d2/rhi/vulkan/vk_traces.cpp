/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 Electronic Arts Inc.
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
** Traces in the world: tyre and tank tracks, footprints, scorch marks, bullet holes ("Bump maps" option,
** OPENW3D_TRACES). The game adds them through RhiDevice::AddTrace (Combat/traces.cpp).
**
** They are not geometry: after the opaque part of the world (and the grass) is drawn, trace.vert draws a thin box
** around each mark and trace.frag works out from the depth buffer which surface lies in it. The result multiplies
** the picture, before the relighting, so a mark has the light, shadows and fog of the ground it is on, lies on it
** exactly, and goes over the borders of meshes. Things that move are told by the alpha of the object motion.
**
** Four rings of fixed size (tracks, footprints, scorch marks, holes): the oldest mark makes room for a new one.
*/

#include "vk_device.h"
#include "trace_vert.h"
#include "trace_frag.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <vector>

namespace vkrhi {

void Make_Trace_Atlas(std::vector<std::vector<uint32_t>> &levels);		// vk_tracetextures.cpp

namespace {

constexpr int RING_COUNT = 4;
constexpr int MARKS[RING_COUNT] = { 1024, 256, 64, 384 };
constexpr int FIRST_MARK[RING_COUNT] = { 0, 1024, 1280, 1344 };
constexpr int TRACE_COUNT = 1728;
constexpr float REACH[RING_COUNT][2] = { { 80.0f, 130.0f }, { 25.0f, 45.0f }, { 130.0f, 200.0f }, { 35.0f, 60.0f } };
constexpr float EMBER_SECONDS = 16.0f;

struct GpuTrace		// trace.vert
{
	RhiTrace Trace;
	float Born, Random, Unused[2];
};
static_assert(sizeof(RhiTrace) == 112 && sizeof(GpuTrace) == 128, "trace.vert, trace.frag");

struct TraceFrame
{
	D3DMATRIX view, proj;
	float eye[4], screen[4], render[4], fog[4], sun[4];
	int32_t rings[RING_COUNT][4];
	float reach[RING_COUNT][4];
	float extra[4];
};

int Ring_Of(int kind)
{
	return kind <= int(RhiTraceKind::TRACK) || kind == int(RhiTraceKind::RUBBER) ? 0 : kind == int(RhiTraceKind::BOOT) ? 1 :
		kind <= int(RhiTraceKind::SCORCH_2) ? 2 : 3;
}

} // namespace

struct Device::TracesState
{
	std::future<std::vector<std::vector<uint32_t>>> Pictures;
	GpuImage Atlas;
	VkBuffer Buffer = VK_NULL_HANDLE;
	VmaAllocation Allocation = nullptr;
	uint8_t *Mapped = nullptr;
	VkSampler Sampler = VK_NULL_HANDLE;
	VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
	VkPipelineLayout Layout = VK_NULL_HANDLE;
	std::map<uint64_t, VkPipeline> Pipelines;
	VkQueryPool Queries = VK_NULL_HANDLE;		// GPU time (OPENW3D_RT_LOG)
	bool QueryWritten[FRAME_COUNT] = {};
	double Milliseconds = 0.0;
	unsigned Timed = 0;
	int Next[RING_COUNT] = {}, Used[RING_COUNT] = {};
	uint32_t Generation[TRACE_COUNT] = {};
	float Clock = 0.0f, Last = -1.0f;		// seconds of drawn frames
	float LastEmber = -1000.0f;
	float LastMark[RING_COUNT] = {}, Longest[RING_COUNT] = {};
	uint64_t Frame = ~0ull;

	// Grass pressed flat (grass.vert): TRAMPLE x TRAMPLE texels of 0.5 m, repeating; slowly rises again.
	std::vector<uint32_t> Trample;
	GpuImage TrampleImage;
	bool TrampleDirty = false, TrampleAny = false;
	float TrampleDecay = 0.0f;
	void Press(const RhiTrace &trace);
};

namespace {
constexpr int TRAMPLE = 512;
constexpr float TRAMPLE_TEXEL = 0.5f;
}

// The pressed band of a track or footprint.
void Device::TracesState::Press(const RhiTrace &t)
{
	if (Trample.empty()) {
		Trample.assign(size_t(TRAMPLE) * TRAMPLE, 0u);
	}
	const float ax = t.Start[0], ay = t.Start[1], dx = t.End[0] - ax, dy = t.End[1] - ay;
	const float length2 = dx * dx + dy * dy, reach = t.HalfWidth * (t.Kind == float(int(RhiTraceKind::BOOT)) ? 0.5f : 1.0f);
	const float strength = std::max(t.StartStrength, t.EndStrength);
	if (reach <= 0.0f || strength <= 0.0f || length2 > 400.0f) {
		return;
	}
	const int x0 = int(std::floor((std::min(ax, ax + dx) - reach) / TRAMPLE_TEXEL)), x1 = int(std::ceil((std::max(ax, ax + dx) + reach) / TRAMPLE_TEXEL));
	const int y0 = int(std::floor((std::min(ay, ay + dy) - reach) / TRAMPLE_TEXEL)), y1 = int(std::ceil((std::max(ay, ay + dy) + reach) / TRAMPLE_TEXEL));
	for (int y = y0; y <= y1; ++y) {
		for (int x = x0; x <= x1; ++x) {
			const float px = (float(x) + 0.5f) * TRAMPLE_TEXEL - ax, py = (float(y) + 0.5f) * TRAMPLE_TEXEL - ay;
			const float along = length2 > 1e-6f ? std::min(std::max((px * dx + py * dy) / length2, 0.0f), 1.0f) : 0.0f;
			const float ex = px - dx * along, ey = py - dy * along;
			const float d = std::sqrt(ex * ex + ey * ey);
			const float press = strength * std::min(std::max((reach + TRAMPLE_TEXEL * 0.5f - d) / TRAMPLE_TEXEL, 0.0f), 1.0f);
			if (press <= 0.0f) {
				continue;
			}
			uint32_t &texel = Trample[size_t(y & (TRAMPLE - 1)) * TRAMPLE + size_t(x & (TRAMPLE - 1))];
			const uint32_t value = uint32_t(press * 255.0f + 0.5f);
			if (value > (texel & 0xFF)) {
				texel = 0xFF000000u | (value << 16) | (value << 8) | value;
				TrampleDirty = TrampleAny = true;
			}
		}
	}
}

GpuImage *Device::Traces_Trample(void)
{
	return TraceData != nullptr && TraceData->TrampleAny && TraceData->TrampleImage.View != VK_NULL_HANDLE ? &TraceData->TrampleImage : nullptr;
}

void Device::Traces_Trample_Upload(void)
{
	if (TraceData == nullptr || !TraceData->TrampleAny) {
		return;
	}
	TracesState &s = *TraceData;
	// Grass rises again over about two minutes.
	if (s.Clock - s.TrampleDecay > 1.0f) {
		s.TrampleDecay = s.Clock;
		bool any = false;
		for (uint32_t &texel : s.Trample) {
			const uint32_t value = texel & 0xFF;
			if (value != 0) {
				const uint32_t lower = value > 2 ? value - 2 : 0;
				texel = lower != 0 ? 0xFF000000u | (lower << 16) | (lower << 8) | lower : 0u;
				any = any || lower != 0;
			}
		}
		s.TrampleDirty = true;
		s.TrampleAny = any;
	}
	if (!s.TrampleDirty || !World_Redirect()) {
		return;
	}
	if (s.TrampleImage.Image == VK_NULL_HANDLE &&
		!Create_Image(s.TrampleImage, VK_FORMAT_B8G8R8A8_UNORM, TRAMPLE, TRAMPLE, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		s.TrampleAny = false;
		return;
	}
	Upload_Level(s.TrampleImage, 0, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(s.Trample.data()), TRAMPLE * 4, TRAMPLE, TRAMPLE);
	s.TrampleDirty = false;
}

void Device::Create_Traces(void)
{
	TracesOn = BumpStrength > 0.0f;
	if (const char *traces = getenv("OPENW3D_TRACES")) {
		TracesOn = atoi(traces) != 0;
	}
	if (!TracesOn) {
		return;
	}
	TraceData = new TracesState;
	TracesState &s = *TraceData;
	VkDescriptorSetLayoutBinding bindings[6] = {};
	for (uint32_t i = 0; i < 6; ++i) {
		bindings[i] = { i, i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
			VkShaderStageFlags(i < 2 ? VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr };
	}
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 6;
	set_info.pBindings = bindings;
	const VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 };
	VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &s.SetLayout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &range;
	VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.maxLod = VK_LOD_CLAMP_NONE;
	if (vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &s.SetLayout) != VK_SUCCESS ||
		vkCreatePipelineLayout(Dev, &layout_info, nullptr, &s.Layout) != VK_SUCCESS ||
		vkCreateSampler(Dev, &sampler, nullptr, &s.Sampler) != VK_SUCCESS ||
		!Grass_Create_Buffer(TRACE_COUNT * sizeof(GpuTrace), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, s.Buffer, s.Allocation, s.Mapped) ||
		!Create_Image(s.Atlas, VK_FORMAT_B8G8R8A8_UNORM, 1024, 1024, 6, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
		Log("Traces: resources could not be created%c", 10);
		Destroy_Traces();
		return;
	}
	s.Pictures = std::async(std::launch::async, [] {
		std::vector<std::vector<uint32_t>> levels;
		Make_Trace_Atlas(levels);
		return levels;
	});
	Log("Traces: on%c", 10);
}

void Device::Destroy_Traces(void)
{
	TracesOn = false;
	if (TraceData == nullptr) {
		return;
	}
	TracesState &s = *TraceData;
	if (s.Pictures.valid()) {
		s.Pictures.wait();
	}
	for (const auto &entry : s.Pipelines) {
		vkDestroyPipeline(Dev, entry.second, nullptr);
	}
	if (s.Queries != VK_NULL_HANDLE) vkDestroyQueryPool(Dev, s.Queries, nullptr);
	if (s.Layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(Dev, s.Layout, nullptr);
	if (s.SetLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(Dev, s.SetLayout, nullptr);
	if (s.Sampler != VK_NULL_HANDLE) vkDestroySampler(Dev, s.Sampler, nullptr);
	if (s.Buffer != VK_NULL_HANDLE) vmaDestroyBuffer(Allocator, s.Buffer, s.Allocation);
	for (GpuImage *image : { &s.Atlas, &s.TrampleImage }) {
		if (image->Image != VK_NULL_HANDLE) {
			if (image->View) vkDestroyImageView(Dev, image->View, nullptr);
			vmaDestroyImage(Allocator, image->Image, image->Allocation);
		}
	}
	delete TraceData;
	TraceData = nullptr;
}

void Device::Traces_Clear(void)
{
	if (TraceData != nullptr) {
		for (int ring = 0; ring < RING_COUNT; ++ring) {
			TraceData->Next[ring] = TraceData->Used[ring] = 0;
		}
		for (uint32_t &generation : TraceData->Generation) {
			++generation;
		}
		std::fill(TraceData->Trample.begin(), TraceData->Trample.end(), 0u);
		TraceData->TrampleDirty = TraceData->TrampleAny = !TraceData->Trample.empty();
	}
}

int Device::AddTrace(const RhiTrace &trace, int id)
{
	if (!TracesOn || TraceData == nullptr) {
		return -1;
	}
	float values[sizeof(RhiTrace) / 4], sum = 0.0f;
	memcpy(values, &trace, sizeof(values));
	for (float value : values) {
		sum += value;
	}
	const int kind = int(trace.Kind);
	if (!std::isfinite(sum) || trace.HalfWidth <= 0.0f || kind < 0 || kind > 15) {
		return -1;
	}
	TracesState &s = *TraceData;
	const int ring = Ring_Of(kind);
	int index = id >= 0 ? id % 2048 : -1;
	if (index < 0 || index >= TRACE_COUNT || (s.Generation[index] & 0xFFFFF) != uint32_t(id / 2048)) {
		index = FIRST_MARK[ring] + s.Next[ring];
		s.Next[ring] = (s.Next[ring] + 1) % MARKS[ring];
		s.Used[ring] = std::min(s.Used[ring] + 1, MARKS[ring]);
		++s.Generation[index];
	}
	GpuTrace mark = {};
	mark.Trace = trace;
	mark.Born = s.Clock;
	mark.Random = float((uint32_t(index) * 2654435761u) >> 16) / 65536.0f;
	// A frame that is still being drawn may see the new mark a moment early: harmless.
	memcpy(s.Mapped + size_t(index) * sizeof(GpuTrace), &mark, sizeof(mark));
	vmaFlushAllocation(Allocator, s.Allocation, VkDeviceSize(index) * sizeof(GpuTrace), sizeof(GpuTrace));
	if (kind <= int(RhiTraceKind::BOOT) && trace.Ground == float(int(RhiTraceGround::GRASS))) {
		s.Press(trace);
	}
	s.LastMark[ring] = s.Clock;
	s.Longest[ring] = std::max(s.Longest[ring], trace.Life);
	if (ring == 2) {
		s.LastEmber = s.Clock;
	}
	return int((s.Generation[index] & 0xFFFFF) * 2048u) + index;
}

VkPipeline Device::Trace_Pipeline(bool embers)
{
	const bool reactive = embers && Object_Motion_Attached();
	const uint64_t key = (uint64_t(SceneColor.Format) << 2) | (embers ? 2u : 0u) | (reactive ? 1u : 0u);
	const auto found = TraceData->Pipelines.find(key);
	if (found != TraceData->Pipelines.end()) {
		return found->second;
	}
	VkShaderModule modules[2] = {};
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = sizeof(trace_vert_spv);
	module_info.pCode = trace_vert_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[0]);
	module_info.codeSize = sizeof(trace_frag_spv);
	module_info.pCode = trace_frag_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[1]);
	VkPipelineShaderStageCreateInfo stages[2] = {};
	stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, modules[0], "main", nullptr };
	stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, modules[1], "main", nullptr };
	const VkPipelineVertexInputStateCreateInfo vertex_input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_FRONT_BIT;		// far sides only: each pixel once, also from inside the box
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState blends[2] = {};
	for (VkPipelineColorBlendAttachmentState &state : blends) {
		state.blendEnable = VK_TRUE;
		state.colorWriteMask = 0x7;
		state.srcColorBlendFactor = state.dstColorBlendFactor = state.srcAlphaBlendFactor = state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	}
	if (!embers) {		// 2 x source x destination
		blends[0].srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
		blends[0].dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
	}
	blends[1].colorWriteMask = 0xF;
	blends[1].colorBlendOp = blends[1].alphaBlendOp = VK_BLEND_OP_MAX;
	VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blend.attachmentCount = reactive ? 2 : 1;
	blend.pAttachments = blends;
	const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamic_states;
	const VkFormat formats[2] = { SceneColor.Format, Reactive.Format };
	VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	rendering.colorAttachmentCount = reactive ? 2 : 1;
	rendering.pColorAttachmentFormats = formats;
	VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = TraceData->Layout;
	VkPipeline pipeline = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(Dev, PipelineCache, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
		Log("Traces: pipeline creation failed%c", 10);
	}
	for (VkShaderModule module : modules) {
		vkDestroyShaderModule(Dev, module, nullptr);
	}
	TraceData->Pipelines.emplace(key, pipeline);
	return pipeline;
}

/*
** The opaque part of a scene has been drawn: the grass, then the marks on what is there.
*/
void Device::OpaqueWorldDone(void)
{
	Traces_Trample_Upload();
	Grass_Draw();
	Traces_Draw();
}

void Device::Traces_Draw(void)
{
	if (!TracesOn || TraceData == nullptr || !World_Redirect() || !HaveWorldCamera || SceneDepth.Image == VK_NULL_HANDLE || TraceData->Frame == FrameNumber ||
		std::fabs(WorldProjection._34) != 1.0f || memcmp(&Transforms[D3DTS_VIEW], &WorldView, sizeof(D3DMATRIX)) != 0) {
		return;
	}
	TracesState &s = *TraceData;
	s.Frame = FrameNumber;
	const float now = Rt_Wave_Time();
	if (now > s.Last && now - s.Last < 1.0f) {
		s.Clock += now - s.Last;
	}
	s.Last = now;
	bool any = false, live[RING_COUNT] = {};
	for (int ring = 0; ring < RING_COUNT; ++ring) {
		live[ring] = s.Used[ring] > 0 && s.Clock - s.LastMark[ring] < s.Longest[ring];
		any = any || live[ring];
	}
	if (!any) {
		return;
	}
	if (s.Pictures.valid()) {
		if (s.Pictures.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
			return;
		}
		const std::vector<std::vector<uint32_t>> levels = s.Pictures.get();
		for (unsigned level = 0; level < levels.size(); ++level) {
			const unsigned size = 1024u >> level;
			Upload_Level(s.Atlas, level, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(levels[level].data()), size * 4, size, size);
		}
	}
	const bool embers = live[2] && s.Clock - s.LastEmber < EMBER_SECONDS;
	const VkPipeline pipeline = Trace_Pipeline(false), ember_pipeline = embers ? Trace_Pipeline(true) : VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	uint8_t *data = pipeline != VK_NULL_HANDLE ? Allocate_Ring(sizeof(TraceFrame), UniformAlignment, offset) : nullptr;
	if (data == nullptr) {
		return;
	}
	const D3DMATRIX &v = WorldView;
	const D3DVIEWPORT9 view = Effective_Viewport();
	const float vw = float(std::max<DWORD>(1, view.Width)), vh = float(std::max<DWORD>(1, view.Height));
	const bool temporal = Temporal_Active(), motion = Object_Motion_Attached();
	TraceFrame frame = {};
	frame.view = v;
	frame.proj = WorldProjection;
	for (int c = 0; c < 3; ++c) {
		frame.eye[c] = -(v.m[3][0] * v.m[c][0] + v.m[3][1] * v.m[c][1] + v.m[3][2] * v.m[c][2]);
	}
	frame.eye[3] = s.Clock;
	frame.screen[0] = (1.0f + (temporal ? 2.0f * JitterX : 0.0f)) / vw;		// as DrawIndexedPrimitive
	frame.screen[1] = (-1.0f - (temporal ? 2.0f * JitterY : 0.0f)) / vh;
	frame.screen[2] = 2.0f / std::max(WorldProjection.m[1][1] * vh, 1e-3f);
	frame.screen[3] = motion ? 1.0f : 0.0f;
	frame.render[0] = float(SceneColor.Width);
	frame.render[1] = float(SceneColor.Height);
	frame.render[2] = temporal ? JitterX : 0.0f;
	frame.render[3] = temporal ? JitterY : 0.0f;
	memcpy(&frame.fog[0], &RenderStates[D3DRS_FOGSTART], 4);
	memcpy(&frame.fog[1], &RenderStates[D3DRS_FOGEND], 4);
	memcpy(&frame.fog[2], &RenderStates[D3DRS_FOGDENSITY], 4);
	const DWORD mode = RenderStates[D3DRS_FOGTABLEMODE] != D3DFOG_NONE ? RenderStates[D3DRS_FOGTABLEMODE] : RenderStates[D3DRS_FOGVERTEXMODE];
	frame.fog[3] = RenderStates[D3DRS_FOGENABLE] != 0 ? float(mode + (RenderStates[D3DRS_RANGEFOGENABLE] ? 4 : 0)) : 0.0f;
	memcpy(frame.sun, SunDirection, 12);
	frame.sun[3] = SunValid ? 1.0f : 0.0f;
	for (int ring = 0; ring < RING_COUNT; ++ring) {
		frame.rings[ring][0] = FIRST_MARK[ring];
		frame.rings[ring][1] = MARKS[ring];
		frame.rings[ring][2] = s.Next[ring];
		frame.rings[ring][3] = s.Used[ring];
		frame.reach[ring][0] = REACH[ring][0];
		frame.reach[ring][1] = REACH[ring][1];
	}
	const bool grass = GrassHeightFrame == FrameNumber && GrassHeight.View != VK_NULL_HANDLE && GrassHeight.Width == SceneColor.Width;
	frame.extra[0] = grass ? 1.0f : 0.0f;
	memcpy(data, &frame, sizeof(frame));

	End_Rendering();
	VkCommandBuffer cmd = Frames[FrameIndex].Main;
	Barrier_All(cmd);
	static const bool log = getenv("OPENW3D_RT_LOG") != nullptr;
	if (log) {
		if (s.Queries == VK_NULL_HANDLE) {
			VkQueryPoolCreateInfo query_info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
			query_info.queryCount = 2 * FRAME_COUNT;
			vkCreateQueryPool(Dev, &query_info, nullptr, &s.Queries);
		}
		uint64_t ticks[2] = {};
		if (s.QueryWritten[FrameIndex] && vkGetQueryPoolResults(Dev, s.Queries, 2 * FrameIndex, 2, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			s.Milliseconds += double(ticks[1] - ticks[0]) * Ctx->Properties.limits.timestampPeriod * 1e-6;
		}
		vkCmdResetQueryPool(cmd, s.Queries, 2 * FrameIndex, 2);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.Queries, 2 * FrameIndex);
	}
	VkRenderingAttachmentInfo attachments[2] = {};
	for (int i = 0; i < 2; ++i) {
		attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		attachments[i].imageView = i == 0 ? SceneColor.AttachmentView : Reactive.AttachmentView;
		attachments[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	}
	VkRenderingInfo rendering = { VK_STRUCTURE_TYPE_RENDERING_INFO };
	rendering.renderArea = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	rendering.layerCount = 1;
	rendering.pColorAttachments = attachments;
	const VkDescriptorBufferInfo buffers[2] = { { Frames[FrameIndex].Ring, offset, sizeof(TraceFrame) }, { s.Buffer, 0, VK_WHOLE_SIZE } };
	const VkDescriptorImageInfo images[4] = {
		{ PointClamp, SceneDepth.View, VK_IMAGE_LAYOUT_GENERAL },
		{ s.Sampler, s.Atlas.View, VK_IMAGE_LAYOUT_GENERAL },
		{ PointClamp, (motion ? ObjectMotion : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL },
		{ PointClamp, (grass ? GrassHeight : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL } };
	VkWriteDescriptorSet writes[6] = {};
	for (uint32_t i = 0; i < 6; ++i) {
		writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, i, 0, 1,
			i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			i < 2 ? nullptr : &images[i - 2], i < 2 ? &buffers[i] : nullptr, nullptr };
	}
	// Flipped like every other draw (DrawIndexedPrimitive).
	const VkViewport viewport = { float(view.X), float(view.Y + view.Height), float(view.Width), -float(view.Height), view.MinZ, view.MaxZ };
	const VkRect2D scissor = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	for (int32_t pass = 0; pass < 2; ++pass) {
		if (pass == 1 && ember_pipeline == VK_NULL_HANDLE) {
			break;
		}
		rendering.colorAttachmentCount = pass == 1 && motion ? 2 : 1;
		vkCmdBeginRendering(cmd, &rendering);
		vkCmdSetViewport(cmd, 0, 1, &viewport);
		vkCmdSetScissor(cmd, 0, 1, &scissor);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass == 0 ? pipeline : ember_pipeline);
		vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.Layout, 0, 6, writes);
		vkCmdPushConstants(cmd, s.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &pass);
		for (int ring = 0; ring < RING_COUNT; ++ring) {
			if (live[ring] && (pass == 0 || ring == 2)) {
				vkCmdDraw(cmd, 36, uint32_t(s.Used[ring]), 0, uint32_t(FIRST_MARK[ring]));
			}
		}
		vkCmdEndRendering(cmd);
	}
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
	if (log) {
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s.Queries, 2 * FrameIndex + 1);
		s.QueryWritten[FrameIndex] = true;
		if (++s.Timed == 30) {
			size_t pressed = 0;
			for (uint32_t texel : s.Trample) {
				pressed += texel != 0;
			}
			Log("Traces: %d tracks, %d footprints, %d scorch marks, %d holes, %zu grass texels pressed, GPU %.3f ms at %ux%u%c", s.Used[0], s.Used[1], s.Used[2], s.Used[3],
				pressed, s.Milliseconds / 30.0, SceneColor.Width, SceneColor.Height, 10);
			s.Timed = 0;
			s.Milliseconds = 0.0;
		}
	}
}

} // namespace vkrhi
