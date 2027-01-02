// SPDX-License-Identifier: GPL-2.0-or-later
// A native program for NeoXP's kernel (docs/NEOXP.md, phase 1): it uses
// nothing but NTDLL.DLL. Built and run by tools/test_nt_probe.py. Every check
// prints one line; the exit status is the number of checks that failed.
typedef unsigned long u32;
typedef long long i64;
typedef unsigned short u16;
typedef void *ptr;
#define STD __stdcall
#define IMPORT __declspec(dllimport)
typedef struct { u16 length, maximum; const u16 *buffer; } Name;
typedef struct { u32 size; ptr root; Name *name; u32 flags; ptr security, quality; } Attributes;
typedef struct { u32 status, information; } Status;
typedef struct { u32 code, flags; ptr next, address; u32 count, information[15]; } Record;
typedef struct { u32 before[39], edi, esi, ebx, edx, ecx, eax, ebp, eip, cs, flags, esp, ss, rest[128]; } Context;
typedef struct { u32 words[6]; } CriticalSection;

IMPORT u32 STD NtDisplayString(Name *);
IMPORT u32 STD NtOpenProcessToken(ptr, u32, ptr *);
IMPORT u32 STD NtDuplicateToken(ptr, u32, Attributes *, u32, u32, ptr *);
IMPORT u32 STD NtQueryInformationToken(ptr, u32, ptr, u32, u32 *);
IMPORT u32 STD NtAccessCheckByType(ptr, ptr, ptr, u32, ptr, u32, u32 *, ptr, u32 *, u32 *, u32 *);
IMPORT u32 STD NtQueryInformationProcess(ptr, u32, ptr, u32, u32 *);
IMPORT u32 STD NtTerminateProcess(ptr, u32);
IMPORT u32 STD NtAllocateVirtualMemory(ptr, ptr *, u32, u32 *, u32, u32);
IMPORT u32 STD NtFreeVirtualMemory(ptr, ptr *, u32 *, u32);
IMPORT u32 STD NtProtectVirtualMemory(ptr, ptr *, u32 *, u32, u32 *);
IMPORT u32 STD NtCreateEvent(ptr *, u32, Attributes *, u32, u32);
IMPORT u32 STD NtOpenEvent(ptr *, u32, Attributes *);
IMPORT u32 STD NtSetEvent(ptr, u32 *);
IMPORT u32 STD NtCreateSemaphore(ptr *, u32, Attributes *, u32, u32);
IMPORT u32 STD NtReleaseSemaphore(ptr, u32, u32 *);
IMPORT u32 STD NtCreateMutant(ptr *, u32, Attributes *, u32);
IMPORT u32 STD NtReleaseMutant(ptr, u32 *);
IMPORT u32 STD NtWaitForSingleObject(ptr, u32, i64 *);
IMPORT u32 STD NtWaitForMultipleObjects(u32, ptr *, u32, u32, i64 *);
IMPORT u32 STD NtDelayExecution(u32, i64 *);
IMPORT u32 STD NtQuerySystemTime(i64 *);
IMPORT u32 STD NtQueueApcThread(ptr, ptr, ptr, ptr, ptr);
IMPORT u32 STD NtAlertThread(ptr);
IMPORT u32 STD NtTestAlert(void);
IMPORT u32 STD NtQueryInformationThread(ptr, u32, ptr, u32, u32 *);
IMPORT u32 STD NtCreateFile(ptr *, u32, Attributes *, Status *, i64 *, u32, u32, u32, u32, ptr, u32);
IMPORT u32 STD NtReadFile(ptr, ptr, ptr, ptr, Status *, ptr, u32, i64 *, u32 *);
IMPORT u32 STD NtWriteFile(ptr, ptr, ptr, ptr, Status *, const void *, u32, i64 *, u32 *);
IMPORT u32 STD NtQueryInformationFile(ptr, Status *, ptr, u32, u32);
IMPORT u32 STD NtSetInformationFile(ptr, Status *, ptr, u32, u32);
IMPORT u32 STD NtCreateSection(ptr *, u32, Attributes *, i64 *, u32, u32, ptr);
IMPORT u32 STD NtMapViewOfSection(ptr, ptr, ptr *, u32, u32, i64 *, u32 *, u32, u32, u32);
IMPORT u32 STD NtUnmapViewOfSection(ptr, ptr);
IMPORT u32 STD NtClose(ptr);
IMPORT u32 STD NtCreateKey(ptr *, u32, Attributes *, u32, ptr, u32, u32 *);
IMPORT u32 STD NtOpenKey(ptr *, u32, Attributes *);
IMPORT u32 STD NtSetValueKey(ptr, Name *, u32, u32, const void *, u32);
IMPORT u32 STD NtQueryValueKey(ptr, Name *, u32, ptr, u32, u32 *);
IMPORT u32 STD NtEnumerateKey(ptr, u32, u32, ptr, u32, u32 *);
IMPORT u32 STD NtDeleteKey(ptr);
IMPORT u32 STD RtlQueryRegistryValues(u32, const u16 *, ptr, ptr, ptr);
IMPORT ptr STD RtlCreateHeap(u32, ptr, u32, u32, ptr, ptr);
IMPORT ptr STD RtlDestroyHeap(ptr);
IMPORT ptr STD RtlAllocateHeap(ptr, u32, u32);
IMPORT ptr STD RtlReAllocateHeap(ptr, u32, ptr, u32);
IMPORT u32 STD RtlFreeHeap(ptr, u32, ptr);
IMPORT u32 STD RtlValidateHeap(ptr, u32, ptr);
IMPORT void STD RtlInitUnicodeString(Name *, const u16 *);
IMPORT u32 STD RtlUpcaseUnicodeString(Name *, Name *, u32);
IMPORT u32 STD RtlInitializeCriticalSection(CriticalSection *);
IMPORT u32 STD RtlEnterCriticalSection(CriticalSection *);
IMPORT u32 STD RtlLeaveCriticalSection(CriticalSection *);
IMPORT u32 STD RtlCreateUserThread(ptr, ptr, u32, u32, u32, u32, ptr, ptr, ptr *, u32 *);
IMPORT void STD RtlExitUserThread(u32);
IMPORT void STD RtlRaiseException(Record *);
IMPORT void STD RtlUnwind(ptr, ptr, Record *, ptr);
IMPORT u32 STD LdrGetDllHandle(ptr, ptr, Name *, ptr *);
IMPORT u32 __cdecl _snwprintf(u16 *, u32, const u16 *, ...);

#define SELF ((ptr)-1)
#define THREAD ((ptr)-2)
#define TEXT(x) ((const u16 *)L##x)
static u32 failures;
static void Say(const u16 *text)
{
    Name name;
    RtlInitUnicodeString(&name, text);
    NtDisplayString(&name);
}
static void Check(u32 good, const u16 *what)
{
    u16 line[160];
    line[159] = 0;
    _snwprintf(line, 159, TEXT("%ls %ls\n"), good ? TEXT("  ok  ") : TEXT("  BAD "), what);
    Say(line);
    if (!good)
        ++failures;
}
static Attributes Named(Name *name, const u16 *text)
{
    Attributes attributes = {sizeof attributes, 0, name, 0x40, 0, 0};
    RtlInitUnicodeString(name, text);
    return attributes;
}

// ------------------------------------------------------------- exceptions
static Record seen;
static u32 resume_at;
static int __cdecl Handler(Record *record, ptr frame, Context *context, ptr dispatcher)
{
    (void)frame;
    (void)dispatcher;
    if (record->flags & 6)
        return 1;    // being unwound
    seen = *record;
    if (!resume_at)
        return 0;    // ExceptionContinueExecution where it was
    context->eip = resume_at;
    return 0;
}
// Runs one faulting piece of code under Handler and goes on behind it.
#define GUARDED(body)                                                             \
    seen.code = 0;                                                                \
    __asm__ volatile("movl $1f, %0\n\tpushl %1\n\tpushl %%fs:0\n\tmovl %%esp, %%fs:0\n\t" body \
                     "\n1:\tpopl %%fs:0\n\taddl $4, %%esp"                         \
                     : "=m"(resume_at) : "r"(Handler) : "eax", "ecx", "edx", "memory", "cc")
static int __cdecl Outer(Record *record, ptr frame, Context *context, ptr dispatcher);
static u32 unwound;
static int __cdecl Inner(Record *record, ptr frame, Context *context, ptr dispatcher)
{
    (void)frame, (void)context, (void)dispatcher;
    if (record->flags & 2)
        ++unwound;
    return 1;
}
static int __cdecl Outer(Record *record, ptr frame, Context *context, ptr dispatcher)
{
    (void)dispatcher;
    if (record->flags & 6)
        return 1;
    // What a compiler's handler does: unwind what is inside, then go on.
    __asm__ volatile("pushl %%ebx\n\tpushl %%esi\n\tpushl %%edi\n\tpushl $0\n\tpushl %1\n\tpushl $1f\n\tpushl %0\n\t"
                     "call *%2\n1:\tpopl %%edi\n\tpopl %%esi\n\tpopl %%ebx"
                     : : "r"(frame), "r"(record), "r"(RtlUnwind) : "eax", "ecx", "edx", "memory", "cc");
    context->eip = resume_at;
    return 0;
}
static void Exceptions(void)
{
    Record own = {0xe0000001, 0, 0, 0, 2, {11, 22}};
    GUARDED("movl 0x44, %%eax");
    Check(seen.code == 0xc0000005 && seen.count == 2 && seen.information[0] == 0 && seen.information[1] == 0x44,
          TEXT("a read at 00000044 is an access violation"));
    GUARDED("movl $0, 0x7ffe0000");
    Check(seen.code == 0xc0000005 && seen.information[0] == 1 && seen.information[1] == 0x7ffe0000,
          TEXT("the shared data cannot be written"));
    GUARDED("xorl %%edx, %%edx\n\txorl %%ecx, %%ecx\n\tmovl $1, %%eax\n\tdivl %%ecx");
    Check(seen.code == 0xc0000094, TEXT("a division by zero"));
    GUARDED("ud2");
    Check(seen.code == 0xc000001d, TEXT("an illegal instruction"));
    GUARDED("int3");
    Check(seen.code == 0x80000003, TEXT("a breakpoint"));
    GUARDED("hlt");
    Check(seen.code == 0xc0000096, TEXT("a privileged instruction"));
    seen.code = 0;
    resume_at = 0;
    __asm__ volatile("pushl %0\n\tpushl %%fs:0\n\tmovl %%esp, %%fs:0\n\tpushl %1\n\tcall *%2\n\tpopl %%fs:0\n\taddl $4, %%esp"
                     : : "r"(Handler), "r"(&own), "r"(RtlRaiseException) : "eax", "ecx", "edx", "memory", "cc");
    Check(seen.code == 0xe0000001 && seen.count == 2 && seen.information[1] == 22, TEXT("RtlRaiseException, continued"));
    unwound = 0;
    __asm__ volatile("movl $1f, %0\n\tpushl %1\n\tpushl %%fs:0\n\tmovl %%esp, %%fs:0\n\tmovl %%esp, %%ebx\n\t"
                     "pushl %2\n\tpushl %%fs:0\n\tmovl %%esp, %%fs:0\n\tmovl 0, %%eax\n"
                     "1:\tmovl %%ebx, %%esp\n\tpopl %%fs:0\n\taddl $4, %%esp"
                     : "=m"(resume_at) : "r"(Outer), "r"(Inner) : "eax", "ebx", "ecx", "edx", "memory", "cc");
    Check(unwound == 1, TEXT("RtlUnwind calls the inner handler once"));
}
// ----------------------------------------------------------------- memory
static void Memory(ptr heap)
{
    unsigned char *blocks[200], *page = 0;
    u32 i, j, good = 1, size = 0x3000, old = 0;
    for (i = 0; i < 200; ++i)
    {
        blocks[i] = RtlAllocateHeap(heap, 0, 1 + i * 37);
        for (j = 0; blocks[i] && j < 1 + i * 37; ++j)
            blocks[i][j] = (unsigned char)i;
    }
    for (i = 0; i < 200; i += 2)
        good &= RtlFreeHeap(heap, 0, blocks[i]) & 1;
    for (i = 1; i < 200; i += 2)
    {
        blocks[i] = RtlReAllocateHeap(heap, 0, blocks[i], 9000);
        for (j = 0; j < 1 + i * 37; ++j)
            good &= blocks[i] && blocks[i][j] == (unsigned char)i;
    }
    Check(good && (RtlValidateHeap(heap, 0, 0) & 1), TEXT("a heap of 200 blocks keeps their bytes"));
    page = RtlAllocateHeap(heap, 8, 3000000);
    for (i = 0, good = page != 0; good && i < 3000000; i += 4096)
        good = !page[i];
    Check(good && (RtlFreeHeap(heap, 0, page) & 1), TEXT("a block of 3 MB comes cleared"));
    page = 0;
    Check(!NtAllocateVirtualMemory(SELF, (ptr *)&page, 0, &size, 0x3000, 4) && page && size == 0x3000 &&
          !((u32)page & 0xffff), TEXT("NtAllocateVirtualMemory"));
    page[0x1000] = 7;
    {
        ptr at = page + 0x1000;
        u32 bytes = 1;
        Check(!NtProtectVirtualMemory(SELF, &at, &bytes, 2, &old) && old == 4 && bytes == 0x1000, TEXT("NtProtectVirtualMemory"));
    }
    seen.code = 0;
    __asm__ volatile("movl $1f, %0\n\tpushl %1\n\tpushl %%fs:0\n\tmovl %%esp, %%fs:0\n\tmovb $1, (%2)\n1:\tpopl %%fs:0\n\taddl $4, %%esp"
                     : "=m"(resume_at) : "r"(Handler), "r"(page + 0x1000) : "eax", "ecx", "edx", "memory", "cc");
    Check(seen.code == 0xc0000005 && seen.information[1] == (u32)page + 0x1000 && page[0x1000] == 7,
          TEXT("one page of 4 KB is read only"));
    page[0x2000] = 1;
    page[0xfff] = 1;
    size = 0;
    Check(!NtFreeVirtualMemory(SELF, (ptr *)&page, &size, 0x8000) && size == 0x3000, TEXT("NtFreeVirtualMemory"));
}
static __declspec(noinline) u32 Deep(u32 depth)
{
    volatile unsigned char frame[2000];
    frame[0] = (unsigned char)depth;
    frame[1999] = 1;
    return depth ? Deep(depth - 1) + frame[1999] : frame[0];
}
// ---------------------------------------------------------------- threads
static CriticalSection section;
static ptr gate, pool;
static volatile u32 total, apcs;
static u32 STD Worker(ptr argument)
{
    u32 i;
    NtWaitForSingleObject(gate, 0, 0);
    for (i = 0; i < 20000; ++i)
    {
        RtlEnterCriticalSection(&section);
        total = total + 1;
        RtlLeaveCriticalSection(&section);
    }
    NtReleaseSemaphore(pool, 1, 0);
    RtlExitUserThread(100 + (u32)argument);
    return 0;
}
static volatile u32 stage;
static u32 STD Spinner(ptr argument)
{
    (void)argument;
    stage = 1;
    while (stage != 2)    // without a single service call
        ;
    RtlExitUserThread(7);
    return 0;
}
static volatile u32 slept;
static u32 STD Sleeper(ptr argument)
{
    i64 wait = -300000000;
    (void)argument;
    slept = NtDelayExecution(1, &wait);
    RtlExitUserThread(0);
    return 0;
}
static void STD Apc(ptr first, ptr second, ptr third)
{
    apcs += (u32)first + (u32)second + (u32)third;
}
static void Threads(void)
{
    ptr threads[4] = {0}, event = 0, opened = 0, mutant = 0;
    u32 i, good = 1, basic[7], previous = 9;
    i64 wait = -200000, before, after, none = 0;
    Name name;
    Attributes attributes = Named(&name, TEXT("\\BaseNamedObjects\\NeoXP"));
    Check(!RtlInitializeCriticalSection(&section) && !NtCreateEvent(&gate, 0x1f0003, 0, 0, 0) &&
          !NtCreateSemaphore(&pool, 0x1f0003, 0, 0, 4), TEXT("a critical section, an event, a semaphore"));
    for (i = 0; i < 4; ++i)
        good &= !RtlCreateUserThread(SELF, 0, 0, 0, 0, 0, Worker, (ptr)i, &threads[i], 0);
    Check(good, TEXT("four threads"));
    Check(NtWaitForMultipleObjects(4, threads, 0, 0, &wait) == 0x102 && total == 0, TEXT("they wait for the event"));
    NtSetEvent(gate, 0);
    Check(!NtWaitForMultipleObjects(4, threads, 0, 0, 0) && total == 80000, TEXT("80000 turns in the critical section"));
    for (i = 0; i < 4; ++i)
        good &= !NtQueryInformationThread(threads[i], 0, basic, sizeof basic, 0) && basic[0] == 100 + i &&
                !NtWaitForSingleObject(pool, 0, &none) && !NtClose(threads[i]);
    Check(good && NtWaitForSingleObject(pool, 0, &none) == 0x102, TEXT("their exit codes and the semaphore"));
    Check(!NtCreateEvent(&event, 0x1f0003, &attributes, 1, 1) && !NtOpenEvent(&opened, 0x1f0003, &attributes) &&
          !NtWaitForSingleObject(opened, 0, &none) && NtWaitForSingleObject(event, 0, &none) == 0x102 &&
          NtCreateEvent(&gate, 0x1f0003, &attributes, 1, 1) == 0xc0000035, TEXT("an event with a name is one event"));
    Check(!NtCreateMutant(&mutant, 0x1f0001, 0, 1) && !NtWaitForSingleObject(mutant, 0, 0) &&
          !NtReleaseMutant(mutant, &previous) && previous == (u32)-1 && !NtReleaseMutant(mutant, 0) &&
          NtReleaseMutant(mutant, 0) == 0xc0000046, TEXT("a mutant counts its owner"));
    wait = -500000;
    NtQuerySystemTime(&before);
    NtDelayExecution(0, &wait);
    NtQuerySystemTime(&after);
    Check(after - before >= 450000 && after - before < 20000000, TEXT("50 ms pass"));
    Check(!RtlCreateUserThread(SELF, 0, 0, 0, 0, 0, Spinner, 0, &threads[0], 0), TEXT("a thread that never calls the kernel"));
    while (stage != 1)
        ;
    stage = 2;
    Check(!NtWaitForSingleObject(threads[0], 0, 0), TEXT("both got their turns"));
    Check(!NtQueueApcThread(THREAD, Apc, (ptr)1, (ptr)20, (ptr)300) && NtDelayExecution(1, &wait) == 0xc0 && apcs == 321,
          TEXT("an APC ends an alertable wait"));
    Check(!NtAlertThread(THREAD) && NtTestAlert() == 0x101 && !NtTestAlert(), TEXT("an alert is told once"));
    Check(!NtAlertThread(THREAD) && !NtDelayExecution(0, &wait) && NtDelayExecution(1, &wait) == 0x101 &&
              !NtDelayExecution(1, &wait),
          TEXT("an alert ends an alertable wait, and only that"));
    // An alert reaches a thread that sleeps already.
    Check(!RtlCreateUserThread(SELF, 0, 0, 0, 0, 0, Sleeper, 0, &threads[1], 0), TEXT("a thread that sleeps for 30 s"));
    wait = -1000000;
    NtDelayExecution(0, &wait);
    NtQuerySystemTime(&before);
    Check(!NtAlertThread(threads[1]) && !NtWaitForSingleObject(threads[1], 0, 0) && slept == 0x101, TEXT("an alert wakes it"));
    NtQuerySystemTime(&after);
    Check(after - before < 50000000, TEXT("at once"));
}
// ------------------------------------------------------------------ files
static void Files(void)
{
    static const char text[] = "NeoXP was here.";
    char back[32] = {0};
    ptr file = 0, mapping = 0;
    char *view = 0;
    Name name;
    Status status;
    i64 at = 0, standard[3];
    u32 size = 0;
    unsigned char yes = 1;
    Attributes attributes = Named(&name, TEXT("\\??\\C:\\windows\\TEMP\\Probe.txt"));
    Check(!NtCreateFile(&file, 0xc0110000, &attributes, &status, 0, 0x80, 0, 5, 0x60, 0, 0) && status.information == 2,
          TEXT("a file is made"));
    Check(!NtWriteFile(file, 0, 0, 0, &status, text, sizeof text, 0, 0) && status.information == sizeof text &&
          !NtReadFile(file, 0, 0, 0, &status, back, 5, &at, 0) && status.information == 5 && back[4] == 'P' && !back[5],
          TEXT("written and read"));
    at = 100;
    Check(NtReadFile(file, 0, 0, 0, &status, back, 5, &at, 0) == 0xc0000011, TEXT("its end is an end"));
    Check(!NtQueryInformationFile(file, &status, standard, sizeof standard, 5) && standard[1] == sizeof text,
          TEXT("its size"));
    Check(!NtCreateSection(&mapping, 0xf0005, 0, 0, 2, 0x8000000, file) &&
          !NtMapViewOfSection(mapping, SELF, (ptr *)&view, 0, 0, 0, &size, 1, 0, 2) && view[6] == 'w' && size == 0x1000 &&
          !NtUnmapViewOfSection(SELF, view) && !NtClose(mapping), TEXT("a view of it"));
    Check(!NtSetInformationFile(file, &status, &yes, 1, 13) && !NtClose(file) &&
          NtCreateFile(&file, 0x80100000, &attributes, &status, 0, 0, 0, 1, 0x60, 0, 0) == 0xc0000034, TEXT("deleted"));
}
// --------------------------------------------------------------- registry
static u32 table_calls;
static u32 STD Query(const u16 *name, u32 type, ptr data, u32 bytes, ptr context, ptr entry)
{
    (void)context, (void)entry;
    if (name[0] == 'N' && type == 4 && bytes == 4 && *(u32 *)data == 98)
        ++table_calls;
    return 0;
}
static void Registry(void)
{
    static const u16 software[] = L"\\Registry\\Machine\\Software\\NeoXP";
    u32 made = 0, value = 98, size = 0, out[32], table[14] = {0};
    ptr key = 0, child = 0, again = 0;
    Name name, sub, number;
    Attributes attributes = Named(&name, software), inner = Named(&sub, TEXT("Child"));
    RtlInitUnicodeString(&number, TEXT("Number"));
    Check(!NtCreateKey(&key, 0xf003f, &attributes, 0, 0, 0, &made) && made == 1 &&
          !NtCreateKey(&again, 0xf003f, &attributes, 0, 0, 0, &made) && made == 2, TEXT("a key is made once"));
    Check(!NtSetValueKey(key, &number, 0, 4, &value, 4) && !NtQueryValueKey(again, &number, 2, out, sizeof out, &size) &&
          size == 16 && out[1] == 4 && out[2] == 4 && out[3] == 98 &&
          NtQueryValueKey(again, &number, 2, out, 12, &size) == 0x80000005, TEXT("its value, and a buffer too short"));
    inner.root = key;
    Check(!NtCreateKey(&child, 0xf003f, &inner, 0, 0, 0, 0) && !NtEnumerateKey(key, 0, 0, out, sizeof out, &size) &&
          out[3] == 10 && ((u16 *)out)[8] == 'C' && NtEnumerateKey(key, 1, 0, out, sizeof out, &size) == 0x8000001a &&
          NtDeleteKey(key) == 0xc0000121 && !NtDeleteKey(child), TEXT("a key below it"));
    table[0] = (u32)Query;
    table[2] = (u32)TEXT("Number");
    Check(!RtlQueryRegistryValues(0, software, table, 0, 0) && table_calls == 1, TEXT("RtlQueryRegistryValues reads it"));
    Check(!NtDeleteKey(key) && NtOpenKey(&again, 0x20019, &attributes) == 0xc0000034, TEXT("and it is gone"));
}
static void Access(void)
{
    // One entry: SELF (S-1-5-10) may do 1. The owner is nobody here (S-1-5-7).
    static u32 nobody[] = {0x101, 0x05000000, 7}, list[] = {28 << 16 | 2, 1, 20 << 16, 1, 0x101, 0x05000000, 10};
    u32 user[32], privileges[16], size = sizeof privileges, granted = 0, verdict = 0, got, map[4] = {1, 2, 4, 7}, quota[8] = {0};
    u32 quality[3] = {12, 2, 0};    // to impersonate
    struct { u32 head; ptr owner, group, audit, list; } security = {0x00040001, nobody, nobody, 0, list};
    Attributes attributes = {sizeof attributes, 0, 0, 0, 0, quality};
    ptr token = 0, copy = 0;
    Check(!NtOpenProcessToken(SELF, 10, &token) && !NtDuplicateToken(token, 12, &attributes, 0, 2, &copy) &&
          !NtQueryInformationToken(token, 1, user, sizeof user, &got), TEXT("the token of this program, and a copy"));
    Check(!NtAccessCheckByType(&security, (ptr)user[0], copy, 1, 0, 0, map, privileges, &size, &granted, &verdict) && !verdict && granted == 1,
          TEXT("an entry for SELF lets in whom the caller names"));
    Check(!NtAccessCheckByType(&security, nobody, copy, 1, 0, 0, map, privileges, &size, &granted, &verdict) && verdict == 0xc0000022,
          TEXT("and nobody else"));
    Check(!NtAccessCheckByType(&security, 0, copy, 1, 0, 0, map, privileges, &size, &granted, &verdict) && verdict == 0xc0000022,
          TEXT("nor anybody when nobody is named"));
    // GlobalMemoryStatus says that no memory is left when this is 0.
    Check(!NtQueryInformationProcess(SELF, 1, quota, sizeof quota, &got) && quota[4] == 0xffffffff, TEXT("the page file has no limit for a process"));
}
void STD Main(ptr peb)
{
    Name name, upper;
    u16 line[100];
    ptr heap = ((ptr *)peb)[0x18 / 4], own, library = 0;
    Say(TEXT("NeoXP: a program on the NTDLL of Windows XP\n"));
    _snwprintf(line, 99, TEXT("  system %u.%u.%u, heap at %p\n"), ((u32 *)peb)[0xa4 / 4], ((u32 *)peb)[0xa8 / 4],
               ((u32 *)peb)[0xac / 4] & 0xffff, heap);
    Say(line);
    RtlInitUnicodeString(&name, TEXT("ntdll.dll"));
    Check(!LdrGetDllHandle(0, 0, &name, &library) && library, TEXT("the loader knows NTDLL"));
    RtlInitUnicodeString(&name, (const u16[]){'x', 'p', 0xf1, 0xe9, 0});
    Check(!RtlUpcaseUnicodeString(&upper, &name, 1) && upper.buffer[0] == 'X' && upper.buffer[2] == 0xd1 && upper.buffer[3] == 0xc9,
          TEXT("capital letters come from L_INTL.NLS"));
    Exceptions();
    Memory(heap);
    own = RtlCreateHeap(2, 0, 0, 0, 0, 0);
    Check(own && own != heap && RtlAllocateHeap(own, 0, 100) && !RtlDestroyHeap(own), TEXT("a heap of its own"));
    Check(Deep(100) == 100, TEXT("the stack grows by 200 KB"));
    Threads();
    Files();
    Registry();
    Access();
    _snwprintf(line, 99, TEXT("%u checks failed\n"), failures);
    Say(line);
    NtTerminateProcess(SELF, failures);
}
