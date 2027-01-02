// SPDX-License-Identifier: GPL-2.0-or-later
// Direct3D for one process under the original DXG.SYS: nt_direct3d.cpp.
#pragma once
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>
#include "nt_memory.h"
#include "nt_system.h"
namespace Gpu { class Backend; struct Surface; }
namespace Nt
{
class Direct3DDriver
{
  public:
    // The functions DXG.SYS calls. Each takes the address of a block.
    enum Entry : unsigned
    {
        GetDriverInfo, CanCreateSurface, CreateSurface, DestroySurface, Lock, Unlock, Blt, GetBltStatus,
        CreateSurfaceEx, GetDriverState, DestroyLocal,
        ContextCreate, ContextDestroy, ContextDestroyAll, SceneCapture, TextureCreate, TextureDestroy,
        Clear2, ValidateTextureStageState, DrawPrimitives2, Calls
    };
    // What the kernel made once for every process.
    struct Shared
    {
        unsigned gates[Calls] = {};
        unsigned screen = 0, video_bytes = 0;    // where the video memory is in the system half
        unsigned callbacks3 = 0, misc2 = 0, d3d_callbacks = 0, global = 0, extended = 0, texture_list = 0, z_list = 0, texture_formats = 0;
        std::function<void(int &, int &, int &)> mode;
        std::function<const unsigned char *()> shown;    // the first byte of the picture
        std::function<void()> changed;    // the picture on the screen was drawn on
        std::function<void(const std::string &)> log;
        bool trace = false;
    };
    Direct3DDriver(Shared &shared, SystemSpace &system, AddressSpace &memory, unsigned process);
    ~Direct3DDriver();
    Direct3DDriver(const Direct3DDriver &) = delete;
    Direct3DDriver &operator=(const Direct3DDriver &) = delete;
    unsigned Answer(Entry entry, unsigned data);
    bool Knows(unsigned surface) const { return records.contains(surface); }
    // The picture the GPU has for these bytes goes into them.
    static void Describe(unsigned *caps, unsigned &flags);    // DDNTCORECAPS and the flags of DD_HALINFO
    static unsigned FourCCs(unsigned *codes);    // at most five
    static Gpu::Backend *gpu_backend;

  private:
    struct DirectDrawHal;
#include "../direct3d_hal_members.inc"
    // What direct3d_hal.inc wants of its class.
    struct Guest
    {
        Direct3DDriver &driver;
        bool Access(unsigned address, unsigned bytes, bool write);
        bool Executable(unsigned) { return false; }
    } virtual_memory{*this};
    struct User
    {
        static thread_local Direct3DDriver *driver;
        static void ScreenMode(int &width, int &height, int &depth);
        static const unsigned char *ScanoutBits();
        static const unsigned *ScreenColors();
        static void ScreenChanged() { driver->shared.changed(); }
    };
    bool Read(unsigned address, void *to, unsigned bytes);
    bool Store(unsigned address, const void *from, unsigned bytes);
    unsigned Read32(unsigned address);
    bool Write32(unsigned address, unsigned value) { return Store(address, &value, 4); }
    unsigned Allocate(unsigned bytes);
    void Free(unsigned address) { system.Free(address); }
    unsigned char *HalHostPointer(unsigned address, unsigned bytes);
    void DriverTrace(const char *text, unsigned value);
    void CountHalPresent() {}
    void PaceFrame() {}    // only a flip waits for the screen
    unsigned Call(unsigned, const unsigned *, unsigned) { return 1; }    // the parser of unknown commands: not asked
    // Surfaces: the records of Windows 98 for a DD_SURFACE_LOCAL.
    struct Record { unsigned address = 0, pass = 0; };
    void Fill(unsigned surface, unsigned record);
    unsigned Import(unsigned surface, unsigned depth = 0);
    unsigned Known(unsigned surface);
    void Refresh();
    void Drop(unsigned surface);
    unsigned MakeSurfaces(unsigned data);
    Shared &shared;
    SystemSpace &system;
    AddressSpace &memory;
    unsigned process_id;
    DirectDrawHal *ddhal = nullptr;
    std::function<void(const char *)> log;
    bool trace_calls = false;
    std::unordered_map<unsigned, Record> records;
    std::unordered_map<unsigned, unsigned> chains;    // the records of the surfaces a flip can move
    unsigned pass = 0, block = 0, traced = 0;    // block: the arguments with the records in them
};
} // namespace Nt
