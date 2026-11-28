//! 输入后端：wm（PostMessage）、uia（UI Automation）、cdp（Chrome DevTools）。
//!
//! 后端只负责"把动作送到目标"，不负责时间轴；执行器先提交画面再调用这里。

#pragma once

#include <windows.h>

#include <memory>
#include <optional>
#include <set>
#include <string>

#include "script.h"

class Backend {
public:
    virtual ~Backend() = default;

    virtual const char* name() const = 0;
    virtual bool isCdp() const { return false; }

    virtual bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) {
        (void)target;
        (void)point;
        detail = std::string(name()) + " 后端不支持元素目标";
        return false;
    }

    virtual bool move(int x, int y, unsigned buttons, std::string& error) = 0;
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

    bool move(int x, int y, unsigned buttons, std::string& error) override;
    bool buttonDown(int x, int y, MouseButton button, bool multiClick,
                    std::string& error) override;
    bool buttonUp(int x, int y, MouseButton button, std::string& error) override;
    bool scroll(int x, int y, int deltaX, int deltaY, std::string& error) override;
    void excludeWindow(HWND hwnd) override;

private:
    bool resolve(int x, int y, HWND& hwnd, std::string& error);
    bool post(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, std::string& error);

    std::set<HWND> excluded_;
};

/// uia 后端：元素定位/Invoke，坐标动作复用 wm。
class UiaBackend : public Backend {
public:
    UiaBackend();
    ~UiaBackend() override;

    const char* name() const override { return "uia"; }

    bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) override;
    bool activateTarget(const TargetSelector& target, MouseButton button, bool multiClick,
                        std::string& error) override;
    bool scrollTarget(const TargetSelector& target, int deltaX, int deltaY,
                      std::string& error) override;

    bool move(int x, int y, unsigned buttons, std::string& error) override {
        return coordinates_.move(x, y, buttons, error);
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

    bool resolveTarget(const TargetSelector& target, PointI& point, std::string& detail) override;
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
    bool connected_ = false;
};

/// 创建后端；失败时 error 为中文原因。
std::unique_ptr<Backend> createBackend(BackendKind kind, const Options& options, std::string& error);

/// 当前进程能否使用 physical 后端（本原型不实现，显式拒绝）。
bool physicalAllowed(bool allowPhysical);
