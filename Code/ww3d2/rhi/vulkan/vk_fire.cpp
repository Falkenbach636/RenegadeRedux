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
** Fire and explosions (follows HDR; OPENW3D_FIRE=0 turns it off). Needs the ray traced scene of the other passes.
**
**   fireballs, flames   come as particles from the engine (fireparticles.cpp) and are marched together with the
**                       smoke (vk_smoke.cpp, rt_smoke.comp, fire.glsl), so each hides the other rightly; the same
**                       pass bends the view through the hot air above them;
**   sparks, chunks      thrown by explosions (AddBlast): a pool of FIRE_SPARKS on the GPU that falls and bounces off
**                       the ray traced scene (rt_sparks.comp), drawn over the world (spark.vert / .frag);
**   rings of dust       particles of the smoke pass, added here along the ground around the blast.
**
** All of it moves with game time (SetEffectTime), so it stops in a pause.
*/

#include "vk_device.h"
#include "rt_sparks_comp.h"
#include "spark_vert.h"
#include "spark_frag.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

namespace {

const uint32_t FIRE_SPARKS = 1024;
const uint32_t FIRE_MAX_SPAWNS = 8;			// blasts a frame
const size_t FIRE_MAX_RINGS = 8;
const float FIRE_RING_LIFE = 1.5f;

struct SparkPush		// spark.vert
{
	D3DMATRIX view_projection;
	float eye[4];
	float screen[4];
	uint32_t address[2];
};

uint32_t Hash(uint32_t x)
{
	x ^= x >> 16; x *= 0x7feb352du;
	x ^= x >> 15; x *= 0x846ca68bu;
	return x ^ (x >> 16);
}

float Random(uint32_t seed)
{
	return float(Hash(seed) & 0xFFFFFF) / 16777216.0f;
}

}

void Device::Create_Fire(void)
{
	FireOn = Rhi_Get_Enhancement(RhiEnhancement::HDR);
	if (const char *hdr = getenv("OPENW3D_HDR")) {
		FireOn = atoi(hdr) != 0;
	}
	if (const char *fire = getenv("OPENW3D_FIRE")) {
		FireOn = FireOn && atoi(fire) != 0;
	}
	if (const char *shimmer = getenv("OPENW3D_FIRE_SHIMMER")) {
		FireShimmer = std::min(std::max(float(atof(shimmer)), 0.0f), 4.0f);
	}
	if (!FireOn) {
		return;
	}
	if (!Rt_Create_Buffer(32 * 32 * 32 * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, FireNoise) || FireNoise.Mapped == nullptr) {
		FireOn = false;
		return;
	}
	for (uint32_t z = 0; z < 32; ++z) {
		for (uint32_t y = 0; y < 32; ++y) {
			for (uint32_t x = 0; x < 32; ++x) {
				uint8_t *cell = FireNoise.Mapped + ((z * 32 + y) * 32 + x) * 8;
				for (uint32_t k = 0; k < 8; ++k) {
					cell[k] = uint8_t(Hash((((z + (k >> 2)) & 31) * 32 + ((y + ((k >> 1) & 1)) & 31)) * 32 + ((x + (k & 1)) & 31) + 1) & 0xFF);
				}
			}
		}
	}
	vmaFlushAllocation(Allocator, FireNoise.Allocation, 0, VK_WHOLE_SIZE);
	FireSparkSim = Rt_Compute_Pipeline(Dev, RtLayout, rt_sparks_comp_spv, sizeof(rt_sparks_comp_spv));
	VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SparkPush) };
	VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &range;
	if (vkCreatePipelineLayout(Dev, &layout, nullptr, &FireLayout) != VK_SUCCESS) {
		FireLayout = VK_NULL_HANDLE;
	}
	Log("Fire: volumes, shimmer %.1f, %u sparks%c", FireShimmer, FireSparkSim != VK_NULL_HANDLE ? FIRE_SPARKS : 0u, 10);
}

void Device::Destroy_Fire(void)
{
	if (FireSparkSim != VK_NULL_HANDLE) {
		vkDestroyPipeline(Dev, FireSparkSim, nullptr);
		FireSparkSim = VK_NULL_HANDLE;
	}
	for (auto &entry : FirePipelines) {
		vkDestroyPipeline(Dev, entry.second, nullptr);
	}
	FirePipelines.clear();
	if (FireLayout != VK_NULL_HANDLE) {
		vkDestroyPipelineLayout(Dev, FireLayout, nullptr);
		FireLayout = VK_NULL_HANDLE;
	}
	Rt_Destroy_Buffer(FireSparks, false);
	Rt_Destroy_Buffer(FireNoise, false);
	for (RtBuffer &buffer : FireSpawns) {
		Rt_Destroy_Buffer(buffer, false);
	}
	if (FireQueries != VK_NULL_HANDLE) {
		vkDestroyQueryPool(Dev, FireQueries, nullptr);
		FireQueries = VK_NULL_HANDLE;
	}
	FireRings.clear();
	FireBlasts.clear();
	FireSparksUntil = 0.0f;
}

void Device::Fire_Timestamp(VkCommandBuffer cmd, bool end)
{
	static const bool log_time = getenv("OPENW3D_RT_LOG") != nullptr;
	if (!log_time) {
		return;
	}
	if (FireQueries == VK_NULL_HANDLE) {
		VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		info.queryType = VK_QUERY_TYPE_TIMESTAMP;
		info.queryCount = 2 * FRAME_COUNT;
		if (vkCreateQueryPool(Dev, &info, nullptr, &FireQueries) != VK_SUCCESS) {
			FireQueries = VK_NULL_HANDLE;
			return;
		}
	}
	if (end) {
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, FireQueries, 2 * FrameIndex + 1);
		FireQueryWritten[FrameIndex] = true;
		return;
	}
	static double sum = 0.0, most = 0.0;
	static int frames = 0;
	uint64_t ticks[2] = {};
	if (FireQueryWritten[FrameIndex] && vkGetQueryPoolResults(Dev, FireQueries, 2 * FrameIndex, 2, sizeof(ticks), ticks, sizeof(uint64_t),
		VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ticks[1] >= ticks[0]) {
		const double ms = double(ticks[1] - ticks[0]) * RtTimestampPeriod * 1e-6;
		sum += ms;
		most = std::max(most, ms);
		if (++frames == 20) {
			Log("Fire: smoke and fire %.2f ms, at most %.2f (%ux%u)%c", sum / 20.0, most, SceneColor.Width, SceneColor.Height, 10);
			sum = most = 0.0;
			frames = 0;
		}
	}
	vkCmdResetQueryPool(cmd, FireQueries, 2 * FrameIndex, 2);
	vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, FireQueries, 2 * FrameIndex);
}

bool Device::WantsFireParticles(const D3DMATRIX &view) const
{
	return FireOn && RtEnabled && RtSmokePipeline != VK_NULL_HANDLE && !RtWorldEnded && World_Redirect() && HaveWorldCamera &&
		SceneDepth.Image != VK_NULL_HANDLE && memcmp(&view, &WorldView, sizeof(D3DMATRIX)) == 0;
}

void Device::SetEffectTime(float seconds)
{
	if (seconds < FireTime - 0.5f || seconds > FireTime + 5.0f) {		// another level
		FireRings.clear();
		FireSparkTime = seconds;
		FireSparksUntil = std::min(FireSparksUntil, seconds);
	}
	FireTime = seconds;
}

void Device::AddBlast(const RhiBlast &blast)
{
	if (!FireOn || !RtEnabled) {
		return;
	}
	static const bool log_fire = getenv("OPENW3D_RT_LOG") != nullptr;
	if (log_fire) {
		Log("Fire: blast at %.1f %.1f %.1f, %.1f m, ground %d (%.1f), dust %.2f %.2f %.2f%c", blast.Position[0], blast.Position[1], blast.Position[2],
			blast.Radius, int(blast.GroundValid), blast.Ground[2], blast.Dust[0], blast.Dust[1], blast.Dust[2], 10);
	}
	if (blast.Sparks + blast.Chunks > 0.0f && FireBlasts.size() < FIRE_MAX_SPAWNS) {
		FireBlasts.push_back(blast);
	}
	if (blast.GroundValid) {
		if (FireRings.size() >= FIRE_MAX_RINGS) {
			FireRings.erase(FireRings.begin());
		}
		FireRings.push_back({ blast, FireTime, ++FireSeed });
	}
}

/*
** Dust driven outwards along the ground: quickly at first, then it hangs and thins out.
*/
void Device::Fire_Add_Dust(void)
{
	size_t kept = 0;
	for (size_t i = 0; i < FireRings.size(); ++i) {
		const FireRing ring = FireRings[i];
		const float age = (FireTime - ring.Born) / FIRE_RING_LIFE;
		if (age >= 1.0f || age < 0.0f) {
			continue;
		}
		FireRings[kept++] = ring;
		const float size = std::min(std::max(ring.Blast.Radius, 1.0f), 9.0f);
		const int puffs = 13 + int(size);
		const float *n = ring.Blast.Normal;
		for (int k = 0; k < puffs && RtSmokeParticles.size() < 1000; ++k) {
			const uint32_t seed = ring.Seed * 977u + uint32_t(k) * 31u;
			const float turn = (float(k) + 1.5f * Random(seed)) * 6.2831853f / float(puffs);
			const float reach = size * (0.30f + 0.65f * Random(seed + 1)) * (1.0f - std::exp(-3.5f * age));
			float d[3] = { std::cos(turn), std::sin(turn), 0.0f };
			d[2] = -(d[0] * n[0] + d[1] * n[1]) / std::max(n[2], 0.3f);		// along the slope
			RhiVolumeParticle p = {};
			p.Radius = (0.30f + 0.18f * Random(seed + 2)) * size * (0.45f + 0.75f * std::sqrt(age)) + 0.3f;
			for (int a = 0; a < 3; ++a) {
				p.Position[a] = ring.Blast.Ground[a] + d[a] * (reach + 0.1f * size) + n[a] * p.Radius * 0.16f;
				p.Color[a] = std::min(ring.Blast.Dust[a] * 1.2f, 0.9f);
			}
			p.Fire = 4.0f;
			p.Seed = float(ring.Seed % 61u);
			p.Scale = size;
			const float rise = std::min(age * 12.0f, 1.0f);
			p.Color[3] = 4.0f * rise * (1.0f - age) * (1.0f - age) * (0.6f + 0.4f * Random(seed + 3));
			if (p.Color[3] > 0.004f) {
				RtSmokeParticles.push_back(p);
			}
		}
	}
	FireRings.resize(kept);
}

/*
** Whether this frame's fire covers so much of the picture (an explosion close by) that one ray in four has to do.
*/
bool Device::Fire_Fills_View(const float *eye) const
{
	static const char *half_text = getenv("OPENW3D_FIRE_HALF");		// 0 never, 1 always
	if (half_text != nullptr) {
		return atoi(half_text) != 0;
	}
	float covered = 0.0f;
	const float scale = 0.785f * std::fabs(WorldProjection.m[0][0] * WorldProjection.m[1][1]);		// of the picture's area
	for (const RhiVolumeParticle &p : RtSmokeParticles) {
		if (p.Fire > 0.5f && p.Fire < 3.5f) {
			const float d[3] = { p.Position[0] - eye[0], p.Position[1] - eye[1], p.Position[2] - eye[2] };
			covered += std::min(p.Radius * p.Radius * scale / std::max(d[0] * d[0] + d[1] * d[1] + d[2] * d[2], 0.01f), 1.0f);
		}
	}
	return covered > 0.30f;
}

VkPipeline Device::Fire_Spark_Pipeline(void)
{
	const bool motion = Temporal_Active() && ObjectMotion.Image != VK_NULL_HANDLE && Reactive.Image != VK_NULL_HANDLE;
	const uint64_t key = (uint64_t(SceneColor.Format) << 32) | (uint64_t(SceneDepth.Format) << 1) | (motion ? 1u : 0u);
	const auto found = FirePipelines.find(key);
	if (found != FirePipelines.end()) {
		return found->second;
	}
	VkShaderModule modules[2] = {};
	VkShaderModuleCreateInfo module_info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	module_info.codeSize = sizeof(spark_vert_spv);
	module_info.pCode = spark_vert_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[0]);
	module_info.codeSize = sizeof(spark_frag_spv);
	module_info.pCode = spark_frag_spv;
	vkCreateShaderModule(Dev, &module_info, nullptr, &modules[1]);
	VkPipelineShaderStageCreateInfo stages[2] = {};
	stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, modules[0], "main", nullptr };
	stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, modules[1], "main", nullptr };
	VkPipelineVertexInputStateCreateInfo vertex_input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depth = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	depth.depthTestEnable = VK_TRUE;
	depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	VkPipelineColorBlendAttachmentState blends[3] = {};
	blends[0].blendEnable = blends[2].blendEnable = VK_TRUE;
	blends[0].colorWriteMask = blends[2].colorWriteMask = 0xF;
	blends[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;		// premultiplied
	blends[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blends[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
	blends[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blends[2].srcColorBlendFactor = blends[2].dstColorBlendFactor = blends[2].srcAlphaBlendFactor = blends[2].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blends[2].colorBlendOp = blends[2].alphaBlendOp = VK_BLEND_OP_MAX;
	VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blend.attachmentCount = motion ? 3 : 1;
	blend.pAttachments = blends;
	const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamic_states;
	const VkFormat formats[3] = { SceneColor.Format, ObjectMotion.Format, Reactive.Format };
	VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	rendering.colorAttachmentCount = motion ? 3 : 1;
	rendering.pColorAttachmentFormats = formats;
	rendering.depthAttachmentFormat = SceneDepth.Format;
	if (SceneDepth.Aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
		rendering.stencilAttachmentFormat = SceneDepth.Format;
	}
	VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = FireLayout;
	VkPipeline pipeline = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(Dev, PipelineCache, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
		Log("Fire: spark pipeline creation failed%c", 10);
	}
	for (VkShaderModule module : modules) {
		vkDestroyShaderModule(Dev, module, nullptr);
	}
	FirePipelines.emplace(key, pipeline);
	return pipeline;
}

/*
** Moves and draws the sparks; marks the fire the smoke pass has drawn in the reactive mask. After that pass.
*/
void Device::Fire_Sparks_Pass(VkCommandBuffer cmd)
{
	const uint32_t fires = FireParticles;
	FireParticles = 0;
	if (!FireOn || FireLayout == VK_NULL_HANDLE) {
		FireBlasts.clear();
		return;
	}
	RtPassConstants constants;
	const bool alive = FireSparkSim != VK_NULL_HANDLE && (!FireBlasts.empty() || FireTime < FireSparksUntil);
	const bool mask = fires > 0 && Temporal_Active() && Reactive.Image != VK_NULL_HANDLE;
	if ((!alive && !mask) || !Rt_Constants(constants)) {
		FireBlasts.clear();
		FireSparkTime = FireTime;
		return;
	}
	if (alive) {
		const bool first = FireSparks.Buffer == VK_NULL_HANDLE;
		if (first) {
			Rt_Create_Buffer(FIRE_SPARKS * 48, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, 16, FireSparks);
			if (FireSparks.Buffer != VK_NULL_HANDLE) {
				vkCmdFillBuffer(cmd, FireSparks.Buffer, 0, VK_WHOLE_SIZE, 0);
				Barrier_All(cmd);
			}
		}
		RtBuffer &spawns = FireSpawns[FrameIndex];
		if (spawns.Buffer == VK_NULL_HANDLE) {
			Rt_Create_Buffer(16 + FIRE_MAX_SPAWNS * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, spawns);
		}
		if (FireSparks.Buffer == VK_NULL_HANDLE || spawns.Mapped == nullptr) {
			FireBlasts.clear();
			return;
		}
		float *out = reinterpret_cast<float *>(spawns.Mapped);
		out[0] = std::min(std::max(FireTime - FireSparkTime, 0.0f), 0.1f);
		out[1] = float(FireBlasts.size());
		out[2] = float(FIRE_SPARKS);
		out[3] = 0.0f;
		out += 4;
		for (const RhiBlast &blast : FireBlasts) {
			const float size = std::min(std::max(blast.Radius, 1.0f), 10.0f);
			const uint32_t sparks = uint32_t(std::min((16.0f + 13.0f * size) * blast.Sparks, 220.0f));
			const uint32_t chunks = uint32_t(std::min((3.0f + 1.6f * size) * blast.Chunks, 24.0f));
			memcpy(out, blast.Position, 12);
			out[3] = blast.Radius;
			out[4] = float(FireNextSpark);
			out[5] = float(sparks);
			out[6] = float(chunks);
			out[7] = float(++FireSeed & 0xFFFF);
			out += 8;
			FireNextSpark = (FireNextSpark + sparks + chunks) % FIRE_SPARKS;
			FireSparksUntil = FireTime + 3.2f;
		}
		vmaFlushAllocation(Allocator, spawns.Allocation, 0, VK_WHOLE_SIZE);
		const uint32_t addresses[4] = { uint32_t(FireSparks.Address), uint32_t(FireSparks.Address >> 32), uint32_t(spawns.Address), uint32_t(spawns.Address >> 32) };
		RtPassConstants sim = constants;
		memcpy(sim.params, addresses, sizeof(addresses));
		Init_Layout(cmd, RtOutput);
		Rt_Dispatch(cmd, FireSparkSim, &sim, RtOutput, SceneColor, SceneColor);
	}
	FireBlasts.clear();
	FireSparkTime = FireTime;

	const VkPipeline pipeline = Fire_Spark_Pipeline();
	if (pipeline == VK_NULL_HANDLE) {
		return;
	}
	const bool motion = Temporal_Active() && ObjectMotion.Image != VK_NULL_HANDLE && Reactive.Image != VK_NULL_HANDLE;
	VkRenderingAttachmentInfo attachments[3] = {};
	const VkImageView views[3] = { SceneColor.AttachmentView, ObjectMotion.AttachmentView, Reactive.AttachmentView };
	for (int i = 0; i < 3; ++i) {
		attachments[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		attachments[i].imageView = views[i];
		attachments[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	}
	VkRenderingAttachmentInfo depth = attachments[0];
	depth.imageView = SceneDepth.AttachmentView;
	VkRenderingInfo rendering = { VK_STRUCTURE_TYPE_RENDERING_INFO };
	rendering.renderArea = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	rendering.layerCount = 1;
	rendering.colorAttachmentCount = motion ? 3 : 1;
	rendering.pColorAttachments = attachments;
	rendering.pDepthAttachment = &depth;
	if (SceneDepth.Aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
		rendering.pStencilAttachment = &depth;
	}
	const float w = float(SceneColor.Width), h = float(SceneColor.Height);
	vkCmdBeginRendering(cmd, &rendering);
	const VkViewport viewport = { 0.0f, h, w, -h, 0.0f, 1.0f };		// flipped like every other draw
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	const VkRect2D scissor = { { 0, 0 }, { SceneColor.Width, SceneColor.Height } };
	vkCmdSetScissor(cmd, 0, 1, &scissor);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	SparkPush push = {};
	push.view_projection = WorldViewProjection;
	memcpy(push.eye, constants.eye, 12);
	push.eye[3] = 2.0f / std::max(std::fabs(WorldProjection.m[1][1]) * h, 1e-3f);
	push.screen[0] = (1.0f + (Temporal_Active() ? 2.0f * JitterX : 0.0f)) / w;
	push.screen[1] = (-1.0f - (Temporal_Active() ? 2.0f * JitterY : 0.0f)) / h;
	const DWORD ambient = RtGlobalAmbient;
	push.screen[3] = 0.4f + float(((ambient >> 16) & 0xFF) + ((ambient >> 8) & 0xFF) + (ambient & 0xFF)) / 255.0f;
	if (mask) {
		push.screen[2] = 1.0f;
		push.address[0] = uint32_t(RtFrames[FrameIndex].Smoke.Address);
		push.address[1] = uint32_t(RtFrames[FrameIndex].Smoke.Address >> 32);
		vkCmdPushConstants(cmd, FireLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
		vkCmdDraw(cmd, fires * 6, 1, 0, 0);
	}
	if (alive) {
		push.screen[2] = 0.0f;
		push.address[0] = uint32_t(FireSparks.Address);
		push.address[1] = uint32_t(FireSparks.Address >> 32);
		vkCmdPushConstants(cmd, FireLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
		vkCmdDraw(cmd, FIRE_SPARKS * 6, 1, 0, 0);
	}
	vkCmdEndRendering(cmd);
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
}

} // namespace vkrhi
