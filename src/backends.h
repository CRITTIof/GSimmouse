//! 输入后端：wm（PostMessage）、uia（UI Automation）、cdp（Chrome DevTools）。
//!
//! 后端只负责"把动作送到目标"，不负责时间轴；执行器先提交画面再调用这里。

#pragma once

#include <windows.h>

#include <memory>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "script.h"

enum class BackendFailureKind {
    None,
    TargetUnavailable,
    PermissionDenied,
    Unsupported,
    Transport,
    PossiblySent,
};

/// 将后端返回的稳定中文错误映射为可供依赖方记录和重试策略使用的类别。
BackendFailureKind classifyBackendError(const std::string& error);

class Backend {
public:
    virtual ~Backend() = default;

    virtual const char* name() const = 0;
    virtual bool isCdp() const { return false; }
    virtual void setKeyboardWindow(const std::string& title) { (void)title; }
    virtual bool keyDown(const Key& key, int x, int y, std::string& error) = 0;
    virtual bool keyUp(const Key& key, std::string& error) = 0;
    virtual bool releasePendingMouse(std::string& error) { (void)error; return true; }
    // 同一 GUI 线程/浏览器页面共享输入状态，供多轨仲裁使用。
    virtual bool inputResource(int x, int y, bool keyboard,
                               const std::optional<TargetSelector>& target,
                               std::string& resource, std::string& error) = 0;

    virtual bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) {
        (void)target;
        (void)point;
        detail = std::string(name()) + " 后端不支持元素目标";
        return false;
    }

    /// 元素定位的等待预算（毫秒）；只对内部会重试的后端生效。
    virtual void setTargetWaitMs(int milliseconds) { (void)milliseconds; }

    virtual bool move(int x, int y, unsigned buttons, std::string& error) = 0;
    /// 固定窗口移动：按标题子串找到窗口并直接向该窗口投递；用于轨迹窗口回放。
    virtual bool moveWindow(const std::string& title, int x, int y, unsigned buttons,
                            std::string& error) {
        (void)title;
        (void)x;
        (void)y;
        (void)buttons;
        error = std::string(name()) + " 后端不支持固定窗口移动";
        return false;
    }
    virtual bool buttonDown(int x, int y, MouseButton button, bool multiClick,
                            std::string& error) = 0;
    virtual bool buttonUp(int x, int y, MouseButton button, std::string& error) = 0;
    virtual bool scroll(int x, int y, int deltaX, int deltaY, std::string& error) = 0;

    virtual bool activateTarget(const TargetSelector& target, MouseButton button,
                                bool multiClick, std::string& error) {
        (void)target;
        (void)button;
        (void)multiClick;
        error = std::string(name()) + " 后端不支持元素触发";
        return false;
    }

    virtual bool scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                              std::string& error) {
        (void)target;
        (void)deltaX;
        (void)deltaY;
        error = std::string(name()) + " 后端不支持元素滚动";
        return false;
    }

    virtual void excludeWindow(HWND hwnd) { (void)hwnd; }
};

/// wm 后端：坐标命中 + PostMessage。
class WmBackend : public Backend {
public:
    const char* name() const override { return "wm"; }
    void setKeyboardWindow(const std::string& title) override { keyboardWindow_ = title; }
    bool keyDown(const Key& key, int x, int y, std::string& error) override;
    bool keyUp(const Key& key, std::string& error) override;
    bool releasePendingMouse(std::string& error) override;
    bool inputResource(int x, int y, bool keyboard, const std::optional<TargetSelector>& target,
                       std::string& resource, std::string& error) override;

    bool move(int x, int y, unsigned buttons, std::string& error) override;
    bool moveWindow(const std::string& title, int x, int y, unsigned buttons,
                    std::string& error) override;
    bool buttonDown(int x, int y, MouseButton button, bool multiClick,
                    std::string& error) override;
    bool buttonUp(int x, int y, MouseButton button, std::string& error) override;
    bool scroll(int x, int y, int deltaX, int deltaY, std::string& error) override;
    void excludeWindow(HWND hwnd) override;

private:
    bool resolve(int x, int y, HWND& hwnd, std::string& error);
    bool post(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, std::string& error);

    std::set<HWND> excluded_;
    struct KeyDestination { HWND hwnd; DWORD thread; DWORD process; bool system; };
    std::map<std::string, KeyDestination> keyTargets_;
    std::optional<KeyDestination> mouseTarget_;
    unsigned mouseButtons_ = 0;
    int mouseX_ = 0, mouseY_ = 0;
    std::string keyboardWindow_;
};

/// uia 后端：元素定位/Invoke，坐标动作复用 wm。
class UiaBackend : public Backend {
public:
    UiaBackend();
    ~UiaBackend() override;

    const char* name() const override { return "uia"; }
    void setKeyboardWindow(const std::string& title) override { coordinates_.setKeyboardWindow(title); }
    bool keyDown(const Key& key, int x, int y, std::string& error) override {
        return coordinates_.keyDown(key, x, y, error);
    }
    bool keyUp(const Key& key, std::string& error) override { return coordinates_.keyUp(key, error); }
    bool releasePendingMouse(std::string& error) override { return coordinates_.releasePendingMouse(error); }
    bool inputResource(int x, int y, bool keyboard, const std::optional<TargetSelector>& target,
                       std::string& resource, std::string& error) override;

    bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) override;
    bool activateTarget(const TargetSelector& target, MouseButton button, bool multiClick,
                        std::string& error) override;
    bool scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                      std::string& error) override;

    bool move(int x, int y, unsigned buttons, std::string& error) override {
        return coordinates_.move(x, y, buttons, error);
    }
    bool moveWindow(const std::string& title, int x, int y, unsigned buttons,
                    std::string& error) override {
        return coordinates_.moveWindow(title, x, y, buttons, error);
    }
    bool buttonDown(int x, int y, MouseButton button, bool multiClick,
                    std::string& error) override {
        return coordinates_.buttonDown(x, y, button, multiClick, error);
    }
    bool buttonUp(int x, int y, MouseButton button, std::string& error) override {
        return coordinates_.buttonUp(x, y, button, error);
    }
    bool scroll(int x, int y, int deltaX, int deltaY, std::string& error) override {
        return coordinates_.scroll(x, y, deltaX, deltaY, error);
    }
    void excludeWindow(HWND hwnd) override { coordinates_.excludeWindow(hwnd); }

private:
    bool findElement(const TargetSelector& target, void** element, std::string& error);
    bool elementCenter(void* element, PointI& point, std::string& error);
    bool coordinateTargetVisible(void* element, const PointI& point, std::string& error);

    WmBackend coordinates_;
    void* automation_ = nullptr;  // IUIAutomation*
};

/// cdp 后端：连本机浏览器调试端口，按 selector 定位并派发事件。
class CdpBackend : public Backend {
public:
    CdpBackend(int port, const std::optional<std::string>& urlContains, std::string& error);
    ~CdpBackend() override;

    const char* name() const override { return "cdp"; }
    bool isCdp() const override { return true; }
    bool keyDown(const Key& key, int x, int y, std::string& error) override;
    bool keyUp(const Key& key, std::string& error) override;
    bool releasePendingMouse(std::string& error) override;
    bool inputResource(int x, int y, bool keyboard, const std::optional<TargetSelector>& target,
                       std::string& resource, std::string& error) override;

    bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) override;
    void setTargetWaitMs(int milliseconds) override;
    bool activateTarget(const TargetSelector& target, MouseButton button, bool multiClick,
                        std::string& error) override;
    bool scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                      std::string& error) override;

    bool move(int x, int y, unsigned buttons, std::string& error) override;
    bool buttonDown(int x, int y, MouseButton button, bool multiClick,
                    std::string& error) override;
    bool buttonUp(int x, int y, MouseButton button, std::string& error) override;
    bool scroll(int x, int y, int deltaX, int deltaY, std::string& error) override;

    const std::string& pageUrl() const { return pageUrl_; }
    bool isConnected() const { return connected_; }

private:
    static std::string buildElementExpression(const std::string& selector);

    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string pageUrl_;
    std::string inputResource_;
    std::optional<std::string> pendingMouseRelease_;
    bool connected_ = false;
    int targetWaitMs_ = 3000;  // 元素定位等待预算
    std::vector<Key> pressedKeys_;
    bool dispatchKey(const Key& key, bool down, std::string& error);
};

/// 创建后端；失败时 error 为中文原因。
std::unique_ptr<Backend> createBackend(BackendKind kind, const Options& options, std::string& error);

/// 当前版本始终返回 false；physical 仅保留脚本兼容占位，不会执行真实系统输入。
bool physicalAllowed(bool allowPhysical);
