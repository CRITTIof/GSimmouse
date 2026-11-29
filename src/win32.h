//! Win32 封装：分层覆盖窗口、DIB、窗口查找与异步消息注入。
//!
//! 与 Rust 版一一对应，只做类型转换和错误收集，不掺业务逻辑。

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

enum class MouseButton { Left, Right, Middle };

void setDpiAware();

struct ScreenMetrics {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

ScreenMetrics virtualScreen();
POINT cursorPosition();
HWND foregroundWindow();
unsigned int lastInputTick();

std::wstring utf8ToWide(const std::string& text);
std::string wideToUtf8(const std::wstring& text);

HWND findWindowByTitle(const std::string& utf8Needle);
HWND rootWindowAt(int x, int y);
bool postClick(HWND hwnd, MouseButton button, int screenX, int screenY);
void pumpMessages();

/// 一块 32bpp 自上而下 DIB，用作离屏画布。
class Canvas {
public:
    Canvas() = default;
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    bool create(int width, int height, std::string& error);

    HDC dc() const { return dc_; }
    void* bits() const { return bits_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

/// 分层窗口：内容完全由 DIB 决定，每帧用 UpdateLayeredWindowIndirect 提交。
class LayeredWindow {
public:
    LayeredWindow() = default;
    ~LayeredWindow();
    LayeredWindow(const LayeredWindow&) = delete;
    LayeredWindow& operator=(const LayeredWindow&) = delete;

    bool create(int width, int height, const std::wstring& title, std::string& error);
    bool present(int x, int y, int width, int height, const void* bgra);

    HWND hwnd() const { return hwnd_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    HWND hwnd_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    void* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

class AutomationNotice {
public:
    bool create(const ScreenMetrics& screen, bool enabled, const std::string& text,
                unsigned color, double opacity, int edgeWidth, int topHeight,
                int fontSize, std::string& error);
    bool present(const ScreenMetrics& screen);
    void hide();
    HWND hwnd() const { return window_.hwnd(); }
private:
    LayeredWindow window_;
    Canvas canvas_;
    bool enabled_ = true;
    std::string text_;
    unsigned color_ = 0x2D9CDB;
    double opacity_ = 0.62;
    int edgeWidth_ = 20;
    int topHeight_ = 48;
    int fontSize_ = 18;
    ScreenMetrics screen_;
};
