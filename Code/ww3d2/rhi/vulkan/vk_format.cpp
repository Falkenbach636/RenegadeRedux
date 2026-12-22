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
** D3D9 pixel formats on the CPU: sizes, conversion to/from 0xAARRGGBB, DXT decoding and the
** D3DXLoadSurfaceFromSurface equivalent used by the Vulkan backend.
*/

#include "vk_common.h"

#include <algorithm>
#include <cstring>

namespace vkrhi {

namespace {

inline uint32_t Expand(uint32_t value, unsigned bits)
{
	// Replicate high bits into low bits: exact 0..max -> 0..255 mapping.
	switch (bits) {
		case 1: return value ? 255 : 0;
		case 2: return value * 85;
		case 3: return (value << 5) | (value << 2) | (value >> 1);
		case 4: return value * 17;
		case 5: return (value << 3) | (value >> 2);
		case 6: return (value << 2) | (value >> 4);
		case 8: return value;
		default: return 0;
	}
}

inline uint32_t Pack(uint32_t a, uint32_t r, uint32_t g, uint32_t b)
{
	return (a << 24) | (r << 16) | (g << 8) | b;
}

inline uint32_t Quantize(uint32_t value8, unsigned bits)
{
	return (value8 * ((1u << bits) - 1) + 127) / 255;
}

} // namespace

FormatInfo Get_Format_Info(D3DFORMAT format)
{
	switch (format) {
		case D3DFMT_A8R8G8B8:
		case D3DFMT_X8R8G8B8:
		case D3DFMT_A8B8G8R8:
		case D3DFMT_X8B8G8R8:
		case D3DFMT_A2B10G10R10:
		case D3DFMT_A2R10G10B10:
		case D3DFMT_X8L8V8U8:
		case D3DFMT_Q8W8V8U8:
		case D3DFMT_V16U16:
			return { 4, false, false, true };
		case D3DFMT_R8G8B8:
			return { 3, false, false, true };
		case D3DFMT_R5G6B5:
		case D3DFMT_X1R5G5B5:
		case D3DFMT_A1R5G5B5:
		case D3DFMT_A4R4G4B4:
		case D3DFMT_X4R4G4B4:
		case D3DFMT_A8R3G3B2:
		case D3DFMT_A8L8:
		case D3DFMT_A8P8:
		case D3DFMT_V8U8:
		case D3DFMT_L6V5U5:
		case D3DFMT_L16:
			return { 2, false, false, true };
		case D3DFMT_R3G3B2:
		case D3DFMT_A8:
		case D3DFMT_L8:
		case D3DFMT_A4L4:
		case D3DFMT_P8:
			return { 1, false, false, true };
		case D3DFMT_DXT1:
			return { 8, true, false, true };
		case D3DFMT_DXT2:
		case D3DFMT_DXT3:
		case D3DFMT_DXT4:
		case D3DFMT_DXT5:
			return { 16, true, false, true };
		case D3DFMT_D16:
		case D3DFMT_D16_LOCKABLE:
		case D3DFMT_D15S1:
			return { 2, false, true, true };
		case D3DFMT_D24S8:
		case D3DFMT_D24X8:
		case D3DFMT_D24X4S4:
		case D3DFMT_D32:
			return { 4, false, true, true };
		default:
			return { 4, false, false, false };
	}
}

unsigned Get_Pitch(D3DFORMAT format, unsigned width)
{
	const FormatInfo info = Get_Format_Info(format);
	if (info.Compressed) {
		return std::max(1u, (width + 3) / 4) * info.BytesPerBlock;
	}
	return width * info.BytesPerBlock;
}

unsigned Get_Rows(D3DFORMAT format, unsigned height)
{
	return Get_Format_Info(format).Compressed ? std::max(1u, (height + 3) / 4) : height;
}

unsigned Get_Level_Size(D3DFORMAT format, unsigned width, unsigned height)
{
	return Get_Pitch(format, width) * Get_Rows(format, height);
}

VkFormat Get_Upload_Format(D3DFORMAT format)
{
	switch (format) {
		case D3DFMT_DXT1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
		case D3DFMT_DXT2:
		case D3DFMT_DXT3: return VK_FORMAT_BC2_UNORM_BLOCK;
		case D3DFMT_DXT4:
		case D3DFMT_DXT5: return VK_FORMAT_BC3_UNORM_BLOCK;
		// Bump (du/dv) maps keep their signed values: sampled as (U, V, L or W, Q) in -1..1 (L in 0..1).
		case D3DFMT_V8U8: return VK_FORMAT_R8G8_SNORM;
		case D3DFMT_L6V5U5:
		case D3DFMT_X8L8V8U8:
		case D3DFMT_Q8W8V8U8: return VK_FORMAT_R8G8B8A8_SNORM;
		default: return VK_FORMAT_B8G8R8A8_UNORM;
	}
}

unsigned Get_Upload_Bytes(D3DFORMAT format)
{
	return format == D3DFMT_V8U8 ? 2 : 4;
}

bool Convert_Bump_Row(D3DFORMAT format, const uint8_t *src, uint8_t *dst, unsigned width)
{
	switch (format) {
		case D3DFMT_V8U8:			// bytes U, V (signed) -> R8G8_SNORM as is
			memcpy(dst, src, size_t(width) * 2);
			return true;
		case D3DFMT_Q8W8V8U8:		// bytes U, V, W, Q (signed) -> R8G8B8A8_SNORM as is
			memcpy(dst, src, size_t(width) * 4);
			return true;
		case D3DFMT_X8L8V8U8:		// bytes U, V (signed), L (unsigned), X
			for (unsigned x = 0; x < width; ++x) {
				const uint8_t *p = src + x * 4;
				uint8_t *q = dst + x * 4;
				q[0] = p[0];
				q[1] = p[1];
				q[2] = uint8_t((p[2] * 127 + 127) / 255);	// 0..255 -> 0..127 (snorm 0..1)
				q[3] = 127;
			}
			return true;
		case D3DFMT_L6V5U5:			// bits 0-4 U, 5-9 V (signed), 10-15 L (unsigned)
			for (unsigned x = 0; x < width; ++x) {
				uint16_t v; memcpy(&v, src + x * 2, 2);
				const int u5 = int(v & 31) - ((v & 16) ? 32 : 0), v5 = int((v >> 5) & 31) - ((v & 512) ? 32 : 0);
				const unsigned l6 = v >> 10;
				uint8_t *q = dst + x * 4;
				q[0] = uint8_t(int8_t(u5 <= -16 ? -127 : u5 * 127 / 15));
				q[1] = uint8_t(int8_t(v5 <= -16 ? -127 : v5 * 127 / 15));
				q[2] = uint8_t((l6 * 127 + 31) / 63);
				q[3] = 127;
			}
			return true;
		default:
			return false;
	}
}

bool Decode_Row(D3DFORMAT format, const uint8_t *src, uint32_t *dst, unsigned width)
{
	switch (format) {
		case D3DFMT_A8R8G8B8:
			memcpy(dst, src, width * 4);
			return true;
		case D3DFMT_X8R8G8B8:
			for (unsigned x = 0; x < width; ++x) {
				uint32_t v; memcpy(&v, src + x * 4, 4);
				dst[x] = v | 0xFF000000u;
			}
			return true;
		case D3DFMT_A8B8G8R8:
		case D3DFMT_X8B8G8R8:
			for (unsigned x = 0; x < width; ++x) {
				const uint8_t *p = src + x * 4;
				const uint32_t a = (format == D3DFMT_X8B8G8R8) ? 255 : p[3];
				dst[x] = Pack(a, p[0], p[1], p[2]);
			}
			return true;
		case D3DFMT_R8G8B8:
			for (unsigned x = 0; x < width; ++x) {
				const uint8_t *p = src + x * 3;
				dst[x] = Pack(255, p[2], p[1], p[0]);
			}
			return true;
		case D3DFMT_R5G6B5:
			for (unsigned x = 0; x < width; ++x) {
				uint16_t v; memcpy(&v, src + x * 2, 2);
				dst[x] = Pack(255, Expand(v >> 11, 5), Expand((v >> 5) & 63, 6), Expand(v & 31, 5));
			}
			return true;
		case D3DFMT_X1R5G5B5:
		case D3DFMT_A1R5G5B5:
			for (unsigned x = 0; x < width; ++x) {
				uint16_t v; memcpy(&v, src + x * 2, 2);
				const uint32_t a = (format == D3DFMT_X1R5G5B5) ? 255 : Expand(v >> 15, 1);
				dst[x] = Pack(a, Expand((v >> 10) & 31, 5), Expand((v >> 5) & 31, 5), Expand(v & 31, 5));
			}
			return true;
		case D3DFMT_A4R4G4B4:
		case D3DFMT_X4R4G4B4:
			for (unsigned x = 0; x < width; ++x) {
				uint16_t v; memcpy(&v, src + x * 2, 2);
				const uint32_t a = (format == D3DFMT_X4R4G4B4) ? 255 : Expand(v >> 12, 4);
				dst[x] = Pack(a, Expand((v >> 8) & 15, 4), Expand((v >> 4) & 15, 4), Expand(v & 15, 4));
			}
			return true;
		case D3DFMT_R3G3B2:
			for (unsigned x = 0; x < width; ++x) {
				const uint8_t v = src[x];
				dst[x] = Pack(255, Expand(v >> 5, 3), Expand((v >> 2) & 7, 3), Expand(v & 3, 2));
			}
			return true;
		case D3DFMT_A8R3G3B2:
			for (unsigned x = 0; x < width; ++x) {
				uint16_t v; memcpy(&v, src + x * 2, 2);
				dst[x] = Pack(v >> 8, Expand((v >> 5) & 7, 3), Expand((v >> 2) & 7, 3), Expand(v & 3, 2));
			}
			return true;
		case D3DFMT_A8:
			for (unsigned x = 0; x < width; ++x) {
				dst[x] = Pack(src[x], 0, 0, 0);
			}
			return true;
		case D3DFMT_L8:
			for (unsigned x = 0; x < width; ++x) {
				dst[x] = Pack(255, src[x], src[x], src[x]);
			}
			return true;
		case D3DFMT_A8L8:
			for (unsigned x = 0; x < width; ++x) {
				const uint8_t l = src[x * 2], a = src[x * 2 + 1];
				dst[x] = Pack(a, l, l, l);
			}
			return true;
		case D3DFMT_A4L4:
			for (unsigned x = 0; x < width; ++x) {
				const uint32_t l = Expand(src[x] & 15, 4), a = Expand(src[x] >> 4, 4);
				dst[x] = Pack(a, l, l, l);
			}
			return true;
		default:
			return false;
	}
}

bool Encode_Row(D3DFORMAT format, const uint32_t *src, uint8_t *dst, unsigned width)
{
	for (unsigned x = 0; x < width; ++x) {
		const uint32_t c = src[x];
		const uint32_t a = c >> 24, r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
		switch (format) {
			case D3DFMT_A8R8G8B8:
				memcpy(dst + x * 4, &c, 4);
				break;
			case D3DFMT_X8R8G8B8: {
				const uint32_t v = c | 0xFF000000u;
				memcpy(dst + x * 4, &v, 4);
				break;
			}
			case D3DFMT_A8B8G8R8:
			case D3DFMT_X8B8G8R8: {
				uint8_t *p = dst + x * 4;
				p[0] = uint8_t(r); p[1] = uint8_t(g); p[2] = uint8_t(b);
				p[3] = (format == D3DFMT_X8B8G8R8) ? 255 : uint8_t(a);
				break;
			}
			case D3DFMT_R8G8B8: {
				uint8_t *p = dst + x * 3;
				p[0] = uint8_t(b); p[1] = uint8_t(g); p[2] = uint8_t(r);
				break;
			}
			case D3DFMT_R5G6B5: {
				const uint16_t v = uint16_t((Quantize(r, 5) << 11) | (Quantize(g, 6) << 5) | Quantize(b, 5));
				memcpy(dst + x * 2, &v, 2);
				break;
			}
			case D3DFMT_X1R5G5B5:
			case D3DFMT_A1R5G5B5: {
				const uint32_t abit = (format == D3DFMT_X1R5G5B5) ? 1 : (a >= 128 ? 1 : 0);
				const uint16_t v = uint16_t((abit << 15) | (Quantize(r, 5) << 10) | (Quantize(g, 5) << 5) | Quantize(b, 5));
				memcpy(dst + x * 2, &v, 2);
				break;
			}
			case D3DFMT_A4R4G4B4:
			case D3DFMT_X4R4G4B4: {
				const uint32_t a4 = (format == D3DFMT_X4R4G4B4) ? 15 : Quantize(a, 4);
				const uint16_t v = uint16_t((a4 << 12) | (Quantize(r, 4) << 8) | (Quantize(g, 4) << 4) | Quantize(b, 4));
				memcpy(dst + x * 2, &v, 2);
				break;
			}
			case D3DFMT_R3G3B2:
				dst[x] = uint8_t((Quantize(r, 3) << 5) | (Quantize(g, 3) << 2) | Quantize(b, 2));
				break;
			case D3DFMT_A8R3G3B2: {
				const uint16_t v = uint16_t((a << 8) | (Quantize(r, 3) << 5) | (Quantize(g, 3) << 2) | Quantize(b, 2));
				memcpy(dst + x * 2, &v, 2);
				break;
			}
			case D3DFMT_A8:
				dst[x] = uint8_t(a);
				break;
			case D3DFMT_L8:
				dst[x] = uint8_t((r * 77 + g * 150 + b * 29 + 128) >> 8);
				break;
			case D3DFMT_A8L8:
				dst[x * 2] = uint8_t((r * 77 + g * 150 + b * 29 + 128) >> 8);
				dst[x * 2 + 1] = uint8_t(a);
				break;
			case D3DFMT_A4L4:
				dst[x] = uint8_t((Quantize(a, 4) << 4) | Quantize((r * 77 + g * 150 + b * 29 + 128) >> 8, 4));
				break;
			default:
				return false;
		}
	}
	return true;
}

namespace {

// Decodes the 4x4 colour part of a DXT block into 16 ARGB values.
void Decode_Colour_Block(const uint8_t *block, uint32_t out[16], bool dxt1)
{
	uint16_t c0, c1;
	memcpy(&c0, block, 2);
	memcpy(&c1, block + 2, 2);
	uint32_t bits;
	memcpy(&bits, block + 4, 4);

	uint32_t r[4], g[4], b[4], a[4] = { 255, 255, 255, 255 };
	r[0] = Expand(c0 >> 11, 5); g[0] = Expand((c0 >> 5) & 63, 6); b[0] = Expand(c0 & 31, 5);
	r[1] = Expand(c1 >> 11, 5); g[1] = Expand((c1 >> 5) & 63, 6); b[1] = Expand(c1 & 31, 5);
	if (!dxt1 || c0 > c1) {
		r[2] = (2 * r[0] + r[1] + 1) / 3; g[2] = (2 * g[0] + g[1] + 1) / 3; b[2] = (2 * b[0] + b[1] + 1) / 3;
		r[3] = (r[0] + 2 * r[1] + 1) / 3; g[3] = (g[0] + 2 * g[1] + 1) / 3; b[3] = (b[0] + 2 * b[1] + 1) / 3;
	} else {
		r[2] = (r[0] + r[1]) / 2; g[2] = (g[0] + g[1]) / 2; b[2] = (b[0] + b[1]) / 2;
		r[3] = g[3] = b[3] = 0; a[3] = 0;
	}
	for (int i = 0; i < 16; ++i) {
		const unsigned idx = (bits >> (2 * i)) & 3;
		out[i] = Pack(a[idx], r[idx], g[idx], b[idx]);
	}
}

void Decode_Dxt_Block(D3DFORMAT format, const uint8_t *block, uint32_t out[16])
{
	if (format == D3DFMT_DXT1) {
		Decode_Colour_Block(block, out, true);
		return;
	}
	Decode_Colour_Block(block + 8, out, false);
	if (format == D3DFMT_DXT2 || format == D3DFMT_DXT3) {
		for (int i = 0; i < 16; ++i) {
			const uint32_t a = Expand((block[i / 2] >> ((i & 1) * 4)) & 15, 4);
			out[i] = (out[i] & 0x00FFFFFFu) | (a << 24);
		}
	} else {
		const uint32_t a0 = block[0], a1 = block[1];
		uint32_t alpha[8] = { a0, a1 };
		if (a0 > a1) {
			for (int i = 1; i < 7; ++i) alpha[i + 1] = ((7 - i) * a0 + i * a1 + 3) / 7;
		} else {
			for (int i = 1; i < 5; ++i) alpha[i + 1] = ((5 - i) * a0 + i * a1 + 2) / 5;
			alpha[6] = 0;
			alpha[7] = 255;
		}
		uint64_t bits = 0;
		memcpy(&bits, block + 2, 6);
		for (int i = 0; i < 16; ++i) {
			const uint32_t a = alpha[(bits >> (3 * i)) & 7];
			out[i] = (out[i] & 0x00FFFFFFu) | (a << 24);
		}
	}
}

} // namespace

bool Decode_Image(D3DFORMAT format, const uint8_t *src, unsigned pitch, unsigned width, unsigned height, uint32_t *dst)
{
	const FormatInfo info = Get_Format_Info(format);
	if (!info.Compressed) {
		for (unsigned y = 0; y < height; ++y) {
			if (!Decode_Row(format, src + size_t(y) * pitch, dst + size_t(y) * width, width)) {
				return false;
			}
		}
		return true;
	}
	const unsigned blocks_x = (width + 3) / 4, blocks_y = (height + 3) / 4;
	uint32_t texels[16];
	for (unsigned by = 0; by < blocks_y; ++by) {
		for (unsigned bx = 0; bx < blocks_x; ++bx) {
			Decode_Dxt_Block(format, src + size_t(by) * pitch + bx * info.BytesPerBlock, texels);
			for (unsigned y = 0; y < 4; ++y) {
				for (unsigned x = 0; x < 4; ++x) {
					const unsigned px = bx * 4 + x, py = by * 4 + y;
					if (px < width && py < height) {
						dst[size_t(py) * width + px] = texels[y * 4 + x];
					}
				}
			}
		}
	}
	return true;
}

bool Encode_Image(D3DFORMAT format, const uint32_t *src, unsigned width, unsigned height, uint8_t *dst, unsigned pitch)
{
	if (Get_Format_Info(format).Compressed) {
		return false;	// no DXT encoder (the engine only copies DXT data 1:1)
	}
	for (unsigned y = 0; y < height; ++y) {
		if (!Encode_Row(format, src + size_t(y) * width, dst + size_t(y) * pitch, width)) {
			return false;
		}
	}
	return true;
}

namespace {

RECT Full_Rect(const CpuImage &image)
{
	RECT r = { 0, 0, LONG(image.Width), LONG(image.Height) };
	return r;
}

// Samples src (ARGB) at the rectangle [x0,x1) x [y0,y1) with a box average.
uint32_t Box_Sample(const std::vector<uint32_t> &src, unsigned src_w, float x0, float y0, float x1, float y1)
{
	const int ix0 = int(x0), iy0 = int(y0);
	const int ix1 = std::max(ix0 + 1, int(x1 + 0.999f));
	const int iy1 = std::max(iy0 + 1, int(y1 + 0.999f));
	uint32_t sum[4] = { 0, 0, 0, 0 };
	uint32_t count = 0;
	for (int y = iy0; y < iy1; ++y) {
		for (int x = ix0; x < ix1; ++x) {
			const uint32_t c = src[size_t(y) * src_w + x];
			sum[0] += c >> 24; sum[1] += (c >> 16) & 255; sum[2] += (c >> 8) & 255; sum[3] += c & 255;
			++count;
		}
	}
	return Pack((sum[0] + count / 2) / count, (sum[1] + count / 2) / count, (sum[2] + count / 2) / count, (sum[3] + count / 2) / count);
}

} // namespace

HRESULT Load_Image_From_Image(const CpuImage &dst, const RECT *dst_rect_in, const CpuImage &src, const RECT *src_rect_in, DWORD filter, D3DCOLOR color_key)
{
	const RECT dr = dst_rect_in ? *dst_rect_in : Full_Rect(dst);
	const RECT sr = src_rect_in ? *src_rect_in : Full_Rect(src);
	const unsigned dw = unsigned(dr.right - dr.left), dh = unsigned(dr.bottom - dr.top);
	const unsigned sw = unsigned(sr.right - sr.left), sh = unsigned(sr.bottom - sr.top);
	if (dw == 0 || dh == 0 || sw == 0 || sh == 0) {
		return D3D_OK;
	}

	const FormatInfo src_info = Get_Format_Info(src.Format);
	const FormatInfo dst_info = Get_Format_Info(dst.Format);

	// Same format, same size, no colour key: raw copy (also the only way to write DXT).
	if (src.Format == dst.Format && sw == dw && sh == dh && color_key == 0) {
		const unsigned bx = src_info.Compressed ? 4 : 1;
		const unsigned rows = src_info.Compressed ? (sh + 3) / 4 : sh;
		const unsigned row_bytes = Get_Pitch(src.Format, sw);
		for (unsigned y = 0; y < rows; ++y) {
			const uint8_t *s = src.Bits + size_t(sr.top / bx + y) * src.Pitch + (sr.left / bx) * src_info.BytesPerBlock;
			uint8_t *d = dst.Bits + size_t(dr.top / bx + y) * dst.Pitch + (dr.left / bx) * dst_info.BytesPerBlock;
			memcpy(d, s, row_bytes);
		}
		return D3D_OK;
	}
	if (dst_info.Compressed) {
		return E_NOTIMPL;
	}

	// Decode the whole source (simple and handles DXT), then resample into the target rect.
	std::vector<uint32_t> decoded(size_t(src.Width) * src.Height);
	if (!Decode_Image(src.Format, src.Bits, src.Pitch, src.Width, src.Height, decoded.data())) {
		return E_NOTIMPL;
	}
	if (color_key != 0) {
		for (uint32_t &c : decoded) {
			if (c == color_key) {
				c = 0;
			}
		}
	}

	const unsigned mode = filter & 0xFF;
	std::vector<uint32_t> row(dw);
	const float scale_x = float(sw) / float(dw), scale_y = float(sh) / float(dh);
	for (unsigned y = 0; y < dh; ++y) {
		for (unsigned x = 0; x < dw; ++x) {
			if (mode <= RHI_FILTER_POINT || (sw == dw && sh == dh)) {
				const unsigned sx = sr.left + std::min(sw - 1, unsigned(x * scale_x));
				const unsigned sy = sr.top + std::min(sh - 1, unsigned(y * scale_y));
				row[x] = decoded[size_t(sy) * src.Width + sx];
			} else {
				float x0 = sr.left + x * scale_x, x1 = x0 + scale_x;
				float y0 = sr.top + y * scale_y, y1 = y0 + scale_y;
				if (scale_x < 1.0f) { x0 = std::min(float(sr.right - 1), x0); x1 = x0 + 1.0f; }
				if (scale_y < 1.0f) { y0 = std::min(float(sr.bottom - 1), y0); y1 = y0 + 1.0f; }
				row[x] = Box_Sample(decoded, src.Width, x0, y0, std::min(x1, float(sr.right)), std::min(y1, float(sr.bottom)));
			}
		}
		if (!Encode_Row(dst.Format, row.data(), dst.Bits + size_t(dr.top + y) * dst.Pitch + dr.left * dst_info.BytesPerBlock, dw)) {
			return E_NOTIMPL;
		}
	}
	return D3D_OK;
}

} // namespace vkrhi
