// SPDX-License-Identifier: GPL-2.0-or-later
// Stands in for WINLOGON.EXE in the tests of phase 3: makes the window station
// and the desktop, as the original does, and starts the program the registry
// names as Userinit. There is no logon.
#include "nt_gui.h"
void Main(void)
{
    static WCHAR winsta[] = L"WinSta0\\Default", directory[] = L"C:\\";
    static struct { unsigned title, type, bytes; WCHAR text[300]; } value;
    STARTUPINFOW startup = {sizeof startup, 0, winsta};
    PROCESS_INFORMATION made;
    UNICODE_STRING key = {0, 0, L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon"}, name = {16, 16, L"Userinit"};
    OBJECT_ATTRIBUTES attributes = {sizeof attributes, 0, &key, 0x40};
    // What SERVICES.EXE sets when it is ready. There are none here: with the
    // event set a program is told so at once and does not wait for them.
    UNICODE_STRING services = {86, 86, L"\\BaseNamedObjects\\SvcctrlStartEvent_A3752DX"};
    OBJECT_ATTRIBUTES ready = {sizeof ready, 0, &services, 0xc0};
    HANDLE station, logon, desktop, handle;
    unsigned got, status = 0;
    Say(L"The stand-in for WINLOGON\n");
    Check(RegisterLogonProcess(GetCurrentProcessId(), 1), L"RegisterLogonProcess");
    station = CreateWindowStationW(L"WinSta0", 0, 0x37f, 0);
    Check(station != 0, L"CreateWindowStation");
    Check(SetProcessWindowStation(station), L"SetProcessWindowStation");
    logon = CreateDesktopW(L"Winlogon", 0, 0, 0, 0x1ff, 0);
    Check(logon != 0, L"CreateDesktop: Winlogon");
    Check(SetThreadDesktop(logon), L"SetThreadDesktop");
    desktop = CreateDesktopW(L"Default", 0, 0, 0, 0x1ff, 0);
    Check(desktop != 0, L"CreateDesktop: Default");
    Check(NtCreateEvent(&handle, 0x1f0003, &ready, 0, 1) >= 0, L"the event of the services");
    LoadLocalFonts();
    Check(UpdatePerUserSystemParameters(0, 1), L"UpdatePerUserSystemParameters");
    Check(SwitchDesktop(desktop), L"SwitchDesktop");
    while (key.buffer[key.length / 2])
        key.length += 2;
    key.maximum = key.length;
    Check(NtOpenKey(&handle, 0x20019, &attributes) >= 0 && NtQueryValueKey(handle, &name, 2, &value, sizeof value - 2, &got) >= 0, L"Userinit");
    if (Check(CreateProcessW(0, value.text, 0, 0, 0, 0, 0, directory, &startup, &made), L"CreateProcess"))
    {
        WaitForSingleObject(made.process, 0xffffffff);
        GetExitCodeProcess(made.process, &status);
        Check(status == 0, L"the program ends");
    }
    ExitProcess(status);
}
