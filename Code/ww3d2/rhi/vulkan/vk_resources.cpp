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
** Vulkan backend resources: surfaces, textures and buffers with CPU-side contents.
*/

#include "vk_device.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace vkrhi {

VkFormat Get_Depth_Format(D3DFORMAT format);	// vk_device.cpp

namespace {

D3DSURFACE_DESC Make_Desc(D3DFORMAT format, DWORD usage, D3DPOOL pool, UINT width, UINT height)
{
	D3DSURFACE_DESC desc = {};
	desc.Format = format;
	desc.Type = D3DRTYPE_SURFACE;
	desc.Usage = usage;
	desc.Pool = pool;
	desc.MultiSampleType = D3DMULTISAMPLE_NONE;
	desc.MultiSampleQuality = 0;
	desc.Width = width;
	desc.Height = height;
	return desc;
}

bool Create_Surface_Image(Device *device, GpuImage &image, const D3DSURFACE_DESC &desc)
{
	const bool depth = Get_Format_Info(desc.Format).Depth;
	if (depth) {
		return device->Create_Image(image, Get_Depth_Format(desc.Format), desc.Width, desc.Height, 1,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	}
	return device->Create_Image(image, VK_FORMAT_B8G8R8A8_UNORM, desc.Width, desc.Height, 1,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
		VK_IMAGE_USAGE_SAMPLED_BIT);
}

/*
** Row-parallel helper for the generated normal maps: pure CPU loops only. fn(y0, y1) handles rows
** [y0, y1) and must write only to those rows' outputs. Small jobs stay on the calling thread.
*/
template <typename F>
void Parallel_Rows(unsigned rows, size_t texels, F &&fn)
{
	static const unsigned workers = [] {
		const unsigned hc = std::thread::hardware_concurrency();
		return std::min(4u, std::max(1u, hc > 1 ? hc - 1 : 1u));
	}();
	const unsigned chunks = (texels < 32768 || rows < 16) ? 1u : std::min(workers, rows / 8);
	if (chunks <= 1) {
		fn(0u, rows);
		return;
	}
	std::vector<std::thread> threads;
	threads.reserve(chunks - 1);
	const unsigned per = (rows + chunks - 1) / chunks;
	for (unsigned c = 1; c < chunks; ++c) {
		const unsigned y0 = std::min(rows, c * per), y1 = std::min(rows, y0 + per);
		if (y0 < y1) {
			threads.emplace_back([&fn, y0, y1] { fn(y0, y1); });
		}
	}
	fn(0u, std::min(rows, per));
	for (std::thread &t : threads) {
		t.join();
	}
}

/*
** Generated normal map disk cache: %LOCALAPPDATA%/OpenW3D/nrm/<key>.bin, the packed A8R8G8B8 mip
** chain exactly as uploaded. OPENW3D_NORMAL_CACHE=0 turns it off.
*/
const uint32_t NORMAL_CACHE_VERSION = 3;	// bump whenever the generator's output changes

struct NormalCacheHeader
{
	char Magic[8];		// "OW3DNRM"
	uint32_t Version;
	uint32_t Width;		// level 0 size
	uint32_t Height;
	uint32_t Levels;	// 0: flat source, no normal map
	uint64_t Key;		// file name hash
	uint64_t Check;		// second, independent hash of the same inputs
};

uint64_t Hash_Bytes(uint64_t seed, const void *data, size_t size)
{
	// 64-bit multiply/rotate over 8-byte words, FNV-1a for the tail. Not cryptographic.
	const uint64_t prime = 0x9E3779B97F4A7C15ull;
	uint64_t h = seed ^ (uint64_t(size) * prime);
	const uint8_t *p = static_cast<const uint8_t *>(data);
	size_t i = 0;
	for (; i + 8 <= size; i += 8) {
		uint64_t v;
		memcpy(&v, p + i, 8);
		v *= 0xC2B2AE3D27D4EB4Full;
		v = (v << 31) | (v >> 33);
		v *= prime;
		h ^= v;
		h = ((h << 27) | (h >> 37)) * 5 + 0x52DCE729;
	}
	for (; i < size; ++i) {
		h ^= p[i];
		h *= 0x100000001B3ull;
	}
	h ^= h >> 33;
	h *= 0xFF51AFD7ED558CCDull;
	h ^= h >> 33;
	h *= 0xC4CEB9FE1A85EC53ull;
	h ^= h >> 33;
	return h;
}

const std::string &Normal_Cache_Dir(void)
{
	static const std::string dir = [] {
		std::string d;
		const char *env = getenv("OPENW3D_NORMAL_CACHE");
		if (env && (!strcmp(env, "0") || !_stricmp(env, "off") || !_stricmp(env, "false"))) {
			Log("Normal map cache: disabled (OPENW3D_NORMAL_CACHE)\n");
			return d;
		}
		const char *base = getenv("LOCALAPPDATA");
		if (!base || !*base) {
			return d;
		}
		d = base;
		std::replace(d.begin(), d.end(), '\\', '/');
		if (d.back() != '/') {
			d += '/';
		}
		d += "OpenW3D/nrm/";
		std::error_code ec;
		std::filesystem::create_directories(std::filesystem::path(d), ec);
		if (ec) {
			Log("Normal map cache: cannot create %s, disabled\n", d.c_str());
			d.clear();
		} else {
			Log("Normal map cache: %s\n", d.c_str());
		}
		return d;
	}();
	return dir;
}

// Reads a cache entry. On success levels == 0 means a flat source (no normal map) and data is empty.
bool Read_Normal_Cache(const std::string &path, uint64_t key, uint64_t check, unsigned w, unsigned h,
	unsigned expected_levels, unsigned &levels, std::vector<uint32_t> &data)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) {
		return false;
	}
	NormalCacheHeader hdr = {};
	bool ok = fread(&hdr, sizeof(hdr), 1, f) == 1 && !memcmp(hdr.Magic, "OW3DNRM", 8) &&
		hdr.Version == NORMAL_CACHE_VERSION && hdr.Key == key && hdr.Check == check &&
		hdr.Width == w && hdr.Height == h && (hdr.Levels == 0 || hdr.Levels == expected_levels);
	if (ok) {
		size_t texels = 0;
		unsigned lw = w, lh = h;
		for (unsigned l = 0; l < hdr.Levels; ++l) {
			texels += size_t(lw) * lh;
			lw = std::max(lw / 2, 1u);
			lh = std::max(lh / 2, 1u);
		}
		data.resize(texels);
		ok = texels == 0 || fread(data.data(), sizeof(uint32_t), texels, f) == texels;
		ok = ok && fgetc(f) == EOF;	// exact size: no truncated or trailing data
		levels = hdr.Levels;
	}
	fclose(f);
	return ok;
}

void Write_Normal_Cache(const std::string &path, uint64_t key, uint64_t check, unsigned w, unsigned h,
	unsigned levels, const std::vector<uint32_t> &data)
{
	NormalCacheHeader hdr = {};
	memcpy(hdr.Magic, "OW3DNRM", 8);
	hdr.Version = NORMAL_CACHE_VERSION;
	hdr.Width = w;
	hdr.Height = h;
	hdr.Levels = levels;
	hdr.Key = key;
	hdr.Check = check;
	char suffix[64];
#ifdef _WIN32
	snprintf(suffix, sizeof(suffix), ".%lu.%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
#else
	snprintf(suffix, sizeof(suffix), ".%p.tmp", static_cast<const void *>(&data));
#endif
	const std::string tmp = path + suffix;
	FILE *f = fopen(tmp.c_str(), "wb");
	if (!f) {
		return;
	}
	bool ok = fwrite(&hdr, sizeof(hdr), 1, f) == 1;
	if (ok && !data.empty()) {
		ok = fwrite(data.data(), sizeof(uint32_t), data.size(), f) == data.size();
	}
	ok = (fclose(f) == 0) && ok;
#ifdef _WIN32
	ok = ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
	ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
	if (!ok) {
		remove(tmp.c_str());
	}
}

} // namespace

/*
** Surface
*/
Surface::Surface(Device *device, const D3DSURFACE_DESC &desc, bool gpu_only, bool owned_by_device) :
	Desc(desc),
	Dev(device),
	GpuOnly(gpu_only),
	OwnedByDevice(owned_by_device)
{
	if (!OwnedByDevice) {
		Dev->AddRef();
	}
	if (GpuOnly) {
		Create_Surface_Image(Dev, Gpu, Desc);
	} else {
		Pitch = Get_Pitch(Desc.Format, Desc.Width);
		Cpu.assign(size_t(Pitch) * Get_Rows(Desc.Format, Desc.Height), 0);
	}
}

Surface::Surface(Texture *parent, UINT level, const D3DSURFACE_DESC &desc) :
	Desc(desc),
	Dev(nullptr),
	Parent(parent),
	Level(level),
	GpuOnly(parent->Is_Render_Target())
{
}

Surface::~Surface()
{
	if (!Parent) {
		Dev->Destroy_Image_Deferred(Gpu);
		if (!OwnedByDevice) {
			Dev->Release();
		}
	}
}

ULONG Surface::AddRef(void)
{
	return Parent ? Parent->AddRef() : ULONG(++Refs);
}

ULONG Surface::Release(void)
{
	if (Parent) {
		return Parent->Release();
	}
	const ULONG refs = --Refs;
	if (refs == 0) {
		delete this;
	}
	return refs;
}

bool Surface::Is_Gpu_Only(void) const
{
	return GpuOnly;
}

HRESULT Surface::LockRect(D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags)
{
	if (Parent) {
		return Parent->LockRect(Level, locked, rect, flags);
	}
	if (GpuOnly) {
		Log("LockRect on a GPU-only surface (%ux%u format %d) is not supported\n", Desc.Width, Desc.Height, int(Desc.Format));
		return D3DERR_INVALIDCALL;
	}
	const FormatInfo info = Get_Format_Info(Desc.Format);
	size_t offset = 0;
	if (rect) {
		const unsigned bx = info.Compressed ? 4 : 1;
		offset = size_t(rect->top / bx) * Pitch + size_t(rect->left / bx) * info.BytesPerBlock;
	}
	locked->pBits = Cpu.data() + offset;
	locked->Pitch = INT(Pitch);
	return D3D_OK;
}

HRESULT Surface::UnlockRect(void)
{
	if (Parent) {
		return Parent->UnlockRect(Level);
	}
	return D3D_OK;
}

bool Surface::Get_Cpu_Image(CpuImage &out)
{
	if (Parent) {
		return Parent->Get_Level_Image(Level, out);
	}
	if (GpuOnly) {
		return false;
	}
	out = { Desc.Format, Desc.Width, Desc.Height, Pitch, Cpu.data() };
	return true;
}

GpuImage *Surface::Get_Gpu_Image(void)
{
	if (Parent) {
		return Parent->Is_Render_Target() ? Parent->Get_Gpu_Image() : nullptr;
	}
	return GpuOnly ? &Gpu : nullptr;
}

void Surface::Mark_Cpu_Dirty(void)
{
	if (Parent) {
		Parent->Mark_Dirty();
	}
}

void Surface::Resize_Gpu(const D3DSURFACE_DESC &desc)
{
	Desc = desc;
	if (!Parent && GpuOnly) {
		Dev->Destroy_Image_Deferred(Gpu);
		Create_Surface_Image(Dev, Gpu, Desc);
	}
}

/*
** Texture
*/
Texture::Texture(Device *device, UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool) :
	Format(format),
	Width(width),
	Height(height),
	Levels(levels),
	Usage(usage),
	Pool(pool),
	Dev(device)
{
	Dev->AddRef();
	if (Levels == 0) {
		Levels = 1;
		for (UINT size = std::max(width, height); size > 1; size >>= 1) {
			++Levels;
		}
	}

	LevelSurfaces.resize(Levels, nullptr);
	for (UINT level = 0; level < Levels; ++level) {
		const UINT w = std::max(1u, Width >> level), h = std::max(1u, Height >> level);
		LevelSurfaces[level] = new Surface(this, level, Make_Desc(Format, Usage, Pool, w, h));
	}

	if (Is_Render_Target()) {
		Dev->Create_Image(Gpu, VK_FORMAT_B8G8R8A8_UNORM, Width, Height, Levels,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
			VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	} else {
		CpuLevels.resize(Levels);
		for (UINT level = 0; level < Levels; ++level) {
			const D3DSURFACE_DESC &d = LevelSurfaces[level]->Desc;
			CpuLevels[level].assign(Get_Level_Size(Format, d.Width, d.Height), 0);
		}
	}
}

Texture::~Texture()
{
	for (Surface *surface : LevelSurfaces) {
		delete surface;
	}
	Dev->Destroy_Image_Deferred(Gpu);
	if (NormalGpu.Image != VK_NULL_HANDLE) {
		Dev->Destroy_Image_Deferred(NormalGpu);
	}
	Dev->Release();
}

ULONG Texture::Release(void)
{
	const ULONG refs = --Refs;
	if (refs == 0) {
		delete this;
	}
	return refs;
}

HRESULT Texture::GetLevelDesc(UINT level, D3DSURFACE_DESC *desc)
{
	if (level >= Levels) {
		return D3DERR_INVALIDCALL;
	}
	*desc = LevelSurfaces[level]->Desc;
	return D3D_OK;
}

HRESULT Texture::GetSurfaceLevel(UINT level, RhiSurface **surface)
{
	if (level >= Levels) {
		*surface = nullptr;
		return D3DERR_INVALIDCALL;
	}
	AddRef();
	*surface = LevelSurfaces[level];
	return D3D_OK;
}

HRESULT Texture::LockRect(UINT level, D3DLOCKED_RECT *locked, const RECT *rect, DWORD)
{
	if (level >= Levels || CpuLevels.empty()) {
		return D3DERR_INVALIDCALL;
	}
	const D3DSURFACE_DESC &d = LevelSurfaces[level]->Desc;
	const FormatInfo info = Get_Format_Info(Format);
	const unsigned pitch = Get_Pitch(Format, d.Width);
	size_t offset = 0;
	if (rect) {
		const unsigned bx = info.Compressed ? 4 : 1;
		offset = size_t(rect->top / bx) * pitch + size_t(rect->left / bx) * info.BytesPerBlock;
	}
	locked->pBits = CpuLevels[level].data() + offset;
	locked->Pitch = INT(pitch);
	return D3D_OK;
}

HRESULT Texture::UnlockRect(UINT level)
{
	if (level >= Levels) {
		return D3DERR_INVALIDCALL;
	}
	Dirty = true;
	return D3D_OK;
}

bool Texture::Get_Level_Image(UINT level, CpuImage &out)
{
	if (level >= Levels || CpuLevels.empty()) {
		return false;
	}
	const D3DSURFACE_DESC &d = LevelSurfaces[level]->Desc;
	out = { Format, d.Width, d.Height, Get_Pitch(Format, d.Width), CpuLevels[level].data() };
	return true;
}

void Texture::Prepare_For_Sampling(void)
{
	if (Is_Render_Target() || !Dirty) {
		return;
	}
	if (Gpu.Image == VK_NULL_HANDLE) {
		if (!Dev->Create_Image(Gpu, Get_Upload_Format(Format), Width, Height, Levels,
			VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
			return;
		}
	}
	Dirty = false;
	for (UINT level = 0; level < Levels; ++level) {
		const D3DSURFACE_DESC &d = LevelSurfaces[level]->Desc;
		Dev->Upload_Level(Gpu, level, Format, CpuLevels[level].data(), Get_Pitch(Format, d.Width), d.Width, d.Height);
	}
}

/*
** Generated normal map: luminance -> height -> central differences -> normal, box-filtered mips.
** The slope scales with the texture's width (per 256 texels), so HD replacements get the same relief.
** Stored as A8R8G8B8 with x, y, z in 0..1 (B8G8R8A8 on the GPU), height in alpha.
*/
bool Texture::Get_Glow_Color(float rgb[3])
{
	if (GlowState == 0) {
		GlowState = -1;
		if (!Is_Render_Target() && !CpuLevels.empty()) {
			// A small level (about 32 texels across) is enough for an average.
			UINT level = 0;
			while (level + 1 < Levels && LevelSurfaces[level]->Desc.Width > 32 && LevelSurfaces[level]->Desc.Height > 32) {
				++level;
			}
			CpuImage src;
			if (Get_Level_Image(level, src)) {
				const unsigned w = src.Width, h = src.Height;
				std::vector<uint32_t> argb(size_t(w) * h);
				const CpuImage dst = { D3DFMT_A8R8G8B8, w, h, w * 4, reinterpret_cast<uint8_t *>(argb.data()) };
				if (SUCCEEDED(Load_Image_From_Image(dst, nullptr, src, nullptr, RHI_FILTER_NONE, 0)) && !argb.empty()) {
					// The brightest quarter: a lamp's or a screen's lit part, not its frame or background.
					std::vector<float> lumas(argb.size());
					for (size_t i = 0; i < argb.size(); ++i) {
						const uint32_t c = argb[i];
						lumas[i] = 0.299f * ((c >> 16) & 0xFF) + 0.587f * ((c >> 8) & 0xFF) + 0.114f * (c & 0xFF);
					}
					std::vector<float> sorted = lumas;
					const size_t quartile = sorted.size() * 3 / 4;
					std::nth_element(sorted.begin(), sorted.begin() + quartile, sorted.end());
					const float median = sorted[quartile];
					double sum[3] = {};
					size_t count = 0;
					for (size_t i = 0; i < argb.size(); ++i) {
						if (lumas[i] >= median) {
							const uint32_t c = argb[i];
							sum[0] += (c >> 16) & 0xFF;
							sum[1] += (c >> 8) & 0xFF;
							sum[2] += c & 0xFF;
							++count;
						}
					}
					if (count > 0) {
						for (int k = 0; k < 3; ++k) {
							GlowColor[k] = float(sum[k] / double(count) / 255.0);
						}
						GlowState = 1;
					}
				}
			}
		}
	}
	if (GlowState != 1) {
		return false;
	}
	memcpy(rgb, GlowColor, sizeof(GlowColor));
	return true;
}

GpuImage *Texture::Get_Normal_Map(float strength)
{
	if (NormalState == 1) {
		return &NormalGpu;
	}
	if (NormalState < 0) {
		return nullptr;
	}
	NormalState = -1;
	if (Is_Render_Target() || CpuLevels.empty() || SurfaceClass == 3 /* RT_SURFACE_GLASS */ || Width < 16 || Height < 16) {
		return nullptr;
	}
	// Source: the first level at most 1024 wide (cost), decoded to A8R8G8B8.
	UINT level = 0;
	while (level + 1 < Levels && LevelSurfaces[level]->Desc.Width > 1024) {
		++level;
	}
	CpuImage src;
	if (!Get_Level_Image(level, src)) {
		return nullptr;
	}
	const unsigned w = src.Width, h = src.Height;
	unsigned levels = 1;
	for (unsigned s = std::max(w, h); s > 1; s >>= 1) {
		++levels;
	}
	size_t chain_texels = 0;
	{
		unsigned lw = w, lh = h;
		for (unsigned l = 0; l < levels; ++l) {
			chain_texels += size_t(lw) * lh;
			lw = std::max(lw / 2, 1u);
			lh = std::max(lh / 2, 1u);
		}
	}

	// Uploads the packed chain (all levels back to back) on this thread.
	auto upload_chain = [&](const std::vector<uint32_t> &chain) -> GpuImage * {
		if (!Dev->Create_Image(NormalGpu, Get_Upload_Format(D3DFMT_A8R8G8B8), w, h, levels, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
			return nullptr;
		}
		unsigned lw = w, lh = h;
		size_t offset = 0;
		for (unsigned l = 0; l < levels; ++l) {
			Dev->Upload_Level(NormalGpu, l, D3DFMT_A8R8G8B8, reinterpret_cast<const uint8_t *>(chain.data() + offset), lw * 4, lw, lh);
			offset += size_t(lw) * lh;
			lw = std::max(lw / 2, 1u);
			lh = std::max(lh / 2, 1u);
		}
		NormalState = 1;
		return &NormalGpu;
	};

	// Disk cache: keyed by the raw source level bytes plus everything else the output depends on.
	const std::string &cache_dir = Normal_Cache_Dir();
	std::string cache_path;
	uint64_t cache_key = 0, cache_check = 0;
	if (!cache_dir.empty()) {
		uint32_t strength_bits;
		memcpy(&strength_bits, &strength, sizeof(strength_bits));
		const uint32_t params[10] = { NORMAL_CACHE_VERSION, uint32_t(Format), Width, Height, Levels, level, w, h, strength_bits, levels };
		const std::vector<uint8_t> &bytes = CpuLevels[level];
		cache_key = Hash_Bytes(Hash_Bytes(0x4E524D3157334F57ull, params, sizeof(params)), bytes.data(), bytes.size());
		cache_check = Hash_Bytes(Hash_Bytes(0xA5C3F00D1B873593ull, params, sizeof(params)), bytes.data(), bytes.size());
		char name[32];
		snprintf(name, sizeof(name), "%016llx.bin", static_cast<unsigned long long>(cache_key));
		cache_path = cache_dir + name;
		unsigned cached_levels = 0;
		std::vector<uint32_t> chain;
		if (Read_Normal_Cache(cache_path, cache_key, cache_check, w, h, levels, cached_levels, chain)) {
			if (cached_levels == 0) {
				return nullptr;		// flat colour
			}
			return upload_chain(chain);
		}
	}

	std::vector<uint32_t> argb(size_t(w) * h);
	const CpuImage dst = { D3DFMT_A8R8G8B8, w, h, w * 4, reinterpret_cast<uint8_t *>(argb.data()) };
	if (FAILED(Load_Image_From_Image(dst, nullptr, src, nullptr, RHI_FILTER_NONE, 0))) {
		return nullptr;
	}
	// The CPU work below is split over rows on a few threads; every texel is computed with exactly the
	// same expressions as the serial version, so the output is bit-identical (min/max are exact).
	std::vector<float> height(argb.size());
	std::vector<float> row_low(h, 1.0f), row_high(h, 0.0f);
	Parallel_Rows(h, argb.size(), [&](unsigned y0, unsigned y1) {
		for (unsigned y = y0; y < y1; ++y) {
			float low = 1.0f, high = 0.0f;
			for (size_t i = size_t(y) * w, end = i + w; i < end; ++i) {
				const uint32_t c = argb[i];
				height[i] = (0.299f * ((c >> 16) & 0xFF) + 0.587f * ((c >> 8) & 0xFF) + 0.114f * (c & 0xFF)) / 255.0f;
				low = std::min(low, height[i]);
				high = std::max(high, height[i]);
			}
			row_low[y] = low;
			row_high[y] = high;
		}
	});
	float low = 1.0f, high = 0.0f;
	for (unsigned y = 0; y < h; ++y) {
		low = std::min(low, row_low[y]);
		high = std::max(high, row_high[y]);
	}
	if (high - low < 0.02f) {
		if (!cache_path.empty()) {
			Write_Normal_Cache(cache_path, cache_key, cache_check, w, h, 0, std::vector<uint32_t>());
		}
		return nullptr;		// flat colour: nothing to bump
	}
	// Level 0 normals: Sobel gradients (less noise than central differences) of the height. Weak gradients
	// fade out: compression noise, dithering, and the low-contrast mottling of paint, dirt and camouflage,
	// which is colour, not shape (as relief it turns vehicles lumpy). Seams, rivets and edges stay. (A
	// coarser second scale used to be mixed in; on vehicle textures it made broad lumps.)
	auto sobel = [&](const std::vector<float> &f, unsigned x, unsigned y, int step, float &gx, float &gy) {
		auto at = [&](int ox, int oy) {
			return f[size_t((int(y) + int(h) * 4 + oy * step) % int(h)) * w + (int(x) + int(w) * 4 + ox * step) % int(w)];
		};
		gx = ((at(1, -1) + 2.0f * at(1, 0) + at(1, 1)) - (at(-1, -1) + 2.0f * at(-1, 0) + at(-1, 1))) / (8.0f * float(step));
		gy = ((at(-1, 1) + 2.0f * at(0, 1) + at(1, 1)) - (at(-1, -1) + 2.0f * at(0, -1) + at(1, -1))) / (8.0f * float(step));
	};
	// Per texel of the level used (w), so the relief across the surface is the same at any resolution.
	const float k = 3.6f * strength * float(w) / 256.0f;
	std::vector<float> normals(size_t(w) * h * 3);
	Parallel_Rows(h, size_t(w) * h, [&](unsigned y0, unsigned y1) {
		for (unsigned y = y0; y < y1; ++y) {
			for (unsigned x = 0; x < w; ++x) {
				float fx, fy;
				sobel(height, x, y, 1, fx, fy);
				float dx = fx;
				float dy = fy;
				const float g = std::sqrt(dx * dx + dy * dy);
				const float t = std::min(std::max((g - 0.02f) / 0.06f, 0.0f), 1.0f);
				const float keep = t * t * (3.0f - 2.0f * t);
				dx *= keep;
				dy *= keep;
				float n[3] = { -dx * k, -dy * k, 1.0f };
				const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + 1.0f);
				float *out = &normals[(size_t(y) * w + x) * 3];
				out[0] = n[0] / len; out[1] = n[1] / len; out[2] = n[2] / len;
			}
		}
	});
	std::vector<uint32_t> chain(chain_texels);
	unsigned lw = w, lh = h;
	size_t offset = 0;
	for (unsigned l = 0; l < levels; ++l) {
		uint32_t *packed = chain.data() + offset;
		Parallel_Rows(lh, size_t(lw) * lh, [&](unsigned y0, unsigned y1) {
			for (size_t i = size_t(y0) * lw, end = size_t(y1) * lw; i < end; ++i) {
				const float *n = &normals[i * 3];
				const float len = std::max(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), 1e-6f);
				auto q = [](float v) { return uint32_t(std::min(std::max(v * 0.5f + 0.5f, 0.0f), 1.0f) * 255.0f + 0.5f); };
				packed[i] = 0xFF000000u | (q(n[0] / len) << 16) | (q(n[1] / len) << 8) | q(n[2] / len);
			}
		});
		offset += size_t(lw) * lh;
		if (l + 1 == levels) {
			break;
		}
		// Next level: 2x2 box (unnormalized sums keep the averaging honest; normalized when packed).
		const unsigned nw = std::max(lw / 2, 1u), nh = std::max(lh / 2, 1u);
		std::vector<float> next(size_t(nw) * nh * 3, 0.0f);
		Parallel_Rows(nh, size_t(nw) * nh * 4, [&](unsigned y0, unsigned y1) {
			for (unsigned y = y0; y < y1; ++y) {
				for (unsigned x = 0; x < nw; ++x) {
					float *out = &next[(size_t(y) * nw + x) * 3];
					for (unsigned j = 0; j < 2; ++j) {
						for (unsigned i = 0; i < 2; ++i) {
							const unsigned sx = std::min(x * 2 + i, lw - 1), sy = std::min(y * 2 + j, lh - 1);
							const float *n = &normals[(size_t(sy) * lw + sx) * 3];
							out[0] += n[0] * 0.25f; out[1] += n[1] * 0.25f; out[2] += n[2] * 0.25f;
						}
					}
				}
			}
		});
		normals.swap(next);
		lw = nw;
		lh = nh;
	}
	if (!cache_path.empty()) {
		Write_Normal_Cache(cache_path, cache_key, cache_check, w, h, levels, chain);
	}
	return upload_chain(chain);
}

/*
** Buffers
*/
HRESULT Buffer::Lock(UINT offset, UINT size, void **data)
{
	if (offset > Data.size() || (size != 0 && offset + size > Data.size())) {
		return D3DERR_INVALIDCALL;
	}
	++Version;
	*data = Data.data() + offset;
	return D3D_OK;
}

} // namespace vkrhi
