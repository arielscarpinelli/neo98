// SPDX-License-Identifier: GPL-2.0-or-later
// Files: drive C: is a folder of the host, whose names are found without
// regard to case, as on a Windows disk.
#include "nt_kernel.h"
#include <strings.h>
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
namespace Nt
{
File::~File()
{
    if (descriptor >= 0)
        close(descriptor);
    if (remove)
        directory ? rmdir(path.c_str()) : unlink(path.c_str());
}
static bool SameName(const std::string &a, const std::string &b)
{
    return a.size() == b.size() && !strcasecmp(a.c_str(), b.c_str());
}
static std::string Narrow(const std::u16string &text)
{
    std::string out;
    for (const char16_t c : text)    // UTF-8 of the basic plane
        if (c < 0x80)
            out += char(c);
        else if (c < 0x800)
            out += {char(0xc0 | c >> 6), char(0x80 | (c & 63))};
        else
            out += {char(0xe0 | c >> 12), char(0x80 | (c >> 6 & 63)), char(0x80 | (c & 63))};
    return out;
}
std::string Kernel::HostPath(const std::u16string &name, bool &exists, bool &parent)
{
    exists = parent = false;
    std::string rest = Narrow(name);
    auto strip = [&](const char *prefix) {
        const size_t size = strlen(prefix);
        const bool has = rest.size() >= size && !strncasecmp(rest.c_str(), prefix, size);
        if (has)
            rest.erase(0, size);
        return has;
    };
    if (strip("\\SystemRoot"))
        rest = "\\WINDOWS" + rest;
    else
    {
        if (!strip("\\??\\") && !strip("\\DosDevices\\"))
            return "";
        if (!strip("C:"))
            return "";
    }
    std::string path = options.drive_c;
    exists = parent = true;
    for (size_t at = 0; at < rest.size();)
    {
        const size_t end = std::min(rest.find('\\', at), rest.size());
        const std::string part = rest.substr(at, end - at);
        at = end + 1;
        if (part.empty())
            continue;
        // No way out of the folder of the drive.
        if (part == "." || part == ".." || part.find('/') != std::string::npos)
            return exists = parent = false, "";
        parent = exists;
        if (!exists)
            return "";
        struct stat info;
        std::string found = part;
        exists = !stat((path + "/" + part).c_str(), &info);
        if (!exists)
            if (DIR *folder = opendir(path.c_str()))
            {
                while (const dirent *entry = readdir(folder))
                    if (SameName(entry->d_name, part))
                    {
                        found = entry->d_name;
                        exists = true;
                        break;
                    }
                closedir(folder);
            }
        path += "/" + found;
    }
    return path;
}
unsigned Kernel::ReadWhole(const File &file, std::vector<unsigned char> &bytes)
{
    struct stat info;
    if (file.directory || file.descriptor < 0 || fstat(file.descriptor, &info))
        return InvalidHandle;
    if (info.st_size >> 31)
        return SectionTooBig;
    bytes.resize(size_t(info.st_size));
    size_t done = 0;
    while (done < bytes.size())
    {
        const ssize_t got = pread(file.descriptor, bytes.data() + done, bytes.size() - done, off_t(done));
        if (got <= 0)
            return Unsuccessful;
        done += size_t(got);
    }
    return Success;
}
unsigned Kernel::OpenFile(unsigned out, unsigned access, unsigned attributes, unsigned block, unsigned disposition,
                          unsigned choices)
{
    std::u16string name;
    if (const unsigned status = ReadName(attributes, name))
        return status;
    if (const auto device = InputNamed(name))
    {
        const unsigned opened[2] = {Success, 1};
        return memory->Put(block, opened) && memory->Put(out, NewHandle(device, access)) ? Success : AccessViolation;
    }
    bool exists, parent;
    const std::string path = HostPath(name, exists, parent);
    if (path.empty() || !parent)
        return ObjectPathNotFound;
    struct stat info = {};
    if (exists && stat(path.c_str(), &info))
        return ObjectNameNotFound;
    const bool directory = exists ? S_ISDIR(info.st_mode) : choices & 1;
    if (exists && (choices & 1) && !directory)
        return NotADirectory;
    if (exists && (choices & 0x40) && directory)
        return FileIsDirectory;
    if (!exists && (disposition == 1 || disposition == 4))
        return ObjectNameNotFound;
    if (exists && disposition == 2)
        return ObjectNameCollision;
    const bool replace = exists && !directory && (disposition == 0 || disposition >= 4);
    auto file = std::make_shared<File>();
    file->name = name;
    file->path = path;
    file->directory = directory;
    file->remove = choices & 0x1000;
    if (directory)
    {
        if (!exists && mkdir(path.c_str(), 0777))
            return AccessDenied;
    }
    else
    {
        // GENERIC_WRITE, GENERIC_ALL, FILE_WRITE_DATA, FILE_APPEND_DATA
        const bool write = (access & 0x50000006) || replace || !exists;
        file->descriptor = open(path.c_str(), (write ? O_RDWR : O_RDONLY) | (exists ? 0 : O_CREAT) | (replace ? O_TRUNC : 0) |
                                                  O_CLOEXEC, 0666);
        if (file->descriptor < 0)
            return AccessDenied;
    }
    // FILE_OPENED, FILE_CREATED, FILE_OVERWRITTEN, FILE_SUPERSEDED
    const unsigned result[2] = {Success, !exists ? 2u : !replace ? 1u : disposition == 0 ? 0u : 3u};
    return memory->Put(block, result) && memory->Put(out, NewHandle(file, access)) ? Success : AccessViolation;
}
unsigned Kernel::NtCreateFile(Thread &, const unsigned *a) { return OpenFile(a[0], a[1], a[2], a[3], a[7], a[8]); }
unsigned Kernel::NtOpenFile(Thread &, const unsigned *a) { return OpenFile(a[0], a[1], a[2], a[3], 1, a[5]); }
unsigned Kernel::Transfer(const unsigned *a, bool write)
{
    // (file, event, apc, apc context, status block, buffer, bytes, offset, key)
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    if (file->directory)
        return InvalidDeviceRequest;
    long long offset = file->position;
    if (a[7] && !memory->Get(a[7], offset))
        return AccessViolation;
    if (offset == -2)    // FILE_USE_FILE_POINTER_POSITION
        offset = file->position;
    if (offset == -1 && write)    // FILE_WRITE_TO_END_OF_FILE
        offset = lseek(file->descriptor, 0, SEEK_END);
    if (offset < 0)
        return InvalidParameter;
    std::vector<unsigned char> bytes(a[6]);
    if (write && !memory->Read(a[5], bytes.data(), a[6]))
        return AccessViolation;
    const ssize_t done = write ? pwrite(file->descriptor, bytes.data(), bytes.size(), offset)
                               : pread(file->descriptor, bytes.data(), bytes.size(), offset);
    if (done < 0)
        return AccessDenied;
    status = !write && !done && a[6] ? EndOfFile : Success;
    if (!write && !memory->Write(a[5], bytes.data(), unsigned(done)))
        return AccessViolation;
    file->position = offset + done;
    const unsigned result[2] = {status, unsigned(done)};
    if (!memory->Put(a[4], result))
        return AccessViolation;
    unsigned ignored;
    if (const auto event = a[1] ? Get<Event>(a[1], Kind::Event, ignored) : nullptr)
        event->Set(true);
    return status;
}
unsigned Kernel::NtReadFile(Thread &thread, const unsigned *a)
{
    if (const auto device = std::dynamic_pointer_cast<InputDevice>(Referenced(thread, a[0])))
        return ReadInput(thread, *device, a);
    return Transfer(a, false);
}
unsigned Kernel::NtWriteFile(Thread &, const unsigned *a) { return Transfer(a, true); }
unsigned Kernel::NtFlushBuffersFile(Thread &, const unsigned *a)
{
    unsigned status;
    if (!Get<File>(a[0], Kind::File, status))
        return status;
    const unsigned result[2] = {};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
struct Basic    // FILE_BASIC_INFORMATION
{
    unsigned long long created, read, written, changed;
    unsigned attributes, pad;
};
static Basic BasicOf(const struct stat &info)
{
    auto time = [](long long seconds) { return 116444736000000000ull + (unsigned long long)seconds * 10000000; };
    return {time(info.st_mtime), time(info.st_atime), time(info.st_mtime), time(info.st_ctime),
            S_ISDIR(info.st_mode) ? 0x10u : 0x20u, 0};
}
// Writes what fits and says so: names at the end of a structure may be cut,
// the part in front of them may not.
unsigned Kernel::Inform(const unsigned *a, const std::vector<unsigned char> &out, unsigned least)
{
    if (a[3] < least)
        return InfoLengthMismatch;
    const unsigned bytes = std::min(a[3], unsigned(out.size()));
    const unsigned result[2] = {bytes < out.size() ? unsigned(BufferOverflow) : unsigned(Success), bytes};
    return memory->Write(a[2], out.data(), bytes) && memory->Put(a[1], result) ? result[0] : AccessViolation;
}
unsigned Kernel::NtQueryInformationFile(Thread &, const unsigned *a)
{
    // (file, status block, buffer, bytes, class)
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    struct stat info;
    if (stat(file->path.c_str(), &info))
        return ObjectNameNotFound;
    // FileAllInformation is most of the others, one behind the other.
    const Basic basic = BasicOf(info);
    const unsigned long long size = file->directory ? 0 : info.st_size, allocated = (size + 0xfff) & ~0xfffull, id = info.st_ino;
    std::u16string name = file->name.substr(std::min(file->name.size(), file->name.find(u':') + 1));
    if (name.empty())
        name = u"\\";
    const unsigned links = 1, length = unsigned(name.size() * 2), access = 0x1f01ff;
    std::vector<unsigned char> all(100 + length);
    auto put = [&](unsigned at, const void *from, size_t bytes) { memcpy(all.data() + at, from, bytes); };
    put(0, &basic, 40);
    put(40, &allocated, 8);
    put(48, &size, 8);
    put(56, &links, 4);
    all[60] = file->remove;
    all[61] = file->directory;
    put(64, &id, 8);
    put(76, &access, 4);
    put(80, &file->position, 8);
    put(96, &length, 4);
    put(100, name.data(), length);
    auto part = [&](unsigned from, unsigned bytes) {
        return Inform(a, std::vector<unsigned char>(all.begin() + from, all.begin() + from + bytes), bytes);
    };
    switch (a[4])
    {
    case 4: return part(0, 40);      // FileBasicInformation
    case 5: return part(40, 24);     // FileStandardInformation
    case 6: return part(64, 8);      // FileInternalInformation
    case 7: return part(72, 4);      // FileEaInformation
    case 8: return part(76, 4);      // FileAccessInformation
    case 9: return Inform(a, std::vector<unsigned char>(all.begin() + 96, all.end()), 8);    // FileNameInformation
    case 14: return part(80, 8);     // FilePositionInformation
    case 16: return part(88, 4);     // FileModeInformation
    case 17: return part(92, 4);     // FileAlignmentInformation
    case 18: return Inform(a, all, 104);
    case 22: return Inform(a, {}, 0);    // FileStreamInformation: no streams to name
    case 34:    // FileNetworkOpenInformation
    {
        std::vector<unsigned char> out(56);
        memcpy(out.data(), &basic, 32);
        memcpy(out.data() + 32, &allocated, 8);
        memcpy(out.data() + 40, &size, 8);
        memcpy(out.data() + 48, &basic.attributes, 4);
        return Inform(a, out, 56);
    }
    case 35:    // FileAttributeTagInformation
    {
        std::vector<unsigned char> out(8);
        memcpy(out.data(), &basic.attributes, 4);
        return Inform(a, out, 8);
    }
    }
    return InvalidInfoClass;
}
unsigned Kernel::NtSetInformationFile(Thread &, const unsigned *a)
{
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    long long value = 0;
    if (!memory->Read(a[2], &value, a[4] == 13 ? 1 : 8))
        return AccessViolation;
    if (a[4] == 13)    // FileDispositionInformation
        file->remove = value & 0xff;
    else if (a[4] == 14)
        file->position = value;
    else if (a[4] == 20)    // FileEndOfFileInformation
    {
        if (file->directory || value < 0 || ftruncate(file->descriptor, value))
            return InvalidParameter;
    }
    else if (a[4] == 10)    // FileRenameInformation: replace, folder, bytes, name
    {
        unsigned head[3];
        if (!memory->Read(a[2], head, 12))
            return AccessViolation;
        std::u16string name(head[2] / 2, 0);
        if (!memory->Read(a[2] + 12, name.data(), unsigned(name.size() * 2)))
            return AccessViolation;
        if (name.empty() || name[0] != u'\\')    // beside where it is
            name = file->name.substr(0, file->name.rfind(u'\\') + 1) + name;
        bool exists, parent;
        const std::string path = HostPath(name, exists, parent);
        if (path.empty() || !parent)
            return ObjectPathNotFound;
        if (exists && !(head[0] & 0xff) && path != file->path)
            return ObjectNameCollision;
        if (rename(file->path.c_str(), path.c_str()))
            return AccessDenied;
        file->path = path;
        file->name = name;
    }
    else if (a[4] != 4 && a[4] != 19)    // times and allocation are left alone
        return InvalidInfoClass;
    const unsigned result[2] = {};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
unsigned Kernel::NtQueryVolumeInformationFile(Thread &, const unsigned *a)
{
    unsigned status;
    if (!Get<File>(a[0], Kind::File, status))
        return status;
    // A disk of 4 GB, half of it free, in clusters of 4 KB. The real size of
    // the host's is more than some old programs can count.
    constexpr unsigned Clusters = 0x100000, Free = 0x80000, Sectors = 8, Sector = 512;
    std::vector<unsigned> out;
    switch (a[4])
    {
    case 1:    // FileFsVolumeInformation: created, serial number, no label
        out = {0, 0, 0x4e583938, 0, 0, 0};
        break;
    case 3:    // FileFsSizeInformation
        out = {Clusters, 0, Free, 0, Sectors, Sector};
        break;
    case 4:    // FileFsDeviceInformation: a disk, mounted
        out = {7, 0x20};
        break;
    case 5:    // FileFsAttributeInformation
        out = {7, 255, 8, 'N' | 'T' << 16, 'F' | 'S' << 16};
        break;
    case 7:    // FileFsFullSizeInformation
        out = {Clusters, 0, Free, 0, Free, 0, Sectors, Sector};
        break;
    default:
        return InvalidInfoClass;
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(out.data());
    const unsigned size = unsigned(out.size() * 4);
    return Inform(a, std::vector<unsigned char>(bytes, bytes + size), a[4] == 5 ? 12 : size);
}
unsigned Kernel::NtQueryAttributesFile(Thread &, const unsigned *a)
{
    std::u16string name;
    if (const unsigned status = ReadName(a[0], name))
        return status;
    bool exists, parent;
    const std::string path = HostPath(name, exists, parent);
    struct stat info;
    if (!parent || path.empty())
        return ObjectPathNotFound;
    if (!exists || stat(path.c_str(), &info))
        return ObjectNameNotFound;
    return memory->Put(a[1], BasicOf(info)) ? Success : AccessViolation;
}
unsigned Kernel::NtQueryFullAttributesFile(Thread &, const unsigned *a)
{
    std::u16string name;
    if (const unsigned status = ReadName(a[0], name))
        return status;
    bool exists, parent;
    const std::string path = HostPath(name, exists, parent);
    struct stat info;
    if (!parent || path.empty())
        return ObjectPathNotFound;
    if (!exists || stat(path.c_str(), &info))
        return ObjectNameNotFound;
    const Basic basic = BasicOf(info);
    const unsigned long long size = S_ISDIR(info.st_mode) ? 0 : info.st_size;
    // FILE_NETWORK_OPEN_INFORMATION: times, allocated, size, attributes
    const unsigned long long out[7] = {basic.created, basic.read, basic.written, basic.changed, (size + 0xfff) & ~0xfffull, size, basic.attributes};
    return memory->Put(a[1], out) ? Success : AccessViolation;
}
static std::u16string Widen(const std::string &text)
{
    std::u16string out;
    for (size_t i = 0; i < text.size();)
    {
        const unsigned char c = text[i++];
        unsigned value = c < 0x80 ? c : c < 0xe0 ? c & 31 : c < 0xf0 ? c & 15 : c & 7;
        for (int more = c < 0xc0 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3; more && i < text.size(); --more)
            value = value << 6 | (text[i++] & 63);
        if (value >= 0x10000)
            out += char16_t(0xd7c0 + (value >> 10)), value = 0xdc00 | (value & 0x3ff);
        out += char16_t(value);
    }
    return out;
}
// The patterns of FsRtlIsNameInExpression. KERNEL32 writes "<" for a star
// that stops at the last dot, ">" for a question mark that may also stand for
// nothing before a dot or the end, and a quotation mark for a dot or the end.
static bool Matches(const char *pattern, const char *name)
{
    for (; *pattern; ++pattern)
        switch (*pattern)
        {
        case '*':
            for (const char *at = name;; ++at)
                if (Matches(pattern + 1, at))
                    return true;
                else if (!*at)
                    return false;
        case '<':
        {
            const char *const dot = strrchr(name, '.');
            for (const char *at = name;; ++at)
                if (Matches(pattern + 1, at))
                    return true;
                else if (!*at || at == dot)
                    return false;
        }
        case '>':
            if (*name && *name != '.')
                ++name;
            break;
        case '"':
            if (*name == '.')
                ++name;
            else if (*name)
                return false;
            break;
        case '?':
            if (!*name++)
                return false;
            break;
        default:
            if (tolower((unsigned char)*pattern) != tolower((unsigned char)*name))
                return false;
            ++name;
        }
    return !*name;
}
unsigned Kernel::NtQueryDirectoryFile(Thread &, const unsigned *a)
{
    // (file, event, apc, context, status block, buffer, bytes, class, one, pattern, restart)
    unsigned status;
    const auto folder = Get<File>(a[0], Kind::File, status);
    if (!folder)
        return status;
    if (!folder->directory)
        return InvalidParameter;
    // Where the name stands in each class, and the identity of the file.
    unsigned name_at, id_at = 0;
    switch (a[7])
    {
    case 1: name_at = 64; break;                    // FileDirectoryInformation
    case 2: name_at = 68; break;                    // FileFullDirectoryInformation
    case 3: name_at = 94; break;                    // FileBothDirectoryInformation
    case 12: name_at = 12; break;                   // FileNamesInformation
    case 37: name_at = 104, id_at = 96; break;      // FileIdBothDirectoryInformation
    case 38: name_at = 80, id_at = 72; break;       // FileIdFullDirectoryInformation
    default: return InvalidInfoClass;
    }
    const bool first = !folder->listed;
    if (first || (a[10] & 0xff))
    {
        std::u16string wanted;
        if (a[9] && !ReadString(a[9], wanted))
            return AccessViolation;
        const std::string pattern = wanted.empty() ? "*" : Narrow(wanted);
        folder->names.clear();
        folder->listed = true;
        if (DIR *list = opendir(folder->path.c_str()))
        {
            while (const dirent *entry = readdir(list))
                if (Matches(pattern.c_str(), entry->d_name))
                    folder->names.push_back(entry->d_name);
            closedir(list);
        }
        // As on NTFS: sorted, the two folders of dots in front.
        std::sort(folder->names.begin(), folder->names.end(), [](const std::string &x, const std::string &y) {
            const bool dots = x == "." || x == "..", other = y == "." || y == "..";
            return dots != other ? dots : strcasecmp(x.c_str(), y.c_str()) < 0;
        });
    }
    std::vector<unsigned char> out;
    size_t last = 0;
    while (!folder->names.empty())
    {
        const std::string name = folder->names.front();
        const std::u16string wide = Widen(name);
        struct stat info;
        if (stat((folder->path + "/" + name).c_str(), &info))
        {
            folder->names.pop_front();
            continue;
        }
        const size_t at = (out.size() + 7) & ~size_t(7), bytes = name_at + wide.size() * 2;
        if (at + bytes > a[6])
        {
            if (out.empty())
                return BufferOverflow;
            break;
        }
        std::vector<unsigned char> entry(bytes);
        const unsigned length = unsigned(wide.size() * 2);
        if (a[7] == 12)
            memcpy(entry.data() + 8, &length, 4);
        else
        {
            const Basic basic = BasicOf(info);
            const unsigned long long size = S_ISDIR(info.st_mode) ? 0 : info.st_size, allocated = (size + 0xfff) & ~0xfffull;
            memcpy(entry.data() + 8, &basic, 32);
            memcpy(entry.data() + 40, &size, 8);
            memcpy(entry.data() + 48, &allocated, 8);
            memcpy(entry.data() + 56, &basic.attributes, 4);
            memcpy(entry.data() + 60, &length, 4);
            const unsigned long long id = info.st_ino;
            if (id_at)
                memcpy(entry.data() + id_at, &id, 8);
        }
        memcpy(entry.data() + name_at, wide.data(), length);
        if (!out.empty())
        {
            const unsigned next = unsigned(at - last);
            memcpy(out.data() + last, &next, 4);
        }
        out.resize(at);
        out.insert(out.end(), entry.begin(), entry.end());
        last = at;
        folder->names.pop_front();
        if (a[8] & 0xff)
            break;
    }
    if (out.empty())
        return first ? NoSuchFile : NoMoreFiles;
    const unsigned result[2] = {Success, unsigned(out.size())};
    if (!memory->Write(a[5], out.data(), unsigned(out.size())) || !memory->Put(a[4], result))
        return AccessViolation;
    unsigned ignored;
    if (const auto event = a[1] ? Get<Event>(a[1], Kind::Event, ignored) : nullptr)
        event->Set(true);
    return Success;
}
unsigned Kernel::NtFsControlFile(Thread &, const unsigned *a)
{
    // NTDLL asks at the start whether the volume of the current folder is
    // mounted (FSCTL_IS_VOLUME_MOUNTED).
    const unsigned result[2] = {};
    if (a[5] != 0x90028)
        return InvalidDeviceRequest;
    return memory->Put(a[4], result) ? Success : AccessViolation;
}
} // namespace Nt
