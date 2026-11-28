//! 物理键名称、Win32/CDP 参数与 ReiconFont 键帽的共同映射。
#pragma once
#include <string>
#include <vector>

struct Key {
    std::string code;
    std::string value;
    std::string shifted;
    unsigned vk = 0;
    unsigned scan = 0;
    wchar_t glyph = 0;
    unsigned modifier = 0; // CDP: Alt=1, Ctrl=2, Meta=4, Shift=8
    int location = 0;
    bool extended = false;
};

bool parseKey(const std::string& name, Key& out);
unsigned keyModifiers(const std::vector<Key>& keys);
std::string keyValue(const Key& key, unsigned modifiers);
std::string keyText(const Key& key, unsigned modifiers);
