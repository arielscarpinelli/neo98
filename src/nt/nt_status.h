// SPDX-License-Identifier: GPL-2.0-or-later
// The NTSTATUS values NeoXP's kernel answers (ntstatus.h of the Windows SDK).
#pragma once
namespace Nt
{
enum Status : unsigned
{
    Success = 0, WaitAbandoned = 0x80, UserApc = 0xc0, Alerted = 0x101, Timeout = 0x102, Pending = 0x103,
    ObjectNameExists = 0x40000000, ImageNotAtBase = 0x40000003,
    GuardPage = 0x80000001, Misalignment = 0x80000002, Breakpoint = 0x80000003, SingleStep = 0x80000004,
    BufferOverflow = 0x80000005, NoMoreFiles = 0x80000006,
    Unsuccessful = 0xc0000001, NotImplemented = 0xc0000002, InvalidInfoClass = 0xc0000003,
    InfoLengthMismatch = 0xc0000004, AccessViolation = 0xc0000005, InvalidHandle = 0xc0000008,
    InvalidParameter = 0xc000000d, NoSuchFile = 0xc000000f, InvalidDeviceRequest = 0xc0000010, EndOfFile = 0xc0000011,
    NoMemory = 0xc0000017, ConflictingAddresses = 0xc0000018, NotMappedView = 0xc0000019,
    IllegalInstruction = 0xc000001d, AccessDenied = 0xc0000022, BufferTooSmall = 0xc0000023,
    ObjectTypeMismatch = 0xc0000024, NotCommitted = 0xc000002d, ObjectNameInvalid = 0xc0000033,
    ObjectNameNotFound = 0xc0000034, ObjectNameCollision = 0xc0000035, ObjectPathNotFound = 0xc000003a,
    InvalidPageProtection = 0xc0000045, MutantNotOwned = 0xc0000046, SemaphoreLimit = 0xc0000047,
    SectionTooBig = 0xc0000040, InvalidImage = 0xc000007b, IntegerDivide = 0xc0000094, PrivilegedInstruction = 0xc0000096,
    FileIsDirectory = 0xc00000ba, NotSupported = 0xc00000bb, NotADirectory = 0xc0000103, ThreadIsTerminating = 0xc000004b,
    FreeVmNotAtBase = 0xc000009f, MemoryNotAllocated = 0xc00000a0,
};
inline bool Good(unsigned status) { return int(status) >= 0; }
} // namespace Nt
