// SPDX-License-Identifier: GPL-2.0-or-later
// What the small test programs of NeoXP use of Windows. The import libraries
// are made from these lines (tools/test_nt_gui.py).
typedef void *HANDLE;
typedef unsigned short WCHAR;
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
GDI32 int STD TextOutW(HANDLE, int, int, const WCHAR *, int);
NETAPI32 unsigned STD NetUserAdd(const WCHAR *, unsigned, const void *, unsigned *);
NETAPI32 unsigned STD NetLocalGroupAddMembers(const WCHAR *, const WCHAR *, unsigned, const void *, unsigned);
ADVAPI32 int STD LsaOpenPolicy(UNICODE_STRING *, OBJECT_ATTRIBUTES *, unsigned, HANDLE *);
ADVAPI32 int STD LsaQueryInformationPolicy(HANDLE, unsigned, void *);
ADVAPI32 int STD LsaSetInformationPolicy(HANDLE, unsigned, void *);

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
