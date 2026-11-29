//! 脚本模型：与 `schema/script.schema.json` 一一对应的强类型表示。
//!
//! JSON 的合法性由 Schema 校验负责；这里只做"校验通过之后"的取值与默认值，
//! 避免在解析层重复抄一套规则。

#pragma once

#include <optional>
#include <cstdint>
#include <string>
#include <vector>

#include "json.h"
#include "keyboard.h"
#include "schema.h"
#include "win32.h"

enum class BackendKind { Auto, Wm, Uia, Cdp, Physical };
enum class UserActivityPolicy { Ignore, Pause, Cancel };
enum class CursorShape { Mouse01 };
enum class TargetBy { AutomationId, Name, Selector };

enum class EasingPreset {
    Linear,
    EaseInQuad,
    EaseOutQuad,
    EaseInOutQuad,
    EaseInCubic,
    EaseOutCubic,
    EaseInOutCubic,
    EaseInOutSine,
};

struct Easing {
    EasingPreset preset = EasingPreset::EaseOutCubic;
    bool custom = false;
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;

    double evaluate(double t) const;
};

struct Rgba {
    unsigned char r = 255;
    unsigned char g = 255;
    unsigned char b = 255;
    unsigned char a = 255;
};

struct PointI {
    int x = 0;
    int y = 0;
};

struct TargetSelector {
    TargetBy by = TargetBy::AutomationId;
    std::string value;
    std::string window;
    bool isWeb() const { return by == TargetBy::Selector; }
};

struct CursorAppearance {
    CursorShape shape = CursorShape::Mouse01;
    Rgba primary{0x4F, 0xD6, 0xFF, 255};
    Rgba secondary{0x0A, 0x6E, 0xC4, 255};
    Rgba outline{255, 255, 255, 255};
    double outlineWidth = 1.4;
    Rgba trail{255, 255, 255, 255};
    double trailOpacity = 0.43;
    double trailWidth = 4.5;
};

struct AutoMouseOptions {
    bool enabled = false;
    std::optional<PointI> spawn;
    int maxCount = 8; // 包含初始鼠标；每组最多16只。
    bool replaceOldest = true;
};

struct AnimationOptions {
    bool enabled = true;
    double fadeMs = 180;
    double teleportMs = 240;
};

struct AutomationNoticeOptions {
    bool enabled = true;
    std::string text = "自动化操作中";
    Rgba color{0x2D, 0x9C, 0xDB, 255};
    double opacity = 0.62;
    int edgeWidth = 20;
    int topHeight = 48;
    int fontSize = 18;
    int width = 24;
};

struct KeyOverlayOptions {
    int fontSize = 52;
    double backgroundOpacity = 0.73;
};

struct SwarmOptions {
    bool enabled = false;
    int concurrency = 12;
    double travelMs = 600;
    std::optional<unsigned> seed;
};

struct Options {
    AutoMouseOptions autoMouse;
    AnimationOptions animations;
    AutomationNoticeOptions automationNotice;
    KeyOverlayOptions keyOverlay;
    SwarmOptions swarm;
    std::optional<std::uint32_t> colorSeed;
    double speed = 1.0;
    BackendKind backend = BackendKind::Auto;
    Easing easing;
    bool trail = true;
    double trailMs = 260.0;
    double rippleMs = 320.0;
    double scale = 1.0;
    double opacity = 0.95;
    CursorAppearance cursor;
    UserActivityPolicy userActivity = UserActivityPolicy::Ignore;
    bool avoidUserCursor = false;
    int conflictRadius = 64;
    int conflictTimeoutMs = 5000;
    bool stopOnError = true;
    double clickHoldMs = 60.0;
    double defaultMoveMs = 400.0;
    double defaultWaitMs = 250.0;
    double defaultDragMs = 600.0;
    double doubleClickIntervalMs = 500.0;
    int cdpPort = 9222;
    std::optional<std::string> cdpUrl;
    std::string keyboardWindow;
    bool showKeys = true;
};

struct Step {
    enum class Kind { Move, Click, Down, Up, Drag, Scroll, Wait, KeyDown, KeyUp, KeyPress };

    Kind kind = Kind::Move;
    std::string label;

    // move / drag 起点
    int x = 0;
    int y = 0;
    double duration = 400.0;
    std::optional<Easing> easing;

    // click / down / up
    MouseButton button = MouseButton::Left;
    int count = 1;
    std::optional<double> holdMs;
    Key key;

    // target（click / scroll）
    std::optional<TargetSelector> target;

    // drag
    std::optional<PointI> from;
    PointI to;
    double dragDuration = 600.0;

    // scroll
    std::optional<int> dx;
    std::optional<int> dy;

    // wait
    double ms = 0.0;
};

struct Script {
    int version = 1;
    std::string name;
    std::string description;
    Options options;
    std::vector<Step> steps;
    // 多轨脚本的子项均为单轨，options 已与根选项合并。
    std::vector<Script> mice;
    std::vector<Script> tasks; // 每项 start 为任务工作点 at，输入配对不能跨任务。
    std::string id;
    std::optional<PointI> start;
};

enum class DefaultsResult { Success, Invalid, Environment };

/// EXE 内嵌的原始默认配置。
const std::string& embeddedDefaultsJson();

/// 合并内嵌配置和当前用户覆盖配置，输出格式化 JSON。
DefaultsResult effectiveDefaultsJson(std::string& json, std::string& error);

/// 当前用户覆盖文件路径（位于 LocalAppData）。
DefaultsResult defaultsOverridePath(std::string& path, std::string& error);

/// 校验并导入用户覆盖配置。
DefaultsResult importDefaultsOverride(const std::string& sourcePath, std::string& error);

/// 删除用户覆盖配置，恢复 EXE 内嵌默认值。
DefaultsResult resetDefaultsOverride(std::string& error);

/// 从已通过 Schema 校验的 JSON 构造强类型脚本。
bool parseScript(const gjson::Value& document, Script& script, std::string& error);

/// 跨步骤语义校验（down/up 配对、时长、目标与后端冲突等）。
std::vector<SchemaIssue> checkSemantics(const Script& script);

/// 根据脚本内容决定实际后端（auto 时）。
BackendKind chooseBackend(const Script& script);

/// 把枚举转换成脚本里的 camelCase 名字。
const char* backendName(BackendKind backend);
const char* buttonName(MouseButton button);
const char* easingName(const Easing& easing);

/// 脚本名义总时长（毫秒，已按倍速缩放）。
double estimateDurationMs(const Script& script);

/// 解析 `#RRGGBB` / `#AARRGGBB`。
bool parseColor(const std::string& text, Rgba& out);

/// 步骤的人类可读描述，用于日志。
std::string describeStep(const Step& step, const Options& options);
