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
** Sky and weather.
**
** Clouds (with the Volumetric Fog option, OPENW3D_CLOUDS=0 turns them off): the engine's sky draws two scrolling
** pictures ("CloudLayer.tga") on a flat dome. The second of these draws gets a cloud shader instead (sky_clouds.glsl),
** the first is left out. Clouds and their shadows on the ground (rt_weather.comp) come from one field (clouds.glsl) over
** a noise picture made here.
** Wet ground (with the Water option, OPENW3D_WET=0 turns it off): rt_weather.comp, too. How wet it is and where rain
** gets comes from the game (Combat/skyweather.cpp, SetWeather).
*/

#include "vk_device.h"
#include "rt_weather_comp.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <numeric>

namespace vkrhi {

VkPipeline Rt_Compute_Pipeline(VkDevice device, VkPipelineLayout layout, const uint32_t *code, size_t size,
	const VkSpecializationInfo *specialization = nullptr);	// vk_upscale.cpp

namespace {

const unsigned NOISE = 512;				// clouds.glsl
const unsigned COARSE = 128;			// the copy for the CPU

struct WeatherBuffer	// rt_weather.comp
{
	float cloud[4], air[4], wet[4], horizon[4], sky[4], fog[4];
	int32_t shelter[4];
};
static_assert(sizeof(WeatherBuffer) == 112, "std430 layout of rt_weather.comp");
const VkDeviceSize WEATHER_BUFFER_SIZE = sizeof(WeatherBuffer) + VkDeviceSize(RhiWeather::SHELTER_SIZE) * RhiWeather::SHELTER_SIZE * sizeof(float);

uint32_t Mix(uint32_t x)
{
	x ^= x >> 16; x *= 0x7feb352du;
	x ^= x >> 15; x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

uint32_t Cell(int x, int y, int period, uint32_t seed)
{
	x = ((x % period) + period) % period;
	y = ((y % period) + period) % period;
	return Mix(uint32_t(x) * 73856093u ^ uint32_t(y) * 19349663u ^ seed * 83492791u);
}

// Gradient noise over the unit square with 'px' x 'py' cells, tiling.
float Gradient(float u, float v, int px, int py, uint32_t seed)
{
	const float x = u * float(px), y = v * float(py);
	const int cx = int(std::floor(x)), cy = int(std::floor(y));
	const float fx = x - float(cx), fy = y - float(cy);
	const float sx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f), sy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
	float corner[4];
	for (int k = 0; k < 4; ++k) {
		const int ix = k & 1, iy = k >> 1;
		const int wx = (((cx + ix) % px) + px) % px, wy = (((cy + iy) % py) + py) % py;
		const uint32_t h = Mix(uint32_t(wx) * 73856093u ^ uint32_t(wy) * 19349663u ^ seed * 83492791u);
		const float angle = float(h & 0xFFFF) * (6.2831853f / 65536.0f);
		corner[k] = std::cos(angle) * (fx - float(ix)) + std::sin(angle) * (fy - float(iy));
	}
	const float a = corner[0] + (corner[1] - corner[0]) * sx, b = corner[2] + (corner[3] - corner[2]) * sx;
	return a + (b - a) * sy;
}

// 1 at scattered points, falling to 0 between them: round billows.
float Billow(float u, float v, int period, uint32_t seed)
{
	const float x = u * float(period), y = v * float(period);
	const int cx = int(std::floor(x)), cy = int(std::floor(y));
	float nearest = 4.0f;
	for (int j = -1; j <= 1; ++j) {
		for (int i = -1; i <= 1; ++i) {
			const uint32_t h = Cell(cx + i, cy + j, period, seed);
			const float dx = float(cx + i) + float(h & 0xFFFF) / 65536.0f - x, dy = float(cy + j) + float(h >> 16) / 65536.0f - y;
			nearest = std::min(nearest, dx * dx + dy * dy);
		}
	}
	return std::max(1.0f - nearest, 0.0f);
}

// Spreads the values evenly over 0..1, so that a share of them can be picked by a threshold.
void Spread(std::vector<float> &values)
{
	std::vector<uint32_t> order(values.size());
	std::iota(order.begin(), order.end(), 0u);
	std::sort(order.begin(), order.end(), [&values](uint32_t a, uint32_t b) { return values[a] < values[b]; });
	const float scale = 1.0f / float(values.size() - 1);
	for (size_t i = 0; i < order.size(); ++i) {
		values[order[i]] = float(i) * scale;
	}
}

std::vector<uint8_t> Make_Noise(void)	// B, G, R, A per texel
{
	std::vector<float> channel[4];
	for (std::vector<float> &c : channel) {
		c.resize(NOISE * NOISE);
	}
	for (unsigned y = 0; y < NOISE; ++y) {
		for (unsigned x = 0; x < NOISE; ++x) {
			const float u = (float(x) + 0.5f) / float(NOISE), v = (float(y) + 0.5f) / float(NOISE);
			const size_t i = size_t(y) * NOISE + x;
			float broad = 0.0f, amount = 1.0f;
			for (int octave = 0, period = 4; octave < 6; ++octave, period *= 2, amount *= 0.52f) {
				broad += Gradient(u, v, period, period, 11u + uint32_t(octave)) * amount;
			}
			channel[0][i] = broad;
			channel[1][i] = Billow(u, v, 10, 31u) * 0.58f + Billow(u, v, 23, 37u) * 0.28f + Billow(u, v, 51, 41u) * 0.14f;
			// Streaks: bent by a broad noise, much finer across than along.
			const float bend = Gradient(u, v, 3, 3, 53u) * 0.10f + Gradient(u, v, 7, 7, 59u) * 0.035f;
			float streak = Gradient(u, v, 4, 4, 61u) * 1.1f;
			amount = 0.8f;
			for (int octave = 0, period = 7; octave < 5; ++octave, period *= 2, amount *= 0.62f) {
				streak += Gradient(u + bend * 0.4f, v + bend, std::max(period / 4, 1), period, 67u + uint32_t(octave)) * amount;
			}
			channel[2][i] = streak;
			channel[3][i] = Gradient(u, v, 12, 12, 83u) + Gradient(u, v, 25, 25, 89u) * 0.6f + Gradient(u, v, 51, 51, 97u) * 0.36f + Gradient(u, v, 103, 103, 101u) * 0.2f;
		}
	}
	std::vector<uint8_t> texels(size_t(NOISE) * NOISE * 4);
	for (int c = 0; c < 4; ++c) {
		Spread(channel[c]);
		const int place = c == 0 ? 2 : (c == 2 ? 0 : c);
		for (size_t i = 0; i < channel[c].size(); ++i) {
			texels[i * 4 + place] = uint8_t(channel[c][i] * 255.0f + 0.5f);
		}
	}
	return texels;
}

} // namespace

bool Device::Create_Weather(void)
{
	const char *clouds = getenv("OPENW3D_CLOUDS");
	const char *wet = getenv("OPENW3D_WET");
	CloudsOn = VolumetricOn && (clouds == nullptr || atoi(clouds) != 0);
	WetOn = WaterOn && (wet == nullptr || atoi(wet) != 0);
	if (!CloudsOn && !WetOn) {
		return true;
	}
	VkDescriptorSetLayoutBinding bindings[8] = {};
	const uint32_t places[8] = { 0, 1, 2, 3, 4, 6, 7, 8 };
	const VkDescriptorType types[8] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
	for (int i = 0; i < 8; ++i) {
		bindings[i] = { places[i], types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
	}
	VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
	set_info.bindingCount = 8;
	set_info.pBindings = bindings;
	bool ok = vkCreateDescriptorSetLayout(Dev, &set_info, nullptr, &WeatherSetLayout) == VK_SUCCESS;
	if (ok) {
		const VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RtPassConstants) };
		const VkDescriptorSetLayout sets[2] = { WeatherSetLayout, RtMaterialSetLayout };
		VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		layout.setLayoutCount = 2;
		layout.pSetLayouts = sets;
		layout.pushConstantRangeCount = 1;
		layout.pPushConstantRanges = &range;
		ok = vkCreatePipelineLayout(Dev, &layout, nullptr, &WeatherLayout) == VK_SUCCESS;
	}
	if (ok) {
		WeatherPipeline = Rt_Compute_Pipeline(Dev, WeatherLayout, rt_weather_comp_spv, sizeof(rt_weather_comp_spv));
		ok = WeatherPipeline != VK_NULL_HANDLE;
	}
	for (RtBuffer &buffer : WeatherBuffers) {
		ok = ok && Rt_Create_Buffer(WEATHER_BUFFER_SIZE, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, 16, buffer);
	}
	Log("RT: weather: clouds %d, wet ground %d%s%c", int(CloudsOn), int(WetOn), ok ? "" : " (creation failed)", 10);
	if (!ok) {
		Destroy_Weather();
	}
	return ok;
}

void Device::Destroy_Weather(void)
{
	if (WeatherPipeline) vkDestroyPipeline(Dev, WeatherPipeline, nullptr);
	if (WeatherLayout) vkDestroyPipelineLayout(Dev, WeatherLayout, nullptr);
	if (WeatherSetLayout) vkDestroyDescriptorSetLayout(Dev, WeatherSetLayout, nullptr);
	WeatherPipeline = VK_NULL_HANDLE;
	WeatherLayout = VK_NULL_HANDLE;
	WeatherSetLayout = VK_NULL_HANDLE;
	for (RtBuffer &buffer : WeatherBuffers) {
		Rt_Destroy_Buffer(buffer, false);
	}
	Destroy_Image_Deferred(CloudNoise);
	CloudsOn = WetOn = false;
}

int Device::WantsWeather(void) const
{
	return (CloudsOn ? 1 : 0) | (WetOn ? 2 : 0);
}

void Device::SetWeather(const RhiWeather &weather)
{
	Weather = weather;
	// Gloomy levels with a good deal of cloud are overcast: no bright gaps.
	const float t = std::min(std::max((weather.cloud_cover - 0.3f) / 0.4f, 0.0f), 1.0f);
	Weather.cloud_cover += (1.0f - weather.cloud_cover) * 0.95f * std::min(std::max(weather.cloud_gloom, 0.0f), 1.0f) * t * t * (3.0f - 2.0f * t);
	WeatherValid = true;
	if (CloudsOn && CloudNoise.Image == VK_NULL_HANDLE) {
		unsigned levels = 1;
		while ((NOISE >> levels) != 0) {
			++levels;
		}
		if (!Create_Image(CloudNoise, VK_FORMAT_B8G8R8A8_UNORM, NOISE, NOISE, levels, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
			CloudsOn = false;
			return;
		}
		std::vector<uint8_t> texels = Make_Noise();
		for (unsigned level = 0, size = NOISE; level < levels; ++level, size /= 2) {
			Upload_Level(CloudNoise, level, D3DFMT_A8R8G8B8, texels.data(), size * 4, size, size);
			if (size == COARSE) {
				CloudCoarse = texels;
			}
			const unsigned half = size / 2;
			std::vector<uint8_t> smaller(size_t(half) * half * 4);
			for (size_t i = 0; i < smaller.size(); ++i) {
				const size_t x = (i / 4) % half, y = (i / 4) / half, c = i % 4;
				const uint8_t *from = texels.data() + (y * 2 * size + x * 2) * 4 + c;
				smaller[i] = uint8_t((from[0] + from[4] + from[size * 4] + from[size * 4 + 4] + 2) / 4);
			}
			texels.swap(smaller);
		}
	}
}

/*
** How much of the sun the clouds leave at 'eye', 0..1: the field of clouds.glsl.
*/
float Device::GetSunThroughClouds(const float *eye) const
{
	if (!CloudsOn || !WeatherValid || CloudCoarse.empty() || !SunValid || eye == nullptr || Weather.cloud_cover <= 0.001f) {
		return 1.0f;
	}
	auto noise = [this](float x, float y, float tile, int channel) {
		const float u = x / tile * float(COARSE) - 0.5f, v = y / tile * float(COARSE) - 0.5f;
		const int cx = int(std::floor(u)), cy = int(std::floor(v));
		const float fx = u - float(cx), fy = v - float(cy);
		auto at = [this, channel](int px, int py) {
			return float(CloudCoarse[(size_t(py & int(COARSE - 1)) * COARSE + size_t(px & int(COARSE - 1))) * 4 + size_t(channel)]) / 255.0f;
		};
		const float a = at(cx, cy) + (at(cx + 1, cy) - at(cx, cy)) * fx, b = at(cx, cy + 1) + (at(cx + 1, cy + 1) - at(cx, cy + 1)) * fx;
		return a + (b - a) * fy;
	};
	const float z = std::max(SunDirection[2], 0.35f), up = std::max(420.0f - eye[2], 120.0f);
	const float x = eye[0] + SunDirection[0] / z * up - Weather.cloud_offset[0], y = eye[1] + SunDirection[1] / z * up - Weather.cloud_offset[1];
	const float t = Weather.cloud_time;
	const float s = noise(x, y, 1700.0f, 2) * 0.6f + noise(0.8f * x + 0.6f * y, 0.8f * y - 0.6f * x + t * 1.3f, 1070.0f, 2) * 0.4f;
	const float field = s * s * (3.0f - 2.0f * s) +
		(noise(0.28f * x - 0.96f * y + t * 0.9f, 0.96f * x + 0.28f * y, 610.0f, 1) - 0.5f) * 0.36f +
		(noise(0.94f * x + 0.34f * y, 0.94f * y - 0.34f * x + t * 0.8f, 383.0f, 3) - 0.5f) * 0.28f;
	const float cover = Weather.cloud_cover;
	const float over = field - (1.15f - cover - 0.45f * std::pow(cover, 8.0f));
	const float shade = std::min(std::max((over + 0.05f) / 0.27f, 0.0f), 1.0f);
	return 1.0f - 0.9f * shade * shade * (3.0f - 2.0f * shade);
}

/*
** A draw of the engine's sky: 0 nothing special, 1 leave it out, 2 the clouds, 3 the sun's disc (dimmed by the clouds).
*/
int Device::Weather_Sky_Draw(const Texture *texture)
{
	if (!CloudsOn || !WeatherValid || CloudNoise.View == VK_NULL_HANDLE || texture->Sky == 0 || !World_Redirect()) {
		return 0;
	}
	if (texture->Sky == 2) {
		return 3;
	}
	if (CloudDrawFrame != FrameNumber) {
		CloudDrawFrame = FrameNumber;
		return 1;
	}
	return 2;
}

void Device::Weather_Sky_Constants(int kind, const float eye[3], float fall[12], float toward[4], float away[4]) const
{
	if (kind == 3) {
		fall[0] = 8.0f;
		fall[1] = GetSunThroughClouds(eye);
		return;
	}
	const float first[4] = { 7.0f, Weather.cloud_cover, Weather.cloud_gloom, Weather.cloud_time };
	const float second[4] = { Weather.cloud_offset[0], Weather.cloud_offset[1], Weather.night ? 1.0f : 0.0f,
		Temporal_Active() ? float(RtFrameCounter & 63) : 0.0f };
	memcpy(fall, first, sizeof(first));
	memcpy(fall + 4, second, sizeof(second));
	memcpy(fall + 8, Weather.horizon, sizeof(Weather.horizon));
	memcpy(toward, Weather.cloud_warm, sizeof(Weather.cloud_warm));
	memcpy(away, Weather.cloud_cold, sizeof(Weather.cloud_cold));
}

/*
** Cloud shadows and wet ground, on the world image after its lighting.
*/
void Device::Rt_Weather_Pass(VkCommandBuffer cmd)
{
	if (WeatherPipeline == VK_NULL_HANDLE || !WeatherValid) {
		return;
	}
	static const int debug = getenv("OPENW3D_WEATHER_DEBUG") ? atoi(getenv("OPENW3D_WEATHER_DEBUG")) : 0;
	auto luma = [](const float c[3]) { return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; };
	auto ramp = [](float low, float high, float x) {
		const float t = std::min(std::max((x - low) / (high - low), 0.0f), 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	// Few clouds: clear shadows. A closed cover lets only diffuse light through, and by night there is little to take away.
	static const float strength = getenv("OPENW3D_CLOUD_SHADOWS") ? std::min(std::max(float(atof(getenv("OPENW3D_CLOUD_SHADOWS"))), 0.0f), 1.0f) : 0.62f;
	float shadow = 0.0f;
	if (CloudsOn && SunValid && CloudNoise.View != VK_NULL_HANDLE) {
		shadow = strength * ramp(0.0f, 0.12f, Weather.cloud_cover) * (1.0f - 0.72f * ramp(0.45f, 0.95f, Weather.cloud_cover)) * (Weather.night ? 0.35f : 1.0f) *
			ramp(0.05f, 0.25f, luma(SunColor));
	}
	const float wetness = WetOn ? std::min(std::max(Weather.wetness, 0.0f), 1.0f) : 0.0f;
	RtPassConstants constants;
	if ((shadow <= 0.0f && wetness <= 0.0f) || !Rt_Ensure_Image(RtOutput) || !Rt_Constants(constants)) {
		return;
	}
	constants.eye[3] = Temporal_Active() ? float(RtFrameCounter & 1023) : 0.0f;
	constants.sun[3] = SunValid ? 1.0f : 0.0f;
	constants.params[0] = RhiWeather::SHELTER_CELL;

	RtBuffer &buffer = WeatherBuffers[FrameIndex];
	WeatherBuffer data = {};
	const float ambient[3] = { float((RtGlobalAmbient >> 16) & 0xFF) / 255.0f, float((RtGlobalAmbient >> 8) & 0xFF) / 255.0f, float(RtGlobalAmbient & 0xFF) / 255.0f };
	const float cloud[4] = { Weather.cloud_cover, Weather.cloud_gloom, Weather.cloud_time, shadow };
	const float air[4] = { Weather.cloud_offset[0], Weather.cloud_offset[1], Temporal_Active() ? 1.0f : 0.0f, luma(ambient) };
	const float wet[4] = { wetness, std::min(std::max(Weather.puddles, 0.0f), 1.0f), std::min(std::max(Weather.rain, 0.0f), 1.0f), Rt_Wave_Time() };
	memcpy(data.cloud, cloud, sizeof(cloud));
	memcpy(data.air, air, sizeof(air));
	memcpy(data.wet, wet, sizeof(wet));
	memcpy(data.horizon, Weather.horizon, sizeof(Weather.horizon));
	data.horizon[3] = float(debug);
	memcpy(data.sky, Weather.sky, sizeof(Weather.sky));
	data.fog[0] = RtFogStart;
	data.fog[1] = RtFogValid ? RtFogEnd : 0.0f;
	if (wetness > 0.0f && Weather.shelter != nullptr) {
		data.shelter[0] = Weather.shelter_first[0];
		data.shelter[1] = Weather.shelter_first[1];
		data.shelter[2] = 1;
		memcpy(buffer.Mapped + sizeof(data), Weather.shelter, size_t(WEATHER_BUFFER_SIZE - sizeof(data)));
	}
	memcpy(buffer.Mapped, &data, sizeof(data));
	vmaFlushAllocation(Allocator, buffer.Allocation, 0, VK_WHOLE_SIZE);

	Init_Layout(cmd, RtOutput);
	const bool in_place = Rt_In_Place() && wetness <= 0.0f;		// (puddles read the picture around them)
	RtFrameData &frame = RtFrames[FrameIndex];
	const VkDescriptorImageInfo depth_info = { PointClamp, SceneDepth.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo output_info = { VK_NULL_HANDLE, (in_place ? SceneColor : RtOutput).View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo color_info = { PointClamp, SceneColor.View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo noise_info = { RtTextureSampler, (CloudNoise.View != VK_NULL_HANDLE ? CloudNoise : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo grass_info = { PointClamp, (GrassHeightFrame == FrameNumber && GrassHeight.View != VK_NULL_HANDLE ? GrassHeight : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorImageInfo reactive_info = { PointClamp, (Temporal_Active() && Reactive.View != VK_NULL_HANDLE && Reactive.WrittenByGpu ? Reactive : DummyTexture).View, VK_IMAGE_LAYOUT_GENERAL };
	const VkDescriptorBufferInfo buffer_info = { buffer.Buffer, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSetAccelerationStructureKHR as_info = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
	as_info.accelerationStructureCount = 1;
	as_info.pAccelerationStructures = &frame.Tlas;
	VkWriteDescriptorSet writes[8] = {};
	auto image = [&writes](int i, uint32_t place, VkDescriptorType type, const VkDescriptorImageInfo *info) {
		writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, place, 0, 1, type, info, nullptr, nullptr };
	};
	image(0, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info);
	writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as_info, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr };
	image(2, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &output_info);
	image(3, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &color_info);
	image(4, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &noise_info);
	image(5, 6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &grass_info);
	image(6, 7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &reactive_info);
	writes[7] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer_info, nullptr };
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, WeatherPipeline);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, WeatherLayout, 0, 8, writes);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, WeatherLayout, 1, 1, &frame.MaterialSet, 0, nullptr);
	vkCmdPushConstants(cmd, WeatherLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
	vkCmdDispatch(cmd, (SceneColor.Width + 7) / 8, (SceneColor.Height + 7) / 8, 1);
	Barrier_All(cmd);
	BoundPipeline = VK_NULL_HANDLE;
	if (!in_place) {
		Copy_Image(cmd, RtOutput, SceneColor);
		Barrier_All(cmd);
	}
}

} // namespace vkrhi
