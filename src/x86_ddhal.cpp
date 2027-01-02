// SPDX-License-Identifier: GPL-2.0-or-later
// The DirectDraw HAL and the Direct3D HAL of the NEO98 display driver.
// With a rasterizer installed (Application::SetGpuBackend, on macOS the
// Metal provider in tools/host_metal.mm) the display driver stops refusing
// the four DDHAL commands of the DCI escape and answers them the way a
// Windows 98 driver with an accelerator does: DDVERSIONINFO names the driver
// model, DDCREATEDRIVEROBJECT builds the driver object, and DDRAW16 index
// 0x30 hands DDRAW the DDHALINFO with the callback tables, the video memory
// heap, the mode list and the Direct3D data. The callbacks are gates of the
// pseudo module NEO98DD32.DLL, the 32-bit half of the driver, and end in
// DisplayDriverApi below.
// Video memory is a lease of host memory the guest maps, like the screen
// surface. The driver sizes every surface (CreateSurface) and DDRAW's heap
// manager cuts the block out of the lease, so every pointer a program gets
// from Lock is real memory. The primary surface is the screen surface itself.
// A flip moves the scanout of the screen to the memory of the back buffer,
// the way a card changes its display start address. Every blit into video
// memory is the driver's own (HalBlt), so every write into that memory comes
// through Lock, Unlock or a blit, and the driver knows about it.
// The Direct3D side takes the DrawPrimitives2 command stream of D3DIM700.DLL,
// keeps the render and texture stage states of each context, and hands the
// primitives to the backend with the state they run under. The backend keeps
// a render target on the GPU between batches and writes it back into the
// bytes when the CPU is about to look (Sync). The device is not a
// transform-and-lighting device: D3DIM transforms, lights and clips, and the
// vertices arrive in screen space.
// The numbers and their sources are in src/win98_ddhal.h.
#include "win98_ddhal.h"
#include "direct3d_state.h"
#include "win98_ddraw_driver.h"
#include "win98_display_modes.h"
#include "gpu_backend.h"
#include "gdi.h"
#include "user.h"
#include "x86_app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
namespace X86
{
namespace H = Win98DDHal;
namespace Modes = Win98DisplayModes;

// An object of the host: a loaded state keeps the one of its own process.
Gpu::Backend *Application::gpu_backend = nullptr;
void Application::SetGpuBackend(Gpu::Backend *backend)
{
    gpu_backend = backend;
    Gdi::SetSurfaceAccessSink(backend ? +[](const unsigned char *bits, bool write) {
        User::ScreenAccessed(bits);
        if (gpu_backend) gpu_backend->CpuAccess(bits, write);
    } : nullptr);
    User::SetHostFullColor(backend ? +[](const unsigned char *bits, int width, int height, int stride,
                                         const unsigned *&full, const unsigned short *&written) {
        return gpu_backend && gpu_backend->FullColor(bits, width, height, stride, full, written);
    } : nullptr);
}
bool Application::DirectDrawHalAvailable() { return gpu_backend != nullptr; }

#define DIRECT3D_HAL Application
#define DIRECT3D_GREEN_BITS 5    // of a screen of sixteen bits
#include "direct3d_hal.inc"

// Whether a DirectDraw object belongs to the DirectX 8 or 9 runtime. DirectX 9
// names its version before anything else; the D3D8.DLL of DirectX 8 asks for
// the capabilities and the formats and never says who it is. DDRAW marks the
// object in its record (measured with DirectX 8.1: the flags 0022252Fh for
// Direct3D 8, 0002152Fh for Direct3D 7), which also keeps the two apart in a
// program that uses both. Without this the driver took the records of every
// texture and buffer of DirectX 8 for lasting ones and read freed memory:
// nothing was drawn, and Max Payne ended.
bool Application::HalRuntime8(unsigned local)
{
    namespace L = H::DirectDrawLocal;
    if (ddhal && ddhal->dx_version >= 0x800) return true;
    return local && virtual_memory.Access(local + L::Flags, 4, false) && (Read32(local + L::Flags) & L::Direct3D8);
}

// The texture formats of the global driver data, which the runtime reads when a
// program asks a device for its formats. The compressed ones are last in the
// list. A program with the device of DirectX 5 or older does not know them: it
// looks for the red mask of every format, and Tomb Raider III never ends the
// search in a mask of zero. The runtime of DirectX 7 keeps them from such a
// device; the one of Windows 98 SE does not, so the driver does. The device
// made last decides, and without a device the list is whole.
void Application::HalOfferFormats(unsigned interface_version)
{
    unsigned count = ddhal->texture_formats;
    if (interface_version < H::Data::ContextDirectX6)
        for (count = 0; count < ddhal->texture_formats; ++count)
            if (Read32(ddhal->texture_list + count * SurfaceDescSize + 0x48 + H::PixelFormat::Flags) & H::PixelFormat::FourCCFlag)
                break;
    Write32(ddhal->global + H::GlobalDriverData::NumTextureFormats, count);
}

void Application::HalContextsEnded()
{
    for (const auto &c : ddhal->contexts) if (c.used) return;
    HalOfferFormats(H::Data::ContextDirectX6);
}

// ---------------------------------------------------------------------------
// Guest memory helpers.

unsigned Application::HalGate(const char *name)
{
    return NewImport(DriverModule, name, 1);
}

// The host bytes behind a video memory address: the heap or the screen.
unsigned char *Application::HalHostPointer(unsigned flat, unsigned bytes)
{
    if (!ddhal) return nullptr;
    const auto &heap = ddhal->heap;
    if (heap.host && flat >= heap.guest && flat < heap.guest + heap.bytes && bytes <= heap.bytes - (flat - heap.guest))
        return heap.host + (flat - heap.guest);
    const unsigned screen = User::ScreenGuestAddress();
    if (screen && flat >= screen && flat < screen + User::ScreenBytes() && bytes <= User::ScreenBytes() - (flat - screen))
        return const_cast<unsigned char *>(User::ScreenBits()) + (flat - screen);
    return nullptr;
}

// ---------------------------------------------------------------------------
// The driver object.

// DDCREATEDRIVEROBJECT. Builds the guest blocks once; DDRAW16 index 0x30
// refreshes the DDHALINFO out of them at every read.
bool Application::HalCreateDriverObject()
{
    if (!gpu_backend) return false;
    if (ddhal && ddhal->info) { ++ddhal->objects; return true; }
    if (!ddhal) ddhal = new DirectDrawHal;
    auto &h = *ddhal;
    // The video memory and the tables of the driver belong to the display
    // driver, not to a process. Under Win98 they lie in the shared arena (the
    // card's aperture and the driver's data), and DDRAW keeps pointers to
    // them in its driver object, which lives in its shared heap and outlasts
    // the process that made it. DDHELP cleans up after a process that ended
    // with its objects alive and calls D3DIM!Direct3D_HALCleanUp with the
    // D3D callback table of that object; a table in the private memory of
    // the dead game faulted there, the driver object stayed, and the next
    // DirectDraw program allocated from the dead game's video memory. So both are session views, the same bytes at the same
    // address in every process, made once and kept for the session.
    if (!h.heap.host)
    {
        const unsigned guest = ReserveSessionView("NEO98 DirectDraw video memory", DirectDrawHal::HeapBytes, true);
        unsigned char *host = guest && CommitSessionView(guest >> 12, DirectDrawHal::HeapBytes >> 12)
                                  ? SessionBytes(guest, DirectDrawHal::HeapBytes) : nullptr;
        if (!host)
        {
            DriverTrace("DDHAL video memory lease failed", DirectDrawHal::HeapBytes);
            return false;
        }
        h.heap = {guest, DirectDrawHal::HeapBytes, host, nullptr, nullptr};
    }
    unsigned count = 0;
    Modes::Table(count);
    h.mode_count = count;
    h.texture_formats = TextureFormatCount - (gpu_backend->CompressedTextures() ? 0 : CompressedFormatCount);
    const unsigned sizes[] = {H::Info::Size, H::DriverCallbacks::Size, H::SurfaceCallbacks::Size,
                              H::PaletteCallbacks::Size, H::Misc2Callbacks::Size, H::D3DCallbacks3::Size,
                              H::D3DCallbacks::Size, H::GlobalDriverData::Size, H::ExtendedCaps::Size,
                              SurfaceDescSize * TextureFormatCount, 4 * CompressedFormatCount,
                              H::PixelFormat::Size * ZFormatCount, H::ModeInfo::Size * count, H::Heap::Size};
    unsigned total = 0;
    for (unsigned size : sizes) total += (size + 15) & ~15u;
    const unsigned tables = ReserveSessionView("NEO98 DirectDraw driver tables", total);
    if (!tables || !CommitSessionView(tables >> 12, (total + 4095) >> 12))
    {
        DriverTrace("DDHAL guest blocks failed", total);
        return false;
    }
    unsigned next = tables, index = 0;
    auto take = [&]() { const unsigned at = next; next += (sizes[index++] + 15) & ~15u; return at; };
    h.info = take();
    h.driver_callbacks = take();
    h.surface_callbacks = take();
    h.palette_callbacks = take();
    h.misc2 = take();
    h.callbacks3 = take();
    h.d3d_callbacks = take();
    h.global = take();
    h.extended = take();
    h.texture_list = take();
    h.fourcc_list = take();
    h.z_list = take();
    h.modes = take();
    h.heaps = take();
    if (!h.info || !h.driver_callbacks || !h.surface_callbacks || !h.palette_callbacks || !h.misc2 ||
        !h.callbacks3 || !h.d3d_callbacks || !h.global || !h.extended || !h.texture_list || !h.z_list ||
        !h.modes || !h.heaps || !h.fourcc_list)
    {
        DriverTrace("DDHAL guest blocks failed", 0);
        h.info = 0;
        return false;
    }
    auto zero = [&](unsigned at, unsigned bytes) {
        static const unsigned char zeros[256] = {};
        while (bytes)
        {
            const unsigned n = bytes < sizeof zeros ? bytes : sizeof zeros;
            Store(at, zeros, n);
            at += n; bytes -= n;
        }
    };
    zero(h.info, H::Info::Size);
    zero(h.d3d_callbacks, H::D3DCallbacks::Size);
    zero(h.global, H::GlobalDriverData::Size);
    zero(h.extended, H::ExtendedCaps::Size);

    // DDHAL_DDCALLBACKS.
    zero(h.driver_callbacks, H::DriverCallbacks::Size);
    Write32(h.driver_callbacks, H::DriverCallbacks::Size);
    Write32(h.driver_callbacks + 4, H::DriverCallbacks::FlagDestroyDriver | H::DriverCallbacks::FlagSetMode |
                                        H::DriverCallbacks::FlagWaitForVerticalBlank |
                                        H::DriverCallbacks::FlagSetExclusiveMode | H::DriverCallbacks::FlagFlipToGDISurface |
                                        H::DriverCallbacks::FlagCanCreateSurface | H::DriverCallbacks::FlagCreateSurface);
    Write32(h.driver_callbacks + H::DriverCallbacks::DestroyDriver, HalGate("DestroyDriver"));
    Write32(h.driver_callbacks + H::DriverCallbacks::CanCreateSurface, HalGate("CanCreateSurface"));
    Write32(h.driver_callbacks + H::DriverCallbacks::CreateSurface, HalGate("CreateSurface"));
    Write32(h.driver_callbacks + H::DriverCallbacks::SetMode, HalGate("SetMode"));
    Write32(h.driver_callbacks + H::DriverCallbacks::WaitForVerticalBlank, HalGate("WaitForVerticalBlank"));
    Write32(h.driver_callbacks + H::DriverCallbacks::SetExclusiveMode, HalGate("SetExclusiveMode"));
    Write32(h.driver_callbacks + H::DriverCallbacks::FlipToGDISurface, HalGate("FlipToGDISurface"));
    // DDHAL_DDSURFACECALLBACKS.
    zero(h.surface_callbacks, H::SurfaceCallbacks::Size);
    Write32(h.surface_callbacks, H::SurfaceCallbacks::Size);
    Write32(h.surface_callbacks + 4, H::SurfaceCallbacks::FlagDestroySurface | H::SurfaceCallbacks::FlagFlip |
                                         H::SurfaceCallbacks::FlagLock | H::SurfaceCallbacks::FlagUnlock |
                                         H::SurfaceCallbacks::FlagGetBltStatus |
                                         H::SurfaceCallbacks::FlagGetFlipStatus | H::SurfaceCallbacks::FlagAddAttachedSurface |
                                         H::SurfaceCallbacks::FlagSetClipList | H::SurfaceCallbacks::FlagBlt);
    Write32(h.surface_callbacks + H::SurfaceCallbacks::DestroySurface, HalGate("DestroySurface"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::Blt, HalGate("Blt"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::Flip, HalGate("Flip"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::Lock, HalGate("Lock"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::Unlock, HalGate("Unlock"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::GetBltStatus, HalGate("GetBltStatus"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::GetFlipStatus, HalGate("GetFlipStatus"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::AddAttachedSurface, HalGate("AddAttachedSurface"));
    Write32(h.surface_callbacks + H::SurfaceCallbacks::SetClipList, HalGate("SetClipList"));
    // DDHAL_DDPALETTECALLBACKS: none; the palette of the primary keeps going
    // through GDI, like on the emulation path.
    zero(h.palette_callbacks, H::PaletteCallbacks::Size);
    Write32(h.palette_callbacks, H::PaletteCallbacks::Size);
    // DDHAL_DDMISCELLANEOUS2CALLBACKS.
    zero(h.misc2, H::Misc2Callbacks::Size);
    Write32(h.misc2, H::Misc2Callbacks::Size);
    Write32(h.misc2 + 4, H::Misc2Callbacks::FlagCreateSurfaceEx | H::Misc2Callbacks::FlagGetDriverState |
                             H::Misc2Callbacks::FlagDestroyDDLocal);
    Write32(h.misc2 + H::Misc2Callbacks::CreateSurfaceEx, HalGate("CreateSurfaceEx"));
    Write32(h.misc2 + H::Misc2Callbacks::GetDriverState, HalGate("GetDriverState"));
    Write32(h.misc2 + H::Misc2Callbacks::DestroyDDLocal, HalGate("DestroyDDLocal"));
    // D3DHAL_CALLBACKS3.
    zero(h.callbacks3, H::D3DCallbacks3::Size);
    Write32(h.callbacks3, H::D3DCallbacks3::Size);
    Write32(h.callbacks3 + H::D3DCallbacks3::Flags, H::D3DCallbacks3::FlagClear2 |
                                                        H::D3DCallbacks3::FlagValidateTextureStageState |
                                                        H::D3DCallbacks3::FlagDrawPrimitives2);
    Write32(h.callbacks3 + H::D3DCallbacks3::Clear2, HalGate("Clear2"));
    Write32(h.callbacks3 + H::D3DCallbacks3::ValidateTextureStageState, HalGate("ValidateTextureStageState"));
    Write32(h.callbacks3 + H::D3DCallbacks3::DrawPrimitives2, HalGate("DrawPrimitives2"));
    // D3DHAL_CALLBACKS: the context entries; everything of the execute buffer
    // model stays empty, this is a DrawPrimitives2 driver. Legacy runtimes
    // still need texture handles for their translated execute streams.
    Write32(h.d3d_callbacks, H::D3DCallbacks::Size);
    Write32(h.d3d_callbacks + H::D3DCallbacks::ContextCreate, HalGate("ContextCreate"));
    Write32(h.d3d_callbacks + H::D3DCallbacks::ContextDestroy, HalGate("ContextDestroy"));
    Write32(h.d3d_callbacks + H::D3DCallbacks::ContextDestroyAll, HalGate("ContextDestroyAll"));
    Write32(h.d3d_callbacks + H::D3DCallbacks::SceneCapture, HalGate("SceneCapture"));
    Write32(h.d3d_callbacks + H::D3DCallbacks::TextureCreate, HalGate("TextureCreate"));
    Write32(h.d3d_callbacks + H::D3DCallbacks::TextureDestroy, HalGate("TextureDestroy"));
    // The texture formats and the Z formats.
    for (unsigned i = 0; i < CompressedFormatCount; ++i)
        Write32(h.fourcc_list + i * 4, texture_formats[TextureFormatCount - CompressedFormatCount + i].fourcc);
    // HKLM\Software\NEO98\BumpMapping: "0" (or a DWORD 0) takes bump mapping
    // from the abilities of the card (docs/DIRECTX-VERSIONS.md). Read here,
    // because the tables are made once and serve every program of the session.
    {
        Registry::Store &store = Registry::System();
        unsigned neo = Registry::Missing;
        bool created = false;
        const Registry::Value *value = nullptr;
        h.bump_mapping = !(!store.Open(store.roots[2], "Software\\NEO98", false, neo, created) &&
                           !store.Query(neo, "BumpMapping", value) && value && value->data && value->size &&
                           ((value->type == 1 && value->data[0] == '0') ||
                            ((value->type == 3 || value->type == 4) && !value->data[0])));
    }
    HalFillTables();
    // The mode list, the same linear modes the display offers.
    for (unsigned i = 0; i < count; ++i)
    {
        int width = 0, height = 0, depth = 0;
        User::ScreenModeAt(i, width, height, depth);
        const unsigned m = h.modes + i * H::ModeInfo::Size;
        Format f;
        DisplayFormat(depth, f);
        Write32(m + H::ModeInfo::Width, unsigned(width));
        Write32(m + H::ModeInfo::Height, unsigned(height));
        Write32(m + H::ModeInfo::Pitch, unsigned(Modes::Stride(width, depth)));
        Write32(m + H::ModeInfo::BPP, unsigned(depth));
        Write32(m + H::ModeInfo::Flags, depth == 8 ? H::ModeInfo::Palettized : 0);
        Write32(m + H::ModeInfo::RMask, f.r);
        Write32(m + H::ModeInfo::GMask, f.g);
        Write32(m + H::ModeInfo::BMask, f.b);
        Write32(m + H::ModeInfo::AMask, 0);
    }
    // The one linear heap: all of the lease.
    Write32(h.heaps + H::Heap::Flags, H::Heap::Linear);
    Write32(h.heaps + H::Heap::Start, h.heap.guest);
    Write32(h.heaps + H::Heap::End, h.heap.guest + h.heap.bytes - 1);
    Write32(h.heaps + H::Heap::Caps, 0);
    Write32(h.heaps + H::Heap::CapsAlt, 0);
    Write32(h.heaps + H::Heap::HeapPointer, 0);
    h.driver_info_gate = HalGate("GetDriverInfo");
    // The far pointers DDRAW maps back with MapSLFix (DDRAW 0x1cc54).
    h.far_driver_callbacks = SegmentMap(h.driver_callbacks);
    h.far_surface_callbacks = SegmentMap(h.surface_callbacks);
    h.far_palette_callbacks = SegmentMap(h.palette_callbacks);
    h.far_modes = SegmentMap(h.modes);
    h.far_fourcc = SegmentMap(h.fourcc_list);
    h.far_heaps = SegmentMap(h.heaps);
    ++h.objects;
    DriverTrace("DDHAL driver object", h.heap.guest);
    return true;
}

// The DDHALINFO as it stands now: the display mode may have changed since the
// last read, and DDRAW re-reads it after every SetMode.
bool Application::HalRefreshInfo()
{
    if (!ddhal || !ddhal->info) return false;
    auto &h = *ddhal;
    InstallScreenLease();
    if (!User::ScreenGuestAddress())
    {
        // The screen surface has no guest address until a lease is installed;
        // the primary surface needs one.
        int width = 0, height = 0, depth = 0;
        User::ScreenMode(width, height, depth);
        User::SetScreenMode(width, height, depth);
        if (!User::ScreenGuestAddress()) return false;
    }
    int width = 0, height = 0, depth = 0;
    User::ScreenMode(width, height, depth);
    const unsigned i = h.info;
    Write32(i, H::Info::Size);
    Write32(i + H::Info::Callbacks, h.far_driver_callbacks);
    Write32(i + H::Info::SurfaceCallbacks, h.far_surface_callbacks);
    Write32(i + H::Info::PaletteCallbacks, h.far_palette_callbacks);
    const unsigned v = i + H::Info::VidMem;
    Write32(v + H::VidMemInfo::Primary, User::ScreenGuestAddress());
    Write32(v + H::VidMemInfo::Flags, 0);
    Write32(v + H::VidMemInfo::DisplayWidth, unsigned(width));
    Write32(v + H::VidMemInfo::DisplayHeight, unsigned(height));
    Write32(v + H::VidMemInfo::DisplayPitch, unsigned(User::ScreenStride()));
    {
        Format f;
        DisplayFormat(depth, f);
        unsigned char pf[H::PixelFormat::Size];
        PutFormat(pf, f);
        Store(v + H::VidMemInfo::DisplayFormat, pf, sizeof pf);
    }
    Write32(v + H::VidMemInfo::OffscreenAlign, 16);
    Write32(v + H::VidMemInfo::OverlayAlign, 16);
    Write32(v + H::VidMemInfo::TextureAlign, 16);
    Write32(v + H::VidMemInfo::ZBufferAlign, 16);
    Write32(v + H::VidMemInfo::AlphaAlign, 16);
    Write32(v + H::VidMemInfo::HeapCount, 1);
    Write32(v + H::VidMemInfo::Heaps, h.far_heaps);
    // DDCORECAPS.
    const unsigned c = i + H::Info::Caps;
    Write32(c, H::Caps::Size);
    // Advertising DDCAPS_BLT makes the driver responsible for video-memory
    // blits and surface allocation. Supply CanCreateSurface and CreateSurface
    // with HalBlt, since DDRAW then rejects surfaces the driver cannot
    // allocate.
    const unsigned blt_caps = H::DDCAPS_BLT | H::DDCAPS_BLTCOLORFILL | H::DDCAPS_BLTDEPTHFILL | H::DDCAPS_BLTSTRETCH |
                              H::DDCAPS_COLORKEY;
    const unsigned fx_caps = H::DDFXCAPS_BLTMIRRORLEFTRIGHT | H::DDFXCAPS_BLTMIRRORUPDOWN | H::DDFXCAPS_BLTSHRINKX |
                             H::DDFXCAPS_BLTSHRINKXN | H::DDFXCAPS_BLTSHRINKY | H::DDFXCAPS_BLTSHRINKYN |
                             H::DDFXCAPS_BLTSTRETCHX | H::DDFXCAPS_BLTSTRETCHXN | H::DDFXCAPS_BLTSTRETCHY |
                             H::DDFXCAPS_BLTSTRETCHYN;
    const unsigned ckey_caps = H::DDCKEYCAPS_SRCBLT | H::DDCKEYCAPS_DESTBLT;
    Write32(c + H::Caps::DwCaps, H::DDCAPS_3D | H::DDCAPS_GDI | blt_caps | H::DDCAPS_CANBLTSYSMEM);
    Write32(c + H::Caps::CKeyCaps, ckey_caps);
    Write32(c + H::Caps::FXCaps, fx_caps);
    {
        // SRCCOPY, BLACKNESS and WHITENESS, one bit per raster operation
        // code (the high word of the ROP).
        unsigned rops[8] = {};
        const unsigned codes[3] = {0xcc, 0x00, 0xff};
        for (unsigned code : codes) rops[code / 32] |= 1u << (code % 32);
        for (unsigned k = 0; k < 8; ++k) Write32(c + H::Caps::Rops + k * 4, rops[k]);
        // System memory to video memory and back: the same blitter.
        const unsigned both[2] = {H::Caps::SVBCaps, H::Caps::VSBCaps};
        for (unsigned block : both)
        {
            Write32(c + block, blt_caps);
            Write32(c + block + H::Caps::BltCKeyCaps, ckey_caps);
            Write32(c + block + H::Caps::BltFXCaps, fx_caps);
            for (unsigned k = 0; k < 8; ++k) Write32(c + block + H::Caps::BltRops + k * 4, rops[k]);
        }
    }
    // Direct3D into a window (a back buffer blitted into the clipped primary)
    // is real here. DDCAPS2_FLIPNOVSYNC is not reported: every flip waits
    // for the retrace (HalFlip).
    Write32(c + H::Caps::Caps2, H::DDCAPS2_WIDESURFACES | H::DDCAPS2_CANRENDERWINDOWED | H::DDCAPS2_PRIMARYGAMMA);
    Write32(c + H::Caps::ZBufferBitDepths, H::DDBD_16 | H::DDBD_32);
    Write32(c + H::Caps::VidMemTotal, h.heap.bytes);
    Write32(c + H::Caps::VidMemFree, h.heap.bytes);
    Write32(c + H::Caps::SurfaceCaps, H::DDSCAPS_3DDEVICE | H::DDSCAPS_BACKBUFFER | H::DDSCAPS_FLIP |
                                          H::DDSCAPS_FRONTBUFFER | H::DDSCAPS_OFFSCREENPLAIN |
                                          H::DDSCAPS_PRIMARYSURFACE | H::DDSCAPS_TEXTURE | H::DDSCAPS_ZBUFFER |
                                          H::DDSCAPS_MIPMAP | H::DDSCAPS_VIDEOMEMORY | H::DDSCAPS_LOCALVIDMEM);
    Write32(i + H::Info::MonitorFrequency, RefreshHertz());
    Write32(i + H::Info::GetDriverInfo, h.driver_info_gate);
    unsigned mode_index = 0;
    for (unsigned m = 0; m < h.mode_count; ++m)
    {
        int w = 0, hh = 0, d = 0;
        if (User::ScreenModeAt(m, w, hh, d) && w == width && hh == height && d == depth) mode_index = m;
    }
    Write32(i + H::Info::ModeIndex, mode_index);
    // The FourCC codes, a far pointer like the mode list (DDRAW 0x1cc54 maps
    // lpdwFourCC with MapSLFix); their count is in the DDCORECAPS.
    const bool compressed = gpu_backend->CompressedTextures();
    Write32(i + H::Info::FourCC, compressed ? h.far_fourcc : 0);
    Write32(c + H::Caps::NumFourCC, compressed ? CompressedFormatCount : 0);
    Write32(i + H::Info::ModeCount, h.mode_count);
    Write32(i + H::Info::ModeInfo, h.far_modes);
    Write32(i + H::Info::Flags, H::Info::FlagsValue | (gpu_backend->DriverModel8() ? H::Info::GetDriverInfo2 : 0));
    Write32(i + H::Info::PDevice, 0);
    Write32(i + H::Info::Instance, 1);
    Write32(i + H::Info::D3DGlobalDriverData, h.global);
    Write32(i + H::Info::D3DCallbacks, h.d3d_callbacks);
    Write32(i + H::Info::ExeBufCallbacks, 0);
    return true;
}

// The DDHAL commands inside DCICOMMAND, DDRAW 0x1d721..0x1d8ea. The answer is
// the escape result: positive for served, -1 for refused.
unsigned Application::DirectDrawHalCommand(unsigned command, unsigned parameter, unsigned out_bytes, unsigned out)
{
    namespace D = Win98DDrawDriver;
    (void)parameter;
    if (!gpu_backend) return ~0u;
    switch (command)
    {
    case D::DdVersionInfo:
        // DDVERSIONDATA: dwHALVersion, dwReserved1, dwReserved2.
        if (out && out_bytes >= 12 && virtual_memory.Access(out, 12, true))
        {
            Write32(out, H::HalVersion);
            Write32(out + 4, 0);
            Write32(out + 8, 0);
        }
        DriverTrace("DDVERSIONINFO", H::HalVersion);
        return 1;
    case D::DdGet32BitDriverName:
        // No separate 32-bit DLL: the 32-bit half lives in the gates.
        DriverTrace("DDGET32BITDRIVERNAME refused", 0);
        return ~0u;
    case D::DdNewCallbackFns:
        // The DDHALDDRAWFNS are for a driver that calls DDRAW16's SetInfo;
        // this driver answers index 0x30 itself.
        DriverTrace("DDNEWCALLBACKFNS", 1);
        return 1;
    case D::DdCreateDriverObject:
        if (!HalCreateDriverObject()) return ~0u;
        if (out && out_bytes >= 4 && virtual_memory.Access(out, 4, true)) Write32(out, 1);
        return 1;
    default:
        return ~0u;
    }
}

// DDRAW16 index 0x30, DDRAW 0x1cc45: the driver's DDHALINFO into DDRAW's
// buffer. 0x1cc97 checks the size field afterwards.
// The driver object belongs to the display driver, one for the session: under
// Win98 the driver hands its DDHALINFO to DDRAW16 once and every process reads
// the same. DDHELP never asks for a driver object of its own, but it is the
// process that sets the mode back after a game died in its mode, and DDRAW
// reads the DDHALINFO again there. Without the HAL in that process DDRAW
// rebuilt the shared driver object for a display without a HAL, and the
// primary surface of every other running program stayed lost for good
// (Restore answered DDERR_WRONGMODE). So a process without the record
// takes the session's, if the session has one.
unsigned Application::DirectDrawHalInfo(unsigned buffer)
{
    if (!buffer) return 0;
    if ((!ddhal || !ddhal->info) && FindSessionName(Win98SessionArena::KindView, "NEO98 DirectDraw driver tables") &&
        !HalCreateDriverObject())
        return 0;
    if (!HalRefreshInfo()) return 0;
    unsigned char block[H::Info::Size];
    if (!Read(ddhal->info, block, sizeof block) || !Store(buffer, block, sizeof block)) return 0;
    DriverTrace("DDHALINFO read", buffer);
    return 1;
}

// DDRAW16 index 0x31: the DDHALDDRAWFNS for a 16-bit driver. Nothing here
// calls them, so they stay empty.
unsigned Application::DirectDrawHalFns(unsigned buffer)
{
    if (buffer && virtual_memory.Access(buffer, 16, true))
    {
        Write32(buffer, 16);
        Write32(buffer + 4, 0);
        Write32(buffer + 8, 0);
        Write32(buffer + 12, 0);
    }
    return 0;
}

// Everything the rasterizer keeps for this driver's memory and for the screen
// goes: the process ends, the driver object goes, or the mode changes.
void Application::HalReleaseAll()
{
    if (!gpu_backend || !ddhal) return;
    if (ddhal->heap.host) gpu_backend->Release(ddhal->heap.host, ddhal->heap.bytes);
    if (User::ScreenBits()) gpu_backend->Release(User::ScreenBits(), User::ScreenBytes());
}

// A saved state carries the bytes of every surface, and the rasterizer may
// hold a newer picture for them than the bytes do (it writes back when the
// CPU reads, HalSync): the picture of each surface this driver knows goes
// into its bytes. The rasterizer keeps what it has. src/x86_state_machine.cpp.
void Application::HalSyncAll()
{
    if (!gpu_backend || !ddhal) return;
    gpu_backend->Flush();
    for (unsigned i = 0; i < ddhal->surface_count; ++i)
    {
        Gpu::Surface view;
        if (ddhal->surfaces[i].lcl && HalSurfaceView(ddhal->surfaces[i].lcl, view) && view.bits)
            gpu_backend->Sync(view, false);
    }
    HalSync(User::ScreenBits(), false);
}

void Application::FreeDirectDrawHal()
{
    if (!ddhal) return;
    HalReleaseAll();
    if (gpu_backend)
        for (unsigned i = 0; i < ddhal->surface_count; ++i)
            gpu_backend->Forget(process_id, ddhal->surfaces[i].handle);
    User::SettleScanout();
    // The video memory is the session's (HalCreateDriverObject); it stays.
    ddhal->heap = {};
    delete ddhal;
    ddhal = nullptr;
}

unsigned Application::HalFlip(unsigned data)
{
    const unsigned target = Read32(data + H::Data::FlipTarget);
    Gpu::Surface view;
    if (!HalSurfaceView(target, view))
    {
        Write32(data + H::Data::FlipResult, H::DDERR_GENERIC);
        return H::DriverHandled;
    }
    // A GPU presenter reads the resident image. Other hosts first need the
    // picture in guest memory for their CPU compositor.
    if (view.bits == User::ScreenBits()) User::ResetScanout();
    else User::SetScanout(view.bits, view.pitch);
    if (!User::DeferScreenRead()) HalSync(view.bits, false);
    User::ScreenChanged();
    CountHalPresent();
    if (log && trace_calls)
    {
        char text[160];
        const unsigned char *p = view.bits + (view.height / 2) * view.pitch + (view.width / 2) * (view.bit_count / 8);
        snprintf(text, sizeof text, "DDHAL flip target=%08x bits=%p pitch=%d centre=%02x%02x%02x%02x corner=%02x%02x%02x%02x screen=%d",
                 target, (void *)view.bits, view.pitch, p[0], p[1], p[2], p[3], view.bits[0], view.bits[1], view.bits[2], view.bits[3],
                 view.bits == User::ScreenBits());
        log(text);
    }
    // One flip per refresh period: a program that flips as fast as it can
    // waits for the retrace, the way a card holds the flip until the vertical
    // blank. The clock is the one of the display (PaceFrame).
    // DDFLIP_NOVSYNC (8) asks for the flip at once, and a program may pass it
    // without looking at the caps: Expendable does, and its menu counts a
    // thousand frames until its demo begins, which were one second here and
    // about ten on a machine of its time. The flag is not honoured, like on
    // a card whose driver does not report DDCAPS2_FLIPNOVSYNC.
    PaceFrame();
    Write32(data + H::Data::FlipResult, H::DD_OK);
    return H::DriverHandled;
}

// The Lock callback. DDRAW's lock path (0x1835c) keeps the surface only when
// the driver has a Lock entry and reads that slot either way, so a
// driver with video memory surfaces has to have one; the bytes themselves are
// at fpVidMem and DDRAW hands that pointer out, hence DDHAL_DRIVER_NOTHANDLED.
// What the driver does learn here is how much of which surface the caller is
// about to write, and that is what paces the frames below.
unsigned Application::HalLock(unsigned data)
{
    namespace D = H::Data;
    const unsigned lcl = Read32(data + D::Surface);
    Gpu::Surface view;
    const bool ok = HalSurfaceView(lcl, view);
    // A Lock of the surface the screen is, GetDC on it included, holds the
    // screen's pixels until Unlock: other threads' drawing on the screen
    // waits for it (src/x86_screen_lock.cpp). A new Lock first lets the
    // threads draw that the last Unlock handed the screen to, the way the
    // Win16Mutex goes to its waiters before DDRAW gets it back; it does so
    // before this callback changes anything, so Dispatch can enter it again.
    const bool screen = ok && view.bits && (view.bits == User::ScreenBits() || view.bits == User::ScanoutBits());
    if (screen)
    {
        const unsigned thread = ThreadId();
        if (!User::ScreenHeldBy(thread) && User::ScreenGrantsPending(thread))
        {
            threads[current_thread].block = 18;
            waiting = true;
            return 0;
        }
        User::LockScreen(process_id, thread);
    }
    // Whatever the caller writes through the pointer is new to the
    // rasterizer; GetDC locks through here as well.
    if (auto *s = HalSurfaceByLcl(lcl)) ++s->generation;
    // DDLOCK_READONLY (10h) promises no write; anything else may write.
    if (ok) HalSync(view.bits, !(Read32(data + D::LockFlags) & 0x10));
    // A frame is a lock that covers at least half of the surface the monitor
    // is reading; a sprite or a dirty rectangle is not. This is the rule of
    // DciBeginAccess on the emulation path, with the lock rectangle of
    // DDHAL_LOCKDATA in place of the DCI rectangle.
    ddhal->frame_lock = false;
    if (ok && view.bits == User::ScanoutBits() && view.width > 0 && view.height > 0)
    {
        long long covered = (long long)view.width * view.height;
        if (Read32(data + D::LockHasRect))
        {
            const int left = int(Read32(data + D::LockArea)), top = int(Read32(data + D::LockArea + 4));
            const int right = int(Read32(data + D::LockArea + 8)), bottom = int(Read32(data + D::LockArea + 12));
            covered = (long long)(right - left) * (bottom - top);
        }
        ddhal->frame_lock = covered * 2 >= (long long)view.width * view.height;
    }
    if (log && trace_calls)
    {
        char text[200];
        snprintf(text, sizeof text, "DDHAL lock lcl=%08x bits=%p pitch=%d screen=%d ok=%d rect=%u frame=%d", lcl,
                 (void *)view.bits, view.pitch, view.bits == User::ScreenBits(), ok ? 1 : 0, Read32(data + D::LockHasRect),
                 ddhal->frame_lock ? 1 : 0);
        log(text);
    }
    Write32(data + D::LockResult, H::DD_OK);
    return H::DriverNotHandled;
}

// The Unlock callback. The HEL wrote through the pointer of the lock; if those
// bytes are the ones the monitor shows, the host image follows them now, the
// way DCIEndAccess publishes on the emulation path, and a whole frame waits
// for the rest of the refresh period like a flip does.
unsigned Application::HalUnlock(unsigned data)
{
    namespace D = H::Data;
    const unsigned lcl = Read32(data + D::Surface);
    if (auto *s = HalSurfaceByLcl(lcl)) ++s->generation;
    Gpu::Surface view;
    const bool viewed = HalSurfaceView(lcl, view);
    const bool visible = viewed && view.bits == User::ScanoutBits();
    // The end of the Lock of HalLock: the threads that wait for the screen
    // draw now (src/user_screen.inc, UnlockScreen).
    if (viewed && view.bits && (view.bits == User::ScreenBits() || view.bits == User::ScanoutBits()))
        User::UnlockScreen(process_id, ThreadId());
    if (visible) User::ScreenChanged();
    Write32(data + D::SurfaceResult, H::DD_OK);
    const bool frame = ddhal->frame_lock;
    ddhal->frame_lock = false;
    if (visible && frame) PaceFrame();
    // DDHAL_DRIVER_NOTHANDLED: DDRAW finishes the unlock itself.
    return H::DriverNotHandled;
}

// The WaitForVerticalBlank callback. A driver of Windows 98 blocks here until
// the beam reaches the blank; the emulation path of DDRAW does it for itself
// by polling the input status register of the VGA at port 3DAh, which this
// port answers out of the wall clock (Application::GuestPortInput). The raster
// is the same one: RefreshHertz pictures a second with a retrace of
// RetraceMicroseconds. DDWAITVB_I_TESTVB only asks where the beam is.
unsigned Application::HalWaitForVerticalBlank(unsigned data)
{
    namespace D = H::Data;
    const unsigned flags = Read32(data + D::VBlankFlags);
    const unsigned long long period = RefreshMicroseconds();
    const unsigned long long now = Now(), phase = now % period;
    const bool in_blank = phase < RetraceMicroseconds;
    Write32(data + D::VBlankInVB, in_blank ? 1 : 0);
    // DDWAITVB_BLOCKBEGINEVENT sets the event in hEvent at the next blank
    // instead of blocking. This driver has no timer that could do that, so it
    // says so rather than answer for a thing it did not do.
    if (flags & H::Data::WaitVbBlockBeginEvent)
    {
        Write32(data + D::VBlankResult, H::DDERR_UNSUPPORTED);
        return H::DriverHandled;
    }
    Write32(data + D::VBlankResult, H::DD_OK);
    if (!(flags & H::Data::WaitVbTest))
    {
        unsigned long long deadline = 0;
        bool blank_after = in_blank;
        if (flags & H::Data::WaitVbBlockEnd)
        {
            deadline = now - phase + (in_blank ? 0 : period) + RetraceMicroseconds;
            blank_after = false;
        }
        else if (flags & H::Data::WaitVbBlockBegin)
        {
            if (!in_blank) deadline = now - phase + period;
            blank_after = true;
        }
        if (deadline > now)
        {
            auto &thread = threads[current_thread];
            thread.block = 3;
            thread.deadline = deadline;
            Suspend(Idle);
        }
        Write32(data + D::VBlankInVB, blank_after ? 1 : 0);
    }
    return H::DriverHandled;
}

unsigned Application::HalSetMode(unsigned data)
{
    const unsigned index = Read32(data + H::Data::ModeIndex);
    int width = 0, height = 0, depth = 0;
    unsigned result = H::DDERR_UNSUPPORTEDMODE;
    if (User::ScreenModeAt(index, width, height, depth))
    {
        User::ResetScanout();
        if (ApplyDisplayMode(width, height, depth, 0) == 0) result = H::DD_OK;
    }
    DriverTrace("DDHAL SetMode", index);
    Write32(data + H::Data::ModeResult, result);
    return H::DriverHandled;
}

// ---------------------------------------------------------------------------
// The gates of NEO98DD32.DLL. Every callback takes one pointer and answers
// DDHAL_DRIVER_HANDLED or DDHAL_DRIVER_NOTHANDLED, with the HRESULT inside
// the block.
unsigned Application::DisplayDriverApi(ApiName name, const unsigned *a)
{
    namespace D = H::Data;
    const unsigned data = a[0];
    if (!gpu_backend || !data)
        return H::DriverNotHandled;
    // DDRAW's session-wide driver can outlive the process that created it.
    // A later process calls its cached HAL callbacks without requesting a
    // new driver object or DDHALINFO first. Attach this caller to the existing
    // session tables and video memory before serving those callbacks.
    if (!ddhal && (!FindSessionName(Win98SessionArena::KindView, "NEO98 DirectDraw driver tables") ||
                   !HalCreateDriverObject()))
        return H::DriverNotHandled;
    switch (name.id)
    {
    API_CASE("GetDriverInfo") return HalGetDriverInfo(data);
    API_CASE("DestroyDriver")
        Write32(data + D::DestroyDriverResult, H::DD_OK);
        if (ddhal->objects) --ddhal->objects;
        if (!ddhal->objects)
        {
            HalReleaseAll();
            for (auto &c : ddhal->contexts) c.used = false;
            HalContextsEnded();
            for (unsigned i = 0; i < ddhal->surface_count; ++i) gpu_backend->Forget(process_id, ddhal->surfaces[i].handle);
            ddhal->surface_count = 0;
            User::SettleScanout();
        }
        DriverTrace("DDHAL DestroyDriver", ddhal->objects);
        return H::DriverHandled;
    API_CASE("CanCreateSurface") return HalCanCreateSurface(data);
    API_CASE("Blt") return HalBlt(data);
    API_CASE("CreateSurface") return HalCreateSurface(data);
    API_CASE("SetMode") return HalSetMode(data);
    API_CASE("WaitForVerticalBlank") return HalWaitForVerticalBlank(data);
    API_CASE("SetExclusiveMode")
        // DDHAL_SETEXCLUSIVEMODEDATA::dwEnterExcl reports entry to or exit
        // from exclusive mode. Forward it to USER screen state.
        User::SetExclusiveMode(Read32(data + D::ExclusiveEnter) != 0);
        DriverTrace("DDHAL SetExclusiveMode", Read32(data + D::ExclusiveEnter));
        Write32(data + D::ExclusiveResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("FlipToGDISurface")
        // DDRAW 2e949 requests leaving GDI before the first surface Flip.
        // HANDLED exits Flip without rotating the surface memory.
        // Let DDRAW continue to HalFlip and its normal pointer rotation.
        if (!Read32(data + D::ToGdi)) return H::DriverNotHandled;
        User::ResetScanout();
        User::ScreenChanged();
        Write32(data + D::ToGdiResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("DestroySurface")
    {
        // A surface of the DirectX 8 runtime comes with a fresh LCL; its
        // record is the copy that carries its handle.
        const unsigned lcl = Read32(data + D::Surface);
        HalSurface *copy = nullptr;
        if (!HalSurfaceByLcl(lcl) && HalTransientSurface(lcl))
        {
            const unsigned more = Read32(lcl + H::SurfaceLocal::More);
            copy = more ? HalShadowByHandle(Read32(more + H::SurfaceMore::Handle)) : nullptr;
        }
        HalForgetSurface(copy ? copy->lcl : lcl);
        Write32(data + D::SurfaceResult, H::DD_OK);
        // DDRAW cut the block out of the heap (HalCreateSurface), and it puts
        // the block back only when the driver leaves the call to it.
        return H::DriverNotHandled;
    }
    API_CASE("Flip") return HalFlip(data);
    API_CASE("Lock") return HalLock(data);
    API_CASE("Unlock") return HalUnlock(data);
    API_CASE("GetBltStatus")
    API_CASE("GetFlipStatus")
        Write32(data + D::StatusResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("AddAttachedSurface")
        Write32(data + D::AttachedResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("SetClipList")
        Write32(data + D::ClipListResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("CreateSurfaceEx")
    {
        // A system memory surface has no DestroySurface; DDRAW says it is
        // going with a CreateSurfaceEx whose fpVidMem is zero (DDK). The
        // record goes then, before its LCL memory serves another surface: a
        // Blitz3D game destroyed a vertex buffer this way, and its LCL came
        // back sixteen bytes lower as a texture that drew white.
        const unsigned lcl = Read32(data + D::CreateExSurface);
        const unsigned gbl = lcl ? Read32(lcl + H::SurfaceLocal::Global) : 0;
        // A handle names one surface: a record that still carries the handle
        // CreateSurfaceEx now gives another surface is left over from a
        // surface that went without telling the driver (Kroko-Mania drops its
        // first Direct3D 8 device, and the runtime hands its handles to the
        // flip chain of the next one).
        const unsigned more = lcl ? Read32(lcl + H::SurfaceLocal::More) : 0;
        if (gbl && Read32(gbl + H::SurfaceGlobal::VidMem) && more)
            HalEvictHandle(Read32(more + H::SurfaceMore::Handle), lcl);
        if (HalTransientSurface(lcl)) HalRegisterShadow(lcl, Read32(data + D::CreateExLocal), 0);
        else if (gbl && !Read32(gbl + H::SurfaceGlobal::VidMem)) HalForgetSurface(lcl);
        else HalRegisterSurface(lcl, Read32(data + D::CreateExLocal), 0);
        Write32(data + D::CreateExResult, H::DD_OK);
        return H::DriverHandled;
    }
    API_CASE("GetDriverState")
        Write32(data + D::DriverStateResult, H::DDERR_UNSUPPORTED);
        return H::DriverNotHandled;
    API_CASE("DestroyDDLocal")
    {
        const unsigned local = Read32(data + D::DestroyLocal);
        for (unsigned i = 0; i < ddhal->surface_count;)
            if (ddhal->surfaces[i].local == local) { gpu_backend->Forget(process_id, ddhal->surfaces[i].handle); ddhal->surfaces[i] = ddhal->surfaces[--ddhal->surface_count]; }
            else ++i;
        for (auto &c : ddhal->contexts) if (c.local == local) c.used = false;
        HalContextsEnded();
        Write32(data + D::DestroyLocalResult, H::DD_OK);
        return H::DriverHandled;
    }
    API_CASE("ContextCreate") return HalContextCreate(data);
    API_CASE("ContextDestroy")
        if (auto *c = HalContextOf(Read32(data + D::DestroyContext))) c->used = false;
        HalContextsEnded();
        Write32(data + D::DestroyContextResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("ContextDestroyAll")
    {
        const unsigned pid = Read32(data + D::DestroyContext);
        for (auto &c : ddhal->contexts) if (c.pid == pid) c.used = false;
        HalContextsEnded();
        Write32(data + D::DestroyContextResult, H::DD_OK);
        return H::DriverHandled;
    }
    API_CASE("TextureCreate")
    {
        // D3DHAL_TEXTURECREATEDATA: context, surface interface, handle, result.
        auto *c = HalContextOf(Read32(data));
        const unsigned object = Read32(data + 4);
        const unsigned lcl = object ? Read32(object + 4) : 0;
        if (c && lcl && !HalSurfaceByLcl(lcl)) HalRegisterSurface(lcl, c->local, 0, false);
        auto *surface = c && lcl ? HalSurfaceByLcl(lcl) : nullptr;
        if (surface)
        {
            surface->legacy_handle = true;
            surface->handle = lcl;
            ++surface->legacy_references;
        }
        Write32(data + 8, surface ? surface->handle : 0);
        Write32(data + 12, surface ? H::DD_OK : H::DDERR_INVALIDPARAMS);
        return H::DriverHandled;
    }
    API_CASE("TextureDestroy")
    {
        // D3DHAL_TEXTUREDESTROYDATA: context, texture handle, result.
        if (auto *surface = HalSurfaceByHandle(Read32(data + 4)))
            if (surface->legacy_references && !--surface->legacy_references) HalForgetSurface(surface->lcl);
        Write32(data + 8, H::DD_OK);
        return H::DriverHandled;
    }
    API_CASE("SceneCapture")
        Write32(data + D::SceneResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("Clear2") return HalClear2(data);
    API_CASE("ValidateTextureStageState")
        Write32(data + D::ValidatePasses, 1);
        Write32(data + D::ValidateResult, H::DD_OK);
        return H::DriverHandled;
    API_CASE("DrawPrimitives2") return HalDrawPrimitives2(data);
    default:
        break;
    }
    DriverTrace("DDHAL unknown callback", name.id);
    return H::DriverNotHandled;
}
} // namespace X86
