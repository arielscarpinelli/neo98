// SPDX-License-Identifier: GPL-2.0-or-later
// Runs in the place of Setup when WINLOGON.EXE first starts, and does the part
// of its work without which nobody can log on: names the computer, adds the
// first user and says in the registry that Setup is over. WINLOGON then starts the system anew.
#include "nt_gui.h"
static void Name(UNICODE_STRING *name, OBJECT_ATTRIBUTES *attributes, const WCHAR *text)
{
    name->buffer = text;
    for (name->length = 0; text[name->length / 2];)
        name->length += 2;
    name->maximum = name->length;
    memset(attributes, 0, sizeof *attributes);
    attributes->length = sizeof *attributes;
    attributes->name = name;
    attributes->attributes = 0x40;
}
static int SetNumber(HANDLE key, const WCHAR *text, unsigned number)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES unused;
    Name(&name, &unused, text);
    return NtSetValueKey(key, &name, 0, 4, &number, 4) >= 0;
}
static int SetText(HANDLE key, const WCHAR *text, const WCHAR *value)
{
    UNICODE_STRING name, data;
    OBJECT_ATTRIBUTES unused;
    Name(&name, &unused, text);
    Name(&data, &unused, value);
    return NtSetValueKey(key, &name, 0, 1, value, data.length + 2u) >= 0;
}
static void NameComputer(const WCHAR *text)
{
    // LSASS makes the accounts of a domain called LsaSetupDomain. Its name has
    // to be that of the computer. SAM takes it from LSASS when it starts.
    struct { UNICODE_STRING name; void *sid; } *domain;
    UNICODE_STRING name, path;
    OBJECT_ATTRIBUTES none, attributes;
    HANDLE policy, key;
    Name(&name, &none, text);
    memset(&none, 0, sizeof none);
    none.length = sizeof none;
    if (!Check(LsaOpenPolicy(0, &none, 0xf0fff, &policy) >= 0 && LsaQueryInformationPolicy(policy, 5, &domain) >= 0, L"the domain of the accounts"))
        return;
    domain->name = name;
    Check(LsaSetInformationPolicy(policy, 5, domain) >= 0, L"its name for LSASS");
    // Nobody logs on while there is no primary domain: the work group here,
    // which has no number.
    Name(&domain->name, &attributes, L"WORKGROUP");
    domain->sid = 0;
    Check(LsaSetInformationPolicy(policy, 3, domain) >= 0, L"the work group");
    Name(&path, &attributes, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\ComputerName\\ComputerName");
    Check(NtOpenKey(&key, 0x20006, &attributes) >= 0 && SetText(key, L"ComputerName", text), L"the name of the computer");
    Name(&path, &attributes, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters");
    Check(NtOpenKey(&key, 0x20006, &attributes) >= 0 && SetText(key, L"Hostname", text) && SetText(key, L"NV Hostname", text), L"its name in the network");
    Name(&path, &attributes, L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon");
    Check(NtOpenKey(&key, 0x20006, &attributes) >= 0 && SetText(key, L"DefaultDomainName", text), L"where people log on");
}
static void AddUser(const WCHAR *name)
{
    // An administrator without a password, as the first user of a home
    // computer: a normal account whose password does not expire.
    struct { const WCHAR *name, *password; unsigned age, privilege; const WCHAR *home, *comment; unsigned flags; const WCHAR *script; }
        user = {name, L"", 0, 1, 0, 0, 0x10221, 0};
    unsigned status = NetUserAdd(0, 1, &user, 0);
    SetLastError(status);
    Check(!status, L"the first user");
    status = NetLocalGroupAddMembers(0, L"Administrators", 3, &name, 1);
    SetLastError(status);
    Check(!status, L"is an administrator");
}
void Main(void)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    HANDLE hold, started, key;
    Say(L"In the place of Setup\n");
    Name(&name, &attributes, L"\\INSTALLATION_SECURITY_HOLD");
    if (NtOpenEvent(&hold, 2, &attributes) >= 0)
        NtSetEvent(hold, 0);
    Name(&name, &attributes, L"\\SAM_SERVICE_STARTED");
    Check(NtCreateEvent(&started, 0x1f0003, &attributes, 0, 0) >= 0 || NtOpenEvent(&started, 0x100000, &attributes) >= 0, L"the event of the accounts database");
    Check(WaitForSingleObject(started, 6000) == 0, L"the accounts database is ready");
    NameComputer(L"NEOXP");
    AddUser(L"Owner");
    Name(&name, &attributes, L"\\Registry\\Machine\\SYSTEM\\Setup");
    if (Check(NtOpenKey(&key, 0x20006, &attributes) >= 0, L"the key of Setup"))
        Check(SetNumber(key, L"SystemSetupInProgress", 0) && SetNumber(key, L"SetupType", 0), L"Setup is over");
    ExitProcess(0);
}
