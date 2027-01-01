// SPDX-License-Identifier: GPL-2.0-or-later
// The registry in memory. It starts from the file tools/nt_hive.py makes of the
// INF files of the disc; real hive files are not read or written yet.
#pragma once
#include <memory>
#include <string>
#include <vector>
namespace Nt
{
struct KeyValue
{
    std::u16string name;
    unsigned type = 0;
    std::vector<unsigned char> data;
};
struct KeyNode
{
    std::u16string name;
    std::vector<unsigned char> type;    // its class, a text that hardly any key has
    unsigned long long written = 0;
    bool deleted = false, is_volatile = false;
    KeyNode *parent = nullptr;
    std::string hive;    // the host file it was loaded from, as the keys of a user are
    // In the order of their names, without regard to case, as Windows
    // enumerates them.
    std::vector<std::shared_ptr<KeyNode>> keys;
    std::vector<KeyValue> values;
    std::shared_ptr<KeyNode> Key(std::u16string_view name) const;
    std::shared_ptr<KeyNode> AddKey(const std::u16string &name);
    KeyValue *Value(std::u16string_view name);
    void SetValue(const std::u16string &name, unsigned type, std::vector<unsigned char> data);
    std::u16string Path() const;
};
int CompareNames(std::u16string_view a, std::u16string_view b);
} // namespace Nt
