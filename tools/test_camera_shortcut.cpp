// SPDX-License-Identifier: GPL-2.0-or-later
// Where tools/host_devices/start_menu.h puts the shortcut of Camera: into the
// group for sound and film of the Start menu, whatever language it is in. On
// the volume in memory and a registry without an image of Windows. Run by
// tools/test_camera_shortcut.py.
#include "host_devices/start_menu.h"
#include <cstdio>

using namespace HostDeviceService;

static unsigned failed = 0;
static void Check(bool good, const char *what)
{
    if (!good) { printf("FAIL %s\n", what); ++failed; }
}
static bool There(const std::string &path)
{
    unsigned node = 0;
    return !Files::System().Lookup(path.c_str(), node);
}
static void Folder(const std::string &path)
{
    for (size_t end = path.find('\\', 3);; end = path.find('\\', end + 1))
    {
        const unsigned error = Files::System().MakeDirectory(path.substr(0, end).c_str());
        Check(!error || error == 183, path.c_str());
        if (end == std::string::npos) return;
    }
}
// As much of a shell link as is looked at: the name of its program.
static void Link(const std::string &path, const char *program)
{
    const std::string bytes = std::string("L\0\0\0", 4) + "C:\\WINDOWS\\" + program + std::string(3, '\0');
    Check(!Files::System().Seed(path.c_str(), bytes.data(), unsigned(bytes.size())), path.c_str());
}
static void Programs(const std::string &path)
{
    auto &store = Registry::System();
    unsigned key = 0;
    bool created = false;
    Check(!store.Open(store.roots[1], "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", true, key, created) &&
          !store.Set(key, "Programs", 1, path.c_str(), unsigned(path.size()) + 1), "the registry");
}

int main()
{
    Folder("C:\\WINDOWS");
    Check(EnglishPrograms() && CameraShortcutPath() == CameraShortcut, "no Start menu yet");
    Folder("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Entertainment");
    Link("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Entertainment\\CD Player.lnk", "CDPLAYER.EXE");
    Programs("C:\\WINDOWS\\Start Menu\\Programs");
    Check(EnglishPrograms() && CameraShortcutPath() == CameraShortcut, "an English Windows keeps its place");

    // French, in the letters of code page 1252.
    const std::string french = "C:\\WINDOWS\\Menu D\xe9marrer\\Programmes";
    Programs(french);
    Check(EnglishPrograms(), "a folder that is not there");
    Folder(french + "\\Accessoires\\Communications");
    Link(french + "\\Accessoires\\Communications\\Acc\xe8s.lnk", "RNAUI.EXE");
    Check(!EnglishPrograms() && CameraShortcutPath() == french + "\\Camera.lnk", "a Windows without the sound programs");
    Folder(french + "\\Accessoires\\Divertissement");
    Link(french + "\\Accessoires\\Divertissement\\Lecteur CD.lnk", "Cdplayer.exe");
    Folder(french + "\\Accessoires\\Outils syst\xe8me");
    Check(CameraShortcutPath() == french + "\\Accessoires\\Divertissement\\Camera.lnk", "the French group");

    // What an earlier version left: gone with its folders, but for those that
    // hold something else.
    Check(!RemoveStrayCameraShortcut(), "nothing to take away");
    Folder("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Multimedia");
    Link(CameraShortcut, "CAMERA.EXE");
    Check(RemoveStrayCameraShortcut() && !There("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Multimedia") &&
          There("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Entertainment\\CD Player.lnk"), "the folder with other things stays");
    Check(!Files::System().Remove("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Entertainment\\CD Player.lnk", false) &&
          !Files::System().Remove("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Entertainment", true), "an empty menu");
    Folder("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Multimedia");
    Link(CameraShortcut, "CAMERA.EXE");
    Check(RemoveStrayCameraShortcut() && !There("C:\\WINDOWS\\Start Menu") && There("C:\\WINDOWS") && There(french), "the English folders are gone");

    // A Dutch Windows shares the first folder with the English one.
    const std::string dutch = "C:\\WINDOWS\\Start Menu\\Programma's";
    Programs(dutch);
    Folder(dutch + "\\Bureau-accessoires\\Entertainment");
    Link(dutch + "\\Bureau-accessoires\\Entertainment\\Geluidsrecorder.lnk", "SNDREC32.EXE");
    Folder("C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Multimedia");
    Link(CameraShortcut, "CAMERA.EXE");
    Check(RemoveStrayCameraShortcut() && !There("C:\\WINDOWS\\Start Menu\\Programs") && There(dutch), "the Dutch menu stays");
    Check(CameraShortcutPath() == dutch + "\\Bureau-accessoires\\Entertainment\\Camera.lnk", "the Dutch group");

    printf("CAMERA SHORTCUT %s\n", failed ? "FAIL" : "PASS");
    return failed ? 1 : 0;
}
