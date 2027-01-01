// SPDX-License-Identifier: GPL-2.0-or-later
// Files: drive C: is a folder of the host, whose names are found without
// regard to case, as on a Windows disk.
#include "nt_kernel.h"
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
unsigned Kernel::NtReadFile(Thread &, const unsigned *a) { return Transfer(a, false); }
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
    unsigned char out[40] = {};
    unsigned bytes;
    if (a[4] == 4)
    {
        const Basic basic = BasicOf(info);
        memcpy(out, &basic, bytes = 40);
    }
    else if (a[4] == 5)    // FileStandardInformation
    {
        const long long size = file->directory ? 0 : info.st_size, allocated = (size + 4095) & ~4095ll;
        const unsigned links = 1;
        memcpy(out, &allocated, 8);
        memcpy(out + 8, &size, 8);
        memcpy(out + 16, &links, 4);
        out[20] = file->remove;
        out[21] = file->directory;
        bytes = 24;
    }
    else if (a[4] == 14)
        memcpy(out, &file->position, bytes = 8);
    else
        return InvalidInfoClass;
    if (a[3] < bytes)
        return InfoLengthMismatch;
    const unsigned result[2] = {Success, bytes};
    return memory->Write(a[2], out, bytes) && memory->Put(a[1], result) ? Success : AccessViolation;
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
    if (a[4] == 5)    // FileFsAttributeInformation
    {
        struct { unsigned attributes = 0x7, name = 255, bytes = 8; char16_t text[4] = {u'N', u'T', u'F', u'S'}; } volume;
        const unsigned count[2] = {Success, 20};
        if (a[3] < 20)
            return InfoLengthMismatch;
        return memory->Write(a[2], &volume, 20) && memory->Put(a[1], count) ? Success : AccessViolation;
    }
    if (a[4] != 4)    // FileFsDeviceInformation
        return InvalidInfoClass;
    if (a[3] < 8)
        return InfoLengthMismatch;
    const unsigned out[2] = {7, 0x20}, result[2] = {Success, 8};    // a disk, mounted
    return memory->Put(a[2], out) && memory->Put(a[1], result) ? Success : AccessViolation;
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
