// SPDX-License-Identifier: GPL-2.0-or-later
// Plays a second of 441 Hz through WINMM.DLL, block after block, and then a
// note of the synthesizer (tools/test_nt_gui.py hears it).
#include "nt_gui.h"
typedef struct { short *data; unsigned bytes, recorded, user, flags, loops; void *next; unsigned reserved; } HEADER;
static short samples[2205];
static HEADER headers[3];
static volatile unsigned opened, done, closed;
static void STD Called(HANDLE wave, unsigned message, unsigned instance, unsigned first, unsigned second)
{
    opened += message == 0x3bb && instance == 42;
    done += message == 0x3bd;
    closed += message == 0x3bc;
}
void Main(void)
{
    const struct { unsigned short tag, channels; unsigned rate, bytes; unsigned short align, bits, more; } format = {1, 1, 22050, 44100, 2, 16, 0};
    unsigned time[3] = {2}, started = 0, tries = 0, good = 1;
    HANDLE wave = 0, notes = 0;
    for (int i = 0; i < 2205; ++i)
        samples[i] = i % 50 < 25 ? 8000 : -8000;
    Check(waveOutGetNumDevs() == 1, L"there is one sound card");
    Check(!waveOutOpen(0, 0, &format, 0, 0, 1), L"it says that it plays this format");
    if (!Check(!waveOutOpen(&wave, 0, &format, (unsigned)Called, 42, 0x30000), L"and opens"))
        ExitProcess(1);
    for (int i = 0; i < 3; ++i)
    {
        headers[i].data = samples;
        headers[i].bytes = sizeof samples;
        good &= !waveOutPrepareHeader(wave, &headers[i], sizeof(HEADER));
        headers[i].flags |= 1;
    }
    // Ten blocks of 100 ms with three headers.
    for (; started < 10 && tries < 1000; ++tries)
        if (headers[started % 3].flags & 1)
            good &= !waveOutWrite(wave, &headers[started++ % 3], sizeof(HEADER));
        else
            Sleep(5);
    for (; done < 10 && tries < 1000; ++tries)
        Sleep(5);
    Check(good && started == 10 && done == 10, L"ten blocks are played and come back");
    Check(!waveOutGetPosition(wave, time, 12) && time[0] == 2 && time[1] == 22050, L"the position is a second");
    waveOutWrite(wave, &headers[0], sizeof(HEADER));
    Check(waveOutClose(wave) == 33, L"it is not closed while it plays");
    Check(!waveOutReset(wave) && done == 11 && headers[0].flags & 1, L"a reset gives the last block back");
    for (int i = 0; i < 3; ++i)
        good &= !waveOutUnprepareHeader(wave, &headers[i], sizeof(HEADER));
    Check(good && !waveOutClose(wave) && opened == 1 && closed == 1, L"it closes");
    Sleep(200);
    Check(midiOutGetNumDevs() == 1 && !midiOutOpen(&notes, 0, 0, 0, 0), L"the synthesizer opens");
    Check(!midiOutShortMsg(notes, 0x7f4590), L"it takes a note");
    Sleep(500);
    Check(!midiOutClose(notes), L"and closes");
    ExitProcess(0);
}
