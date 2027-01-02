// SPDX-License-Identifier: GPL-2.0-or-later
// DirectDraw under the original DXG.SYS. The original FRAMEBUF.DLL stays the
// display driver of GDI; the functions a driver with DirectDraw has on top
// (DrvGetDirectDrawInfo, DrvEnableDirectDraw) and what they name are here.
// Video memory is one block of the host: the screen starts at its first byte,
// DXG.SYS hands out the rest, and a flip moves the place the screen starts at.
#include "nt_direct3d.h"
#include "nt_kernel.h"
#include "../gpu_backend.h"
#include <cstring>
namespace Nt
{
using X86::Reg;
namespace
{
enum : unsigned { NotHandled = 0, Handled = 1, StillDrawing = 0x8876021c, Unsupported = 0x80004001, WrongMemory = 0x8007000e };
enum : unsigned    // DDSCAPS_ and DDCAPS_
{
    Flips = 0x10, Plain = 0x40, Primary = 0x200, InVideo = 0x4000, Visible = 0x8000, LocalVideo = 0x10000000,
    CanRenderWindowed = 0x80000, FlipNoVsync = 0x400000, WideSurfaces = 0x1000,
};
constexpr unsigned HeapStart = 8 << 20;    // behind the largest mode
constexpr unsigned long long Frame = 166667;    // 60 Hz, in units of 100 ns
struct PixelFormat { unsigned size = 32, flags = 0x40, fourcc = 0, bits = 0, masks[4] = {}; };
struct VideoInformation    // VIDEOMEMORYINFO
{
    unsigned primary = 0, flags = 0, width, height, pitch;
    PixelFormat format;
    unsigned plain = 16, overlay = 16, texture = 16, depth = 16, alpha = 16, address;
};
struct HalInformation    // DD_HALINFO
{
    unsigned size = 0x1a0;
    VideoInformation video;
    unsigned caps[0x13c / 4] = {};
    unsigned get_information = 0, flags = 0, d3d_data = 0, d3d_callbacks = 0, buffer_callbacks = 0;
};
static_assert(sizeof(VideoInformation) == 0x4c && sizeof(HalInformation) == 0x1a0);
struct Heap { unsigned flags = 1, start = HeapStart, end = Kernel::VideoBytes - 1, caps = 0, caps_alt = 0, heap = 0; };    // VIDEOMEMORY
} // namespace

unsigned Kernel::DisplayEntry(unsigned original)
{
    driver_entry = original;
    return Stub({"DrvEnableDriver", &Kernel::XDrvEnableDriver, 3});
}
unsigned Kernel::XDrvEnableDriver(Thread &thread, const unsigned *a)
{
    // (version, bytes, DRVENABLEDATA: version, count, functions)
    constexpr unsigned More = 5;
    const unsigned back = Get(Reg::Eip), data = a[2];
    no_result = true;
    CallGuest(thread, driver_entry, {a[0], a[1], a[2]}, [this, back, data](unsigned good) {
        const unsigned count = system->Get<unsigned>(data + 4), table = system->Get<unsigned>(data + 8);
        if (good && !display_table)
        {
            MakeDisplayCalls();
            display_table = system->Allocate((count + More) * 8);
            memcpy(system->Host(display_table, count * 8), system->Host(table, count * 8), count * 8);
            const unsigned more[More * 2] = {60, Stub({"DrvEnableDirectDraw", &Kernel::XDrvEnableDirectDraw, 4}),
                                                61, Stub({"DrvDisableDirectDraw", &Kernel::XDrvDisableDirectDraw, 1}),
                                                59, Stub({"DrvGetDirectDrawInfo", &Kernel::XDrvGetDirectDrawInfo, 6}),
                                                24, Stub({"DrvEscape", &Kernel::XDrvEscape, 6}),
                                                67, Stub({"DrvIcmSetDeviceGammaRamp", &Kernel::XDrvSetGammaRamp, 3})};
            system->Put(display_table + count * 8, more);
            for (unsigned i = 0; i < count; ++i)
                if (!system->Get<unsigned>(display_table + i * 8))
                {
                    device_entry = system->Get<unsigned>(display_table + i * 8 + 4);
                    system->Put(display_table + i * 8 + 4, Stub({"DrvEnablePDEV", &Kernel::XDrvEnableDevice, 11}));
                }
        }
        if (good)
        {
            system->Put(data + 4, count + More);
            system->Put(data + 8, display_table);
        }
        Set(Reg::Eip, back);
        Set(Reg::Eax, good);
    });
    return 0;
}
unsigned Kernel::XDrvEnableDevice(Thread &thread, const unsigned *a)
{
    // The eighth argument is a DEVINFO: FRAMEBUF.DLL says nothing of a ramp.
    constexpr unsigned MoreCapabilities = 296, GammaRamp = 0x10;    // flGraphicsCaps2, GCAPS2_CHANGEGAMMARAMP
    const unsigned back = Get(Reg::Eip), size = a[6], information = a[7];
    no_result = true;
    CallGuest(thread, device_entry, {a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10]}, [this, back, size, information](unsigned device) {
        if (device && size >= MoreCapabilities + 4)
            system->Put(information + MoreCapabilities, system->Get<unsigned>(information + MoreCapabilities) | GammaRamp);
        Set(Reg::Eip, back);
        Set(Reg::Eax, device);
    });
    return 0;
}
unsigned Kernel::XDrvSetGammaRamp(Thread &, const unsigned *a)
{
    // (device, kind: 1 for 256 words each of red, green and blue, ramp)
    const auto *ramp = reinterpret_cast<const unsigned short *>(system->Host(a[2], 3 * 256 * 2));
    if (a[1] != 1 || !ramp)
        return 0;
    const std::lock_guard guard(screen_lock);
    ramp_set = false;
    for (unsigned i = 0; i < 256; ++i)
    {
        red_ramp[i] = unsigned(ramp[i] >> 8) << 16, green_ramp[i] = unsigned(ramp[256 + i] >> 8) << 8, blue_ramp[i] = ramp[512 + i] >> 8;
        ramp_set = ramp_set || (red_ramp[i] | green_ramp[i] | blue_ramp[i]) != i * 0x10101;
    }
    return 1;
}
unsigned Kernel::XDrvGetDirectDrawInfo(Thread &thread, const unsigned *a)
{
    // (device, DD_HALINFO, heaps, VIDEOMEMORY list, codes, list of codes):
    // asked twice, the second time with room for the lists
    HalInformation hal;
    hal.video.width = screen.width, hal.video.height = screen.height, hal.video.pitch = screen.stride;
    hal.video.address = screen.base;
    hal.video.format.bits = screen.bits;
    const bool deep = screen.bits == 32;
    const unsigned masks[4] = {deep ? 0xff0000u : 0xf800u, deep ? 0xff00u : 0x7e0u, deep ? 0xffu : 0x1fu, 0};
    memcpy(hal.video.format.masks, masks, sizeof masks);
    hal.caps[0] = sizeof hal.caps;
    // DXG.SYS refuses a driver that says DDCAPS_GDI.
    hal.caps[2] = CanRenderWindowed | FlipNoVsync | WideSurfaces;
    hal.caps[0x3c / 4] = hal.caps[0x40 / 4] = VideoBytes - HeapStart;
    hal.caps[0x84 / 4] = Flips | Plain | Primary | InVideo | Visible | LocalVideo;
    hal.get_information = display_calls[0];
    hal.flags = 4;    // DDHALINFO_GETDRIVERINFOSET
    unsigned codes[5], count = 0;
    if (auto *driver = Graphics(thread))
    {
        driver->Describe(hal.caps, hal.flags);
        hal.d3d_data = direct3d->global;
        hal.d3d_callbacks = direct3d->d3d_callbacks;
        count = driver->FourCCs(codes);
        hal.caps[0x4c / 4] = count;
    }
    system->Put(a[1], hal);
    system->Put(a[2], 1u);
    system->Put(a[4], count);
    if (a[3])
        system->Put(a[3], Heap());
    for (unsigned i = 0; a[5] && i < count; ++i)
        system->Put(a[5] + i * 4, codes[i]);
    return 1;
}
unsigned Kernel::XDrvEnableDirectDraw(Thread &, const unsigned *a)
{
    // (device, DD_CALLBACKS, DD_SURFACECALLBACKS, DD_PALETTECALLBACKS)
    unsigned driver[11] = {sizeof driver, 0x80000000u | 0x10 | 0x20, 0, 0, 0, 0, display_calls[1], display_calls[2], 0, 0, display_calls[3]};
    unsigned surface[16] = {sizeof surface, 0x2 | 0x8 | 0x200, 0, display_calls[4], 0, display_calls[5], 0, 0, 0, 0, 0, display_calls[6]};
    const unsigned palette[4] = {sizeof palette};
    if (direct3d)
    {
        const auto *gates = direct3d->gates;
        driver[1] |= 2, driver[3] = gates[Direct3DDriver::CreateSurface], driver[7] = gates[Direct3DDriver::CanCreateSurface];
        surface[1] |= 1 | 0x10 | 0x20 | 0x100;
        surface[2] = gates[Direct3DDriver::DestroySurface], surface[5] = gates[Direct3DDriver::Lock], surface[6] = gates[Direct3DDriver::Unlock];
        surface[7] = gates[Direct3DDriver::Blt], surface[10] = gates[Direct3DDriver::GetBltStatus];
    }
    system->Put(a[1], driver);
    system->Put(a[2], surface);
    system->Put(a[3], palette);
    return 1;
}
unsigned Kernel::XDrvDisableDirectDraw(Thread &, const unsigned *)
{
    if (Direct3DDriver::gpu_backend)
        Direct3DDriver::gpu_backend->Release(screen.memory->bytes, VideoBytes);
    const std::lock_guard guard(screen_lock);
    screen.start = newest = 0;
    return 0;
}
// What the program of this thread does with Direct3D; nothing without a GPU.
Direct3DDriver *Kernel::Graphics(Thread &thread)
{
    if (!Direct3DDriver::gpu_backend || !thread.process->memory)
        return nullptr;
    if (!direct3d)
    {
        direct3d = std::make_shared<Direct3DDriver::Shared>();
        MakeDirect3DCalls(std::make_integer_sequence<unsigned, Direct3DDriver::Calls>());
        direct3d->screen = screen.base;
        direct3d->video_bytes = VideoBytes;
        direct3d->mode = [this](int &width, int &height, int &depth) { width = int(screen.width), height = int(screen.height), depth = int(screen.bits); };
        // For the program its last picture is on the screen, seen or not.
        direct3d->shown = [this] { return screen.memory->bytes + newest; };
        direct3d->changed = [this] { DropPicture(); };
        direct3d->log = [this](const std::string &text) { Log(text); };
        direct3d->trace = options.trace || getenv("NEOXP_TRACE_D3D");
    }
    auto &driver = graphics[thread.process->id];
    if (!driver)
        driver = std::make_shared<Direct3DDriver>(*direct3d, *system, *thread.process->memory, thread.process->id);
    return driver.get();
}
template <unsigned Call> unsigned Kernel::XDdDirect3D(Thread &thread, const unsigned *a)
{
    // A surface can go after its program, in another one.
    if constexpr (Call == Direct3DDriver::DestroySurface)
    {
        SettlePictures();
        for (const auto &[id, driver] : graphics)
            if (driver->Knows(system->Get<unsigned>(a[0] + 4)))
                return driver->Answer(Direct3DDriver::DestroySurface, a[0]);
    }
    auto *driver = Graphics(thread);
    return driver ? driver->Answer(Direct3DDriver::Entry(Call), a[0]) : unsigned(NotHandled);
}
template <unsigned... Call> void Kernel::MakeDirect3DCalls(std::integer_sequence<unsigned, Call...>)
{
    static const char *const names[] = {"DdGetDriverInfo", "DdCanCreateSurface", "DdCreateSurface", "DdDestroySurface", "DdLock", "DdUnlock", "DdBlt",
                                        "DdGetBltStatus", "DdCreateSurfaceEx", "DdGetDriverState", "DdDestroyDDLocal", "D3dContextCreate",
                                        "D3dContextDestroy", "D3dContextDestroyAll", "D3dSceneCapture", "D3dTextureCreate", "D3dTextureDestroy",
                                        "D3dClear2", "D3dValidateTextureStageState", "D3dDrawPrimitives2"};
    static_assert(std::size(names) == sizeof...(Call));
    ((direct3d->gates[Call] = Stub({names[Call], &Kernel::XDdDirect3D<Call>, 1})), ...);
}
void Kernel::MakeDisplayCalls()
{
    const Gate calls[] = {{"DdGetDriverInfo", &Kernel::XDdGetDriverInfo, 1}, {"DdWaitForVerticalBlank", &Kernel::XDdWaitForVerticalBlank, 1},
                          {"DdCanCreateSurface", &Kernel::XDdCanCreateSurface, 1}, {"DdMapMemory", &Kernel::XDdMapMemory, 1},
                          {"DdFlip", &Kernel::XDdFlip, 1}, {"DdLock", &Kernel::XDdLock, 1}, {"DdGetFlipStatus", &Kernel::XDdGetFlipStatus, 1}};
    for (const auto &call : calls)
        display_calls.push_back(Stub(call));
}
unsigned Kernel::XDdGetDriverInfo(Thread &thread, const unsigned *a)
{
    // (device, size, flags, GUID, bytes expected, where to; bytes, result)
    if (options.trace)
        Log(Format("DirectDraw asks for %08x", system->Get<unsigned>(a[0] + 12)));
    if (auto *driver = Graphics(thread))
        return driver->Answer(Direct3DDriver::GetDriverInfo, a[0]);
    system->Put(a[0] + 0x28, unsigned(Unsupported));
    return Handled;
}
unsigned Kernel::XDdCanCreateSurface(Thread &, const unsigned *a)
{
    // (DirectDraw, description, whether the format differs; result)
    system->Put(a[0] + 12, system->Get<unsigned>(a[0] + 8) ? 0x88760218u : 0u);    // DDERR_INVALIDPIXELFORMAT
    return Handled;
}
unsigned Kernel::XDdMapMemory(Thread &thread, const unsigned *a)
{
    // (DirectDraw, map, process, where; result)
    const auto process = std::dynamic_pointer_cast<Process>(Referenced(thread, system->Get<unsigned>(a[0] + 8)));
    AddressSpace &space = process && process->memory ? *process->memory : *memory;
    unsigned status = Success;
    if (system->Get<unsigned>(a[0] + 4))
    {
        unsigned base = 0;
        status = space.Map(base, VideoBytes, Page::ReadWrite, Mem::Mapped, screen.memory, "");
        system->Put(a[0] + 12, status ? 0u : base);
    }
    else
        status = space.Unmap(system->Get<unsigned>(a[0] + 12));
    system->Put(a[0] + 16, status ? unsigned(WrongMemory) : 0u);
    return Handled;
}
void Kernel::SleepUntil(Thread &thread, unsigned long long time)
{
    thread.wait.clear();
    thread.wait_all = thread.alertable = false;
    thread.deadline = time;
    thread.success = Handled;    // what the function answers afterwards
    thread.state = Thread::State::Waiting;
}
// ---------------------------------------------------------------- surfaces
unsigned Kernel::XDdLock(Thread &, const unsigned *a)
{
    // (DirectDraw, surface, has a rectangle, rectangle, address; result, ...)
    system->Put(a[0] + 0x20, 0u);
    return NotHandled;    // DXG.SYS works out the address
}
void Kernel::ShowPicture(unsigned place)
{
    FetchPicture(place);
    const std::lock_guard guard(screen_lock);
    screen.start = place;
    shown_picture.clear();
}
// The monitor gets a picture of 16 bits as the GPU has it. The way through
// memory, to 16 bits and back, can wait for somebody who reads it there.
bool Kernel::ShowFromGpu(unsigned place)
{
    if (screen.bits != 16 || !Direct3DDriver::gpu_backend)
        return false;
    next_picture.resize(size_t(screen.width) * screen.height);
    if (!Direct3DDriver::gpu_backend->CopyPicture(screen.memory->bytes + place, int(screen.width), int(screen.height), next_picture.data()))
        return false;
    const std::lock_guard guard(screen_lock);
    screen.start = place;
    shown_picture.swap(next_picture);
    return true;
}
// Somebody has drawn on the screen: its memory has the picture now.
void Kernel::DropPicture()
{
    const std::lock_guard guard(screen_lock);
    shown_picture.clear();
}
// One that is with the GPU alone; the supervisor looks after the last.
void Kernel::KeepPicture(unsigned place)
{
    const bool first = unseen.empty();
    std::erase(unseen, place);
    unseen.push_back(place);
    unseen_time = InterruptTime();
    if (first)
        Kick();
}
void Kernel::FetchPicture(unsigned place)
{
    Gpu::Surface surface;
    surface.bits = screen.memory->bytes + place;
    if (Direct3DDriver::gpu_backend)
        Direct3DDriver::gpu_backend->Sync(surface, false);
}
// All pictures go to memory, and the last one to the screen: others may draw
// there from now on.
void Kernel::SettlePictures()
{
    if (unseen.empty())
        return;
    if (const auto last = std::exchange(unshown, nullptr))
        last();
    const auto places = std::exchange(unseen, {});
    for (const unsigned place : places)
        FetchPicture(place);
    ShowPicture(newest);
}
unsigned long long Kernel::RunPictures()
{
    if (unseen.empty())
        return ~0ull;
    // A program that flips at every blank is a little late now and then.
    const auto due = unseen_time + 3 * Frame;
    if (InterruptTime() < due)
        return due;
    SettlePictures();
    return ~0ull;
}
unsigned Kernel::XDdFlip(Thread &thread, const unsigned *a)
{
    // (DirectDraw, surface shown, surface to show, flags; result, ...)
    const auto time = InterruptTime();
    const unsigned flags = system->Get<unsigned>(a[0] + 12);
    // A flip is taken at a blank of the screen; a second one before that waits.
    // DirectDraw asks again and again for a program that waits: it sleeps here.
    if (!(flags & 8) && time < flip_done)
    {
        system->Put(a[0] + 16, unsigned(StillDrawing));
        // DirectX 9 waits by asking millions of times: it gets short rests. One
        // that asks now and then, with other work between, goes on at once.
        if (flags & 1)
            SleepUntil(thread, flip_done);
        else if (++early_flips > 8)
            SleepUntil(thread, std::min(flip_done, time + 2000));
        return Handled;
    }
    const unsigned target = system->Get<unsigned>(system->Get<unsigned>(a[0] + 8));
    const unsigned place = system->Get<unsigned>(target + 8);
    if (place >= VideoBytes)
        return system->Put(a[0] + 16, unsigned(WrongMemory)), Handled;
    // The monitor shows a picture for a while, and one that is gone before that
    // is never seen: it stays with the GPU, as bringing it to memory can take
    // longer than drawing it. Only a program that does not wait for the blank
    // is that fast: the first picture after each blank is always shown.
    newest = place;
    if (Graphics(thread) && time / Frame == picture_time / Frame)
    {
        Direct3DDriver::gpu_backend->Flush();
        KeepPicture(place);
    }
    else
    {
        if (Graphics(thread) && ShowFromGpu(place))
            KeepPicture(place);
        else
        {
            std::erase(unseen, place);
            ShowPicture(place);
        }
        picture_time = time;
    }
    flip_done = (time / Frame + 1) * Frame;
    early_flips = 0;
    system->Put(a[0] + 16, 0u);
    return Handled;
}
unsigned Kernel::XDdGetFlipStatus(Thread &, const unsigned *a)
{
    system->Put(a[0] + 12, InterruptTime() < flip_done ? unsigned(StillDrawing) : 0u);
    return Handled;
}
unsigned Kernel::XDdWaitForVerticalBlank(Thread &thread, const unsigned *a)
{
    // (DirectDraw, flags: 1 begin, 4 end, 0x80000000 only ask, whether it is in one, event; result)
    const auto time = InterruptTime(), at = time % Frame, length = Frame / 20;
    const unsigned flags = system->Get<unsigned>(a[0] + 4);
    system->Put(a[0] + 16, 0u);
    if (flags & 0x80000000u)
    {
        system->Put(a[0] + 8, unsigned(at < length));
        return Handled;
    }
    SleepUntil(thread, time - at + (!(flags & 4) ? Frame : at < length ? length : Frame + length));
    return Handled;
}
} // namespace Nt
