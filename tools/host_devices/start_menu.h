// SPDX-License-Identifier: GPL-2.0-or-later
// Where the shortcut of Camera belongs. The folders of the Start menu have
// names in the language of Windows, and Setup calls its group for sound and
// film Multimedia on one CD and Entertainment on the next: the registry names
// the folder Programs, and the group is the one with the CD Player.
#pragma once
#include "../../src/files.h"
#include "../../src/registry.h"
#include <cstring>
#include <string>
#include <strings.h>
namespace HostDeviceService
{
// The place on an English Windows. Earlier versions used it on every Windows.
constexpr char CameraShortcut[]="C:\\WINDOWS\\Start Menu\\Programs\\Accessories\\Multimedia\\Camera.lnk";
inline std::string ProgramsFolder()
{
    if(Registry::SystemInitializationError())return "";
    auto &store=Registry::System();unsigned key=0;bool created=false;const Registry::Value *value=nullptr;
    if(store.Open(store.roots[1],"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders",false,key,created)||
       store.Query(key,"Programs",value)||!value||value->type!=1||!value->data)return "";
    return std::string(reinterpret_cast<const char*>(value->data),strnlen(reinterpret_cast<const char*>(value->data),value->size));
}
// Whether Windows has its folder Programs where an English one has it.
inline bool EnglishPrograms()
{
    const std::string programs=ProgramsFolder();unsigned node=0;
    return programs.empty()||!strcasecmp(programs.c_str(),"C:\\WINDOWS\\Start Menu\\Programs")||Files::System().Lookup(programs.c_str(),node);
}
// The folder below `path` with a shortcut to the CD Player, the Sound Recorder
// or the volume control; empty without one.
inline std::string MediaFolder(const std::string &path,unsigned depth=3)
{
    auto &files=Files::System();unsigned folder=0,cursor=0,node=0;
    if(files.Lookup(path.c_str(),folder))return "";
    std::string below;
    while(!files.EnumerateNext(folder,cursor,node))
    {
        const auto *entry=files.Get(node);if(!entry)continue;
        const std::string name=entry->name;const auto size=entry->size;
        if(entry->attributes&16)
        {if(depth&&below.empty()&&name!="."&&name!="..")below=MediaFolder(path+"\\"+name,depth-1);continue;}
        if(name.size()<5||strcasecmp(name.c_str()+name.size()-4,".lnk")||size>4096)continue;
        const auto *bytes=files.Bytes(node);if(!bytes)continue;
        for(const char *program:{"cdplayer.exe","sndrec32.exe","sndvol32.exe"})
            for(unsigned at=0,length=unsigned(strlen(program));at+length<=size;++at)
                if(!strncasecmp(reinterpret_cast<const char*>(bytes)+at,program,length))return path;
    }
    return below;
}
// The full name the shortcut gets.
inline std::string CameraShortcutPath()
{
    if(EnglishPrograms())return CameraShortcut;
    const std::string programs=ProgramsFolder(),media=MediaFolder(programs);
    return (media.empty()?programs:media)+"\\Camera.lnk";
}
// Takes the shortcut an earlier version left in English folders of a Windows
// in another language, and those folders as far as nothing else is in them.
// Whether there was one.
inline bool RemoveStrayCameraShortcut()
{
    auto &files=Files::System();unsigned node=0;
    std::string path=CameraShortcut;
    if(files.Lookup(path.c_str(),node)||files.Remove(path.c_str(),false))return false;
    for(size_t end=path.rfind('\\');end!=std::string::npos&&end>strlen("C:\\WINDOWS");end=path.rfind('\\'))
    {path.resize(end);if(files.Remove(path.c_str(),true))break;}
    return true;
}
}
