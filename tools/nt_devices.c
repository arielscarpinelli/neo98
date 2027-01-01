// SPDX-License-Identifier: GPL-2.0-or-later
// Lists the devices with SETUPAPI.DLL, and walks their tree
// (tools/test_nt_devices.py).
#include "nt_gui.h"
typedef struct { unsigned size, type[4], node, reserved; } DEVICE;
static unsigned visited;
static void Walk(unsigned node, unsigned depth)
{
    unsigned next, above, deep = 0;
    for (unsigned more = 1; more; node = next)
    {
        ++visited;
        if (CM_Get_Depth(&deep, node, 0) || deep != depth)
            Check(0, L"a device hangs as deep as it says");
        if (!CM_Get_Child(&next, node, 0))
        {
            if (CM_Get_Parent(&above, next, 0) || above != node)
                Check(0, L"a child knows its parent");
            Walk(next, depth + 1);
        }
        more = visited < 100 && !CM_Get_Sibling(&next, node, 0);
    }
}
void Main(void)
{
    HANDLE list = 0;
    DEVICE device = {sizeof device};
    unsigned count = 0, started = 0, named = 0, state, problem, root;
    // The services start beside this program.
    for (int tries = 0; tries < 200 && !count; ++tries)
    {
        list = SetupDiGetClassDevsW(0, 0, 0, 6);    // those present, of all classes
        if (list != (HANDLE)-1)
            while (SetupDiEnumDeviceInfo(list, count, &device))
            {
                WCHAR text[200] = {0}, id[200] = {0};
                ++count;
                started += !CM_Get_DevNode_Status(&state, &problem, device.node, 0) && state & 8 && !problem;
                named += SetupDiGetDeviceRegistryPropertyW(list, &device, 0, 0, text, sizeof text, 0) &&
                         SetupDiGetDeviceInstanceIdW(list, &device, id, 200, 0);
                Check(1, text);
            }
        if (!count)
            Sleep(50);
    }
    Check(count >= 8, L"SETUPAPI lists the devices");
    // The root of the tree is in the list too, without a name.
    Check(started == count && named == count - 1, L"each is started and has a name");
    SetupDiDestroyDeviceInfoList(list);
    if (Check(!CM_Locate_DevNodeW(&root, 0, 0), L"the tree has a root"))
        Walk(root, 0);
    Check(visited == count, L"the tree holds the same devices");
    Check(CM_Locate_DevNodeW(&root, L"NEOXP\\NOTHING\\0000", 0) != 0, L"what is not there is not found");
    // The card, as IPCONFIG.EXE sees it: the test reads the file.
    static WCHAR command[] = L"C:\\WINDOWS\\system32\\cmd.exe /c ipconfig /all >C:\\CARD.TXT";
    STARTUPINFOW start = {sizeof start};
    PROCESS_INFORMATION made;
    Check(CreateProcessW(0, command, 0, 0, 0, 0, 0, 0, &start, &made) && !WaitForSingleObject(made.process, 30000), L"IPCONFIG.EXE runs");
    Check(1, L"the devices end");
    ExitProcess(0);
}
