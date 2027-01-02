// SPDX-License-Identifier: GPL-2.0-or-later
// The screen: what a video miniport answers, for the original FRAMEBUF.DLL.
// It sees plain memory in one of a few modes, and nothing of a real card.
#include "nt_kernel.h"
#include <cstring>
#include <fstream>
namespace Nt
{
struct ModeInformation    // VIDEO_MODE_INFORMATION
{
    unsigned length = 80, index, width, height, stride, planes = 1, bits, frequency = 60, wide, high;
    unsigned color_bits[3], masks[3], attributes = 3, bitmap_width, bitmap_height, driver = 0;
};
static_assert(sizeof(ModeInformation) == 80);
static const unsigned short sizes[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 1024},
                                         // Those of older games and of the 3dfx card, behind the one it starts with.
                                         {320, 200}, {320, 240}, {400, 256}, {400, 300}, {512, 256}, {512, 384}, {640, 200}, {640, 350},
                                         {640, 400}, {856, 480}, {960, 720}};
static std::vector<ModeInformation> Modes()
{
    std::vector<ModeInformation> all;
    for (const auto &size : sizes)
        for (const unsigned bits : {16u, 32u})
        {
            ModeInformation mode;
            mode.index = unsigned(all.size());
            mode.width = mode.bitmap_width = size[0];
            mode.height = mode.bitmap_height = size[1];
            mode.bits = bits;
            mode.stride = size[0] * bits / 8;
            mode.wide = 320;
            mode.high = 240;
            const bool deep = bits == 32;
            const unsigned depths[3] = {deep ? 8u : 5u, deep ? 8u : 6u, deep ? 8u : 5u};
            const unsigned masks[3] = {deep ? 0xff0000u : 0xf800u, deep ? 0xff00u : 0x7e0u, deep ? 0xffu : 0x1fu};
            memcpy(mode.color_bits, depths, 12);
            memcpy(mode.masks, masks, 12);
            all.push_back(mode);
        }
    return all;
}
unsigned Kernel::DeviceControl(const std::u16string &device, unsigned code, unsigned in, unsigned in_size, unsigned out, unsigned out_size,
                               unsigned &returned)
{
    if (device == u"\\Device\\KsecDD")
        return SecurityControl(code, in, in_size, out, out_size, returned);
    static const auto modes = Modes();
    auto answer = [&](const void *data, unsigned size) -> unsigned {
        if (out_size < size)
            return BufferTooSmall;
        returned = size;
        return memory->Write(out, data, size) ? Success : AccessViolation;
    };
    if (device == u"\\Device\\Video0")
        switch (code)
        {
        case 0x23001c:    // the entries of WIN32K.SYS: there is no plug and play device behind it
        {
            unsigned words[5];
            if (in_size < sizeof words || !memory->Get(in, words))
                return BufferTooSmall;
            words[2] = words[3] = words[4] = 0;
            return answer(words, sizeof words);
        }
        case 0x23000c: case 0x230028: case 0x23002c: case 0x230410: case 0x23041c: case 0x23043c: return Success;
        case 0x230010: return answer("\1\0\0\0", 4);    // the monitor is on
        case 0x230024: return answer("\1", 1);          // the card of the text mode
        case 0x230404:
        {
            const unsigned count[2] = {unsigned(modes.size()), sizeof(ModeInformation)};
            return answer(count, sizeof count);
        }
        case 0x230400: return answer(modes.data(), unsigned(modes.size() * sizeof(ModeInformation)));
        case 0x230408: return answer(&modes[screen.mode], sizeof(ModeInformation));
        case 0x23040c:
        {
            unsigned mode;
            if (!memory->Get(in, mode) || (mode &= 0x3fffffff) >= modes.size())
                return InvalidParameter;
            SettlePictures();
            const std::lock_guard guard(screen_lock);
            screen.mode = mode;
            screen.start = newest = 0;
            shown_picture.clear();
            screen.width = modes[mode].width;
            screen.height = modes[mode].height;
            screen.bits = modes[mode].bits;
            screen.stride = modes[mode].stride;
            Log("the screen has " + std::to_string(screen.width) + " by " + std::to_string(screen.height) + " points of " +
                std::to_string(screen.bits) + " bits");
            return out_size >= 4 ? answer("\0\0\0\0", 4) : unsigned(Success);
        }
        case 0x230458:
        {
            // Too large for the views of sections: it has a place of its own.
            constexpr unsigned bytes = VideoBytes, place = 0x90000000;
            if (!screen.memory)
            {
                const std::lock_guard guard(screen_lock);
                screen.memory = std::make_shared<HostMemory>(bytes);
                screen.base = system->Map(place, bytes, screen.memory, X86::Prot::Read | X86::Prot::Write) ? place : 0;
            }
            const unsigned map[4] = {screen.base, bytes, screen.base, modes[screen.mode].stride * modes[screen.mode].height};
            return screen.base ? answer(map, sizeof map) : unsigned(NoMemory);
        }
        case 0x23045c: return Success;
        }
    char text[96];
    snprintf(text, sizeof text, " is asked %08x, %u bytes in, %u out", code, in_size, out_size);
    Log(std::string(device.begin(), device.end()) + text);
    return InvalidDeviceRequest;
}
void Kernel::Ramp(std::vector<unsigned> &pixels) const
{
    if (ramp_set)
        for (auto &point : pixels)
            point = red_ramp[point >> 16 & 255] | green_ramp[point >> 8 & 255] | blue_ramp[point & 255];
}
bool Kernel::CopyScreen(std::vector<unsigned> &pixels, unsigned &width, unsigned &height) const
{
    Screen now;
    {
        const std::lock_guard guard(screen_lock);
        now = screen;
        if (!shown_picture.empty() && shown_picture.size() == size_t(now.width) * now.height)
        {
            pixels = shown_picture;
            width = now.width, height = now.height;
            Ramp(pixels);
            return true;
        }
    }
    if (!now.memory || !now.memory->bytes || !now.width)
        return false;
    width = now.width, height = now.height;
    pixels.resize(size_t(width) * height);
    for (unsigned y = 0; y < height; ++y)
    {
        const unsigned char *from = now.memory->bytes + now.start + y * now.stride;
        unsigned *to = &pixels[size_t(y) * width];
        if (now.bits == 32)
            memcpy(to, from, size_t(width) * 4);
        else
            for (unsigned x = 0; x < width; ++x)
            {
                const unsigned color = from[x * 2] | from[x * 2 + 1] << 8;
                to[x] = (color >> 11) * 255 / 31 << 16 | (color >> 5 & 63) * 255 / 63 << 8 | (color & 31) * 255 / 31;
            }
    }
    const std::lock_guard guard(screen_lock);
    Ramp(pixels);
    return true;
}
bool Kernel::SaveScreen(const std::string &path) const
{
    std::vector<unsigned> pixels;
    unsigned width, height;
    if (!CopyScreen(pixels, width, height))
        return false;
    // A bitmap file of 24 bits, from the last row up.
    const unsigned row = (width * 3 + 3) & ~3u, size = row * height;
    unsigned char head[54] = {'B', 'M'};
    const unsigned total = 54 + size, fields[] = {54, 40, width, height, 0x00180001, 0, size};
    memcpy(head + 2, &total, 4);
    memcpy(head + 10, fields, sizeof fields);
    std::vector<unsigned char> rows(size);
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
            memcpy(&rows[(height - 1 - y) * row + x * 3], &pixels[size_t(y) * width + x], 3);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(head), sizeof head);
    file.write(reinterpret_cast<const char *>(rows.data()), std::streamsize(rows.size()));
    return file.good();
}
} // namespace Nt
