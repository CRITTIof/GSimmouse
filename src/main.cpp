//! GSimmouse C++ CLI：validate / run / backends。
//!
//! 与 C# CLI 共用同一份脚本协议与示例；渲染用系统 Direct2D，
//! 输入走 PostMessage / UIA / CDP，不移动真实光标。

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "backends.h"
#include "live.h"
#include "json.h"
#include "key_overlay.h"
#include "mouse01_svg.inc"
#include "reicon_license.inc"
#include "multi_mouse.h"
#include "render.h"
#include "schema.h"
#include "script.h"
#include "svg.h"
#include "timeline.h"
#include "win32.h"

namespace {

constexpr int kExitSuccess = 0;
constexpr int kExitInvalidScript = 2;
constexpr int kExitExecutionFailed = 3;
constexpr int kExitEnvironment = 4;
constexpr int kExitCancelled = 130;

struct Args {
    std::string command;
    std::string scriptPath;
    std::string defaultsSourcePath;
    bool dryRun = false;
    bool noRender = false;
    bool allowPhysical = false;
    bool noTrail = false;
    bool noHalo = false;
    bool noAutomationNotice = false;
    std::optional<std::string> backend;
    std::optional<double> speed;
    std::optional<double> scale;
    std::optional<double> opacity;
    std::optional<std::string> userActivity;
    std::optional<int> cdpPort;
    int cancelAfterMs = -1;  // 测试用：到点模拟一次取消
    std::string snapshot;
    bool profile = false;
    bool noStagger = false;
    bool noDcomp = false;
    int liveIdleTimeoutMs = 0;
    int liveTargetWaitMs = 500;
    int liveTargetTimeoutMs = 2000;
    bool liveNoTargetCache = false;
};

int defaultsCommand(const Args& args) {
    if (args.command != "defaults") return -1;
    auto fail = [](DefaultsResult result, const std::string& error) {
        std::cerr << "错误：" << error << "\n";
        return result == DefaultsResult::Invalid ? kExitInvalidScript : kExitEnvironment;
    };
    if (args.scriptPath.empty() || args.scriptPath == "show") {
        std::string json;
        std::string error;
        const DefaultsResult result = effectiveDefaultsJson(json, error);
        if (result != DefaultsResult::Success) return fail(result, error);
        std::cout << json;
        return kExitSuccess;
    }
    if (args.scriptPath == "builtin") {
        std::cout << embeddedDefaultsJson();
        if (embeddedDefaultsJson().empty() || embeddedDefaultsJson().back() != '\n') {
            std::cout << '\n';
        }
        return kExitSuccess;
    }
    if (args.scriptPath == "path") {
        std::string path;
        std::string error;
        const DefaultsResult result = defaultsOverridePath(path, error);
        if (result != DefaultsResult::Success) return fail(result, error);
        std::cout << path << "\n";
        return kExitSuccess;
    }
    if (args.scriptPath == "import") {
        std::string error;
        const DefaultsResult result = importDefaultsOverride(args.defaultsSourcePath, error);
        if (result != DefaultsResult::Success) return fail(result, error);
        std::cout << "已导入用户默认配置。\n";
        return kExitSuccess;
    }
    if (args.scriptPath == "reset") {
        std::string error;
        const DefaultsResult result = resetDefaultsOverride(error);
        if (result != DefaultsResult::Success) return fail(result, error);
        std::cout << "已删除用户覆盖，恢复 EXE 内嵌默认配置。\n";
        return kExitSuccess;
    }
    std::cerr << "用法：gsim-cpp defaults show|builtin|path|import <文件>|reset\n";
    return kExitInvalidScript;
}

std::atomic<bool> g_cancelRequested{false};

BOOL WINAPI consoleCtrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        g_cancelRequested.store(true);
        return TRUE;
    }
    return FALSE;
}

const char* usage() {
    return "用法：gsim-cpp <命令> [参数]\n"
           "\n"
           "命令：\n"
           "  validate <脚本.json>   校验脚本（Schema + 语义）\n"
           "  run <脚本.json>        执行脚本\n"
           "  backends               显示虚拟屏幕与后端可用性\n"
           "  defaults <操作>        查看、导入或重置默认配置\n"
           "  licenses               查看内嵌字体版权和许可\n"
           "  live                   实时模式：从 stdin 逐行读取命令并立即执行\n"
           "\n"
           "live 选项：\n"
           "  --backend / --speed / --scale / --opacity / --cdp-port 同 run\n"
           "  --live-idle-timeout <毫秒>  空闲多久后自动退出，0 表示不超时（默认 0）\n"
           "  --live-target-wait <毫秒>   查找目标的最长等待（默认 500）\n"
           "  --live-target-timeout <毫秒> 单条命令解析目标的耗时上限（默认 2000）\n"
           "  --live-no-target-cache       不缓存已解析的目标\n"
           "  --no-render / --no-trail / --no-halo / --no-automation-notice 同 run\n"
           "\n"
           "run 选项：\n"
           "  --dry-run              只打印计划，不注入\n"
           "  --no-render            不创建覆盖窗口\n"
           "  --backend <名字>       wm / uia / cdp / auto\n"
           "  --speed <倍速>         覆盖 options.speed\n"
           "  --scale <0.5-3>        覆盖光标缩放（不影响坐标）\n"
           "  --opacity <0-1>        覆盖光标不透明度\n"
           "  --user-activity <策略> ignore / pause / cancel\n"
           "  --cdp-port <端口>      覆盖 options.cdpPort\n"
           "  --no-trail             关闭移动轨迹\n"
           "  --no-halo              关闭光标光晕（同色圆形柔光）\n"
           "  --allow-physical       已废弃；physical 始终拒绝真实系统输入\n"
           "  --snapshot <文件.bmp>  渲染中间帧并保存，不执行\n"
           "  --profile              输出渲染、调度和输入耗时统计\n"
           "  --no-automation-notice 关闭“自动化进行中”提示层\n"
           "  --no-stagger           关闭 >8 光标时的隔帧轮转（每轨回到 60fps）\n"
           "  --no-dcomp             关闭 DirectComposition 合成层，回退到每光标分层窗口\n"
           "  --cancel-after <毫秒>  到点模拟一次取消（测试用）\n"
           "  -h, --help             显示帮助";
}

bool parseArgs(int argc, char** argv, Args& args, std::string& error) {
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto value = [&](const char* flag, std::string& out) -> bool {
            if (i + 1 >= argc) {
                error = std::string("参数 ") + flag + " 缺少取值";
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (argument == "-h" || argument == "--help") {
            std::cout << usage() << "\n";
            std::exit(0);
        } else if (argument == "--dry-run") {
            args.dryRun = true;
        } else if (argument == "--no-render") {
            args.noRender = true;
        } else if (argument == "--allow-physical") {
            args.allowPhysical = true;
        } else if (argument == "--no-trail") {
            args.noTrail = true;
        } else if (argument == "--no-halo") {
            args.noHalo = true;
        } else if (argument == "--no-automation-notice") {
            args.noAutomationNotice = true;
        } else if (argument == "--backend") {
            std::string text;
            if (!value("--backend", text)) return false;
            args.backend = text;
        } else if (argument == "--speed") {
            std::string text;
            if (!value("--speed", text)) return false;
            args.speed = std::atof(text.c_str());
        } else if (argument == "--scale") {
            std::string text;
            if (!value("--scale", text)) return false;
            args.scale = std::atof(text.c_str());
        } else if (argument == "--opacity") {
            std::string text;
            if (!value("--opacity", text)) return false;
            args.opacity = std::atof(text.c_str());
        } else if (argument == "--user-activity") {
            std::string text;
            if (!value("--user-activity", text)) return false;
            args.userActivity = text;
        } else if (argument == "--cdp-port") {
            std::string text;
            if (!value("--cdp-port", text)) return false;
            args.cdpPort = std::atoi(text.c_str());
        } else if (argument == "--cancel-after") {
            std::string text;
            if (!value("--cancel-after", text)) return false;
            args.cancelAfterMs = std::atoi(text.c_str());
        } else if (argument == "--snapshot") {
            if (!value("--snapshot", args.snapshot)) return false;
        } else if (argument == "--profile") {
            args.profile = true;
        } else if (argument == "--no-stagger") {
            args.noStagger = true;
        } else if (argument == "--no-dcomp") {
            args.noDcomp = true;
        } else if (argument == "--live-idle-timeout") {
            std::string text;
            if (!value("--live-idle-timeout", text)) return false;
            args.liveIdleTimeoutMs = std::atoi(text.c_str());
        } else if (argument == "--live-target-wait") {
            std::string text;
            if (!value("--live-target-wait", text)) return false;
            args.liveTargetWaitMs = std::atoi(text.c_str());
        } else if (argument == "--live-target-timeout") {
            std::string text;
            if (!value("--live-target-timeout", text)) return false;
            args.liveTargetTimeoutMs = std::atoi(text.c_str());
        } else if (argument == "--live-no-target-cache") {
            args.liveNoTargetCache = true;
        } else if (!argument.empty() && argument[0] == '-') {
            error = "未知参数 " + argument + "\n\n" + usage();
            return false;
        } else {
            positional.push_back(argument);
        }
    }

    if (positional.empty()) {
        error = usage();
        return false;
    }
    const std::string first = positional[0];
    if (first == "validate" || first == "run" || first == "backends" || first == "defaults" ||
        first == "licenses" || first == "live") {
        args.command = first;
        if (first == "backends" || first == "licenses" || first == "live") {
            if (positional.size() > 1) {
                error = first + " 不接受脚本路径";
                return false;
            }
        } else if (first == "defaults") {
            args.scriptPath = positional.size() > 1 ? positional[1] : "show";
            if (args.scriptPath == "import") {
                if (positional.size() != 3) {
                    error = "defaults import 需要配置文件路径";
                    return false;
                }
                args.defaultsSourcePath = positional[2];
            } else if (positional.size() > 2) {
                error = "defaults " + args.scriptPath + " 不接受额外参数";
                return false;
            }
        } else if (positional.size() < 2) {
            error = std::string(first) + " 需要脚本路径";
            return false;
        } else {
            args.scriptPath = positional[1];
        }
    } else {
        // 与 C# 一致：直接给脚本路径等价于 run。
        args.command = "run";
        args.scriptPath = first;
    }
    return true;
}

bool readFile(const std::string& path, std::string& text, std::string& error) {
    std::ifstream input(std::filesystem::path(utf8ToWide(path)), std::ios::binary);
    if (!input) {
        error = "读不到脚本 " + path;
        return false;
    }
    text.assign((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return true;
}

std::string svgPathData(const std::string& svg) {
    const std::size_t start = svg.find("d=\"");
    if (start == std::string::npos) {
        return {};
    }
    const std::size_t from = start + 3;
    const std::size_t end = svg.find('"', from);
    if (end == std::string::npos) {
        return {};
    }
    return svg.substr(from, end - from);
}

bool loadDocument(const Args& args, gjson::Value& document, Script& script, int& exitCode) {
    std::string text;
    std::string error;
    if (!readFile(args.scriptPath, text, error)) {
        std::cerr << "错误：" << error << "\n";
        exitCode = kExitEnvironment;
        return false;
    }

    if (!gjson::Parser(text).parse(document, error)) {
        std::cerr << "错误：" << error << "\n";
        exitCode = kExitInvalidScript;
        return false;
    }

    std::vector<SchemaIssue> issues;
    validateWithSchema(document, issues);
    bool hasError = false;
    for (const SchemaIssue& issue : issues) {
        std::cerr << (issue.error ? "错误 " : "警告 ") << issue.path << "：" << issue.message
                  << "\n";
        hasError = hasError || issue.error;
    }
    if (hasError) {
        exitCode = kExitInvalidScript;
        return false;
    }

    if (!parseScript(document, script, error)) {
        std::cerr << "错误：" << error << "\n";
        exitCode = kExitInvalidScript;
        return false;
    }

    const std::vector<SchemaIssue> semantic = checkSemantics(script);
    for (const SchemaIssue& issue : semantic) {
        std::cerr << (issue.error ? "错误 " : "警告 ") << issue.path << "：" << issue.message
                  << "\n";
        hasError = hasError || issue.error;
    }
    if (hasError) {
        exitCode = kExitInvalidScript;
        return false;
    }
    return true;
}

void describePlan(const Script& script, const Timeline& timeline, BackendKind kind) {
    std::cout << "== 脚本：" << script.name << "\n";
    std::cout << "== 后端：" << backendName(kind) << "，时长 "
              << static_cast<long long>(timeline.durationMs()) << "ms，共 "
              << script.steps.size() << " 步\n";
    for (const StepSpan& span : timeline.stepSpans()) {
        std::printf("  [%6.0fms] %s\n", span.startMs, span.description.c_str());
    }
}

double cursorDistance(int ax, int ay, int bx, int by) {
    const double dx = ax - bx;
    const double dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

/// 执行时间轴；返回退出码。
class HeldKeyboard {
public:
    explicit HeldKeyboard(Backend* backend) : backend_(backend) {}
    ~HeldKeyboard() { release(); }
    bool release() {
        bool ok=true;
        if (backend_) for (auto i=keys.rbegin(); i!=keys.rend(); ++i) {
            std::string error;
            if (!backend_->keyUp(*i,error)) {
                std::cerr << "错误：退出时释放 " << i->code << " 失败：" << error << "\n";
                ok=false;
            }
        }
        keys.clear();
        return ok;
    }
    std::vector<Key> keys;
private:
    Backend* backend_;
};

int execute(const Script& script, const Timeline& timeline, Backend* backend, bool render,
            const std::string& snapshotPath, int cancelAfterMs, bool profile) {
    const ScreenMetrics screen = virtualScreen();

    std::string error;

    // 只有真正要画东西时才解析 SVG、建 D2D 设备和画布。
    // --no-render 且不写快照时跳过整条绘制链，启动只留脚本解析和注入。
    const bool needOverlay = render && snapshotPath.empty();
    const bool needDrawing = render || !snapshotPath.empty();

    SvgPath svgPath;
    Renderer renderer;
    Canvas canvas;
    LayeredWindow overlay;
    AutomationNotice automationNotice;
    KeyOverlay keyOverlay;

    if (needDrawing) {
        if (!parseSvgPath(svgPathData(kMouseSvg), svgPath, error)) {
            std::cerr << "错误：内置光标 SVG 解析失败：" << error << "\n";
            return kExitEnvironment;
        }
        if (!renderer.initialize(svgPath, script.options, error)) {
            std::cerr << "错误：" << error << "\n";
            return kExitEnvironment;
        }
        if (needOverlay) {
            // 渲染器直接写覆盖窗口的 DIB，提交时不再整幅拷贝。
            if (!overlay.create(renderer.canvasSize(), renderer.canvasSize(),
                                L"GSimmouse C++ 虚拟光标", error)) {
                std::cerr << "错误：无法创建覆盖窗口：" << error << "\n";
                std::cerr << "可加 --no-render 在不显示光标的情况下执行。\n";
                return kExitEnvironment;
            }
            renderer.attachCanvas(overlay.dc(), overlay.bits());
            if (backend != nullptr) {
                backend->excludeWindow(overlay.hwnd());
            }
        } else {
            if (!canvas.create(renderer.canvasSize(), renderer.canvasSize(), error)) {
                std::cerr << "错误：" << error << "\n";
                return kExitEnvironment;
            }
            renderer.attachCanvas(canvas.dc(), canvas.bits());
        }
    }

    const bool displayKeys=render && script.options.showKeys && std::any_of(
        timeline.actions().begin(),timeline.actions().end(),[](const Action& a){return a.kind==ActionKind::KeyDown;});

    if (needOverlay) {
        const auto& notice = script.options.automationNotice;
        const unsigned noticeColor = (static_cast<unsigned>(notice.color.r) << 16) |
                                     (static_cast<unsigned>(notice.color.g) << 8) |
                                     notice.color.b;
        if (!automationNotice.create(screen, notice.enabled, notice.text, noticeColor,
                                     notice.opacity, notice.width, notice.topHeight,
                                     notice.fontSize, error)) {
            std::cerr << "错误：无法创建自动化提示层：" << error << "\n";
            return kExitEnvironment;
        }
        if (automationNotice.hwnd() && backend) backend->excludeWindow(automationNotice.hwnd());
    }

    const HDC drawDc = needOverlay ? overlay.dc() : (needDrawing ? canvas.dc() : nullptr);

    if (displayKeys) {
        if (!keyOverlay.initialize(script.options.keyOverlay.fontSize,
                                   script.options.keyOverlay.backgroundOpacity, error)) {
            std::cerr << "错误：" << error << "\n";
            return kExitEnvironment;
        }
        if (backend) backend->excludeWindow(keyOverlay.hwnd());
    }
    HeldKeyboard heldKeyboard(backend);

    if (!snapshotPath.empty()) {
        const double at = timeline.durationMs() * 0.5;
        SceneBounds bounds;
        // 从 0 走到目标时刻，让轨迹先积累起来，快照才是真实观感。
        for (double t = 0.0; t <= at; t += 16.667) {
            const Frame stepFrame = timeline.frameAt(t);
            std::vector<const Ripple*> stepRipples;
            timeline.collectRipples(t, stepRipples);
            if (!renderer.render(drawDc, stepFrame, t, stepRipples, screen, bounds, error)) {
                std::cerr << "错误：" << error << "\n";
                return kExitEnvironment;
            }
        }
        const Frame frame = timeline.frameAt(at);
        std::vector<const Ripple*> ripples;
        timeline.collectRipples(at, ripples);
        if (!renderer.render(drawDc, frame, at, ripples, screen, bounds, error)) {
            std::cerr << "错误：" << error << "\n";
            return kExitEnvironment;
        }
        if (!renderer.saveSnapshot(snapshotPath, bounds, error)) {
            std::cerr << "错误：" << error << "\n";
            return kExitEnvironment;
        }
        std::cout << "== 快照已写入：" << snapshotPath << "（" << bounds.width << "x"
                  << bounds.height << "）\n";
        return kExitSuccess;
    }

    const POINT cursorBefore = cursorPosition();
    const HWND foregroundBefore = foregroundWindow();
    uint32_t lastTick = lastInputTick();

    const auto startClock = std::chrono::steady_clock::now();
    PreciseTimer timer;
    const double frameMs = 1000.0 / 60.0;
    double pausedTotalMs = 0.0;
    bool paused = false;
    auto pauseStart = startClock;
    auto lastInputAt = startClock - std::chrono::seconds(10);
    std::vector<bool> fired(timeline.actions().size(), false);
    // actions 按 atMs 升序时，未触发的动作总是集合前缀 [firstUnfired, n)：
    // 每帧判断"有没有到期动作"从全表扫描降为一次比较。
    std::size_t firstUnfired = 0;
    const bool actionsOrdered = std::is_sorted(
        timeline.actions().begin(), timeline.actions().end(),
        [](const Action& a, const Action& b) { return a.atMs < b.atMs; });
    std::size_t reportedSteps = 0;
    long long frames = 0;
    double totalWorkMs = 0.0;
    long long presents = 0;
    double lastRenderElapsed = -frameMs;
    std::vector<const Ripple*> rippleScratch;
    bool cancelled = false;
    bool failed = false;
    bool automationNoticePresented = false;
    // 提示层当前使用的屏幕几何；每帧与 virtualScreen() 比较，变化时按新尺寸重建。
    ScreenMetrics noticeScreen = screen;

    auto elapsedMs = [&](std::chrono::steady_clock::time_point now) {
        const double raw =
            std::chrono::duration<double, std::milli>(now - startClock).count();
        return raw - pausedTotalMs;
    };

    while (true) {
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = elapsedMs(now);
        if (elapsed > timeline.durationMs() + 250.0) {
            break;
        }
        if (g_cancelRequested.load() ||
            (cancelAfterMs >= 0 && elapsed >= static_cast<double>(cancelAfterMs))) {
            cancelled = true;
            break;
        }

        // 用户活动：PostMessage 不会更新 GetLastInputInfo，这里只统计真实输入。
        const uint32_t tick = lastInputTick();
        const bool newInput = tick != lastTick;
        if (newInput) {
            lastTick = tick;
            lastInputAt = now;
        }

        if (script.options.userActivity == UserActivityPolicy::Cancel && newInput) {
            cancelled = true;
            break;
        }
        if (script.options.userActivity == UserActivityPolicy::Pause && !paused && newInput) {
            paused = true;
            pauseStart = now;
        }
        if (paused) {
            const double idleMs =
                std::chrono::duration<double, std::milli>(now - lastInputAt).count();
            if (idleMs > 500.0) {
                paused = false;
                pausedTotalMs +=
                    std::chrono::duration<double, std::milli>(now - pauseStart).count();
            }
            double nextDueMs = frameMs;
            for (std::size_t i = firstUnfired; i < timeline.actions().size(); ++i) {
                if (!fired[i]) {
                    nextDueMs = std::min(nextDueMs, std::max(0.5, timeline.actions()[i].atMs - elapsed));
                    break;
                }
            }
            const double sleepMs = std::clamp(nextDueMs, 1.0, 8.0);
            timer.sleepMs(sleepMs);
            continue;
        }

        const auto workStart = std::chrono::steady_clock::now();
        const double time = std::min(elapsed, timeline.durationMs());
        const Frame frame = timeline.frameAt(time);
        bool actionDue;
        if (actionsOrdered) {
            actionDue = firstUnfired < timeline.actions().size() &&
                        timeline.actions()[firstUnfired].atMs <= elapsed;
        } else {
            actionDue = false;
            for (std::size_t actionIndex = 0; actionIndex < timeline.actions().size(); ++actionIndex) {
                if (!fired[actionIndex] && timeline.actions()[actionIndex].atMs <= elapsed) {
                    actionDue = true;
                    break;
                }
            }
        }
        // 高精度唤醒后相邻两帧的间隔可能差几十微秒，留半帧容差避免偶发丢帧。
        const bool frameDue = elapsed - lastRenderElapsed >= frameMs - 0.5;
        timeline.collectRipples(time, rippleScratch);

        if (needDrawing && (actionDue || frameDue || !render)) {
            SceneBounds bounds;
            if (!renderer.render(drawDc, frame, time, rippleScratch, screen, bounds, error)) {
                std::cerr << "错误：" << error << "\n";
                failed = true;
                break;
            }
            if (needOverlay) {
                // 只提交本帧真正有内容的矩形，而不是固定的 512×512 画布。
                // 失败原因由 present 给出：参数/状态非法与 ULW 错误码是两回事。
                if (!overlay.present(bounds.x, bounds.y, bounds.width, bounds.height, error)) {
                    std::cerr << "错误：" << error << "\n";
                    failed = true;
                    break;
                }
                ++presents;
                // 虚拟屏幕的尺寸或原点可能因改分辨率/缩放/换显示器而变化：此时让提示层
                // 按新几何重建并整层重画；只有真正重建不出来才中止整轮运行。
                const ScreenMetrics currentScreen = virtualScreen();
                const bool screenChanged =
                    currentScreen.x != noticeScreen.x || currentScreen.y != noticeScreen.y ||
                    currentScreen.width != noticeScreen.width ||
                    currentScreen.height != noticeScreen.height;
                if (!automationNoticePresented || screenChanged) {
                    if (!automationNotice.present(currentScreen, error)) {
                        std::cerr << "错误：" << error << "\n";
                        failed = true;
                        break;
                    }
                    noticeScreen = currentScreen;
                    automationNoticePresented = true;
                }
            }
            lastRenderElapsed = elapsed;
        }

        // 输入注入：进度等待 + 分发到后端。两条调度路径共用同一份逻辑。
        const auto inject = [&](const Action& action) -> bool {
            // 动作点附近有真实操作时稍等，避免和用户抢同一个控件。
            if (script.options.avoidUserCursor && action.kind != ActionKind::KeyUp) {
                const auto waitStart = std::chrono::steady_clock::now();
                while (std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - lastInputAt)
                           .count() < 500.0 &&
                       cursorDistance(cursorPosition().x, cursorPosition().y, action.x,
                                      action.y) < script.options.conflictRadius &&
                       std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - waitStart)
                               .count() < 2000.0) {
                    timer.sleepMs(8.0);
                }
            }

            bool ok = true;
            switch (action.kind) {
                case ActionKind::KeyDown:
                    heldKeyboard.keys.push_back(action.key);
                    ok = !displayKeys || keyOverlay.update(heldKeyboard.keys,error);
                    if (ok) ok=backend->keyDown(action.key,action.x,action.y,error);
                    break;
                case ActionKind::KeyUp:
                    ok=backend->keyUp(action.key,error);
                    if (ok) {
                        std::erase_if(heldKeyboard.keys,[&](const Key& key){return key.code==action.key.code;});
                        if (displayKeys) ok=keyOverlay.update(heldKeyboard.keys,error);
                    }
                    break;
                case ActionKind::Move:
                    ok = action.window.has_value()
                             ? backend->moveWindow(*action.window, action.x, action.y,
                                                   action.buttonsMask, error)
                             : backend->move(action.x, action.y, action.buttonsMask, error);
                    break;
                case ActionKind::ButtonDown:
                    ok = backend->buttonDown(action.x, action.y, action.button,
                                             action.multiClick, error);
                    break;
                case ActionKind::ButtonUp:
                    ok = backend->buttonUp(action.x, action.y, action.button, error);
                    break;
                case ActionKind::Scroll:
                    ok = action.target.has_value()
                             ? backend->scrollTarget(*action.target, action.dx, action.dy, error)
                             : backend->scroll(action.x, action.y, action.dx, action.dy, error);
                    break;
                case ActionKind::TargetActivate:
                    ok = action.target.has_value()
                             ? backend->activateTarget(*action.target, action.button,
                                                       action.multiClick, error)
                             : false;
                    break;
            }
            if (!ok) {
                std::cerr << "错误：步骤 " << (action.stepIndex + 1) << " 注入失败：" << error
                          << "\n";
            }
            return ok;
        };

        // 先提交画面，再执行同一时刻到期的输入。
        if (actionsOrdered) {
            while (firstUnfired < timeline.actions().size() &&
                   timeline.actions()[firstUnfired].atMs <= elapsed) {
                const Action& action = timeline.actions()[firstUnfired];
                fired[firstUnfired] = true;
                ++firstUnfired;
                if (backend == nullptr) {
                    continue;
                }
                if (!inject(action)) {
                    failed = true;
                    break;
                }
            }
        } else {
            for (std::size_t i = 0; i < timeline.actions().size(); ++i) {
                const Action& action = timeline.actions()[i];
                if (fired[i] || action.atMs > elapsed) {
                    continue;
                }
                fired[i] = true;
                if (backend == nullptr) {
                    continue;
                }
                if (!inject(action)) {
                    failed = true;
                    break;
                }
            }
        }
        if (failed) {
            break;
        }

        totalWorkMs += std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - workStart)
                           .count();
        pumpMessages();

        while (reportedSteps < timeline.stepSpans().size() &&
               timeline.stepSpans()[reportedSteps].endMs <= elapsed) {
            const StepSpan& span = timeline.stepSpans()[reportedSteps];
            std::printf("  步骤 %zu ✓ %s\n", reportedSteps + 1, span.description.c_str());
            ++reportedSteps;
        }

        ++frames;
        // 落后超过两帧就丢帧对齐到当前时刻：补帧只会更晚，还会把 CPU 打满。
        if (elapsed > (frames + 2) * frameMs) {
            frames = static_cast<long long>(elapsed / frameMs);
        }
        const auto deadline =
            startClock + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                             std::chrono::duration<double, std::milli>(frames * frameMs +
                                                                       pausedTotalMs));
        timer.sleepUntil(deadline);
    }

    if (!heldKeyboard.release()) failed=true;
    if (displayKeys) keyOverlay.update({},error);
    automationNotice.hide();
    if (cancelled) {
        std::cout << "已取消。\n";
        if (profile) std::printf("== 性能：帧=%lld 提交=%lld 平均绘制=%.2fms\n",frames,presents,totalWorkMs/std::max<long long>(frames,1));
        return kExitCancelled;
    }
    if (failed) {
        if (profile) std::printf("== 性能：帧=%lld 提交=%lld 平均绘制=%.2fms\n",frames,presents,totalWorkMs/std::max<long long>(frames,1));
        return kExitExecutionFailed;
    }

    const POINT cursorAfter = cursorPosition();
    const HWND foregroundAfter = foregroundWindow();
    const double totalMs = std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - startClock)
                               .count();
    std::printf("== 完成：%lld 帧，平均 %.2fms/帧（渲染+提交 %.2fms），真实光标 (%ld, %ld) -> (%ld, %ld) %s，前台窗口 %s\n", frames,
                totalMs / std::max<long long>(frames, 1),
                totalWorkMs / std::max<long long>(frames, 1),
                cursorBefore.x, cursorBefore.y, cursorAfter.x, cursorAfter.y,
                (cursorBefore.x == cursorAfter.x && cursorBefore.y == cursorAfter.y)
                    ? "未改变"
                    : "有变化（可能来自用户操作）",
                foregroundBefore == foregroundAfter ? "未改变" : "有变化");
    if (profile) std::printf("== 性能：帧=%lld 提交=%lld 平均绘制=%.2fms\n",frames,presents,totalWorkMs/std::max<long long>(frames,1));
    return kExitSuccess;
}

int runCommand(const Args& args) {
    if (args.command == "defaults") return defaultsCommand(args);
    gjson::Value document;
    Script script;
    int exitCode = kExitSuccess;
    if (!loadDocument(args, document, script, exitCode)) {
        return exitCode;
    }

    if (!args.backend.has_value()) {
        // 未指定命令行覆盖时保留脚本选择，尤其是纯键盘 cdp 脚本。
    } else if (*args.backend == "auto") {
        script.options.backend = BackendKind::Auto;
    } else if (*args.backend == "wm") {
        script.options.backend = BackendKind::Wm;
    } else if (*args.backend == "uia") {
        script.options.backend = BackendKind::Uia;
    } else if (*args.backend == "cdp") {
        script.options.backend = BackendKind::Cdp;
    } else if (*args.backend == "physical") {
        script.options.backend = BackendKind::Physical;
    } else {
        std::cerr << "错误：未知后端 " << *args.backend << "\n";
        return kExitInvalidScript;
    }
    if (args.speed.has_value()) {
        script.options.speed = std::clamp(*args.speed, 0.1, 10.0);
    }
    if (args.noTrail) {
        script.options.trail = false;
    }
    if (args.noHalo) {
        script.options.cursor.halo.enabled = false;
    }
    if (args.noAutomationNotice) script.options.automationNotice.enabled = false;
    if (args.scale.has_value()) {
        script.options.scale = std::clamp(*args.scale, 0.5, 3.0);
    }
    if (args.opacity.has_value()) {
        script.options.opacity = std::clamp(*args.opacity, 0.0, 1.0);
    }
    if (args.userActivity.has_value()) {
        if (*args.userActivity == "pause") {
            script.options.userActivity = UserActivityPolicy::Pause;
        } else if (*args.userActivity == "cancel") {
            script.options.userActivity = UserActivityPolicy::Cancel;
        } else {
            script.options.userActivity = UserActivityPolicy::Ignore;
        }
    }
    if (args.cdpPort.has_value()) {
        script.options.cdpPort = *args.cdpPort;
    }

    auto overrideChildren=[&](std::vector<Script>& children) { for (auto& mouse : children) {
        if (args.backend) mouse.options.backend=script.options.backend;
        if (args.speed) mouse.options.speed=script.options.speed;
        if (args.noTrail) mouse.options.trail=false;
        if (args.noHalo) mouse.options.cursor.halo.enabled=false;
        if (args.noAutomationNotice) mouse.options.automationNotice.enabled=false;
        if (args.scale) mouse.options.scale=script.options.scale;
        if (args.opacity) mouse.options.opacity=script.options.opacity;
        if (args.cdpPort) mouse.options.cdpPort=script.options.cdpPort;
    }};
    overrideChildren(script.mice);
    overrideChildren(script.tasks);
    // 命令行覆盖同样必须符合后端/目标约束。
    bool invalid=false;
    for (const auto& issue : checkSemantics(script)) if (issue.error) {
        std::cerr << "错误 " << issue.path << "：" << issue.message << "\n"; invalid=true;
    }
    if (invalid) return kExitInvalidScript;
    if (script.mice.empty() && script.tasks.empty() && (script.options.autoMouse.enabled || script.options.animations.enabled)) {
        Script mouse=script;
        mouse.id="initial";
        script.mice.push_back(std::move(mouse));
    }
    if (args.command == "validate") {
        const ScreenMetrics screen = virtualScreen();
        Timeline probe;
        std::string buildError;
        if (!probe.build(script, screen.x + screen.width / 2.0, screen.y + screen.height / 2.0,
                         {}, buildError)) {
            std::cerr << "错误：" << buildError << std::endl;
            return kExitInvalidScript;
        }
    }
    if (!script.mice.empty() || !script.tasks.empty()) {
        if (args.command=="validate") {
            std::printf("脚本有效：%zu %s，预计 %.0fms（不含冲突等待和动画收尾）\n",script.tasks.empty()?script.mice.size():script.tasks.size(),script.tasks.empty()?"只鼠标":"个蜂群任务",estimateDurationMs(script));
            return kExitSuccess;
        }
        MultiMouseRunOptions options;
        options.dryRun=args.dryRun; options.render=!args.noRender;
        options.cancelAfterMs=args.cancelAfterMs; options.snapshot=args.snapshot;
        options.profile=args.profile;
        return runMultiMouse(script,options,g_cancelRequested,svgPathData(kMouseSvg));
    }

    const BackendKind kind = chooseBackend(script);
    if (args.command == "validate") {
        std::cout << "脚本有效：" << script.steps.size() << " 步，预计 "
                  << static_cast<long long>(estimateDurationMs(script)) << "ms，后端 "
                  << backendName(kind) << "\n";
        return kExitSuccess;
    }

    const bool hasTargets = std::any_of(
        script.steps.begin(), script.steps.end(),
        [](const Step& step) { return step.target.has_value(); });

    std::unique_ptr<Backend> backend;
    std::string error;
    if (!args.dryRun || hasTargets) {
        if (kind == BackendKind::Physical && !physicalAllowed(args.allowPhysical)) {
            std::cerr << "错误：physical 后端当前仅为兼容占位，始终拒绝真实系统输入\n";
            return kExitEnvironment;
        }
        backend = createBackend(kind, script.options, error);
        if (backend == nullptr) {
            std::cerr << "错误：无法创建 " << backendName(kind) << " 后端：" << error << "\n";
            return kExitEnvironment;
        }
        backend->setKeyboardWindow(script.options.keyboardWindow);
    }

    std::map<int, PointI> targetPoints;
    for (std::size_t i = 0; i < script.steps.size(); ++i) {
        const Step& step = script.steps[i];
        if (!step.target.has_value()) {
            continue;
        }
        if (backend == nullptr) {
            std::cerr << "错误：步骤 " << (i + 1) << " 使用了元素目标，但当前后端不支持\n";
            return kExitExecutionFailed;
        }
        PointI point;
        std::string detail;
        if (!backend->resolveTarget(*step.target, point, detail)) {
            std::cerr << "错误：步骤 " << (i + 1) << " 的元素目标无法定位：" << detail << "\n";
            return kExitExecutionFailed;
        }
        targetPoints[static_cast<int>(i)] = point;
        std::cout << "== 已解析步骤 " << (i + 1) << " 的元素目标：(" << point.x << ", "
                  << point.y << ")\n";
    }

    const ScreenMetrics screen = virtualScreen();
    const double startX = screen.x + screen.width / 2.0;
    const double startY = screen.y + screen.height / 2.0;

    Timeline timeline;
    if (!timeline.build(script, startX, startY, targetPoints, error)) {
        std::cerr << "错误：" << error << "\n";
        return kExitInvalidScript;
    }

    describePlan(script, timeline, kind);

    if (args.dryRun) {
        std::cout << "演练完成：未产生任何输入。\n";
        return kExitSuccess;
    }

    return execute(script, timeline, backend.get(), !args.noRender, args.snapshot,
                   args.cancelAfterMs, args.profile);
}

bool applyLiveOverrides(const Args& args, Script& script) {
    if (args.backend.has_value()) {
        if (*args.backend == "auto") {
            script.options.backend = BackendKind::Auto;
        } else if (*args.backend == "wm") {
            script.options.backend = BackendKind::Wm;
        } else if (*args.backend == "uia") {
            script.options.backend = BackendKind::Uia;
        } else if (*args.backend == "cdp") {
            script.options.backend = BackendKind::Cdp;
        } else if (*args.backend == "physical") {
            script.options.backend = BackendKind::Physical;
        } else {
            std::cerr << "错误：未知后端 " << *args.backend << "\n";
            return false;
        }
    }
    if (args.speed.has_value()) script.options.speed = std::clamp(*args.speed, 0.1, 10.0);
    if (args.noTrail) script.options.trail = false;
    if (args.noHalo) script.options.cursor.halo.enabled = false;
    if (args.noAutomationNotice) script.options.automationNotice.enabled = false;
    if (args.scale.has_value()) script.options.scale = std::clamp(*args.scale, 0.5, 3.0);
    if (args.opacity.has_value()) script.options.opacity = std::clamp(*args.opacity, 0.0, 1.0);
    if (args.cdpPort.has_value()) script.options.cdpPort = *args.cdpPort;
    if (args.userActivity.has_value()) {
        std::cerr << "提示：实时模式固定使用 ignore 用户活动策略，--user-activity 被忽略\n";
    }
    return true;
}

int liveCommand(const Args& args) {
    // 空脚本只用于取得与批量模式一致的默认配置（defaults.json 覆盖 + 命令行覆盖）。
    gjson::Value document;
    std::string error;
    if (!gjson::Parser("{\"version\":1,\"name\":\"live\",\"steps\":[]}").parse(document, error)) {
        std::cerr << "错误：" << error << "\n";
        return kExitEnvironment;
    }
    Script script;
    if (!parseScript(document, script, error)) {
        std::cerr << "错误：" << error << "\n";
        return kExitInvalidScript;
    }
    if (!applyLiveOverrides(args, script)) {
        return kExitInvalidScript;
    }

    LiveOptions live;
    live.render = !args.noRender;
    live.allowPhysical = args.allowPhysical;
    live.idleTimeoutMs = args.liveIdleTimeoutMs;
    live.targetWaitMs = args.liveTargetWaitMs;
    live.targetTimeoutMs = args.liveTargetTimeoutMs;
    live.targetCache = !args.liveNoTargetCache;
    return runLiveSession(script.options, live, script.options.backend, g_cancelRequested);
}

int backendsCommand() {
    const ScreenMetrics screen = virtualScreen();
    std::printf("虚拟屏幕：%dx%d @ (%d, %d)\n", screen.width, screen.height, screen.x, screen.y);
    std::printf("wm：可用（PostMessage，坐标命中）\n");

    UiaBackend uia;
    std::printf("uia：%s\n", uia.name() != nullptr ? "可用（UI Automation COM）" : "不可用");
    std::printf("cdp：需要浏览器以 --remote-debugging-port=9222 启动，并打开目标网页\n");
    return kExitSuccess;
}

}  // namespace

int wmain(int argc, wchar_t** wideArgv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    // 必须先声明 Per-Monitor V2：脚本坐标是物理像素，晚于窗口创建会拿到 DIP 虚拟化坐标。
    setDpiAware();
    SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Args args;
    std::string error;
    std::vector<std::string> utf8Arguments;
    utf8Arguments.reserve(argc);
    for (int i = 0; i < argc; ++i) utf8Arguments.push_back(wideToUtf8(wideArgv[i]));
    std::vector<char*> argv;
    argv.reserve(argc);
    for (auto& argument : utf8Arguments) argv.push_back(argument.data());
    if (!parseArgs(argc, argv.data(), args, error)) {
        std::cerr << "错误：" << error << "\n";
        CoUninitialize();
        return kExitInvalidScript;
    }

    // 命令行开关与同名环境变量等价：两者任一为真即关闭对应功能。
    if (args.noStagger) SetEnvironmentVariableW(L"GSIM_NO_STAGGER", L"1");
    if (args.noDcomp) SetEnvironmentVariableW(L"GSIM_NO_DCOMP", L"1");

    int exitCode = kExitSuccess;
    if (args.command == "backends") {
        exitCode = backendsCommand();
    } else if (args.command == "live") {
        exitCode = liveCommand(args);
    } else if (args.command == "licenses") {
        std::cout << kReiconLicense;
    } else {
        exitCode = runCommand(args);
    }

    SetConsoleCtrlHandler(consoleCtrlHandler, FALSE);
    CoUninitialize();
    return exitCode;
}
