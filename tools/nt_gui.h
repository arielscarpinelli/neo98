// SPDX-License-Identifier: GPL-2.0-or-later
// What the small test programs of NeoXP use of Windows. The import libraries
// are made from these lines (tools/test_nt_gui.py).
typedef void *HANDLE;
#ifdef __cplusplus
typedef wchar_t WCHAR;
#else
typedef unsigned short WCHAR;
#endif
typedef struct { long left, top, right, bottom; } RECT;
typedef struct { HANDLE window; unsigned message, wide, l, time; long x, y; } MSG;
typedef struct { unsigned size, style; void *procedure; int extra, window_extra; HANDLE instance, icon, cursor, brush; const WCHAR *menu, *name; HANDLE small; } WNDCLASSEXW;
typedef struct { HANDLE dc; int erase; RECT area; int restore, update; unsigned char reserved[32]; } PAINTSTRUCT;
typedef struct { unsigned size; WCHAR *reserved, *desktop, *title; unsigned x, y, width, height, columns, rows, fill, flags; unsigned short show, more; void *data; HANDLE in, out, error; } STARTUPINFOW;
typedef struct { HANDLE process, thread; unsigned process_id, thread_id; } PROCESS_INFORMATION;
typedef struct { unsigned short length, maximum; const WCHAR *buffer; } UNICODE_STRING;
typedef struct { unsigned length; HANDLE root; UNICODE_STRING *name; unsigned attributes; void *security, *quality; } OBJECT_ATTRIBUTES;
#define API __declspec(dllimport)
#define NTDLL API
#define KERNEL32 API
#define USER32 API
#define GDI32 API
#define NETAPI32 API
#define ADVAPI32 API
#define WINMM API
#define WS2_32 API
#define SETUPAPI API
#define DSOUND API
#define DDRAW API
#define DINPUT8 API
#define OLE32 API
#define OPENGL32 API
#define STD __stdcall
NTDLL int STD NtCreateEvent(HANDLE *, unsigned, OBJECT_ATTRIBUTES *, unsigned, int);
NTDLL int STD NtOpenEvent(HANDLE *, unsigned, OBJECT_ATTRIBUTES *);
NTDLL int STD NtSetEvent(HANDLE, unsigned *);
NTDLL int STD NtSetValueKey(HANDLE, UNICODE_STRING *, unsigned, unsigned, const void *, unsigned);
NTDLL int STD NtOpenKey(HANDLE *, unsigned, OBJECT_ATTRIBUTES *);
NTDLL int STD NtQueryValueKey(HANDLE, UNICODE_STRING *, unsigned, void *, unsigned, unsigned *);
NTDLL int STD NtDisplayString(UNICODE_STRING *);
void *__cdecl memcpy(void *, const void *, unsigned);    // what the compiler makes of initializers
void *__cdecl memset(void *, int, unsigned);
KERNEL32 int STD CreateProcessW(const WCHAR *, WCHAR *, void *, void *, int, unsigned, void *, const WCHAR *, STARTUPINFOW *, PROCESS_INFORMATION *);
KERNEL32 unsigned STD WaitForSingleObject(HANDLE, unsigned);
KERNEL32 unsigned STD GetLastError(void);
KERNEL32 void STD SetLastError(unsigned);
KERNEL32 void STD Sleep(unsigned);
KERNEL32 unsigned STD GetCurrentProcessId(void);
KERNEL32 HANDLE STD GetModuleHandleW(const WCHAR *);
KERNEL32 const WCHAR *STD GetCommandLineW(void);
KERNEL32 HANDLE STD CreateFileW(const WCHAR *, unsigned, unsigned, void *, unsigned, unsigned, HANDLE);
KERNEL32 int STD DeviceIoControl(HANDLE, unsigned, const void *, unsigned, void *, unsigned, unsigned *, void *);
KERNEL32 int STD CloseHandle(HANDLE);
KERNEL32 HANDLE STD CreateEventW(void *, int, int, const WCHAR *);
KERNEL32 int STD SetEvent(HANDLE);
KERNEL32 HANDLE STD CreateThread(void *, unsigned, unsigned(STD *)(void *), void *, unsigned, unsigned *);
KERNEL32 int STD SetThreadPriority(HANDLE, int);
KERNEL32 unsigned STD SuspendThread(HANDLE);
KERNEL32 unsigned STD ResumeThread(HANDLE);
KERNEL32 int STD TerminateThread(HANDLE, unsigned);
KERNEL32 unsigned STD WaitForMultipleObjects(unsigned, const HANDLE *, int, unsigned);
KERNEL32 unsigned STD GetTickCount(void);
KERNEL32 int STD GetExitCodeThread(HANDLE, unsigned *);
KERNEL32 void STD GetSystemInfo(void *);
KERNEL32 HANDLE STD LoadLibraryW(const WCHAR *);
KERNEL32 void *STD GetProcAddress(HANDLE, const char *);
KERNEL32 void *STD VirtualAlloc(void *, unsigned, unsigned, unsigned);
KERNEL32 int STD VirtualProtect(void *, unsigned, unsigned, unsigned *);
KERNEL32 int STD VirtualFree(void *, unsigned, unsigned);
KERNEL32 int STD DisableThreadLibraryCalls(HANDLE);
KERNEL32 void STD InitializeCriticalSection(void *);
KERNEL32 void STD EnterCriticalSection(void *);
KERNEL32 void STD LeaveCriticalSection(void *);
KERNEL32 void STD DeleteCriticalSection(void *);
KERNEL32 unsigned STD TlsAlloc(void);
KERNEL32 void *STD TlsGetValue(unsigned);
KERNEL32 int STD TlsSetValue(unsigned, void *);
KERNEL32 HANDLE STD GetProcessHeap(void);
KERNEL32 void *STD HeapAlloc(HANDLE, unsigned, unsigned);
KERNEL32 int STD HeapFree(HANDLE, unsigned, void *);
KERNEL32 int STD GetExitCodeProcess(HANDLE, unsigned *);
KERNEL32 __declspec(noreturn) void STD ExitProcess(unsigned);
USER32 int STD RegisterLogonProcess(unsigned, int);
USER32 HANDLE STD CreateWindowStationW(const WCHAR *, unsigned, unsigned, void *);
USER32 int STD SetProcessWindowStation(HANDLE);
USER32 HANDLE STD CreateDesktopW(const WCHAR *, const WCHAR *, void *, unsigned, unsigned, void *);
USER32 int STD SetThreadDesktop(HANDLE);
USER32 int STD SwitchDesktop(HANDLE);
USER32 int STD LoadLocalFonts(void);
USER32 int STD UpdatePerUserSystemParameters(HANDLE, int);
USER32 unsigned short STD RegisterClassExW(const WNDCLASSEXW *);
USER32 HANDLE STD CreateWindowExW(unsigned, const WCHAR *, const WCHAR *, unsigned, int, int, int, int, HANDLE, HANDLE, HANDLE, void *);
USER32 int STD ShowWindow(HANDLE, int);
USER32 int STD UpdateWindow(HANDLE);
USER32 int STD GetMessageW(MSG *, HANDLE, unsigned, unsigned);
USER32 int STD PeekMessageW(MSG *, HANDLE, unsigned, unsigned, unsigned);
USER32 int STD TranslateMessage(const MSG *);
USER32 int STD DispatchMessageW(const MSG *);
USER32 int STD DefWindowProcW(HANDLE, unsigned, unsigned, unsigned);
USER32 HANDLE STD BeginPaint(HANDLE, PAINTSTRUCT *);
USER32 int STD EndPaint(HANDLE, const PAINTSTRUCT *);
USER32 int STD GetClientRect(HANDLE, RECT *);
USER32 int STD DrawTextW(HANDLE, const WCHAR *, int, RECT *, unsigned);
USER32 HANDLE STD LoadCursorW(HANDLE, const WCHAR *);
USER32 HANDLE STD LoadIconW(HANDLE, const WCHAR *);
USER32 void STD PostQuitMessage(int);
USER32 unsigned STD SetTimer(HANDLE, unsigned, unsigned, void *);
GDI32 HANDLE STD CreateFontW(int, int, int, int, int, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, const WCHAR *);
GDI32 HANDLE STD SelectObject(HANDLE, HANDLE);
USER32 int STD ClientToScreen(HANDLE, void *);
USER32 int STD IsWindow(HANDLE);
USER32 int STD IsWindowVisible(HANDLE);
USER32 int STD GetCursorInfo(void *);
USER32 HANDLE STD WindowFromDC(HANDLE);
USER32 int STD GetSystemMetrics(int);
USER32 HANDLE STD GetDC(HANDLE);
USER32 int STD ReleaseDC(HANDLE, HANDLE);
GDI32 int STD DeleteObject(HANDLE);
GDI32 int STD DeleteDC(HANDLE);
GDI32 HANDLE STD CreateCompatibleDC(HANDLE);
GDI32 HANDLE STD CreateDIBSection(HANDLE, const void *, unsigned, void **, HANDLE, unsigned);
GDI32 int STD GetClipBox(HANDLE, RECT *);
GDI32 int STD GdiFlush(void);
GDI32 int STD BitBlt(HANDLE, int, int, int, int, HANDLE, int, int, unsigned);
USER32 int STD DestroyWindow(HANDLE);
USER32 int STD ShowCursor(int);
USER32 int STD ChangeDisplaySettingsW(void *, unsigned);
GDI32 int STD ChoosePixelFormat(HANDLE, const void *);
GDI32 int STD SetPixelFormat(HANDLE, int, const void *);
GDI32 int STD SwapBuffers(HANDLE);
GDI32 int STD SetDeviceGammaRamp(HANDLE, const void *);
GDI32 unsigned STD GetPixel(HANDLE, int, int);
GDI32 int STD SetBkColor(HANDLE, unsigned);
GDI32 int STD TextOutW(HANDLE, int, int, const WCHAR *, int);
OPENGL32 HANDLE STD wglCreateContext(HANDLE);
OPENGL32 int STD wglDeleteContext(HANDLE);
OPENGL32 int STD wglMakeCurrent(HANDLE, HANDLE);
OPENGL32 void *STD wglGetProcAddress(const char *);
OPENGL32 const char *STD glGetString(unsigned);
OPENGL32 unsigned STD glGetError(void);
OPENGL32 void STD glViewport(int, int, int, int);
OPENGL32 void STD glClearColor(float, float, float, float);
OPENGL32 void STD glClear(unsigned);
OPENGL32 void STD glBegin(unsigned);
OPENGL32 void STD glEnd(void);
OPENGL32 void STD glColor3f(float, float, float);
OPENGL32 void STD glVertex2f(float, float);
OPENGL32 void STD glEnableClientState(unsigned);
OPENGL32 void STD glVertexPointer(int, unsigned, int, const void *);
OPENGL32 void STD glDrawArrays(unsigned, int, int);
OPENGL32 void STD glReadPixels(int, int, int, int, unsigned, unsigned, void *);
WINMM int STD DriverCallback(unsigned, unsigned, HANDLE, unsigned, unsigned, unsigned, unsigned);
WINMM int STD DefDriverProc(unsigned, HANDLE, unsigned, int, int);
WINMM unsigned STD waveOutGetNumDevs(void);
WINMM unsigned STD waveOutOpen(HANDLE *, unsigned, const void *, unsigned, unsigned, unsigned);
WINMM unsigned STD waveOutPrepareHeader(HANDLE, void *, unsigned);
WINMM unsigned STD waveOutUnprepareHeader(HANDLE, void *, unsigned);
WINMM unsigned STD waveOutWrite(HANDLE, void *, unsigned);
WINMM unsigned STD waveOutGetPosition(HANDLE, void *, unsigned);
WINMM unsigned STD waveOutReset(HANDLE);
WINMM unsigned STD waveOutClose(HANDLE);
WINMM unsigned STD midiOutGetNumDevs(void);
WINMM unsigned STD midiOutOpen(HANDLE *, unsigned, unsigned, unsigned, unsigned);
WINMM unsigned STD midiOutShortMsg(HANDLE, unsigned);
WINMM unsigned STD midiOutClose(HANDLE);
WINMM int STD PlaySoundW(const WCHAR *, HANDLE, unsigned);
WS2_32 int STD WSAStartup(unsigned short, void *);
WS2_32 int STD WSACleanup(void);
WS2_32 int STD WSAGetLastError(void);
WS2_32 unsigned STD socket(int, int, int);
WS2_32 int STD closesocket(unsigned);
WS2_32 int STD bind(unsigned, const void *, int);
WS2_32 int STD listen(unsigned, int);
WS2_32 unsigned STD accept(unsigned, void *, int *);
WS2_32 int STD connect(unsigned, const void *, int);
WS2_32 int STD getsockname(unsigned, void *, int *);
WS2_32 int STD send(unsigned, const void *, int, int);
WS2_32 int STD recv(unsigned, void *, int, int);
WS2_32 int STD sendto(unsigned, const void *, int, int, const void *, int);
WS2_32 int STD recvfrom(unsigned, void *, int, int, void *, int *);
WS2_32 int STD select(int, void *, void *, void *, const void *);
WS2_32 int STD ioctlsocket(unsigned, int, unsigned *);
WS2_32 int STD setsockopt(unsigned, int, int, const void *, int);
WS2_32 void *STD gethostbyname(const char *);
WS2_32 HANDLE STD WSACreateEvent(void);
WS2_32 int STD WSAEventSelect(unsigned, HANDLE, int);
WS2_32 int STD WSAEnumNetworkEvents(unsigned, HANDLE, void *);
WS2_32 int STD WSARecv(unsigned, void *, unsigned, unsigned *, unsigned *, void *, void *);
WS2_32 int STD WSAGetOverlappedResult(unsigned, void *, unsigned *, int, unsigned *);
SETUPAPI HANDLE STD SetupDiGetClassDevsW(const void *, const WCHAR *, HANDLE, unsigned);
SETUPAPI int STD SetupDiEnumDeviceInfo(HANDLE, unsigned, void *);
SETUPAPI int STD SetupDiGetDeviceRegistryPropertyW(HANDLE, void *, unsigned, unsigned *, void *, unsigned, unsigned *);
SETUPAPI int STD SetupDiGetDeviceInstanceIdW(HANDLE, void *, WCHAR *, unsigned, unsigned *);
SETUPAPI int STD SetupDiDestroyDeviceInfoList(HANDLE);
SETUPAPI unsigned STD CM_Get_DevNode_Status(unsigned *, unsigned *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Get_Parent(unsigned *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Get_Child(unsigned *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Get_Sibling(unsigned *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Get_Depth(unsigned *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Get_Device_IDW(unsigned, WCHAR *, unsigned, unsigned);
SETUPAPI unsigned STD CM_Locate_DevNodeW(unsigned *, const WCHAR *, unsigned);
DDRAW int STD DirectDrawCreateEx(void *, void **, const void *, void *);
DSOUND int STD DirectSoundCreate8(const void *, void **, void *);
DINPUT8 int STD DirectInput8Create(HANDLE, unsigned, const void *, void **, void *);
OLE32 int STD CoInitialize(void *);
OLE32 int STD CoCreateInstance(const void *, void *, unsigned, const void *, void **);
NETAPI32 unsigned STD NetUserAdd(const WCHAR *, unsigned, const void *, unsigned *);
NETAPI32 unsigned STD NetLocalGroupAddMembers(const WCHAR *, const WCHAR *, unsigned, const void *, unsigned);
ADVAPI32 int STD LsaOpenPolicy(UNICODE_STRING *, OBJECT_ATTRIBUTES *, unsigned, HANDLE *);
ADVAPI32 int STD LsaQueryInformationPolicy(HANDLE, unsigned, void *);
ADVAPI32 int STD LsaSetInformationPolicy(HANDLE, unsigned, void *);

typedef struct { unsigned a; unsigned short b, c; unsigned char d[8]; } GUID;
// Method n of an object, by its place in the table.
#define CALL(object, n, types, ...) ((int(STD *) types)(*(void ***)(object))[n])(object, ##__VA_ARGS__)
#define RELEASE(object) CALL(object, 2, (void *))

static void Say(const WCHAR *text)
{
    UNICODE_STRING string = {0, 0, text};
    while (text[string.length / 2])
        string.length += 2;
    string.maximum = string.length;
    NtDisplayString(&string);
}
static int Check(int good, const WCHAR *what)
{
    WCHAR digits[] = L"  (error 00000)\n";
    unsigned error = GetLastError();
    Say(good ? L"  ok   " : L"  BAD  ");
    Say(what);
    for (int at = 13; !good && at > 8; --at, error /= 10)
        digits[at] = (WCHAR)('0' + error % 10);
    Say(good ? L"\n" : digits);
    return good;
}
