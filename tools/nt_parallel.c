// SPDX-License-Identifier: GPL-2.0-or-later
// Threads of one program that compute, lock, wait, and get stopped in the
// middle, and programs that compute beside each other (tools/test_nt_gui.py, in
// both modes of the kernel).
#include "nt_gui.h"
enum { Threads = 8 };
static unsigned section[6], guarded, loose, results[Threads];
static volatile unsigned counting, allocations;
static HANDLE ping, pong;
static unsigned STD Guarded(void *given)
{
    for (unsigned i = 0; i < 20000; ++i)
    {
        EnterCriticalSection(section);
        ++guarded;
        LeaveCriticalSection(section);
        __sync_fetch_and_add(&loose, 1);
    }
    return (unsigned)given;
}
static unsigned STD Work(void *given)
{
    unsigned value = (unsigned)given;
    for (unsigned i = 0; i < 150000000; ++i)
        value = value * 1664525 + 1013904223;
    results[(unsigned)given] = value;
    return 0;
}
static unsigned STD Count(void *given)
{
    for (;;)
        ++counting;
    return (unsigned)given;
}
static unsigned STD Answer(void *given)
{
    for (unsigned i = 0; i < 5000; ++i)
    {
        WaitForSingleObject(ping, 0xffffffff);
        SetEvent(pong);
    }
    return (unsigned)given;
}
// Memory that comes and goes, and code written into it, in all of them.
static unsigned STD Churn(void *given)
{
    for (unsigned i = 0; i < 300; ++i)
    {
        unsigned old, want = (unsigned)given << 16 | i;
        unsigned char *const code = VirtualAlloc(0, 0x3000, 0x3000, 4);
        void *const block = HeapAlloc(GetProcessHeap(), 0, 100 + i);
        if (!code || !block)
            return 1;
        code[0] = 0xb8;    // mov eax, want / ret
        for (int byte = 0; byte < 4; ++byte)
            code[1 + byte] = (unsigned char)(want >> 8 * byte);
        code[5] = 0xc3;
        if (!VirtualProtect(code, 0x1000, 0x20, &old) || ((unsigned(*)(void))code)() != want)
            return 2;
        HeapFree(GetProcessHeap(), 0, block);
        if (!VirtualFree(code, 0, 0x8000))
            return 3;
        __sync_fetch_and_add(&allocations, 1);
    }
    return 0;
}
static unsigned Together(unsigned(STD *body)(void *), unsigned count)
{
    HANDLE made[Threads];
    const unsigned start = GetTickCount();
    for (unsigned i = 0; i < count; ++i)
        made[i] = CreateThread(0, 0, body, (void *)i, 0, 0);
    if (WaitForMultipleObjects(count, made, 1, 60000) >= Threads)
        Check(0, L"the threads end");
    for (unsigned i = 0; i < count; ++i)
        CloseHandle(made[i]);
    return GetTickCount() - start;
}
static void Number(const WCHAR *text, unsigned value)
{
    WCHAR digits[12] = L"         \n";
    int at = 9;
    do
        digits[--at] = (WCHAR)('0' + value % 10);
    while (value /= 10);
    Say(text);
    Say(digits + at);
}
// The same work in so many programs, each with WORK behind its name.
static unsigned Programs(unsigned count)
{
    HANDLE made[4];
    const unsigned start = GetTickCount();
    for (unsigned i = 0; i < count; ++i)
    {
        WCHAR line[] = L"C:\\PARALLEL.EXE WORK";
        STARTUPINFOW startup = {sizeof startup};
        PROCESS_INFORMATION process;
        Check(CreateProcessW(0, line, 0, 0, 0, 0, 0, 0, &startup, &process), L"a program starts");
        CloseHandle(process.thread);
        made[i] = process.process;
    }
    WaitForMultipleObjects(count, made, 1, 60000);
    for (unsigned i = 0; i < count; ++i)
        CloseHandle(made[i]);
    return GetTickCount() - start;
}
void Main(void)
{
    const WCHAR *end = GetCommandLineW();
    while (*end)
        ++end;
    if (end[-1] == 'K')
    {
        Work(0);
        Work(0);
        ExitProcess(0);
    }
    unsigned system[9], code = 0;
    GetSystemInfo(system);
    const unsigned processors = system[5];
    Number(L"  processors: ", processors);
    InitializeCriticalSection(section);
    const unsigned locking = Together(Guarded, Threads);
    Check(guarded == Threads * 20000 && loose == guarded, L"a critical section and LOCK lose nothing");
    Number(L"  milliseconds for 160000 rounds of it: ", locking);
    Together(Churn, Threads);
    Check(allocations == Threads * 300, L"memory and code come and go in eight threads");
    // The same work once and four times.
    const unsigned once = Together(Work, 1), four = Together(Work, 4);
    Number(L"  milliseconds of one thread: ", once);
    Number(L"  milliseconds of four beside each other: ", four);
    const unsigned program = Programs(1), programs = Programs(4);
    Number(L"  milliseconds of one program: ", program);
    Number(L"  milliseconds of four programs: ", programs);
    Check(results[1] != results[2] && results[3], L"each has its own result");
    // Stopped in the middle of computing.
    HANDLE thread = CreateThread(0, 0, Count, 0, 0, 0);
    for (int tries = 0; !counting && tries < 1000; ++tries)
        Sleep(1);
    unsigned moved = 0;
    for (int i = 0; i < 200; ++i)
    {
        SuspendThread(thread);
        const unsigned seen = counting;
        for (volatile int wait = 0; wait < 10000; ++wait)
            ;
        moved += counting != seen;
        ResumeThread(thread);
    }
    Check(!moved, L"a suspended thread stands still");
    unsigned seen = counting;
    Sleep(50);
    Check(counting != seen, L"and goes on afterwards");
    Check(TerminateThread(thread, 77) && !WaitForSingleObject(thread, 5000) && GetExitCodeThread(thread, &code) && code == 77,
          L"a thread is ended while it computes");
    seen = counting;
    Sleep(20);
    Check(counting == seen, L"and does nothing more");
    ping = CreateEventW(0, 0, 0, 0);
    pong = CreateEventW(0, 0, 0, 0);
    thread = CreateThread(0, 0, Answer, 0, 0, 0);
    const unsigned start = GetTickCount();
    unsigned answers = 0;
    for (unsigned i = 0; i < 5000; ++i)
    {
        SetEvent(ping);
        answers += !WaitForSingleObject(pong, 5000);
    }
    Number(L"  milliseconds for 5000 times there and back: ", GetTickCount() - start);
    Check(answers == 5000, L"two threads answer each other");
    // The program ends while others still compute.
    CreateThread(0, 0, Count, 0, 0, 0);
    CreateThread(0, 0, Count, 0, 0, 0);
    Sleep(20);
    ExitProcess(0);
}
