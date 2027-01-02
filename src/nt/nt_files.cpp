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
#include <sys/xattr.h>
#include <unistd.h>
namespace Nt
{
// What is locked in the files of this run, whoever opened them.
struct FileLock
{
    const File *owner;
    dev_t device;
    ino_t inode;
    unsigned long long from, length;
    bool exclusive;
};
static std::vector<FileLock> file_locks;
File::~File()
{
    std::erase_if(file_locks, [this](const FileLock &lock) { return lock.owner == this; });
    if (descriptor >= 0)
        close(descriptor);
    if (remove)
        directory ? rmdir(path.c_str()) : unlink(path.c_str());
}
// Read-only, hidden, system and archive have no place in a host's file, so they
// go beside it. Where the file system keeps nothing beside files they are lost.
static const char attribute_name[] = "user.neoxp.attributes";
static unsigned StoredAttributes(const std::string &path, bool directory)
{
    unsigned char value = directory ? 0 : 0x20;
#ifdef __APPLE__
    getxattr(path.c_str(), attribute_name, &value, 1, 0, 0);
#else
    getxattr(path.c_str(), attribute_name, &value, 1);
#endif
    const unsigned all = (value & 0x27) | (directory ? 0x10 : 0);
    return all ? all : 0x80;    // FILE_ATTRIBUTE_NORMAL
}
static void StoreAttributes(const std::string &path, bool directory, unsigned attributes)
{
    const unsigned char value = attributes & 0x27;
    if (((StoredAttributes(path, directory) ^ value) & 0x27) == 0)
        return;
#ifdef __APPLE__
    setxattr(path.c_str(), attribute_name, &value, 1, 0, 0);
#else
    setxattr(path.c_str(), attribute_name, &value, 1, 0);
#endif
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
// The bytes of a file that a section can write to: what is written into a
// view is in the file at once and the other way round, as the host sees to it.
std::shared_ptr<HostMemory> Kernel::MappedFile(const File &file, unsigned size, bool make)
{
    struct stat info;
    if (file.descriptor < 0 || fstat(file.descriptor, &info))
        return nullptr;
    auto &known = mapped_files[{(unsigned long long)info.st_dev, (unsigned long long)info.st_ino}];
    auto memory = known.lock();
    if ((memory && memory->size >= size) || !make)
        return memory;
    if ((fcntl(file.descriptor, F_GETFL) & O_ACCMODE) != O_RDWR || (info.st_size < off_t(size) && ftruncate(file.descriptor, off_t(size))))
        return nullptr;
    memory = std::make_shared<HostMemory>(size, file.descriptor);
    if (!memory->bytes)
        return nullptr;
    known = memory;
    return memory;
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
static bool IsNetwork(std::u16string_view device)
{
    return device == u"\\DEVICE\\AFD" || device.starts_with(u"\\DEVICE\\AFD\\") || device == u"\\DEVICE\\TCP" || device == u"\\DEVICE\\UDP" || device == u"\\DEVICE\\IP" ||
           device == u"\\DEVICE\\{4E454F58-5000-4E45-5400-000000000001}";    // the card, CardId of nt_net.cpp
}
// Whether a process runs a program or a library from this file. It can not be
// written to or deleted then; the cleaner of InstallShield waits for that.
bool Kernel::Runs(const std::string &path) const
{
    for (const auto &process : processes)
        if (!process->done && process->memory)
            for (const auto &[base, region] : process->memory->Regions())
                if (region.type == Mem::Image && region.file == path)
                    return true;
    return false;
}
unsigned Kernel::OpenFile(unsigned out, unsigned access, unsigned attributes, unsigned block, unsigned disposition,
                          unsigned choices, unsigned wanted)
{
    std::u16string name;
    if (const unsigned status = ReadName(attributes, name))
        return status;
    if (IsPipe(name))
    {
        std::shared_ptr<PipeEnd> end;
        const unsigned status = OpenPipe(name, choices, end), opened[2] = {status, 1};
        if (status)
            return status;
        return memory->Put(block, opened) && memory->Put(out, NewHandle(end, access)) ? Success : AccessViolation;
    }
    if (const auto device = InputNamed(name))
    {
        const unsigned opened[2] = {Success, 1};
        return memory->Put(block, opened) && memory->Put(out, NewHandle(device, access)) ? Success : AccessViolation;
    }
    if (Resolve(name) == u"\\DEVICE\\KSECDD")
    {
        const auto device = std::make_shared<KernelObject>(types["File"]);
        device->name = u"\\Device\\KsecDD";
        const unsigned opened[2] = {Success, 1};
        return memory->Put(block, opened) && memory->Put(out, NewHandle(device, access)) ? Success : AccessViolation;
    }
    if (DeviceName(name) == u"\\DEVICE\\NEOSOUND")
    {
        const unsigned opened[2] = {Success, 1};
        return memory->Put(block, opened) && memory->Put(out, NewHandle(NewSoundStream(), access)) ? Success : AccessViolation;
    }
    if (DeviceName(name) == u"\\DEVICE\\NEOOPENGL")
    {
        const unsigned opened[2] = {Success, 1};
        return memory->Put(block, opened) && memory->Put(out, NewHandle(NewOpenGLProgram(), access)) ? Success : AccessViolation;
    }
    if (DeviceName(name) == u"\\DEVICE\\NEOGLIDE")
    {
        const unsigned opened[2] = {Success, 1};
        const auto program = NewGlideProgram();
        if (!program)
            return ObjectNameNotFound;
        return memory->Put(block, opened) && memory->Put(out, NewHandle(program, access)) ? Success : AccessViolation;
    }
    bool exists, parent;
    const std::string path = HostPath(name, exists, parent);
    // A device that is not there, like those of NETBT.SYS.
    if (const auto device = DeviceName(name); (device.starts_with(u"\\DEVICE\\") && !device.starts_with(u"\\DEVICE\\HARDDISKVOLUME")) || (device.starts_with(u"\\??\\") && device.find(u'\\', 4) == device.npos))
        return ObjectNameNotFound;
    if (path.empty() || !parent)
        return ObjectPathNotFound;
    struct stat info = {};
    if (exists && stat(path.c_str(), &info))
        return ObjectNameNotFound;
    const bool directory = exists ? S_ISDIR(info.st_mode) : choices & 1;
    if (exists && !directory && name.ends_with(u'\\'))
        return 0xc0000033;    // STATUS_OBJECT_NAME_INVALID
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
        if (exists && write && Runs(path))
            return 0xc0000043;    // STATUS_SHARING_VIOLATION
        if (exists && file->remove && Runs(path))
            return 0xc0000121;    // STATUS_CANNOT_DELETE
        file->descriptor = open(path.c_str(), (write ? O_RDWR : O_RDONLY) | (exists ? 0 : O_CREAT) | O_CLOEXEC, 0666);
        if (file->descriptor < 0)
            return AccessDenied;
        if (replace && MappedFile(*file, 0, false))
            return 0xc0000243;    // STATUS_USER_MAPPED_FILE
        if (replace && ftruncate(file->descriptor, 0))
            return AccessDenied;
    }
    if (!exists || replace)
        StoreAttributes(path, directory, wanted | (directory ? 0 : 0x20));
    // FILE_OPENED, FILE_CREATED, FILE_OVERWRITTEN, FILE_SUPERSEDED
    const unsigned result[2] = {Success, !exists ? 2u : !replace ? 1u : disposition == 0 ? 0u : 3u};
    return memory->Put(block, result) && memory->Put(out, NewHandle(file, access)) ? Success : AccessViolation;
}
unsigned Kernel::NtLockFile(Thread &, const unsigned *a)
{
    // (file, event, APC, its context, result, offset, length, key, fail at once, exclusive)
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    unsigned long long from, length;
    struct stat info;
    if (!memory->Get(a[5], from) || !memory->Get(a[6], length))
        return AccessViolation;
    if (file->descriptor < 0 || fstat(file->descriptor, &info))
        return InvalidParameter;
    for (const auto &lock : file_locks)
        if (lock.device == info.st_dev && lock.inode == info.st_ino && from < lock.from + lock.length && lock.from < from + length &&
            (lock.exclusive || (a[9] & 0xff)))
        {
            if (!(a[8] & 0xff))
                Log("a wait for a lock of a file is not there yet");
            return 0xc0000055;    // STATUS_LOCK_NOT_GRANTED
        }
    file_locks.push_back({file.get(), info.st_dev, info.st_ino, from, length, (a[9] & 0xff) != 0});
    const unsigned result[2] = {Success, 0};
    if (a[1])
        if (const auto event = Get<Event>(a[1], Kind::Event, status))
            event->Set(true), Wake();
    return memory->Put(a[4], result) ? Success : AccessViolation;
}
unsigned Kernel::NtUnlockFile(Thread &, const unsigned *a)    // (file, result, offset, length, key)
{
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    unsigned long long from, length;
    if (!memory->Get(a[2], from) || !memory->Get(a[3], length))
        return AccessViolation;
    const auto lock = std::find_if(file_locks.begin(), file_locks.end(), [&](const FileLock &one) {
        return one.owner == file.get() && one.from == from && one.length == length;
    });
    if (lock == file_locks.end())
        return 0xc000007e;    // STATUS_RANGE_NOT_LOCKED
    file_locks.erase(lock);
    const unsigned result[2] = {Success, 0};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
unsigned Kernel::NtDeleteFile(Thread &, const unsigned *a)
{
    std::u16string name;
    if (const unsigned status = ReadName(a[0], name))
        return status;
    bool exists, parent;
    const std::string path = HostPath(name, exists, parent);
    if (!exists)
        return parent ? unsigned(ObjectNameNotFound) : 0xc000003a;    // STATUS_OBJECT_PATH_NOT_FOUND
    return remove(path.c_str()) ? AccessDenied : Success;
}
unsigned Kernel::NtCreateFile(Thread &, const unsigned *a)
{
    std::u16string name;
    if (const unsigned status = ReadName(a[2], name))
        return status;
    if (const auto device = DeviceName(name); IsNetwork(device))
        return OpenNetwork(device, a);
    return OpenFile(a[0], a[1], a[2], a[3], a[7], a[8], a[5]);
}
unsigned Kernel::NtOpenFile(Thread &, const unsigned *a)
{
    std::u16string name;
    if (const unsigned status = ReadName(a[2], name))
        return status;
    const unsigned create[11] = {a[0], a[1], a[2], a[3]};
    if (const auto device = DeviceName(name); IsNetwork(device))
        return OpenNetwork(device, create);
    return OpenFile(a[0], a[1], a[2], a[3], 1, a[5]);
}
// A transfer is over: tells those who wait for it.
unsigned Kernel::Transferred(Thread &thread, File &file, const unsigned *a, unsigned status, unsigned done)
{
    const unsigned result[2] = {status, done};
    if (!memory->Put(a[4], result))
        return AccessViolation;
    unsigned ignored;
    if (const auto event = a[1] ? Get<Event>(a[1], Kind::Event, ignored) : nullptr)
        event->Set(true), Wake();
    if (a[2] && status != EndOfFile)
        thread.apcs.push_back({a[2], a[3], a[4], 0});
    else if (file.completion && a[3] && status != EndOfFile)
    {
        file.completion->packets.push_back({file.completion_key, a[3], status, done});
        Wake();
    }
    return status;
}
unsigned Kernel::Transfer(Thread &thread, const unsigned *a, bool write)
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
    return Transferred(thread, *file, a, status, unsigned(done));
}
unsigned Kernel::NtReadFile(Thread &thread, const unsigned *a)
{
    if (const auto end = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])))
        return ReadPipe(thread, *end, a);
    if (const auto device = std::dynamic_pointer_cast<InputDevice>(Referenced(thread, a[0])))
        return ReadInput(thread, *device, a);
    if (const auto end = std::dynamic_pointer_cast<KernelObject>(Referenced(thread, a[0])); end && end->name == u"\\Device\\Afd")
        return TransferSocket(thread, *end, a, false);
    return Transfer(thread, a, false);
}
unsigned Kernel::NtWriteFile(Thread &thread, const unsigned *a)
{
    if (const auto end = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])))
        return WritePipe(thread, *end, a);
    if (const auto end = std::dynamic_pointer_cast<KernelObject>(Referenced(thread, a[0])); end && end->name == u"\\Device\\Afd")
        return TransferSocket(thread, *end, a, true);
    return Transfer(thread, a, true);
}
// One transfer whose pages lie apart: a list of their addresses, 64 bits each.
unsigned Kernel::TransferPages(Thread &thread, const unsigned *a, bool write)
{
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    long long offset = 0;
    if (!a[7] || !memory->Get(a[7], offset) || offset < 0 || a[6] & 0xfff)
        return InvalidParameter;
    if (file->directory)
        return InvalidDeviceRequest;
    std::vector<unsigned char> bytes(a[6]);
    std::vector<unsigned long long> pages(a[6] >> 12);
    if (!memory->Read(a[5], pages.data(), unsigned(pages.size() * 8)))
        return AccessViolation;
    if (write)
        for (size_t i = 0; i < pages.size(); ++i)
            if (!memory->Read(unsigned(pages[i]), &bytes[i << 12], 0x1000))
                return AccessViolation;
    const ssize_t done = write ? pwrite(file->descriptor, bytes.data(), bytes.size(), offset)
                               : pread(file->descriptor, bytes.data(), bytes.size(), offset);
    if (done < 0)
        return AccessDenied;
    if (!write)
        for (size_t i = 0; i < pages.size() && (i << 12) < size_t(done); ++i)
            if (!memory->Write(unsigned(pages[i]), &bytes[i << 12], unsigned(std::min<size_t>(0x1000, size_t(done) - (i << 12)))))
                return AccessViolation;
    return Transferred(thread, *file, a, !write && !done && a[6] ? unsigned(EndOfFile) : unsigned(Success), unsigned(done));
}
unsigned Kernel::NtWriteFileGather(Thread &thread, const unsigned *a) { return TransferPages(thread, a, true); }
unsigned Kernel::NtReadFileScatter(Thread &thread, const unsigned *a) { return TransferPages(thread, a, false); }
unsigned Kernel::NtFlushBuffersFile(Thread &thread, const unsigned *a)
{
    unsigned status;
    if (!std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])) && !Get<File>(a[0], Kind::File, status))
        return status;
    const unsigned result[2] = {};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
struct Basic    // FILE_BASIC_INFORMATION
{
    unsigned long long created, read, written, changed;
    unsigned attributes, pad;
};
static Basic BasicOf(const struct stat &info, const std::string &path)
{
    auto time = [](long long seconds) { return 116444736000000000ull + (unsigned long long)seconds * 10000000; };
    return {time(info.st_mtime), time(info.st_atime), time(info.st_mtime), time(info.st_ctime),
            StoredAttributes(path, S_ISDIR(info.st_mode)), 0};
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
unsigned Kernel::NtQueryInformationFile(Thread &thread, const unsigned *a)
{
    if (const auto end = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])))
        return QueryPipe(*end, a);
    // (file, status block, buffer, bytes, class)
    unsigned status;
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    struct stat info;
    if (stat(file->path.c_str(), &info))
        return ObjectNameNotFound;
    // FileAllInformation is most of the others, one behind the other.
    const Basic basic = BasicOf(info, file->path);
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
unsigned Kernel::NtSetInformationFile(Thread &thread, const unsigned *a)
{
    if (const auto end = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])))
        return SetPipe(*end, a);
    unsigned status;
    if (const auto socket = Referenced(thread, a[0]); socket && a[4] == 30 && socket->name == u"\\Device\\Afd")
    {
        unsigned words[2];
        if (!memory->Get(a[2], words))
            return AccessViolation;
        const auto port = Get<Completion>(words[0], Kind::Completion, status);
        return port ? (SetSocketCompletion(*socket, port, words[1]), memory->Put(a[1], std::array<unsigned, 2>{}) ? Success : AccessViolation) : status;
    }
    const auto file = Get<File>(a[0], Kind::File, status);
    if (!file)
        return status;
    long long value = 0;
    if (!memory->Read(a[2], &value, a[4] == 13 ? 1 : 8))
        return AccessViolation;
    if (a[4] == 13)    // FileDispositionInformation
    {
        if ((value & 0xff) && !file->directory && Runs(file->path))
            return 0xc0000121;    // STATUS_CANNOT_DELETE
        file->remove = value & 0xff;
    }
    else if (a[4] == 14)
        file->position = value;
    else if (a[4] == 30)    // FileCompletionInformation: port, key
    {
        unsigned words[2];
        memcpy(words, &value, 8);
        file->completion = Get<Completion>(words[0], Kind::Completion, status);
        file->completion_key = words[1];
        if (!file->completion)
            return status;
    }
    else if (a[4] == 20)    // FileEndOfFileInformation
    {
        // A view whose bytes are gone would end this program, not just the guest.
        struct stat info;
        if (!file->directory && MappedFile(*file, 0, false) && !fstat(file->descriptor, &info) && value < info.st_size)
            return 0xc0000243;    // STATUS_USER_MAPPED_FILE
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
    else if (a[4] == 4)    // FileBasicInformation: 0 leaves a field alone
    {
        Basic basic;
        if (!memory->Get(a[2], basic))
            return AccessViolation;
        if (basic.attributes)
            StoreAttributes(file->path, file->directory, basic.attributes);
        timespec times[2];
        const unsigned long long given[2] = {basic.read, basic.written};
        for (int i = 0; i < 2; ++i)
        {
            const bool has = given[i] > 116444736000000000ull && given[i] < 0x8000000000000000ull;
            times[i].tv_sec = has ? time_t((given[i] - 116444736000000000ull) / 10000000) : 0;
            times[i].tv_nsec = has ? long(given[i] % 10000000) * 100 : UTIME_OMIT;
        }
        utimensat(AT_FDCWD, file->path.c_str(), times, 0);
    }
    else if (a[4] != 19)    // the allocation is the host's business
        return InvalidInfoClass;
    const unsigned result[2] = {};
    return memory->Put(a[1], result) ? Success : AccessViolation;
}
unsigned Kernel::NtQueryVolumeInformationFile(Thread &thread, const unsigned *a)
{
    unsigned status;
    const bool pipe = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])) != nullptr;
    if (!pipe && !Get<File>(a[0], Kind::File, status))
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
        out = {pipe ? 0x11u : 7u, pipe ? 0u : 0x20u};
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
    return memory->Put(a[1], BasicOf(info, path)) ? Success : AccessViolation;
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
    const Basic basic = BasicOf(info, path);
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
            const Basic basic = BasicOf(info, folder->path + "/" + name);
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
unsigned Kernel::NtFsControlFile(Thread &thread, const unsigned *a)
{
    if (const auto end = std::dynamic_pointer_cast<PipeEnd>(Referenced(thread, a[0])))
        return ControlPipe(thread, end, a);
    // NTDLL asks at the start whether the volume of the current folder is
    // mounted (FSCTL_IS_VOLUME_MOUNTED).
    const unsigned result[2] = {};
    if (a[5] != 0x90028)
        return InvalidDeviceRequest;
    return memory->Put(a[4], result) ? Success : AccessViolation;
}
} // namespace Nt
