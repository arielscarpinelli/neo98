// SPDX-License-Identifier: GPL-2.0-or-later
// Direct3D under the original DXG.SYS, with the same rasterizer and the same
// code as the display driver of Windows 98: src/direct3d_hal.inc.
// The blocks of arguments are the same in both systems, and so are the
// commands. The surfaces are not: DXG.SYS names a DD_SURFACE_LOCAL in the
// kernel, and the shared code reads the records of DDRAW.DLL. So every surface
// gets a set of those records here, filled in again whenever it is named.
// A surface in video memory has an offset in DXG.SYS and the address in the
// system half in its record; one in system memory has the program's address.
#include "nt_direct3d.h"
#include "../direct3d_state.h"
#include "../gpu_backend.h"
#include "../win98_ddhal.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
namespace Gdi
{
struct DibLease { unsigned guest = 0, bytes = 0; unsigned char *host = nullptr; };
} // namespace Gdi
namespace Nt
{
namespace H = Win98DDHal;
Gpu::Backend *Direct3DDriver::gpu_backend = nullptr;
thread_local Direct3DDriver *Direct3DDriver::User::driver = nullptr;
#define DIRECT3D_HAL Direct3DDriver
#define DIRECT3D_GREEN_BITS 6    // of a screen of sixteen bits
#include "../direct3d_hal.inc"

namespace
{
namespace Local    // DD_SURFACE_LOCAL
{
enum : unsigned { Global = 0, Flags = 4, Caps = 8, SourceKey = 0x10, DestKey = 0x18, More = 0x20, AttachList = 0x24 };
}
namespace Global    // DD_SURFACE_GLOBAL
{
enum : unsigned { BlockSizeY = 0, BlockSizeX = 4, Memory = 8, Pitch = 0xc, Height = 0x18, Width = 0x1c, Format = 0x24 };
}
namespace More    // DD_SURFACE_MORE
{
enum : unsigned { MipMaps = 0, Caps = 0xc, Handle = 0x18 };
}
constexpr unsigned Attachments = 24, NodeBytes = 16;
constexpr unsigned GlobalAt = H::LocalBytes, MoreAt = GlobalAt + H::GlobalBytes, NodesAt = (MoreAt + H::MoreBytes + 15) & ~15u;
constexpr unsigned RecordBytes = NodesAt + Attachments * NodeBytes, BlockBytesOfCall = 0x100, UserBlock = 4;
constexpr unsigned Chain = H::DDSCAPS_PRIMARYSURFACE | H::DDSCAPS_FLIP | H::DDSCAPS_FRONTBUFFER | H::DDSCAPS_BACKBUFFER;
} // namespace

// ------------------------------------------------------ what the code needs
bool Direct3DDriver::Guest::Access(unsigned address, unsigned bytes, bool write)
{
    if (address >= 0x80000000)
        return driver.system.Host(address, bytes ? bytes : 1);
    for (unsigned long long at = address & ~0xfffu, end = (unsigned long long)address + bytes; at < end; at += 0x1000)
    {
        const unsigned rights = AddressSpace::CpuRights(driver.memory.Rights(unsigned(at)));
        if (!(rights & (write ? X86::Prot::Write : X86::Prot::Read)))
            return false;
    }
    return true;
}
void Direct3DDriver::User::ScreenMode(int &width, int &height, int &depth) { driver->shared.mode(width, height, depth); }
const unsigned char *Direct3DDriver::User::ScanoutBits() { return driver->shared.shown(); }
const unsigned *Direct3DDriver::User::ScreenColors()
{
    static const unsigned none[256] = {};    // there are no modes with a palette
    return none;
}
bool Direct3DDriver::Read(unsigned address, void *to, unsigned bytes)
{
    if (address < 0x80000000)
        return memory.Read(address, to, bytes);
    const auto *from = system.Host(address, bytes);
    if (from)
        memcpy(to, from, bytes);
    return from;
}
bool Direct3DDriver::Store(unsigned address, const void *from, unsigned bytes)
{
    if (address < 0x80000000)
        return memory.Write(address, from, bytes);
    auto *to = system.Host(address, bytes);
    if (to)
        memcpy(to, from, bytes);
    return to;
}
unsigned Direct3DDriver::Read32(unsigned address)
{
    unsigned value = 0;
    return Read(address, &value, sizeof value) ? value : 0;
}
unsigned Direct3DDriver::Allocate(unsigned bytes)
{
    const unsigned address = system.Allocate(bytes);
    if (address)
        memset(system.Host(address, bytes), 0, bytes);
    return address;
}
unsigned char *Direct3DDriver::HalHostPointer(unsigned address, unsigned bytes)
{
    const unsigned at = address - shared.screen;
    return address >= shared.screen && at < shared.video_bytes && bytes <= shared.video_bytes - at ? system.Host(shared.screen) + at : nullptr;
}
void Direct3DDriver::DriverTrace(const char *text, unsigned value)
{
    // A program that asks for something that is not there does so every frame.
    if (!shared.log || (!trace_calls && ++traced > 200))
        return;
    char line[200];
    snprintf(line, sizeof line, "%s %08x", text, value);
    shared.log(line);
}

// ------------------------------------------------------------------ surfaces
// The bytes of a block of 4 by 4 points, 0 for a surface that is not compressed.
static unsigned CompressedBlock(const unsigned *global)
{
    return global[Global::Format / 4 + 1] & 4 ? Direct3DState::BlockBytes(global[Global::Format / 4 + 2]) : 0;    // DDPF_FOURCC
}
void Direct3DDriver::Fill(unsigned surface, unsigned record)
{
    unsigned local[0x2c / 4] = {}, global[0x44 / 4] = {}, more[0x1c / 4] = {};
    Read(surface, local, sizeof local);
    Read(local[Local::Global / 4], global, sizeof global);
    if (local[Local::More / 4])
        Read(local[Local::More / 4], more, sizeof more);
    const unsigned caps = local[Local::Caps / 4], extra = record + MoreAt, body = record + GlobalAt;
    unsigned place = global[Global::Memory / 4];
    if (!(caps & H::DDSCAPS_SYSTEMMEMORY) && place < shared.video_bytes)
        place += shared.screen;
    if (trace_calls)
    {
        char line[200];
        snprintf(line, sizeof line, "surface %08x handle %u flags %08x caps %08x %08x memory %08x pitch %u, %u by %u, format %08x %08x %u bits", surface,
                 more[More::Handle / 4], local[Local::Flags / 4], caps, more[More::Caps / 4], global[Global::Memory / 4], global[Global::Pitch / 4],
                 global[Global::Width / 4], global[Global::Height / 4], global[Global::Format / 4 + 1], global[Global::Format / 4 + 2],
                 global[Global::Format / 4 + 3]);
        shared.log(line);
    }
    Write32(record + H::SurfaceLocal::More, extra);
    Write32(record + H::SurfaceLocal::Global, body);
    Write32(record + H::SurfaceLocal::Flags, (local[Local::Flags / 4] & ~H::SurfaceLocal::HasPixelFormat) |
                                                 (global[Global::Format / 4] ? H::SurfaceLocal::HasPixelFormat : 0));
    Write32(record + H::SurfaceLocal::Caps, caps);
    Store(record + H::SurfaceLocal::SourceColorKey, &local[Local::SourceKey / 4], 8);
    Store(record + H::SurfaceLocal::DestColorKey, &local[Local::DestKey / 4], 8);
    Write32(body + H::SurfaceGlobal::VidMem, place);
    Write32(body + H::SurfaceGlobal::Pitch, global[Global::Pitch / 4]);
    unsigned width = global[Global::Width / 4], height = global[Global::Height / 4];
    // A compressed surface in system memory is as wide as the bytes of a row of
    // blocks here, and as high as it has such rows. One in video memory counts
    // its points, as both do in Windows 98.
    if (const unsigned bytes = caps & H::DDSCAPS_SYSTEMMEMORY ? CompressedBlock(global) : 0)
        width = width / bytes * 4, height *= 4;
    Write32(body + H::SurfaceGlobal::Height, width << 16 | (height & 0xffff));
    // Compressed points have 8 bits in system memory and none in video memory;
    // with one answer for both the shared code copies between them.
    if (CompressedBlock(global))
        global[Global::Format / 4 + 3] = 0;
    Store(body + H::SurfaceGlobal::PixelFormat, &global[Global::Format / 4], H::PixelFormat::Size);
    Write32(extra, H::MoreBytes);
    Write32(extra + H::SurfaceMore::MipMapCount, more[More::MipMaps / 4]);
    Store(extra + H::SurfaceMore::CapsEx, &more[More::Caps / 4], 12);
    Write32(extra + H::SurfaceMore::Handle, more[More::Handle / 4]);
}
unsigned Direct3DDriver::Import(unsigned surface, unsigned depth)
{
    if (!surface || depth > 20)
        return 0;
    if (!depth)
        ++pass;
    Record &known = records[surface];
    if (known.pass == pass)
        return 0;    // the lists of a flip chain go round
    known.pass = pass;
    if (!known.address && !(known.address = Allocate(RecordBytes)))
        return 0;
    const unsigned record = known.address;
    Fill(surface, record);
    if (Read32(record + H::SurfaceLocal::Caps) & Chain)
        chains[surface] = record;
    else
        chains.erase(surface);
    // The shared code goes down the mip levels by the first attached mip map.
    // Here the other faces of a cube, which are mip maps too, may come before
    // the next level.
    std::vector<unsigned> others;
    for (unsigned node = Read32(surface + Local::AttachList), guard = 0; node && guard < 64; ++guard)
    {
        others.push_back(Read32(node + 4));
        node = Read32(node);
    }
    std::stable_partition(others.begin(), others.end(), [&](unsigned other) {
        const unsigned more = other ? Read32(other + Local::More) : 0;
        return more && Read32(more + More::Caps) & 0x10000;    // DDSCAPS2_MIPMAPSUBLEVEL
    });
    unsigned used = 0;
    for (const unsigned attached : others)
    {
        if (used == Attachments)
            break;
        const unsigned child = Import(attached, depth + 1);    // `known` may have moved
        if (!child)
            continue;
        const unsigned mine = record + NodesAt + used++ * NodeBytes;
        Write32(mine + H::Attach::Link, 0);
        Write32(mine + H::Attach::Surface, child);
        if (used > 1)
            Write32(mine - NodeBytes + H::Attach::Link, mine);
    }
    Write32(record + H::SurfaceLocal::AttachList, used ? record + NodesAt : 0);
    return record;
}
// The record the shared code knows the surface by: for a texture whose mip
// levels have no surfaces of their own it is a copy the code has made.
unsigned Direct3DDriver::Known(unsigned surface)
{
    const unsigned record = Import(surface);
    const unsigned handle = record ? Read32(record + MoreAt + H::SurfaceMore::Handle) : 0;
    const auto *copy = handle && !HalSurfaceByLcl(record) ? HalShadowByHandle(handle) : nullptr;
    return copy ? copy->lcl : record;
}
void Direct3DDriver::Refresh()
{
    // A flip exchanges the memory of the surfaces of a chain.
    // There can be thousands of textures beside them, and this is asked at each draw.
    for (const auto &[surface, record] : chains)
        Fill(surface, record);
}
void Direct3DDriver::Drop(unsigned surface)
{
    const auto found = records.find(surface);
    if (found == records.end())
        return;
    const unsigned record = found->second.address, handle = Read32(record + MoreAt + H::SurfaceMore::Handle);
    if (const auto *copy = handle && !HalSurfaceByLcl(record) ? HalShadowByHandle(handle) : nullptr)
        HalForgetSurface(copy->lcl);
    else
        HalForgetSurface(record);
    for (auto &context : ddhal->contexts)
    {
        if (context.target == record)
            context.target = 0;
        if (context.z == record)
            context.z = 0;
    }
    records.erase(found);
    chains.erase(surface);
    Free(record);
}
unsigned Direct3DDriver::MakeSurfaces(unsigned data)
{
    // The shared code says how large each surface is; DXG.SYS finds the place.
    const unsigned list = Read32(data + H::Data::CreateSurfaceList), count = std::min(Read32(data + H::Data::CreateSurfaceCount), 256u);
    const unsigned record = Allocate(RecordBytes), one = record + NodesAt;
    for (unsigned i = 0; record && i < count; ++i)
    {
        const unsigned surface = Read32(list + i * 4), global = surface ? Read32(surface + Local::Global) : 0;
        if (!global)
            continue;
        Fill(surface, record);
        const unsigned body = record + GlobalAt;
        Write32(body + H::SurfaceGlobal::VidMem, 0);
        Write32(one, record);
        Write32(block + H::Data::CreateSurfaceList, one);
        Write32(block + H::Data::CreateSurfaceCount, 1);
        HalCreateSurface(block);
        if (Read32(body + H::SurfaceGlobal::VidMem) != H::Data::PleaseAllocBlockSize)
            continue;
        const bool own = Read32(surface + Local::Caps) & H::DDSCAPS_SYSTEMMEMORY;
        unsigned words[0x44 / 4] = {};
        Read(global, words, sizeof words);
        // The runtime fills compressed textures itself and goes from one row of
        // blocks to the next by the pitch; Windows 98 has the size of all there.
        unsigned pitch = Read32(body + H::SurfaceGlobal::Pitch);
        if (CompressedBlock(words))
            pitch = own ? words[Global::Width / 4] : Direct3DState::BlockPitch(words[Global::Width / 4], words[Global::Format / 4 + 2]);
        Write32(global + Global::Pitch, pitch);
        Write32(global + Global::BlockSizeX, Read32(body + H::SurfaceGlobal::BlockSizeX));
        if (!own)
            Write32(global + Global::BlockSizeY, Read32(body + H::SurfaceGlobal::BlockSizeY));
        Write32(global + Global::Memory, own ? UserBlock : unsigned(H::Data::PleaseAllocBlockSize));
    }
    Free(record);
    Write32(data + H::Data::CreateSurfaceResult, H::DD_OK);
    return H::DriverNotHandled;
}

// -------------------------------------------------------------------- calls
Direct3DDriver::Direct3DDriver(Shared &shared, SystemSpace &system, AddressSpace &memory, unsigned process)
    : shared(shared), system(system), memory(memory), process_id(process), trace_calls(shared.trace)
{
    User::driver = this;
    log = [this](const char *text) { this->shared.log(text); };
    ddhal = new DirectDrawHal;
    auto &h = *ddhal;
    block = Allocate(BlockBytesOfCall);
    if (!shared.global)
    {
        shared.callbacks3 = Allocate(H::D3DCallbacks3::Size);
        shared.misc2 = Allocate(H::Misc2Callbacks::Size);
        shared.d3d_callbacks = Allocate(H::D3DCallbacks::Size);
        shared.global = Allocate(H::GlobalDriverData::Size);
        shared.extended = Allocate(H::ExtendedCaps::Size);
        shared.texture_list = Allocate(SurfaceDescSize * TextureFormatCount);
        shared.z_list = Allocate(H::PixelFormat::Size * ZFormatCount);
        h.texture_formats = TextureFormatCount - (gpu_backend->CompressedTextures() ? 0 : CompressedFormatCount);
        h.global = shared.global, h.extended = shared.extended, h.texture_list = shared.texture_list, h.z_list = shared.z_list;
        HalFillTables();
        shared.texture_formats = h.texture_formats;
        const unsigned *gates = shared.gates;
        Write32(shared.callbacks3, H::D3DCallbacks3::Size);
        Write32(shared.callbacks3 + H::D3DCallbacks3::Flags,
                H::D3DCallbacks3::FlagClear2 | H::D3DCallbacks3::FlagValidateTextureStageState | H::D3DCallbacks3::FlagDrawPrimitives2);
        Write32(shared.callbacks3 + H::D3DCallbacks3::Clear2, gates[Clear2]);
        Write32(shared.callbacks3 + H::D3DCallbacks3::ValidateTextureStageState, gates[ValidateTextureStageState]);
        Write32(shared.callbacks3 + H::D3DCallbacks3::DrawPrimitives2, gates[DrawPrimitives2]);
        Write32(shared.misc2, H::Misc2Callbacks::Size);
        Write32(shared.misc2 + 4, H::Misc2Callbacks::FlagCreateSurfaceEx | H::Misc2Callbacks::FlagGetDriverState | H::Misc2Callbacks::FlagDestroyDDLocal);
        Write32(shared.misc2 + H::Misc2Callbacks::CreateSurfaceEx, gates[CreateSurfaceEx]);
        Write32(shared.misc2 + H::Misc2Callbacks::GetDriverState, gates[GetDriverState]);
        Write32(shared.misc2 + H::Misc2Callbacks::DestroyDDLocal, gates[DestroyLocal]);
        Write32(shared.d3d_callbacks, H::D3DCallbacks::Size);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::ContextCreate, gates[ContextCreate]);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::ContextDestroy, gates[ContextDestroy]);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::ContextDestroyAll, gates[ContextDestroyAll]);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::SceneCapture, gates[SceneCapture]);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::TextureCreate, gates[TextureCreate]);
        Write32(shared.d3d_callbacks + H::D3DCallbacks::TextureDestroy, gates[TextureDestroy]);
    }
    h.callbacks3 = shared.callbacks3, h.misc2 = shared.misc2, h.d3d_callbacks = shared.d3d_callbacks;
    h.global = shared.global, h.extended = shared.extended, h.texture_list = shared.texture_list, h.z_list = shared.z_list;
    h.texture_formats = shared.texture_formats;
}
Direct3DDriver::~Direct3DDriver()
{
    User::driver = this;
    for (unsigned i = 0; i < ddhal->surface_count; ++i)
    {
        gpu_backend->Forget(process_id, ddhal->surfaces[i].handle);
        if (ddhal->surfaces[i].shadow)
            Free(ddhal->surfaces[i].shadow);
    }
    for (const auto &[surface, record] : records)
        Free(record.address);
    Free(block);
    delete ddhal;
}
// The runtimes of DirectX 8 and 9 that Windows XP takes say who they are.
bool Direct3DDriver::HalRuntime8(unsigned) { return ddhal->dx_version >= 0x800; }
// DXG.SYS has read the list long before, for every program; the runtime of
// DirectX 7 keeps the compressed formats from older devices by itself.
void Direct3DDriver::HalOfferFormats(unsigned) {}
void Direct3DDriver::Describe(unsigned *caps, unsigned &flags)
{
    namespace C = H::Caps;
    const unsigned blits = H::DDCAPS_BLT | H::DDCAPS_BLTCOLORFILL | H::DDCAPS_BLTDEPTHFILL | H::DDCAPS_BLTSTRETCH | H::DDCAPS_COLORKEY;
    const unsigned effects = H::DDFXCAPS_BLTMIRRORLEFTRIGHT | H::DDFXCAPS_BLTMIRRORUPDOWN | H::DDFXCAPS_BLTSHRINKX | H::DDFXCAPS_BLTSHRINKXN |
                             H::DDFXCAPS_BLTSHRINKY | H::DDFXCAPS_BLTSHRINKYN | H::DDFXCAPS_BLTSTRETCHX | H::DDFXCAPS_BLTSTRETCHXN |
                             H::DDFXCAPS_BLTSTRETCHY | H::DDFXCAPS_BLTSTRETCHYN;
    const unsigned keys = H::DDCKEYCAPS_SRCBLT | H::DDCKEYCAPS_DESTBLT;
    caps[C::DwCaps / 4] |= H::DDCAPS_3D | blits | H::DDCAPS_CANBLTSYSMEM;
    caps[C::CKeyCaps / 4] = keys;
    caps[C::FXCaps / 4] = effects;
    for (const unsigned code : {0xccu, 0x00u, 0xffu})    // SRCCOPY, BLACKNESS, WHITENESS
        for (const unsigned at : {unsigned(C::Rops), C::SVBCaps + C::BltRops, C::VSBCaps + C::BltRops})
            caps[at / 4 + code / 32] |= 1u << code % 32;
    for (const unsigned at : {unsigned(C::SVBCaps), unsigned(C::VSBCaps)})
    {
        caps[at / 4] = blits;
        caps[(at + C::BltCKeyCaps) / 4] = keys;
        caps[(at + C::BltFXCaps) / 4] = effects;
    }
    caps[C::ZBufferBitDepths / 4] = H::DDBD_16 | H::DDBD_32;
    caps[C::SurfaceCaps / 4] |= H::DDSCAPS_3DDEVICE | H::DDSCAPS_BACKBUFFER | H::DDSCAPS_FRONTBUFFER | H::DDSCAPS_TEXTURE |
                                H::DDSCAPS_ZBUFFER | H::DDSCAPS_MIPMAP;
    if (gpu_backend->DriverModel8())
        flags |= H::Info::GetDriverInfo2;
}
unsigned Direct3DDriver::FourCCs(unsigned *codes)
{
    if (!gpu_backend->CompressedTextures())
        return 0;
    for (unsigned i = 0; i < CompressedFormatCount; ++i)
        codes[i] = texture_formats[TextureFormatCount - CompressedFormatCount + i].fourcc;
    return CompressedFormatCount;
}
unsigned Direct3DDriver::Answer(Entry entry, unsigned data)
{
    namespace D = H::Data;
    User::driver = this;
    // The arguments with the records in the place of the surfaces.
    const auto with = [&](unsigned bytes, std::initializer_list<unsigned> surfaces, auto &&body) {
        unsigned words[BlockBytesOfCall / 4] = {}, before[BlockBytesOfCall / 4];
        Read(data, words, bytes);
        memcpy(before, words, bytes);
        for (const unsigned at : surfaces)
            words[at / 4] = Known(words[at / 4]);
        Store(block, words, bytes);
        const unsigned answer = body(block);
        Read(block, words, bytes);
        for (const unsigned at : surfaces)
            words[at / 4] = before[at / 4];
        Store(data, words, bytes);
        return answer;
    };
    const auto fine = [&](unsigned at) {
        Write32(data + at, H::DD_OK);
        return unsigned(H::DriverHandled);
    };
    switch (entry)
    {
    case GetDriverInfo:
    {
        // The device comes first here. A question of DirectX 8 and 9 has its
        // size in the question; the one outside is that of an older structure.
        const unsigned info = data + 4, size = info + H::DriverInfoData::ExpectedSize, outside = Read32(size);
        const unsigned question = Read32(info + H::DriverInfoData::Data);
        unsigned char guid[16] = {};
        Read(info + H::DriverInfoData::Guid, guid, sizeof guid);
        unsigned type = 0;
        if (question && H::SameGuid(guid, H::GetDriverInfo2Guid) && Read32(question + H::DriverInfo2::Magic) == H::DriverInfo2::MagicValue)
        {
            Write32(size, Read32(question + H::DriverInfo2::Expected));
            type = Read32(question + H::DriverInfo2::Type);
        }
        const unsigned answer = HalGetDriverInfo(info);
        // DirectX 8 and 9 look here, and not in the capabilities of DirectDraw,
        // for DDCAPS2_FLIPNOVSYNC; without it each picture waits for the blank.
        // Windows 98 does not get it: its flips always wait (HalFlip).
        if ((type == H::DriverInfo2::GetCaps8 || type == H::DriverInfo2::GetCaps9) && Read32(question + H::Caps8::DeviceType * 4) == 1)
            Write32(question + H::Caps8::Caps2 * 4, Read32(question + H::Caps8::Caps2 * 4) | 0x400000);
        Write32(size, outside);
        return answer;
    }
    case CanCreateSurface: return HalCanCreateSurface(data);
    case CreateSurface: return MakeSurfaces(data);
    case DestroySurface:
        Drop(Read32(data + D::Surface));
        Write32(data + D::SurfaceResult, H::DD_OK);
        return H::DriverNotHandled;    // DXG.SYS gives the memory back
    case Lock:
    case Unlock:
    {
        const unsigned record = Known(Read32(data + D::Surface));
        if (auto *surface = HalSurfaceByLcl(record))
            ++surface->generation;
        Gpu::Surface view;
        if (entry == Lock && HalSurfaceView(record, view))
            HalSync(view.bits, !(Read32(data + D::LockFlags) & 0x10));    // DDLOCK_READONLY
        if (entry == Lock && view.bits && view.bits == User::ScanoutBits())
            User::ScreenChanged();
        Write32(data + (entry == Lock ? D::LockResult : D::SurfaceResult), H::DD_OK);
        return H::DriverNotHandled;    // DXG.SYS works out the address
    }
    case Blt: return with(0xd8, {D::BltDest, D::BltSource}, [&](unsigned at) { return HalBlt(at); });
    case GetBltStatus: return fine(D::StatusResult);
    case CreateSurfaceEx:
    {
        const unsigned surface = Read32(data + D::CreateExSurface), record = Import(surface), local = Read32(data + D::CreateExLocal);
        if (record && !Read32(record + GlobalAt + H::SurfaceGlobal::VidMem))
            Drop(surface);    // a surface in system memory says so that it goes
        else if (record)
        {
            HalEvictHandle(Read32(record + MoreAt + H::SurfaceMore::Handle), record);
            if (Read32(record + MoreAt + H::SurfaceMore::Caps3) & H::SurfaceMore::LightweightMipMap)
                HalRegisterShadow(record, local, 0);
            else
                HalRegisterSurface(record, local, 0);
        }
        return fine(D::CreateExResult);
    }
    case GetDriverState:
        Write32(data + D::DriverStateResult, H::DDERR_UNSUPPORTED);
        return H::DriverNotHandled;
    case DestroyLocal: return fine(D::DestroyLocalResult);
    case ContextCreate: return with(0x18, {D::ContextTarget, D::ContextZ}, [&](unsigned at) { return HalContextCreate(at); });
    case ContextDestroy:
        if (auto *context = HalContextOf(Read32(data + D::DestroyContext)))
            context->used = false;
        return fine(D::DestroyContextResult);
    case ContextDestroyAll:
        for (auto &context : ddhal->contexts)
            context.used = false;
        return fine(D::DestroyContextResult);
    case SceneCapture: return fine(D::SceneResult);
    case TextureCreate:    // of runtimes before DirectX 7, which are not in the kernel
        Write32(data + 12, H::DDERR_UNSUPPORTED);
        return H::DriverHandled;
    case TextureDestroy: return fine(8);
    case Clear2:
        Refresh();
        return HalClear2(data);
    case ValidateTextureStageState:
        Write32(data + D::ValidatePasses, 1);
        return fine(D::ValidateResult);
    case DrawPrimitives2:
        Refresh();
        if (Read32(data + D::DP2Flags) & D::DP2UserMemVertices)
            return with(0x38, {D::DP2Commands}, [&](unsigned at) { return HalDrawPrimitives2(at); });
        return with(0x38, {D::DP2Commands, D::DP2Vertices}, [&](unsigned at) { return HalDrawPrimitives2(at); });
    case Calls: break;
    }
    return H::DriverNotHandled;
}
} // namespace Nt
