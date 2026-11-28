#include "keyboard.h"
#include <algorithm>

namespace {
struct NamedKey {
    const char* code;
    const char* value;
    unsigned vk;
    unsigned scan;
    wchar_t glyph;
    unsigned modifier = 0;
    int location = 0;
    bool extended = false;
    const char* shifted = "";
};
const NamedKey named[] = {
    {"Escape","Escape",0x1B,0x01,0xE000},
    {"Insert","Insert",0x2D,0x52,0xE00D,0,0,true},
    {"Delete","Delete",0x2E,0x53,0xE00E,0,0,true},
    {"Home","Home",0x24,0x47,0xE00F,0,0,true},
    {"End","End",0x23,0x4F,0xE010,0,0,true},
    {"PageUp","PageUp",0x21,0x49,0xE011,0,0,true},
    {"PageDown","PageDown",0x22,0x51,0xE012,0,0,true},
    {"Backquote","`",0xC0,0x29,0xE013,0,0,false,"~"},
    {"Minus","-",0xBD,0x0C,0xE01E,0,0,false,"_"},
    {"Equal","=",0xBB,0x0D,0xE01F,0,0,false,"+"},
    {"Backspace","Backspace",0x08,0x0E,0xE020},
    {"Tab","Tab",0x09,0x0F,0xE021},
    {"BracketLeft","[",0xDB,0x1A,0xE02C,0,0,false,"{"},
    {"BracketRight","]",0xDD,0x1B,0xE02D,0,0,false,"}"},
    {"Backslash","\\",0xDC,0x2B,0xE02E,0,0,false,"|"},
    {"CapsLock","CapsLock",0x14,0x3A,0xE02F},
    {"Semicolon",";",0xBA,0x27,0xE039,0,0,false,":"},
    {"Quote","'",0xDE,0x28,0xE03A,0,0,false,"\""},
    {"Enter","Enter",0x0D,0x1C,0xE03B},
    {"ShiftLeft","Shift",0x10,0x2A,0xE03C,8,1},
    {"ShiftRight","Shift",0x10,0x36,0xE03C,8,2},
    {"Comma",",",0xBC,0x33,0xE044,0,0,false,"<"},
    {"Period",".",0xBE,0x34,0xE045,0,0,false,">"},
    {"Slash","/",0xBF,0x35,0xE046,0,0,false,"?"},
    {"ControlLeft","Control",0x11,0x1D,0xE047,2,1},
    {"ControlRight","Control",0x11,0x1D,0xE047,2,2,true},
    {"MetaLeft","Meta",0x5B,0x5B,0xE049,4,1,true},
    {"MetaRight","Meta",0x5C,0x5C,0xE049,4,2,true},
    {"AltLeft","Alt",0x12,0x38,0xE04A,1,1},
    {"AltRight","Alt",0x12,0x38,0xE04A,1,2,true},
    {"Space"," ",0x20,0x39,0xE04B},
    {"ArrowLeft","ArrowLeft",0x25,0x4B,0xE04C,0,0,true},
    {"ArrowUp","ArrowUp",0x26,0x48,0xE04D,0,0,true},
    {"ArrowDown","ArrowDown",0x28,0x50,0xE04E,0,0,true},
    {"ArrowRight","ArrowRight",0x27,0x4D,0xE04F,0,0,true},
    {"NumLock","NumLock",0x90,0x45,0xE050,0,3,true},
    {"NumpadDivide","/",0x6F,0x35,0xE046,0,3,true},
    {"NumpadMultiply","*",0x6A,0x37,0xE051,0,3},
    {"NumpadSubtract","-",0x6D,0x4A,0xE01E,0,3},
    {"NumpadAdd","+",0x6B,0x4E,0xE052,0,3},
    {"NumpadEnter","Enter",0x0D,0x1C,0xE03B,0,3,true},
    {"NumpadDecimal",".",0x6E,0x53,0xE045,0,3},
    {"PrintScreen","PrintScreen",0x2C,0x37,0xE053,0,0,true},
    {"ScrollLock","ScrollLock",0x91,0x46,0xE054},
    {"Pause","Pause",0x13,0x45,0xE055},
    {"ContextMenu","ContextMenu",0x5D,0x5D,0xE056,0,0,true},
};
}

bool parseKey(const std::string& name, Key& out) {
    std::string code = name;
    if (code == "Ctrl" || code == "Control") code = "ControlLeft";
    else if (code == "Shift") code = "ShiftLeft";
    else if (code == "Alt") code = "AltLeft";
    else if (code == "Win" || code == "Meta") code = "MetaLeft";
    else if (code == "Esc") code = "Escape";
    else if (code == "Spacebar" || code == " ") code = "Space";
    if (code.size() == 1) {
        char c = code[0];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (c >= 'A' && c <= 'Z') code = std::string("Key") + c;
        else if (c >= '0' && c <= '9') code = std::string("Digit") + c;
    }
    out = Key{};
    out.code = code;
    if (code.size() == 4 && code.rfind("Key",0) == 0 && code[3] >= 'A' && code[3] <= 'Z') {
        static const unsigned scans[] = {0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C};
        out.vk = code[3]; out.scan = scans[code[3]-'A']; out.glyph = code[3];
        out.value = std::string(1, static_cast<char>(code[3]-'A'+'a'));
        out.shifted = std::string(1,code[3]); return true;
    }
    const bool digit = code.size() == 6 && code.rfind("Digit",0) == 0;
    const bool numpad = code.size() == 7 && code.rfind("Numpad",0) == 0;
    if ((digit || numpad) && code.back() >= '0' && code.back() <= '9') {
        const unsigned n = code.back()-'0';
        static const unsigned scans[] = {0x52,0x4F,0x50,0x51,0x4B,0x4C,0x4D,0x47,0x48,0x49};
        out.vk = (numpad ? 0x60 : 0x30)+n;
        out.scan = numpad ? scans[n] : (n == 0 ? 0x0B : n+1);
        out.glyph = static_cast<wchar_t>('0'+n); out.value = std::string(1,code.back());
        out.shifted = numpad ? out.value : std::string(1,")!@#$%^&*("[n]);
        out.location = numpad ? 3 : 0; return true;
    }
    for (unsigned n=1; n<=12; ++n) {
        if (code == "F"+std::to_string(n)) {
            out.vk = 0x6F+n; out.scan = n<=10 ? 0x3A+n : 0x57+n-11;
            out.value = code; out.glyph = static_cast<wchar_t>(0xE000+n); return true;
        }
    }
    for (const auto& key : named) {
        if (code != key.code) continue;
        out.value=key.value; out.shifted=key.shifted; out.vk=key.vk; out.scan=key.scan;
        out.glyph=key.glyph; out.modifier=key.modifier; out.location=key.location;
        out.extended=key.extended; return true;
    }
    return false;
}

unsigned keyModifiers(const std::vector<Key>& keys) {
    unsigned result=0;
    for (const auto& key : keys) result |= key.modifier;
    return result;
}
std::string keyValue(const Key& key, unsigned modifiers) {
    return (modifiers & 8) && !key.shifted.empty() ? key.shifted : key.value;
}
std::string keyText(const Key& key, unsigned modifiers) {
    if (modifiers & 7) return {};
    if (key.value == "Enter") return "\r";
    const auto value = keyValue(key,modifiers);
    return value.size()==1 ? value : std::string{};
}
