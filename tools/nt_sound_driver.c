// SPDX-License-Identifier: GPL-2.0-or-later
// NEOSOUND.DRV: the driver of NeoXP's sound card for the original WINMM.DLL.
// The registry names it under Drivers32 (src/nt/nt_registry.cpp). It plays
// waves and notes through \\.\NeoSound (src/nt/nt_sound.cpp) and records
// nothing. A thread for each stream of waves hands played blocks back.
#include "nt_gui.h"
#pragma comment(linker, "/export:DriverProc=_DriverProc@20")
#pragma comment(linker, "/export:wodMessage=_wodMessage@20")
#pragma comment(linker, "/export:modMessage=_modMessage@20")
typedef struct { unsigned short tag, channels; unsigned rate, bytes; unsigned short align, bits; } FORMAT;
typedef struct Header { void *data; unsigned bytes, recorded, user, flags, loops; struct Header *next; unsigned reserved; } HEADER;    // WAVEHDR
typedef struct { void *data; unsigned bytes, recorded, user, flags; } NOTES;    // MIDIHDR, its first part
typedef struct { HANDLE handle; const FORMAT *format; unsigned callback, instance; } WAVEOPEN;
typedef struct { HANDLE handle; unsigned callback, instance; } MIDIOPEN;
typedef struct
{
    HANDLE device, event, thread, handle;
    unsigned callback, instance, flags, closing, waiting;
    unsigned align, rate;
    unsigned lock[6];    // a CRITICAL_SECTION
} STREAM;
enum { NoError = 0, BadDevice = 2, Allocated = 4, NoMemory = 7, NotSupported = 8, BadParameter = 11, BadFormat = 32, StillPlaying = 33 };
enum { Done = 1, Prepared = 2, InQueue = 16 };
enum { OpenWave = 1, OpenNotes, Play, Next, Pause, Restart, Reset, BreakLoop, Position, Volume, GroupVolume, Note, LongNote };

static int Ask(HANDLE device, unsigned what, const void *in, unsigned bytes, unsigned *out)
{
    unsigned returned;
    return DeviceIoControl(device, 0x80000000u | (0x800 + what) << 2, in, bytes, out, out ? 4 : 0, &returned, 0);
}
static HANDLE OpenDevice(void)
{
    return CreateFileW(L"\\\\.\\NeoSound", 0xc0000000u, 3, 0, 3, 0, 0);
}
static void Tell(const STREAM *stream, unsigned message, unsigned parameter)
{
    if (stream->callback)
        DriverCallback(stream->callback, stream->flags >> 16, stream->handle, message, stream->instance, parameter, 0);
}
// Hands back what was played. The mark is set under the lock, so that after
// Reset no block is left that somebody has taken and not marked yet.
static void HandBack(STREAM *stream)
{
    for (;;)
    {
        unsigned tag = 0;
        EnterCriticalSection(stream->lock);
        if (Ask(stream->device, Next, 0, 0, &tag) && tag)
        {
            HEADER *header = (HEADER *)tag;
            header->flags = (header->flags & ~InQueue) | Done;
            --stream->waiting;
        }
        else
            tag = 0;
        LeaveCriticalSection(stream->lock);
        if (!tag)
            return;
        Tell(stream, 0x3bd, tag);    // WOM_DONE
    }
}
static unsigned STD Worker(void *context)
{
    STREAM *stream = context;
    while (WaitForSingleObject(stream->event, 0xffffffff), !stream->closing)
        HandBack(stream);
    return 0;
}
static void Free(STREAM *stream)
{
    if (stream->thread)
        CloseHandle(stream->thread);
    if (stream->event)
        CloseHandle(stream->event);
    CloseHandle(stream->device);
    DeleteCriticalSection(stream->lock);
    HeapFree(GetProcessHeap(), 0, stream);
}
static STREAM *NewStream(void)
{
    const HANDLE device = OpenDevice();
    STREAM *stream;
    if (device == (HANDLE)-1)
        return 0;
    stream = HeapAlloc(GetProcessHeap(), 8, sizeof *stream);
    if (!stream)
    {
        CloseHandle(device);
        return 0;
    }
    stream->device = device;
    InitializeCriticalSection(stream->lock);
    return stream;
}
static void Copy(void *to, const void *from, unsigned room, unsigned bytes)
{
    memcpy(to, from, room < bytes ? room : bytes);
}
static unsigned AllVolume(unsigned group, int set, unsigned value, unsigned *out)
{
    const unsigned in[3] = {group, (unsigned)set, value};
    const HANDLE device = OpenDevice();
    unsigned now = 0;
    if (device == (HANDLE)-1)
        return BadDevice;
    Ask(device, GroupVolume, in, sizeof in, &now);
    CloseHandle(device);
    if (out)
        *out = now;
    return NoError;
}
static unsigned OpenWaves(unsigned user, const WAVEOPEN *open, unsigned flags)
{
    const FORMAT *format = open->format;
    unsigned in[5] = {format->rate, format->channels, format->bits, 0, flags & 1}, id;    // WAVE_FORMAT_QUERY
    STREAM *stream;
    if (format->tag != 1)
        return BadFormat;
    if (!(stream = NewStream()))
        return NoMemory;
    if (!in[4] && !(stream->event = CreateEventW(0, 0, 0, 0)))
        return Free(stream), NoMemory;
    in[3] = (unsigned)stream->event;
    if (!Ask(stream->device, OpenWave, in, sizeof in, 0))
        return id = GetLastError(), Free(stream), id == 50 ? BadFormat : Allocated;    // ERROR_NOT_SUPPORTED
    if (in[4])
        return Free(stream), NoError;
    stream->handle = open->handle;
    stream->callback = open->callback;
    stream->instance = open->instance;
    stream->flags = flags;
    stream->align = format->align;
    stream->rate = format->rate;
    if (!(stream->thread = CreateThread(0, 0, Worker, stream, 0, &id)))
        return Free(stream), NoMemory;
    SetThreadPriority(stream->thread, 15);    // THREAD_PRIORITY_TIME_CRITICAL
    *(STREAM **)user = stream;
    Tell(stream, 0x3bb, 0);    // WOM_OPEN
    return NoError;
}
static unsigned PlayBlock(STREAM *stream, HEADER *header)
{
    const unsigned in[5] = {(unsigned)header->data, header->bytes, (unsigned)header, header->flags, header->loops};
    int good;
    if (!(header->flags & Prepared))
        return 34;    // WAVERR_UNPREPARED
    if (header->flags & InQueue)
        return StillPlaying;
    EnterCriticalSection(stream->lock);
    header->flags = (header->flags & ~Done) | InQueue;
    good = Ask(stream->device, Play, in, sizeof in, 0);
    if (good)
        ++stream->waiting;
    else
        header->flags &= ~InQueue;
    LeaveCriticalSection(stream->lock);
    return good ? NoError : NoMemory;
}
unsigned STD wodMessage(unsigned device, unsigned message, unsigned user, unsigned first, unsigned second)
{
    STREAM *stream = (STREAM *)user;
    unsigned in[2] = {1, first}, value;
    switch (message)
    {
    case 100: case 101: case 102: case 103: return NoError;    // DRVM_INIT, EXIT, DISABLE, ENABLE
    case 3: return 1;    // WODM_GETNUMDEVS
    case 4:              // WODM_GETDEVCAPS: every format up to 44.1 kHz, volume on both sides, exact position
    {
        struct { unsigned short maker, product; unsigned version; WCHAR name[32]; unsigned formats; unsigned short channels, reserved; unsigned support; }
            caps = {1, 1, 0x501, L"NeoXP sound", 0xfff, 2, 0, 0x2c};
        Copy((void *)first, &caps, second, sizeof caps);
        return NoError;
    }
    case 5: return OpenWaves(user, (const WAVEOPEN *)first, second);
    case 6:              // WODM_CLOSE
        HandBack(stream);
        if (stream->waiting)
            return StillPlaying;
        Tell(stream, 0x3bc, 0);    // WOM_CLOSE
        stream->closing = 1;
        SetEvent(stream->event);
        WaitForSingleObject(stream->thread, 0xffffffff);
        Free(stream);
        return NoError;
    case 9: return PlayBlock(stream, (HEADER *)first);
    case 10: return Ask(stream->device, Pause, 0, 0, 0), NoError;
    case 11: return Ask(stream->device, Restart, 0, 0, 0), NoError;
    case 12:
        Ask(stream->device, Reset, 0, 0, 0);
        HandBack(stream);
        Ask(stream->device, Restart, 0, 0, 0);
        return NoError;
    case 13:             // WODM_GETPOS, in an MMTIME
    {
        unsigned *time = (unsigned *)first;
        if (second < 8 || !Ask(stream->device, Position, 0, 0, &value))
            return BadParameter;
        if (time[0] == 2)         // TIME_SAMPLES
            time[1] = value / stream->align;
        else if (time[0] == 1)    // TIME_MS; in two steps, for 64 bits need a library
            value /= stream->align, time[1] = value / stream->rate * 1000 + value % stream->rate * 1000 / stream->rate;
        else
            time[0] = 4, time[1] = value;    // TIME_BYTES
        return NoError;
    }
    case 16:             // WODM_GETVOLUME
        if (!stream)
            return AllVolume(0, 0, 0, (unsigned *)first);
        in[0] = 0;
        return Ask(stream->device, Volume, in, sizeof in, (unsigned *)first) ? NoError : BadParameter;
    case 17:
        if (!stream)
            return AllVolume(0, 1, first, 0);
        return Ask(stream->device, Volume, in, sizeof in, &value) ? NoError : BadParameter;
    case 20: return Ask(stream->device, BreakLoop, 0, 0, 0), NoError;
    }
    return NotSupported;    // WINMM prepares headers itself then
}
unsigned STD modMessage(unsigned device, unsigned message, unsigned user, unsigned first, unsigned second)
{
    STREAM *stream = (STREAM *)user;
    switch (message)
    {
    case 100: case 101: case 102: case 103: return NoError;
    case 1: return 1;    // MODM_GETNUMDEVS
    case 2:              // MODM_GETDEVCAPS: a synthesizer of square waves, 32 voices, all channels, volume on both sides
    {
        struct { unsigned short maker, product; unsigned version; WCHAR name[32]; unsigned short kind, voices, notes, channels; unsigned support; }
            caps = {1, 2, 0x501, L"NeoXP synthesizer", 3, 32, 32, 0xffff, 3};
        Copy((void *)first, &caps, second, sizeof caps);
        return NoError;
    }
    case 3:
    {
        const MIDIOPEN *open = (const MIDIOPEN *)first;
        if (!(stream = NewStream()))
            return NoMemory;
        if (!Ask(stream->device, OpenNotes, 0, 0, 0))
            return Free(stream), Allocated;
        stream->handle = open->handle;
        stream->callback = open->callback;
        stream->instance = open->instance;
        stream->flags = second;
        *(STREAM **)user = stream;
        Tell(stream, 0x3c7, 0);    // MOM_OPEN
        return NoError;
    }
    case 4:
        Tell(stream, 0x3c8, 0);    // MOM_CLOSE
        Free(stream);
        return NoError;
    case 7: return Ask(stream->device, Note, &first, 4, 0) ? NoError : BadParameter;
    case 8:
    {
        NOTES *notes = (NOTES *)first;
        const unsigned in[2] = {(unsigned)notes->data, notes->bytes};
        if (!(notes->flags & Prepared))
            return 64;    // MIDIERR_UNPREPARED
        Ask(stream->device, LongNote, in, sizeof in, 0);
        notes->flags = (notes->flags & ~4u) | Done;
        Tell(stream, 0x3c9, first);    // MOM_DONE
        return NoError;
    }
    case 9: return Ask(stream->device, Reset, 0, 0, 0), NoError;
    case 10: return AllVolume(1, 0, 0, (unsigned *)first);
    case 11: return AllVolume(1, 1, first, 0);
    }
    return NotSupported;
}
int STD DriverProc(unsigned id, HANDLE driver, unsigned message, int first, int second)
{
    return message >= 1 && message <= 8 ? 1 : DefDriverProc(id, driver, message, first, second);
}
int STD Main(HANDLE module, unsigned reason, void *reserved)
{
    if (reason == 1)
        DisableThreadLibraryCalls(module);
    return 1;
}
