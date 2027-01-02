// SPDX-License-Identifier: GPL-2.0-or-later
// Transfer between Metal BGRA pixels and the guest's unchanged pixel layout.
#pragma once
#include "../src/gpu_backend.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <cstddef>
#include <cstring>
#include <vector>
namespace HostSurfacePixels
{
// The two standard little-endian DirectDraw 32-bit colour layouts. A
// colour key or a bump map still needs the full texture conversion.
inline bool Bgra32(const Gpu::Surface &s)
{
    return s.bits && s.width > 0 && s.height > 0 && s.pitch > 0 && s.width <= s.pitch / 4 &&
           s.bit_count == 32 && !s.indexed && !s.bump && !s.color_key && !s.depth && !s.fourcc &&
           s.r_mask == 0xff0000 && s.g_mask == 0xff00 && s.b_mask == 0xff &&
           (s.a_mask == 0 || s.a_mask == 0xff000000);
}

// The screen at 16 bits is 5-5-5 on Windows 98 (Win98DisplayModes::Pixel) and
// 5-6-5 on Windows XP.
inline bool Screen16(const Gpu::Surface &s)
{
    return s.bits && s.width > 0 && s.height > 0 && s.pitch > 0 && s.width <= s.pitch / 2 &&
           s.bit_count == 16 && !s.indexed && !s.bump && !s.color_key && !s.depth && !s.fourcc &&
           s.b_mask == 0x1f && ((s.r_mask == 0x7c00 && s.g_mask == 0x3e0) || (s.r_mask == 0xf800 && s.g_mask == 0x7e0));
}

// The colours of `count` BGRA pixels after the way through 5-5-5 and back:
// FromBgra, then Win98DisplayModes::Pixel. Written for the vectorizer.
inline void Steps555(const unsigned *in, unsigned *out, size_t count)
{
    const auto *from = reinterpret_cast<const unsigned char *>(in);
    auto *to = reinterpret_cast<unsigned char *>(out);
    for (size_t i = 0; i < count * 4; ++i)
    {
        const unsigned short level = (unsigned short)((unsigned short)(from[i] * 31 + 127) / 255);
        to[i] = (unsigned char)((unsigned short)(level * 255 + 15) / 31);
    }
}

// `count` BGRA pixels with their colours through a table, alpha as it is.
inline void Curve(const unsigned *in, unsigned *out, size_t count, const unsigned char (&table)[256])
{
    size_t i = 0;
#if defined(__aarch64__)
    // Sixteen bytes at a time: a lookup answers for 64 entries of the table
    // and leaves the other bytes alone.
    const uint8x16x4_t parts[4] = {vld1q_u8_x4(table), vld1q_u8_x4(table + 64), vld1q_u8_x4(table + 128), vld1q_u8_x4(table + 192)};
    const uint8x16_t step = vdupq_n_u8(64), alpha = vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
    for (; i + 4 <= count; i += 4)
    {
        const uint8x16_t from = vreinterpretq_u8_u32(vld1q_u32(in + i));
        uint8x16_t at = from, to = vqtbl4q_u8(parts[0], at);
        for (int n = 1; n < 4; ++n)
        {
            at = vsubq_u8(at, step);
            to = vqtbx4q_u8(to, parts[n], at);
        }
        vst1q_u32(out + i, vreinterpretq_u32_u8(vbslq_u8(alpha, from, to)));
    }
#endif
    for (; i < count; ++i)
    {
        const unsigned c = in[i];
        out[i] = (c & 0xff000000u) | unsigned(table[(c >> 16) & 255]) << 16 | unsigned(table[(c >> 8) & 255]) << 8 | table[c & 255];
    }
}

// The same by way of 5-6-5.
inline void Steps565(const unsigned *in, unsigned *out, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        const unsigned c = in[i];
        const unsigned r = ((c >> 16 & 255) * 31 + 127) / 255, g = ((c >> 8 & 255) * 63 + 127) / 255, b = ((c & 255) * 31 + 127) / 255;
        out[i] = (c & 0xff000000u) | r * 255 / 31 << 16 | g * 255 / 63 << 8 | b * 255 / 31;
    }
}

// Write straight into a tightly packed BGRA buffer. A guest row may be
// unaligned or padded. X8R8G8B8 has opaque alpha even if X contains zero.
inline void UploadBgra32(const Gpu::Surface &s, unsigned *out)
{
    for (int y = 0; y < s.height; ++y)
    {
        const auto *src = s.bits + size_t(y) * size_t(s.pitch);
        auto *dst = out + size_t(y) * size_t(s.width);
        if (s.a_mask)
            std::memcpy(dst, src, size_t(s.width) * 4);
        else
            for (int x = 0; x < s.width; ++x)
            {
                unsigned pixel;
                std::memcpy(&pixel, src + size_t(x) * 4, 4);
                dst[x] = pixel | 0xff000000u;
            }
    }
}

inline void PackChannel(unsigned mask, unsigned (&out)[256])
{
    unsigned shift = 0, bits = 0;
    if (mask) {
        while (!(mask & 1)) { mask >>= 1; ++shift; }
        while (mask & 1) { mask >>= 1; ++bits; }
    }
    for (unsigned v8 = 0; v8 < 256; ++v8) {
        const unsigned value = !bits ? 0 : bits >= 8 ? v8 << (bits - 8) :
                               (v8 * ((1u << bits) - 1) + 127) / 255;
        out[v8] = value << shift;
    }
}
// The ordered dither of a 16-bit card (D3DRENDERSTATE_DITHERENABLE): a 4x4
// Bayer threshold replaces the rounding of each colour channel narrower than
// eight bits, so a gradient keeps its slope instead of falling into bands of
// 32 or 64 steps. Alpha is not dithered.
struct DitherChannel
{
    unsigned shift = 0, bits = 0, levels = 0;
    explicit DitherChannel(unsigned mask)
    {
        if (!mask) return;
        while (!(mask & 1)) { mask >>= 1; ++shift; }
        while (mask & 1) { mask >>= 1; ++bits; }
        levels = (1u << bits) - 1;
    }
    // floor(v * levels / 255 + (2t + 1) / 32), t in 0..15: never above levels.
    // An intensity the channel holds exactly stays: a picture that was 16-bit
    // before must come back unchanged, however often it makes the round trip.
    unsigned Of(unsigned v8, unsigned threshold) const
    {
        if (!bits) return 0;
        if (bits >= 8) return (v8 << (bits - 8)) << shift;
        const unsigned nearest = (v8 * levels + 127) / 255;
        if ((nearest * 255 + levels / 2) / levels == v8) return nearest << shift;
        return ((32 * v8 * levels + 255 * (2 * threshold + 1)) / (32 * 255)) << shift;
    }
};
// `rgba`: red is the lowest byte of a pixel (Vulkan), not blue (Metal).
inline void FromBgraDithered(const Gpu::Surface &s, const unsigned *in, bool rgba = false)
{
    const unsigned red_at = rgba ? 0 : 16, blue_at = rgba ? 16 : 0;
    static constexpr unsigned char Bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    const unsigned bytes = s.bit_count / 8;
    const DitherChannel red(s.r_mask), green(s.g_mask), blue(s.b_mask);
    unsigned alpha[256];
    PackChannel(s.a_mask, alpha);
    // The divisions once per intensity and threshold, not per pixel.
    unsigned short reds[16][256], greens[16][256], blues[16][256];
    for (unsigned t = 0; t < 16; ++t)
        for (unsigned v = 0; v < 256; ++v) {
            reds[t][v] = (unsigned short)red.Of(v, t);
            greens[t][v] = (unsigned short)green.Of(v, t);
            blues[t][v] = (unsigned short)blue.Of(v, t);
        }
    static thread_local std::vector<unsigned> line;
    line.resize(size_t(s.width));
    for (int y = 0; y < s.height; ++y) {
        unsigned char *row = s.bits + size_t(y) * size_t(s.pitch);
        // Not every device has cached memory for the copy: on V3DV (Raspberry
        // Pi) a processor waits for each single read of it. A whole row at a
        // time takes the widest reads there are.
        memcpy(line.data(), in + size_t(y) * size_t(s.width), size_t(s.width) * 4);
        const unsigned *src = line.data();
        for (int x = 0; x < s.width; ++x) {
            const unsigned p = src[x], t = Bayer[y & 3][x & 3];
            const unsigned pixel = blues[t][(p >> blue_at) & 255] | greens[t][(p >> 8) & 255] |
                                   reds[t][(p >> red_at) & 255] | alpha[p >> 24];
            if (bytes == 1) row[x] = (unsigned char)pixel;
            else { row[x * 2] = pixel & 255; row[x * 2 + 1] = (pixel >> 8) & 255; }
        }
    }
}
// `dither` asks for the card's dither; it only changes surfaces of 8 and 16
// bits, whose channels are narrower than the GPU's eight.
inline void FromBgra(const Gpu::Surface &s, const unsigned *in, bool dither = false)
{
    const unsigned bytes = s.bit_count / 8;
    if (dither && (bytes == 1 || bytes == 2) && !s.indexed) { FromBgraDithered(s, in); return; }
    if (bytes == 4 && s.r_mask == 0xff0000 && s.g_mask == 0xff00 && s.b_mask == 0xff) {
        for (int y = 0; y < s.height; ++y)
            std::memcpy(s.bits + size_t(y) * size_t(s.pitch), in + size_t(y) * size_t(s.width), size_t(s.width) * 4);
        return;
    }
    // Masks and quantization stay constant across the picture. Move their
    // shifts and rounding out of the per-pixel loop without dropping bits.
    unsigned red[256], green[256], blue[256], alpha[256];
    PackChannel(s.r_mask, red); PackChannel(s.g_mask, green);
    PackChannel(s.b_mask, blue); PackChannel(s.a_mask, alpha);
    for (int y = 0; y < s.height; ++y) {
        unsigned char *row = s.bits + size_t(y) * size_t(s.pitch);
        const unsigned *src = in + size_t(y) * size_t(s.width);
        for (int x = 0; x < s.width; ++x) {
            const unsigned p = src[x];
            const unsigned pixel = blue[p & 255] | green[(p >> 8) & 255] | red[(p >> 16) & 255] | alpha[p >> 24];
            switch (bytes) {
            case 1: row[x] = (unsigned char)pixel; break;
            case 2: row[x * 2] = pixel & 255; row[x * 2 + 1] = (pixel >> 8) & 255; break;
            case 3: row[x * 3] = pixel & 255; row[x * 3 + 1] = (pixel >> 8) & 255; row[x * 3 + 2] = (pixel >> 16) & 255; break;
            default: row[x * 4] = pixel & 255; row[x * 4 + 1] = (pixel >> 8) & 255; row[x * 4 + 2] = (pixel >> 16) & 255; row[x * 4 + 3] = pixel >> 24; break;
            }
        }
    }
}
} // namespace HostSurfacePixels
