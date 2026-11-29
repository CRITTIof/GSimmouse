//! 当前模拟按键的分层显示窗口；字体只注册到当前进程。
#pragma once
#include "keyboard.h"
#include "win32.h"
#include <memory>

class KeyOverlay {
public:
    ~KeyOverlay();
    bool initialize(int fontSize, double backgroundOpacity, std::string& error);
    bool update(const std::vector<Key>& keys, std::string& error);
    HWND hwnd() const { return window_.hwnd(); }
private:
    HANDLE fontResource_ = nullptr;
    HFONT font_ = nullptr;
    int fontSize_ = 52;
    double backgroundOpacity_ = 0.73;
    LayeredWindow window_;
};
