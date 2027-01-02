// SPDX-License-Identifier: GPL-2.0-or-later
// Tokens: who a process or a thread acts for. The first one belongs to the
// system; LSASS makes the others when somebody logs on.
//
// They are kept and handed on as Windows does it, but nothing is refused on
// their account yet: there are no descriptors on objects to compare with.
#include "nt_kernel.h"
#include <algorithm>
#include <cstring>
#include <random>
namespace Nt
{
enum : unsigned { NoToken = 0xc000007c, NotAllAssigned = 0x106, NoSuchPrivilege = 0xc0000060 };
using Sid = std::vector<unsigned char>;
static Sid WellKnown(std::initializer_list<unsigned> parts)    // S-1-5-...
{
    Sid sid = {1, (unsigned char)parts.size(), 0, 0, 0, 0, 0, 5};
    for (const unsigned part : parts)
        sid.insert(sid.end(), reinterpret_cast<const unsigned char *>(&part), reinterpret_cast<const unsigned char *>(&part) + 4);
    return sid;
}
static std::vector<unsigned char> AllowAll(const Sid &first, const Sid &second)    // an ACL with two entries
{
    std::vector<unsigned char> acl = {2, 0, 0, 0, 2, 0, 0, 0};
    for (const Sid *sid : {&first, &second})
    {
        const unsigned size = unsigned(8 + sid->size());
        const unsigned char head[8] = {0, 0, (unsigned char)size, 0, 0, 0, 0, 0x10};    // GENERIC_ALL
        acl.insert(acl.end(), head, head + 8);
        acl.insert(acl.end(), sid->begin(), sid->end());
    }
    acl[2] = (unsigned char)acl.size();
    return acl;
}
unsigned long long Kernel::NewLuid() { return next_luid++; }
std::shared_ptr<Token> Kernel::SystemToken()
{
    if (!system_token)
    {
        system_token = std::make_shared<Token>(types["Token"]);
        auto &token = *system_token;
        token.id = NewLuid();
        token.modified = NewLuid();
        token.session_id = 0x3e7;
        token.user = {WellKnown({18}), 0};
        // The administrators, who own what the system makes; everyone; whoever logged on.
        token.groups = {{WellKnown({32, 544}), 0xe}, {{1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0}, 7}, {WellKnown({11}), 7}};
        for (unsigned luid = 2; luid <= 30; ++luid)
            token.privileges[luid] = 3;
        token.owner = token.groups[0].sid;
        token.group = token.user.sid;
        token.dacl = AllowAll(token.user.sid, token.owner);
        memcpy(token.source.data(), "*SYSTEM*", 8);
    }
    return system_token;
}
std::shared_ptr<Token> Kernel::TokenOf(Process &process)
{
    if (!process.token)
        process.token = SystemToken();
    return process.token;
}
std::shared_ptr<Token> Kernel::TokenOf(Thread &thread) { return thread.token ? thread.token : TokenOf(*thread.process); }
std::shared_ptr<Token> Kernel::CopyToken(const Token &token, bool primary, unsigned level)
{
    auto copy = std::make_shared<Token>(types["Token"]);
    copy->CopyFrom(token);
    copy->id = NewLuid();
    copy->primary = primary;
    copy->level = primary ? 0 : level;
    return copy;
}
std::shared_ptr<Token> Kernel::GetToken(Thread &thread, unsigned handle, unsigned &status)
{
    const auto object = Referenced(thread, handle);
    const auto token = std::dynamic_pointer_cast<Token>(object);
    status = !object ? InvalidHandle : token ? Success : ObjectTypeMismatch;
    return token;
}
void Token::CopyFrom(const Token &other)
{
    id = other.id, modified = other.modified, session_id = other.session_id, expires = other.expires;
    user = other.user, groups = other.groups, privileges = other.privileges;
    owner = other.owner, group = other.group, dacl = other.dacl, source = other.source;
    primary = other.primary, level = other.level, session = other.session;
}
// ----------------------------------------------------------------- questions
unsigned Kernel::TokenInformation(const Token &token, unsigned type, std::vector<unsigned char> &block, unsigned base)
{
    auto add = [&](std::initializer_list<unsigned> words) {
        for (const unsigned word : words)
            block.insert(block.end(), reinterpret_cast<const unsigned char *>(&word), reinterpret_cast<const unsigned char *>(&word) + 4);
    };
    auto append = [&](const std::vector<unsigned char> &bytes) { block.insert(block.end(), bytes.begin(), bytes.end()); };
    auto luid = [&](unsigned long long value) { add({unsigned(value), unsigned(value >> 32)}); };
    switch (type)
    {
    case 1:    // TokenUser
        add({base + 8, token.user.attributes});
        append(token.user.sid);
        break;
    case 2:    // TokenGroups
    {
        unsigned at = unsigned(4 + token.groups.size() * 8);
        add({unsigned(token.groups.size())});
        for (const auto &group : token.groups)
        {
            add({base + at, group.attributes});
            at += unsigned(group.sid.size());
        }
        for (const auto &group : token.groups)
            append(group.sid);
        break;
    }
    case 3:    // TokenPrivileges
        add({unsigned(token.privileges.size())});
        for (const auto &[privilege, attributes] : token.privileges)
            add({privilege, 0, attributes});
        break;
    case 4:    // TokenOwner
        add({base + 4});
        append(token.owner);
        break;
    case 5:    // TokenPrimaryGroup
        add({base + 4});
        append(token.group);
        break;
    case 6:    // TokenDefaultDacl
        add({token.dacl.empty() ? 0 : base + 4});
        append(token.dacl);
        break;
    case 7:    // TokenSource
        block.assign(token.source.begin(), token.source.end());
        break;
    case 8:    // TokenType
        add({token.primary ? 1u : 2u});
        break;
    case 9:    // TokenImpersonationLevel
        if (token.primary)
            return 0xc0000003;
        add({token.level});
        break;
    case 10:    // TokenStatistics
        luid(token.id), luid(token.session_id), luid(token.expires);
        add({token.primary ? 1u : 2u, token.level, 0x1000, 0x800, unsigned(token.groups.size()), unsigned(token.privileges.size())});
        luid(token.modified);
        break;
    case 11:    // TokenRestrictedSids: none
        add({0});
        break;
    case 12:    // TokenSessionId
        add({token.session});
        break;
    case 15:    // TokenSandBoxInert
        add({0});
        break;
    default:
        return InvalidInfoClass;
    }
    return Success;
}
unsigned Kernel::NtQueryInformationToken(Thread &thread, const unsigned *a)
{
    // (token, class, buffer, bytes, returned)
    unsigned status;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    std::vector<unsigned char> block;
    if ((status = TokenInformation(*token, a[1], block, a[2])))
        return status;
    if (a[4] && !memory->Put(a[4], unsigned(block.size())))
        return AccessViolation;
    if (a[3] < block.size())
        return BufferTooSmall;
    return memory->Write(a[2], block.data(), unsigned(block.size())) ? Success : AccessViolation;
}
// ----------------------------------------------------------------- what callers write
bool Kernel::ReadSid(unsigned address, std::vector<unsigned char> &sid)
{
    unsigned char head[2];
    if (!memory->Get(address, head) || head[1] > 15)
        return false;
    sid.resize(8 + head[1] * 4u);
    return memory->Read(address, sid.data(), unsigned(sid.size()));
}
bool Kernel::ReadAcl(unsigned address, std::vector<unsigned char> &acl)
{
    unsigned short head[4];
    acl.clear();
    if (!address)
        return true;
    if (!memory->Get(address, head) || head[1] < 8)
        return false;
    acl.resize(head[1]);
    return memory->Read(address, acl.data(), unsigned(acl.size()));
}
bool Kernel::ReadGroups(unsigned address, std::vector<Token::Group> &groups)
{
    unsigned count = 0;
    if (!memory->Get(address, count) || count > 1024)
        return false;
    groups.resize(count);
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned entry[2];
        if (!memory->Get(address + 4 + i * 8, entry) || !ReadSid(entry[0], groups[i].sid))
            return false;
        groups[i].attributes = entry[1];
    }
    return true;
}
bool Kernel::ReadPrivileges(unsigned address, std::vector<std::array<unsigned, 3>> &privileges)
{
    unsigned count = 0;
    if (!memory->Get(address, count) || count > 1024)
        return false;
    privileges.resize(count);
    return !count || memory->Read(address + 4, privileges.data(), count * 12);
}
// ------------------------------------------------------- making and changing
unsigned Kernel::NtCreateToken(Thread &, const unsigned *a)
{
    // (out, access, attributes, type, logon session, expires, user, groups,
    // privileges, owner, primary group, default list, source)
    const auto token = std::make_shared<Token>(types["Token"]);
    unsigned user[2], at = 0;
    std::vector<std::array<unsigned, 3>> privileges;
    if (!memory->Get(a[4], token->session_id) || !memory->Get(a[5], token->expires) || !memory->Get(a[6], user) ||
        !ReadSid(user[0], token->user.sid) || !ReadGroups(a[7], token->groups) || !ReadPrivileges(a[8], privileges) ||
        !memory->Get(a[10], at) || !ReadSid(at, token->group) || !memory->Read(a[12], token->source.data(), 16))
        return AccessViolation;
    token->user.attributes = user[1];
    for (const auto &[low, high, attributes] : privileges)
        token->privileges[low] = attributes;
    token->owner = token->user.sid;
    if (a[9] && (!memory->Get(a[9], at) || (at && !ReadSid(at, token->owner))))
        return AccessViolation;
    if (a[11] && (!memory->Get(a[11], at) || !ReadAcl(at, token->dacl)))
        return AccessViolation;
    token->id = NewLuid();
    token->modified = NewLuid();
    token->primary = a[3] == 1;
    if (!token->primary)
        token->level = LevelAt(a[2]);
    return memory->Put(a[0], NewHandle(token, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::LevelAt(unsigned attributes)
{
    // The level is in the quality of service behind the attributes.
    unsigned service = 0, level = 2;    // SecurityImpersonation
    if (attributes && memory->Get(attributes + 20, service) && service)
        memory->Get(service + 4, level);
    return level;
}
unsigned Kernel::NtDuplicateToken(Thread &thread, const unsigned *a)
{
    // (token, access, attributes, effective only, type, out)
    unsigned status;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    const auto copy = CopyToken(*token, a[4] == 1, LevelAt(a[2]));
    if (a[3] & 0xff)    // without what is switched off
        std::erase_if(copy->privileges, [](const auto &entry) { return !(entry.second & 2); });
    const Handle *handle = FindHandle(a[0]);
    return memory->Put(a[5], NewHandle(copy, a[1] ? a[1] : handle ? handle->access : 0xf01ff)) ? Success : AccessViolation;
}
unsigned Kernel::NtFilterToken(Thread &thread, const unsigned *a)
{
    // (token, flags, groups to switch off, privileges to drop, restricting, out)
    unsigned status;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    const auto copy = CopyToken(*token, token->primary, token->level);
    std::vector<Token::Group> groups;
    std::vector<std::array<unsigned, 3>> privileges;
    if ((a[2] && !ReadGroups(a[2], groups)) || (a[3] && !ReadPrivileges(a[3], privileges)))
        return AccessViolation;
    for (auto &group : copy->groups)
        for (const auto &off : groups)
            if (group.sid == off.sid)
                group.attributes = (group.attributes & ~7u) | 0x10;    // SE_GROUP_USE_FOR_DENY_ONLY
    if (a[1] & 1)    // DISABLE_MAX_PRIVILEGE: all but the one to walk through folders
        std::erase_if(copy->privileges, [](const auto &entry) { return entry.first != 23; });
    for (const auto &privilege : privileges)
        copy->privileges.erase(privilege[0]);
    const Handle *handle = FindHandle(a[0]);
    return memory->Put(a[5], NewHandle(copy, handle ? handle->access : 0xf01ff)) ? Success : AccessViolation;
}
unsigned Kernel::NtSetInformationToken(Thread &thread, const unsigned *a)    // (token, class, buffer, bytes)
{
    unsigned status, at = 0;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    if (!memory->Get(a[2], at))
        return AccessViolation;
    bool read = true;
    switch (a[1])
    {
    case 4: read = ReadSid(at, token->owner); break;
    case 5: read = ReadSid(at, token->group); break;
    case 6: read = ReadAcl(at, token->dacl); break;
    case 12: token->session = at; break;
    case 16: case 17: break;    // TokenAuditPolicy, TokenOrigin: nobody looks at them
    case 14: break;    // TokenSessionReference: whether it counts among those of its logon session
    default: return InvalidInfoClass;
    }
    token->modified = NewLuid();
    return read ? Success : AccessViolation;
}
unsigned Kernel::NtAdjustPrivilegesToken(Thread &thread, const unsigned *a)
{
    // (token, switch all off, new ones, bytes, those before, returned)
    unsigned status;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    std::vector<std::array<unsigned, 3>> wanted, before;
    if (a[1] & 0xff)
        for (const auto &[privilege, attributes] : token->privileges)
            wanted.push_back({privilege, 0, 0});
    else if (!a[2] || !ReadPrivileges(a[2], wanted))
        return AccessViolation;
    bool all = true;
    for (const auto &[low, high, attributes] : wanted)
    {
        const auto found = token->privileges.find(low);
        all &= found != token->privileges.end();
        if (found != token->privileges.end() && (found->second ^ attributes) & 2)
            before.push_back({low, 0, found->second});
    }
    const unsigned need = unsigned(4 + before.size() * 12);
    if (a[4])
    {
        if (a[5] && !memory->Put(a[5], need))
            return AccessViolation;
        if (a[3] < need)
            return BufferTooSmall;
        if (!memory->Put(a[4], unsigned(before.size())) || (!before.empty() && !memory->Write(a[4] + 4, before.data(), need - 4)))
            return AccessViolation;
    }
    for (const auto &[low, high, attributes] : wanted)
        if (const auto found = token->privileges.find(low); found != token->privileges.end())
            found->second = (found->second & ~2u) | (attributes & 2);
    if (!before.empty())
        token->modified = NewLuid();
    return all ? unsigned(Success) : unsigned(NotAllAssigned);
}
unsigned Kernel::NtAdjustGroupsToken(Thread &thread, const unsigned *a)    // as above, with groups
{
    unsigned status;
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    std::vector<Token::Group> wanted;
    if (!(a[1] & 0xff) && a[2] && !ReadGroups(a[2], wanted))
        return AccessViolation;
    for (auto &group : token->groups)
    {
        if (group.attributes & 1)    // mandatory
            continue;
        if (a[1] & 0xff)
            group.attributes = (group.attributes & ~4u) | (group.attributes & 2) * 2;
        for (const auto &one : wanted)
            if (one.sid == group.sid)
                group.attributes = (group.attributes & ~4u) | (one.attributes & 4);
    }
    token->modified = NewLuid();
    return !a[4] || memory->Put(a[4], 0u) ? Success : AccessViolation;
}
unsigned Kernel::NtPrivilegeCheck(Thread &thread, const unsigned *a)    // (token, PRIVILEGE_SET, result)
{
    unsigned status, head[2];
    const auto token = GetToken(thread, a[0], status);
    if (!token)
        return status;
    if (!memory->Get(a[1], head) || head[0] > 64)
        return AccessViolation;
    unsigned held = 0;
    for (unsigned i = 0; i < head[0]; ++i)
    {
        unsigned entry[3];
        if (!memory->Get(a[1] + 8 + i * 12, entry))
            return AccessViolation;
        const auto found = token->privileges.find(entry[0]);
        if (found == token->privileges.end() || !(found->second & 2))
            continue;
        ++held;
        memory->Put(a[1] + 8 + i * 12 + 8, entry[2] | 0x80000000);    // SE_PRIVILEGE_USED_FOR_ACCESS
    }
    return memory->Put(a[2], (unsigned char)(head[1] & 1 ? held == head[0] : held > 0)) ? Success : AccessViolation;
}
// -------------------------------------------------------- whose token counts
unsigned Kernel::NtOpenProcessToken(Thread &thread, const unsigned *a)
{
    unsigned status;
    Process *const process = Target(thread, a[0], status);
    return !process ? status : memory->Put(a[2], NewHandle(TokenOf(*process), a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtOpenProcessTokenEx(Thread &thread, const unsigned *a)    // (process, access, attributes, out)
{
    unsigned status;
    Process *const process = Target(thread, a[0], status);
    if (!process)
        return status;
    kernel_handle = memory->kernel && a[2] & 0x200;
    return memory->Put(a[3], NewHandle(TokenOf(*process), a[1])) ? Success : AccessViolation;
}
unsigned Kernel::NtOpenThreadToken(Thread &thread, const unsigned *a)    // (thread, access, as the process, out)
{
    const unsigned more[5] = {a[0], a[1], a[2], 0, a[3]};
    return NtOpenThreadTokenEx(thread, more);
}
unsigned Kernel::NtOpenThreadTokenEx(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    const auto &token = static_cast<Thread &>(*object).token;
    if (!token)
        return NoToken;
    kernel_handle = memory->kernel && a[3] & 0x200;
    return memory->Put(a[4], NewHandle(token, a[1])) ? Success : AccessViolation;
}
unsigned Kernel::SetThreadToken(Thread &thread, const unsigned *a)    // (thread, class, a handle or none, bytes)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    unsigned handle = 0, status = Success;
    if (!memory->Get(a[2], handle))
        return AccessViolation;
    const auto token = handle ? GetToken(thread, handle, status) : nullptr;
    if (status)
        return status;
    if (token && token->primary)
        return 0xc000005c;    // STATUS_BAD_TOKEN_TYPE: not one to impersonate with
    static_cast<Thread &>(*object).token = token;
    return Success;
}
unsigned Kernel::SetProcessToken(Thread &thread, const unsigned *a)    // (process, class, token and thread, bytes)
{
    unsigned status, handles[2];
    Process *const process = Target(thread, a[0], status);
    if (!process)
        return status;
    if (!memory->Get(a[2], handles))
        return AccessViolation;
    const auto token = GetToken(thread, handles[0], status);
    if (!token)
        return status;
    if (!token->primary)
        return 0xc000005c;
    process->token = token;
    return Success;
}
unsigned Kernel::NtImpersonateThread(Thread &thread, const unsigned *a)    // (who, whom, quality of service)
{
    const auto who = Referenced(thread, a[0]), whom = Referenced(thread, a[1]);
    if (!who || !whom)
        return InvalidHandle;
    if (who->kind != Kind::Thread || whom->kind != Kind::Thread)
        return ObjectTypeMismatch;
    unsigned level = 2;
    if (a[2])
        memory->Get(a[2] + 4, level);
    Impersonate(static_cast<Thread &>(*who), TokenOf(static_cast<Thread &>(*whom)), level);
    return Success;
}
void Kernel::Impersonate(Thread &thread, const std::shared_ptr<Token> &token, unsigned level)
{
    thread.token = CopyToken(*token, false, level);
}
unsigned Kernel::NtImpersonateClientOfPort(Thread &thread, const unsigned *a)    // (port, its message)
{
    unsigned client[2];    // the process and the thread it came from
    if (!memory->Get(a[1] + 8, client))
        return AccessViolation;
    const auto sender = ThreadById(client[1]);
    if (!sender)
        return 0xc0000022;
    Impersonate(thread, TokenOf(*sender), 2);
    return Success;
}
unsigned Kernel::NtImpersonateAnonymousToken(Thread &thread, const unsigned *a)
{
    const auto object = Referenced(thread, a[0]);
    if (!object || object->kind != Kind::Thread)
        return object ? ObjectTypeMismatch : InvalidHandle;
    const auto token = std::make_shared<Token>(types["Token"]);
    token->id = NewLuid();
    token->modified = NewLuid();
    token->session_id = 0x3e6;
    token->user = {WellKnown({7}), 0};
    token->groups = {{{1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0}, 7}};
    token->owner = token->group = token->user.sid;
    token->primary = false;
    token->level = 2;
    static_cast<Thread &>(*object).token = token;
    return Success;
}
// ------------------------------------------------------- for WIN32K.SYS
unsigned Kernel::XPsReferencePrimaryToken(Thread &thread, const unsigned *a)
{
    const auto process = FromBody(a[0]);
    return Hold(process && process->kind == Kind::Process ? TokenOf(static_cast<Process &>(*process)) : TokenOf(*thread.process));
}
unsigned Kernel::XPsReferenceImpersonationToken(Thread &, const unsigned *a)    // (thread, copy on open, effective only, level)
{
    const auto object = FromBody(a[0]);
    const auto token = object && object->kind == Kind::Thread ? static_cast<Thread &>(*object).token : nullptr;
    if (!token)
        return 0;
    system->Put<unsigned char>(a[1], 0);
    system->Put<unsigned char>(a[2], 0);
    system->Put(a[3], token->level);
    return Hold(token);
}
unsigned Kernel::XSeQueryInformationToken(Thread &, const unsigned *a)
{
    // (token, class, out): a block of pool, or the session id itself
    const auto token = std::dynamic_pointer_cast<Token>(FromBody(a[0]));
    if (!token)
        return InvalidParameter;
    if (a[1] == 12)
        return system->Put(a[2], token->session), Success;
    std::vector<unsigned char> block;
    if (const unsigned status = TokenInformation(*token, a[1], block, 0))
        return status;
    const unsigned at = system->Allocate(unsigned(block.size())), size = unsigned(block.size());
    block.clear();
    TokenInformation(*token, a[1], block, at);
    memcpy(system->Host(at, size), block.data(), size);
    system->Put(a[2], at);
    return Success;
}
unsigned Kernel::XSeCreateClientSecurity(Thread &, const unsigned *a)    // (thread, quality of service, remote, context)
{
    const auto object = FromBody(a[0]);
    if (!object || object->kind != Kind::Thread)
        return InvalidParameter;
    memset(system->Host(a[3], 0x3c), 0, 0x3c);
    system->Put(a[3] + 0x0c, Hold(CopyToken(*TokenOf(static_cast<Thread &>(*object)), false, 2)));
    return Success;
}
unsigned Kernel::XSeImpersonateClientEx(Thread &thread, const unsigned *a)    // (context, thread)
{
    const auto token = std::dynamic_pointer_cast<Token>(FromBody(system->Get<unsigned>(a[0] + 0x0c)));
    const auto object = a[1] ? FromBody(a[1]) : nullptr;
    if (!token)
        return NoToken;
    (object && object->kind == Kind::Thread ? static_cast<Thread &>(*object) : thread).token = token;
    return Success;
}
unsigned Kernel::XPsRevertToSelf(Thread &thread, const unsigned *)
{
    thread.token = nullptr;
    return 0;
}
// -------------------------------------------------------- checks and numbers
// What the list in a security descriptor lets a token do. Generic rights are
// the object's own by now. Result: whether all that is asked for is allowed,
// and for MAXIMUM_ALLOWED everything that is.
unsigned Kernel::Granted(unsigned descriptor, const Token &token, unsigned access, unsigned map, unsigned &granted, unsigned &verdict, unsigned self)
{
    unsigned mapping[4];
    if (!memory->Get(map, mapping))
        return AccessViolation;
    const auto own = [&mapping](unsigned rights) {
        unsigned out = rights & 0x0fffffff;
        for (int i = 0; i < 4; ++i)
            if (rights & (0x80000000u >> i))
                out |= mapping[i];
        return out;
    };
    const bool most = access & 0x02000000;
    const unsigned asked = own(access) & 0x01ffffff;
    unsigned allowed = 0, denied = 0;
    const auto has = [&token](unsigned number) {
        const auto found = token.privileges.find(number);
        return found != token.privileges.end() && found->second & 2;
    };
    if (asked & 0x01000000 && has(8))    // the audit list: SeSecurityPrivilege
        allowed |= 0x01000000;
    if (asked & 0x00080000 && has(9))    // SeTakeOwnershipPrivilege
        allowed |= 0x00080000;
    // Revision, control, and where the owner, the group and both lists are.
    unsigned head[5];
    if (!memory->Get(descriptor, head))
        return AccessViolation;
    const unsigned control = head[0] >> 16, from = control & 0x8000 ? descriptor : 0;
    const auto sid_at = [this](unsigned at, std::vector<unsigned char> &sid) {
        unsigned char start[2];
        if (!memory->Get(at, start) || start[1] > 15)
            return false;
        sid.resize(8 + start[1] * 4);
        return memory->Read(at, sid.data(), unsigned(sid.size()));
    };
    const auto is = [&token](const std::vector<unsigned char> &sid, bool deny) {
        if (token.user.sid == sid)
            return deny || !(token.user.attributes & 0x10);
        for (const auto &group : token.groups)
            if (group.sid == sid && group.attributes & (deny ? 0x14 : 4))    // enabled; or there to deny only
                return true;
        return false;
    };
    // An entry for SELF (S-1-5-10) means whoever the caller names for it. COM
    // lets a program into its own server that way.
    static const std::vector<unsigned char> self_sid{1, 1, 0, 0, 0, 0, 0, 5, 10, 0, 0, 0};
    std::vector<unsigned char> sid, named;
    if (self && !sid_at(self, named))
        return AccessViolation;
    if (!head[1])
        return 0xc0000079;    // STATUS_INVALID_SECURITY_DESCR
    if (!sid_at(from + head[1], sid))
        return AccessViolation;
    if (is(sid, false))
        allowed |= 0x00060000;    // the owner reads and changes the list
    if (!(control & 4) || !head[4])
        allowed |= most ? mapping[3] | asked : asked;    // no list: everybody, everything
    else
    {
        unsigned short list[4];
        if (!memory->Get(from + head[4], list))
            return AccessViolation;
        unsigned at = from + head[4] + 8;
        for (unsigned i = 0; i < list[2]; ++i)
        {
            struct { unsigned char type, flags; unsigned short size; unsigned rights; } entry;
            if (!memory->Get(at, entry))
                return AccessViolation;
            unsigned who = at + 8;
            if (entry.type == 5 || entry.type == 6)    // for one kind of object: these have numbers of 16 bytes
            {
                unsigned present = 0;
                memory->Get(who, present);
                who += 4 + (present & 1) * 16 + (present >> 1 & 1) * 16;
            }
            const bool allow = entry.type == 0 || entry.type == 5, deny = entry.type == 1 || entry.type == 6;
            if ((allow || deny) && !(entry.flags & 8))    // 8: only for what inherits it
            {
                if (!sid_at(who, sid))
                    return AccessViolation;
                if (self && sid == self_sid)
                    sid = named;
                if (is(sid, deny))
                    (allow ? allowed : denied) |= own(entry.rights) & ~(allow ? denied : allowed);
            }
            if (entry.size < 8)
                break;
            at += entry.size;
        }
    }
    allowed &= 0x01ffffff;
    const bool good = (asked & ~allowed) == 0 && (!most || allowed);
    granted = !good ? 0 : most ? allowed : asked;
    verdict = good ? unsigned(Success) : unsigned(AccessDenied);
    if (!good && options.trace)
        Log(Format("access %08x refused, %08x is allowed", access, allowed));
    return Success;
}
unsigned Kernel::NtAccessCheck(Thread &thread, const unsigned *a)
{
    // (descriptor, token, access, mapping, privileges, their size, granted, status)
    const auto token = std::dynamic_pointer_cast<Token>(Referenced(thread, a[1]));
    if (!token)
        return InvalidHandle;
    if (token->primary)
        return 0xc000005c;    // STATUS_NO_IMPERSONATION_TOKEN
    unsigned granted, verdict;
    if (const unsigned status = Granted(a[0], *token, a[2], a[3], granted, verdict))
        return status;
    return memory->Put(a[6], granted) && memory->Put(a[7], verdict) ? Success : AccessViolation;
}
unsigned Kernel::NtAccessCheckAndAuditAlarm(Thread &thread, const unsigned *a)
{
    // (subsystem, id, type, name, descriptor, access, mapping, made, granted, status, tell when closed)
    if (!thread.token)
        return 0xc000005c;
    unsigned granted, verdict;
    if (const unsigned status = Granted(a[4], *thread.token, a[5], a[6], granted, verdict))
        return status;
    return memory->Put(a[8], granted) && memory->Put(a[9], verdict) && memory->Put(a[10], (unsigned char)0) ? Success : AccessViolation;
}
unsigned Kernel::NtAccessCheckByTypeAndAuditAlarm(Thread &thread, const unsigned *a)
{
    // (subsystem, id, type, name, descriptor, self, access, audit type, flags,
    // object types, how many, mapping, made, granted, status, tell when closed)
    if (!thread.token)
        return 0xc000005c;
    unsigned granted, verdict;
    if (const unsigned status = Granted(a[4], *thread.token, a[6], a[11], granted, verdict, a[5]))
        return status;
    return memory->Put(a[13], granted) && memory->Put(a[14], verdict) && memory->Put(a[15], (unsigned char)0) ? Success : AccessViolation;
}
unsigned Kernel::NtAccessCheckByType(Thread &thread, const unsigned *a)
{
    // (descriptor, self, token, access, object types, how many, mapping, privileges, their size, granted, status)
    const auto token = std::dynamic_pointer_cast<Token>(Referenced(thread, a[2]));
    if (!token)
        return InvalidHandle;
    if (token->primary)
        return 0xc000005c;    // STATUS_NO_IMPERSONATION_TOKEN
    unsigned granted, verdict;
    if (const unsigned status = Granted(a[0], *token, a[3], a[6], granted, verdict, a[1]))
        return status;
    return memory->Put(a[9], granted) && memory->Put(a[10], verdict) ? Success : AccessViolation;
}
unsigned Kernel::NtCompareTokens(Thread &thread, const unsigned *a)
{
    // (one, other, equal): would every access check come out the same?
    unsigned status;
    const auto one = GetToken(thread, a[0], status);
    const auto other = one ? GetToken(thread, a[1], status) : nullptr;
    if (!other)
        return status;
    const auto groups = [](const Token &token) {
        std::map<std::vector<unsigned char>, unsigned> out;
        for (const auto &group : token.groups)
            out[group.sid] = group.attributes & 0x14;
        return out;
    };
    const auto rights = [](const Token &token) {
        std::map<unsigned, unsigned> out;
        for (const auto &[number, attributes] : token.privileges)
            out[number] = attributes & 2;
        return out;
    };
    const bool same = one == other || (one->user.sid == other->user.sid && (one->user.attributes & 0x10) == (other->user.attributes & 0x10) &&
                                       groups(*one) == groups(*other) && rights(*one) == rights(*other));
    return memory->Put(a[2], (unsigned char)same) ? Success : AccessViolation;
}
// Nobody reads a security log yet.
unsigned Kernel::NtOpenObjectAuditAlarm(Thread &, const unsigned *a) { return memory->Put(a[11], (unsigned char)0) ? Success : AccessViolation; }
unsigned Kernel::NtCloseObjectAuditAlarm(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtDeleteObjectAuditAlarm(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtPrivilegedServiceAuditAlarm(Thread &, const unsigned *) { return Success; }
unsigned Kernel::NtAllocateLocallyUniqueId(Thread &, const unsigned *a) { return memory->Put(a[0], NewLuid()) ? Success : AccessViolation; }
unsigned Kernel::NtAllocateUuids(Thread &, const unsigned *a)    // (time, how many, sequence, seed)
{
    // 100 ns since 15 October 1582. The seed is the address of a network
    // card; the lowest bit of its first byte says that this is none.
    std::random_device random;
    if (!uuid_seed[0])
    {
        uuid_sequence = random() & 0x3fff;
        for (auto &byte : uuid_seed)
            byte = (unsigned char)random();
        uuid_seed[0] |= 1;
    }
    constexpr unsigned Many = 10000;
    uuid_time = std::max(SystemTime() + 5748192000000000ull, uuid_time + Many);
    return memory->Put(a[0], uuid_time) && memory->Put(a[1], Many) && memory->Put(a[2], uuid_sequence) && memory->Write(a[3], uuid_seed.data(), 6)
               ? Success : AccessViolation;
}
unsigned Kernel::NtSetUuidSeed(Thread &, const unsigned *a) { return memory->Read(a[0], uuid_seed.data(), 6) ? Success : AccessViolation; }
} // namespace Nt
