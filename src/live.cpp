//! 实时模式：从 stdin 逐行读取 NDJSON 命令，串行排队、即时执行并渲染。
//!
//! 协议是「行」而不是完整脚本：一条命令只包含一步动作（或一次 wait）。
//! 每条命令都会重新构建一个只含一步的迷你时间轴，因此位移、点击、拖拽、
//! 滚动、按键都能在界面里实时看到，而不必先落盘一份 JSON 脚本。

#include "live.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <io.h>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "backends.h"
#include "json.h"
#include "key_overlay.h"
#include "mouse01_svg.inc"
#include "render.h"
#include "schema.h"
#include "svg.h"
#include "timeline.h"
#include "win32.h"

namespace {

constexpr int kExitSuccess = 0;
constexpr int kExitInvalidScript = 2;
constexpr int kExitExecutionFailed = 3;
constexpr int kExitEnvironment = 4;
constexpr int kExitCancelled = 130;

constexpr int kProtocolVersion = 1;
constexpr std::size_t kMaxFrameBytes = 1024 * 1024;
constexpr std::size_t kMaxPendingCommands = 256;
constexpr double kFrameMs = 1000.0 / 60.0;

using Clock = std::chrono::steady_clock;

std::mutex g_stdoutMutex;

// stdout 是协议通道：写失败基本等于客户端已经退出或管道被关闭。
// reader 线程也会写 stdout，所以用原子量共享该状态，避免数据竞争；
// 一旦置位，后续帧一律不再写入——既停止对已断管道的无效 printf，
// 也保证 closed 帧写失败时不会陷入反复重试。
std::atomic<bool> g_stdoutBroken{false};

bool writeLine(const std::string& line) {
    if (g_stdoutBroken.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_stdoutMutex);
    bool ok = std::fwrite(line.data(), 1, line.size(), stdout) == line.size();
    if (std::fputc('\n', stdout) == EOF) {
        ok = false;
    }
    if (std::fflush(stdout) != 0) {
        ok = false;
    }
    if (!ok) {
        g_stdoutBroken.store(true, std::memory_order_relaxed);
    }
    return ok;
}

std::string escapeJson(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8] = {};
                    std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(ch));
                    out += buffer;
                } else {
                    out += static_cast<char>(ch);
                }
        }
    }
    return out;
}

std::string number(double value) {
    char buffer[64] = {};
    std::snprintf(buffer, sizeof buffer, "%.3f", value);
    return buffer;
}

std::string cursorJson(double x, double y) {
    return "{\"x\":" + number(x) + ",\"y\":" + number(y) + "}";
}

std::string idJson(bool hasId, const std::string& id) {
    return hasId && !id.empty() ? "\"id\":" + id : "\"id\":null";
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

const char* stepKindName(Step::Kind kind) {
    switch (kind) {
        case Step::Kind::Move: return "move";
        case Step::Kind::Click: return "click";
        case Step::Kind::Down: return "down";
        case Step::Kind::Up: return "up";
        case Step::Kind::Drag: return "drag";
        case Step::Kind::Scroll: return "scroll";
        case Step::Kind::Wait: return "wait";
        case Step::Kind::KeyDown: return "keyDown";
        case Step::Kind::KeyUp: return "keyUp";
        case Step::Kind::KeyPress: return "keyPress";
        case Step::Kind::Trace: return "trace";
    }
    return "unknown";
}

// ---------------------------------------------------------------- 协议解析

enum class LiveOp { Invalid, Command, Sync, Ping, Status, Cancel, Shutdown, Probe };

struct LiveFrame {
    LiveOp op = LiveOp::Invalid;
    bool hasId = false;
    std::string id;
    std::string errorCode = "InvalidJson";
    std::string message;
    Step step;
    TargetSelector target;
    bool awaitVisual = false;
    bool awaitNone = false;
    bool hasAfter = false;
    double afterMs = 0.0;
    bool hasAt = false;
    double atMs = 0.0;
    bool now = false;
    bool force = false;
};

bool invalidFrame(LiveFrame& frame, const char* code, std::string message) {
    frame.op = LiveOp::Invalid;
    frame.errorCode = code;
    frame.message = std::move(message);
    return false;
}

bool jsonString(const gjson::Value& object, const char* key, std::string& out) {
    const gjson::Value* value = object.find(key);
    if (value == nullptr || value->kind != gjson::Value::Kind::String) {
        return false;
    }
    out = value->text;
    return true;
}

gjson::Value makeDocument(const gjson::Value& step) {
    gjson::Value document;
    document.kind = gjson::Value::Kind::Object;
    gjson::Value version;
    version.kind = gjson::Value::Kind::Number;
    version.number = 1.0;
    document.members.emplace_back("version", version);
    gjson::Value steps;
    steps.kind = gjson::Value::Kind::Array;
    steps.items.push_back(step);
    document.members.emplace_back("steps", std::move(steps));
    return document;
}

std::string rewriteIssuePath(const std::string& path, const char* prefix) {
    const std::string root = "$.steps[0]";
    if (path == "$") {
        return prefix;
    }
    if (path == root) {
        return prefix;
    }
    if (path.rfind(root, 0) == 0) {
        return std::string(prefix) + path.substr(root.size());
    }
    return path;
}

/// 用仓库现有 Schema 校验单个 step 节点（除了 steps 之外的结构与原格式完全一致）。
bool validateStepNode(const gjson::Value& node, const char* prefix, std::string& error) {
    std::vector<SchemaIssue> issues;
    validateWithSchema(makeDocument(node), issues);
    for (const SchemaIssue& issue : issues) {
        if (!issue.error) {
            continue;
        }
        error = rewriteIssuePath(issue.path, prefix) + "：" + issue.message;
        return false;
    }
    return true;
}

bool parseCommandStep(const gjson::Value& node, const Options& options, Step& step,
                      std::string& error) {
    if (!validateStepNode(node, "cmd", error)) {
        return false;
    }
    return parseStepValue(node, options, step, error);
}

bool parseProbeTarget(const gjson::Value& node, const Options& options, TargetSelector& target,
                      std::string& error) {
    gjson::Value click;
    click.kind = gjson::Value::Kind::Object;
    gjson::Value action;
    action.kind = gjson::Value::Kind::String;
    action.text = "click";
    click.members.emplace_back("action", action);
    click.members.emplace_back("target", node);

    if (!validateStepNode(click, "probe", error)) {
        return false;
    }
    Step step;
    if (!parseStepValue(click, options, step, error)) {
        return false;
    }
    if (!step.target.has_value()) {
        error = "probe 缺少 target";
        return false;
    }
    target = *step.target;
    return true;
}

bool parseFrame(const std::string& line, const Options& options, LiveFrame& frame) {
    gjson::Value root;
    std::string error;
    if (!gjson::Parser(line).parse(root, error)) {
        return invalidFrame(frame, "InvalidJson", error);
    }
    if (root.kind != gjson::Value::Kind::Object) {
        return invalidFrame(frame, "InvalidJson", "帧必须是 JSON 对象");
    }

    std::string name;
    if (!jsonString(root, "op", name)) {
        return invalidFrame(frame, "InvalidJson", "缺少字符串字段 op");
    }
    if (const gjson::Value* id = root.find("id")) {
        if (id->kind == gjson::Value::Kind::String) {
            frame.hasId = true;
            frame.id = "\"" + escapeJson(id->text) + "\"";
        } else if (id->kind == gjson::Value::Kind::Number && id->number >= 0.0 &&
                   id->number <= 9007199254740992.0 && id->number == std::floor(id->number)) {
            frame.hasId = true;
            frame.id = std::to_string(static_cast<long long>(id->number));
        } else {
            return invalidFrame(frame, "InvalidJson", "id 必须是整数或字符串");
        }
    }

    if (name == "ping") {
        frame.op = LiveOp::Ping;
        return true;
    }
    if (name == "sync") {
        frame.op = LiveOp::Sync;
        return true;
    }
    if (name == "status") {
        frame.op = LiveOp::Status;
        return true;
    }
    if (name == "cancel") {
        frame.op = LiveOp::Cancel;
        return true;
    }
    if (name == "shutdown") {
        if (const gjson::Value* force = root.find("force")) {
            if (force->kind != gjson::Value::Kind::Boolean) {
                return invalidFrame(frame, "InvalidJson", "force 必须是布尔值");
            }
            frame.force = force->boolean;
        }
        frame.op = LiveOp::Shutdown;
        return true;
    }
    if (name == "probe") {
        const gjson::Value* target = root.find("target");
        if (target == nullptr) {
            return invalidFrame(frame, "InvalidScript", "probe 缺少 target");
        }
        if (!parseProbeTarget(*target, options, frame.target, error)) {
            return invalidFrame(frame, "InvalidScript", error);
        }
        frame.op = LiveOp::Probe;
        return true;
    }
    if (name != "cmd" && name != "command") {
        return invalidFrame(frame, "InvalidJson", "未知 op：" + name);
    }

    const gjson::Value* cmd = root.find("step");
    if (cmd == nullptr) {
        cmd = root.find("cmd");
    }
    if (cmd == nullptr || cmd->kind != gjson::Value::Kind::Object) {
        return invalidFrame(frame, "InvalidScript", "step 必须是对象");
    }
    if (!parseCommandStep(*cmd, options, frame.step, error)) {
        return invalidFrame(frame, "InvalidScript", error);
    }

    const gjson::Value* after = root.find("after");
    const gjson::Value* at = root.find("at");
    if (after != nullptr && at != nullptr) {
        return invalidFrame(frame, "InvalidJson", "after 与 at 只能给一个");
    }
    if (at != nullptr) {
        if (at->kind != gjson::Value::Kind::Number || at->number < 0.0) {
            return invalidFrame(frame, "InvalidJson", "at 必须是非负数（毫秒）");
        }
        frame.hasAt = true;
        frame.atMs = at->number;
    }
    if (after != nullptr) {
        if (after->kind != gjson::Value::Kind::Number || after->number < 0.0) {
            return invalidFrame(frame, "InvalidJson", "after 必须是非负数（毫秒）");
        }
        frame.hasAfter = true;
        frame.afterMs = after->number;
    }
    if (const gjson::Value* now = root.find("now")) {
        if (now->kind != gjson::Value::Kind::Boolean || !now->boolean) {
            return invalidFrame(frame, "InvalidJson", "now 只能为 true，可省略");
        }
        frame.now = true;
    }
    if (frame.now && (frame.hasAt || frame.hasAfter)) {
        return invalidFrame(frame, "InvalidJson", "now 与 at/after 互斥");
    }

    std::string await;
    if (jsonString(root, "await", await)) {
        if (await == "visual") {
            frame.awaitVisual = true;
        } else if (await == "none") {
            frame.awaitNone = true;
        } else if (await != "input") {
            return invalidFrame(frame, "InvalidJson", "await 只能是 input/visual/none");
        }
    }
    frame.op = LiveOp::Command;
    return true;
}

// ---------------------------------------------------------------- 读线程

struct SharedInbound {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<LiveFrame> queue;
    bool eof = false;
    bool shutdownRequested = false;
};

void respondInvalid(const LiveFrame& frame) {
    writeLine("{\"type\":\"ack\"," + idJson(frame.hasId, frame.id) +
              ",\"ok\":false,\"error\":{\"code\":\"" + escapeJson(frame.errorCode) +
              "\",\"message\":\"" + escapeJson(frame.message) + "\"}}");
}

void readLoop(const std::shared_ptr<SharedInbound>& inbound, Options options) {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        LiveFrame frame;
        bool parsed = false;
        if (line.size() > kMaxFrameBytes) {
            invalidFrame(frame, "FrameTooLarge", "单行命令超过 1 MB");
        } else {
            parsed = parseFrame(line, options, frame);
        }
        if (!parsed) {
            respondInvalid(frame);
            continue;
        }

        bool shuttingDown = false;
        bool overflow = false;
        {
            std::lock_guard<std::mutex> lock(inbound->mutex);
            shuttingDown = inbound->shutdownRequested && !frame.force;
            if (frame.op == LiveOp::Shutdown && !frame.force) {
                inbound->shutdownRequested = true;
            }
            shuttingDown = inbound->shutdownRequested && frame.op != LiveOp::Shutdown;
            if (shuttingDown) {
                // 已请求优雅退出，之后到达的命令不再排队。
            } else if (inbound->queue.size() >= kMaxPendingCommands) {
                overflow = true;
            } else {
                inbound->queue.push_back(std::move(frame));
            }
        }
        if (shuttingDown) {
            LiveFrame rejected;
            rejected.hasId = frame.hasId;
            rejected.id = frame.id;
            rejected.errorCode = "ShuttingDown";
            rejected.message = "已收到 shutdown，不再接受新命令";
            respondInvalid(rejected);
            continue;
        }
        if (overflow) {
            LiveFrame full;
            full.hasId = frame.hasId;
            full.id = frame.id;
            full.errorCode = "QueueFull";
            full.message = "排队命令超过 " + std::to_string(kMaxPendingCommands) + " 条";
            respondInvalid(full);
            continue;
        }
        inbound->cv.notify_one();
    }
    {
        std::lock_guard<std::mutex> lock(inbound->mutex);
        inbound->eof = true;
    }
    inbound->cv.notify_all();
}

// ---------------------------------------------------------------- 目标定位

struct TargetResult {
    bool ok = false;
    PointI point;
    std::string code;
    std::string detail;
    double elapsedMs = 0.0;
    bool cached = false;
    bool overBudget = false;
};

// 目标缓存条目：除了命中坐标，还记下解析时刻和当时窗口的矩形快照。
// 如果只按 (by, window, value) 命中，窗口被移动、关闭或重建之后，命令仍然落在旧坐标上，
// 而 ack 依旧是 ok——静默错位比显式失败难查得多。所以命中前必须重新确认窗口还在、位置没变。
struct TargetCacheEntry
{
    PointI point{};
    HWND window = nullptr;
    RECT rect{};
    Clock::time_point at{};
};

// 缓存存活上限：窗口可能被重建后又落回同一矩形，单靠矩形比对识别不出来，
// 用时间兜底，避免命中一份已经没有任何参照意义的坐标。
constexpr auto kTargetCacheTtl = std::chrono::milliseconds(500);

bool targetCacheEntryValid(const TargetCacheEntry& entry)
{
    if (Clock::now() - entry.at > kTargetCacheTtl)
    {
        return false;
    }
    if (entry.window == nullptr || IsWindow(entry.window) == FALSE)
    {
        return false;
    }
    RECT current{};
    if (GetWindowRect(entry.window, &current) == FALSE)
    {
        return false;
    }
    return current.left == entry.rect.left && current.top == entry.rect.top &&
           current.right == entry.rect.right && current.bottom == entry.rect.bottom;
}

// 记录一次成功解析：把坐标锚定到一个窗口，并保存它此刻的矩形。
// 优先用目标自带的 window 限定（uia 的 window 就是这个语义）；没有限定或标题已失效时，
// 退化成坐标所在的顶层窗口——至少窗口移动、关闭时能感知到。
// 锚不到窗口就不写缓存：没有可校验的参照物，缓存剩下的只是一份过期坐标。
bool makeTargetCacheEntry(const TargetSelector& target, PointI point, TargetCacheEntry& entry)
{
    HWND window = target.window.empty() ? nullptr : findWindowByTitle(target.window);
    if (window == nullptr)
    {
        window = rootWindowAt(point.x, point.y);
    }
    if (window == nullptr)
    {
        return false;
    }
    RECT rect{};
    if (GetWindowRect(window, &rect) == FALSE)
    {
        return false;
    }
    entry.point = point;
    entry.window = window;
    entry.rect = rect;
    entry.at = Clock::now();
    return true;
}

// ---------------------------------------------------------------- 会话

class LiveSession {
public:
    LiveSession(Options options, LiveOptions live, BackendKind kind,
                const std::atomic<bool>& cancelRequested)
        : options_(std::move(options)),
          live_(live),
          kind_(kind),
          cancelRequested_(cancelRequested),
          supportsTarget_(kind == BackendKind::Uia || kind == BackendKind::Cdp) {}

    int run();

private:
    struct RunState {
        bool active = false;
        bool acked = false;
        bool hasId = false;
        std::string id;
        std::string actionName;
        double requestedMs = 0.0;
        double base = 0.0;
        double endMs = 0.0;
        double startedAt = 0.0;
        std::size_t nextAction = 0;
        bool awaitVisual = false;
        bool awaitNone = false;
        Timeline timeline;
    };

    bool setup(std::string& error);
    void teardown();

    double nowMs() const;

    void drainInbound();
    void drainCanceledInbound(const std::string& reason);
    void handleFrame(LiveFrame&& frame);
    void waitForWork(double now);

    bool startNext(double now);
    void advance(double now);
    bool dispatchDue(double now);
    bool dispatch(const Action& action, std::string& error);
    void finishRun(double now);
    void abortRun(const std::string& message);
    void render(double now);

    bool ensureKeyOverlay(std::string& error);
    bool validateStepState(const Step& step, std::string& code, std::string& message);
    void applyStepState(const Step& step);
    void resyncPredicted();
    void releaseInput();
    void cancelPending(const std::string& reason);
    void cancelAll(const std::string& reason);
    void closeSession(const char* reason, int exitCode, std::string message);
    void onEof();

    TargetResult resolveTarget(const TargetSelector& target, bool useCache);

    void writeReady();
    void writeStatus();
    void writeSync(const LiveFrame& frame);
    void probe(const LiveFrame& frame);
    void emitError(bool hasId, const std::string& id, const std::string& code,
                   const std::string& message);
    void ackStart(double now);
    std::string heldJson() const;

    Options options_;
    LiveOptions live_;
    BackendKind kind_;
    const std::atomic<bool>& cancelRequested_;
    bool supportsTarget_ = false;
    std::unique_ptr<Backend> backend_;
    ScreenMetrics screen_{};
    PreciseTimer timer_;
    Clock::time_point sessionStart_{};

    // 渲染资源
    bool drawing_ = false;
    SvgPath svgPath_;
    Renderer renderer_;
    LayeredWindow overlay_;
    AutomationNotice notice_;
    KeyOverlay keyOverlay_;
    HDC drawDc_ = nullptr;
    bool noticePresented_ = false;
    bool keyOverlayReady_ = false;
    bool displayKeys_ = false;

    // 输入状态
    double cursorX_ = 0.0;
    double cursorY_ = 0.0;
    std::set<MouseButton> heldButtons_;
    std::vector<Key> heldKeys_;
    std::set<MouseButton> predictedButtons_;
    std::set<std::string> predictedKeys_;

    // 排队与计时
    std::shared_ptr<SharedInbound> inbound_;
    bool shutdownPending_ = false;
    std::deque<LiveFrame> pending_;
    RunState run_;
    double scheduledEnd_ = 0.0;
    double tailUntil_ = 0.0;
    Frame lastPose_;
    std::vector<Ripple> carried_;
    std::vector<Ripple> frameRipples_;
    std::vector<const Ripple*> ripplePointers_;
    std::vector<const Ripple*> rippleScratch_;
    double nextFrameAt_ = 0.0;
    double lastInputAt_ = 0.0;
    std::size_t frames_ = 0;
    long long commands_ = 0;
    bool closed_ = false;
    bool eofHandled_ = false;
    int exitCode_ = kExitSuccess;
    std::map<std::string, TargetCacheEntry> targetCache_;
};

double LiveSession::nowMs() const {
    return std::chrono::duration<double, std::milli>(Clock::now() - sessionStart_).count();
}

std::string LiveSession::heldJson() const {
    std::string buttons;
    for (const MouseButton button : heldButtons_) {
        if (!buttons.empty()) {
            buttons += ',';
        }
        buttons += '"';
        buttons += buttonName(button);
        buttons += '"';
    }
    std::string keys;
    for (const Key& key : heldKeys_) {
        if (!keys.empty()) {
            keys += ',';
        }
        keys += '"' + escapeJson(key.code) + '"';
    }
    return "{\"buttons\":[" + buttons + "],\"keys\":[" + keys + "]}";
}

bool LiveSession::setup(std::string& error) {
    screen_ = virtualScreen();
    const POINT real = cursorPosition();
    const bool inside = real.x >= screen_.x && real.x < screen_.x + screen_.width &&
                        real.y >= screen_.y && real.y < screen_.y + screen_.height;
    cursorX_ = inside ? static_cast<double>(real.x) : screen_.x + screen_.width / 2.0;
    cursorY_ = inside ? static_cast<double>(real.y) : screen_.y + screen_.height / 2.0;

    if (kind_ == BackendKind::Physical && !physicalAllowed(live_.allowPhysical)) {
        error = "physical 后端当前仅为兼容占位，始终拒绝真实系统输入";
        return false;
    }
    backend_ = createBackend(kind_, options_, error);
    if (backend_ == nullptr) {
        error = std::string("无法创建 ") + backendName(kind_) + " 后端：" + error;
        return false;
    }
    backend_->setKeyboardWindow(options_.keyboardWindow);
    backend_->setTargetWaitMs(live_.targetWaitMs);

    displayKeys_ = live_.render && options_.showKeys;
    sessionStart_ = Clock::now();
    if (!live_.render) {
        return true;
    }

    if (!parseSvgPath(svgPathData(std::string(kMouseSvg)), svgPath_, error)) {
        error = "无法解析光标路径：" + error;
        return false;
    }
    if (!renderer_.initialize(svgPath_, options_, error)) {
        error = "无法初始化渲染器：" + error;
        return false;
    }
    if (!overlay_.create(renderer_.canvasSize(), renderer_.canvasSize(),
                         L"GSimmouse C++ 虚拟鼠标（实时）", error)) {
        error = "无法创建光标窗口：" + error;
        return false;
    }
    renderer_.attachCanvas(overlay_.dc(), overlay_.bits());
    drawDc_ = overlay_.dc();
    backend_->excludeWindow(overlay_.hwnd());

    const AutomationNoticeOptions& notice = options_.automationNotice;
    const unsigned color = (static_cast<unsigned>(notice.color.r) << 16) |
                           (static_cast<unsigned>(notice.color.g) << 8) |
                           static_cast<unsigned>(notice.color.b);
    if (!notice_.create(screen_, notice.enabled, notice.text, color, notice.opacity, notice.width,
                        notice.topHeight, notice.fontSize, error)) {
        error = "无法创建自动化提示层：" + error;
        return false;
    }
    if (notice_.hwnd() != nullptr) {
        backend_->excludeWindow(notice_.hwnd());
    }
    drawing_ = true;
    return true;
}

void LiveSession::teardown() {
    if (notice_.hwnd() != nullptr) {
        notice_.hide();
    }
    releaseInput();
    backend_.reset();
}

// ---------------------------------------------------------------- 主循环

int LiveSession::run() {
    const Clock::time_point started = Clock::now();
    std::string error;
    if (!setup(error)) {
        std::fprintf(stderr, "错误：%s\n", error.c_str());
        // 客户端通常以「读到第一帧」判断会话是否建立：装配失败也必须先给出终态帧，
        // 否则它会永远阻塞在第一次读上。这里不调用 closeSession()——失败时 backend_
        // 可能为空，releaseInput() 等清理动作既无意义也不安全。
        const double elapsed =
            std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        writeLine("{\"type\":\"closed\",\"reason\":\"error\",\"commands\":" +
                  std::to_string(commands_) + ",\"frames\":" + std::to_string(frames_) +
                  ",\"elapsedMs\":" + number(elapsed) +
                  ",\"held\":{\"buttons\":[],\"keys\":[]}" +
                  ",\"released\":{\"buttons\":0,\"keys\":0}" +
                  ",\"message\":\"" + escapeJson(error) + "\"}");
        return kExitEnvironment;
    }
    inbound_ = std::make_shared<SharedInbound>();
    std::thread reader([inbound = inbound_, options = options_] { readLoop(inbound, options); });
    reader.detach();

    writeReady();

    while (!closed_) {
        const double now = nowMs();
        ++frames_;

        if (g_stdoutBroken.load(std::memory_order_relaxed)) {
            // 客户端已经断开：继续注入输入既无人观测，也可能误触真实窗口。
            // 立刻走取消收尾；此时 writeLine 已按标记丢弃后续帧，
            // closeSession() 的 closed 帧不会对着断掉的管道反复重试。
            drainCanceledInbound("标准输出已关闭");
            cancelAll("标准输出已关闭");
            closeSession("cancelled", kExitCancelled, "标准输出已关闭");
            break;
        }

        if (cancelRequested_.load()) {
            // 已经到达读线程队列、但还没搬进 pending_ 的命令也要有终态回执，
            // 否则它们既不会执行、也没有任何应答（违反「每条命令恰好一个终态」）。
            drainCanceledInbound("收到取消信号");
            cancelAll("收到取消信号");
            closeSession("cancelled", kExitCancelled, "收到取消信号");
            break;
        }
        const double idleSince = lastInputAt_ > 0.0 ? lastInputAt_ : 0.0;
        if (live_.idleTimeoutMs > 0 && now - idleSince >= static_cast<double>(live_.idleTimeoutMs)) {
            drainCanceledInbound("空闲超时");
            cancelAll("空闲超时");
            closeSession("idleTimeout", kExitSuccess, "");
            break;
        }

        drainInbound();
        if (closed_) {
            break;
        }

        if (run_.active || !pending_.empty()) {
            advance(now);
            if (closed_) {
                break;
            }
            render(now);
        } else if (now < tailUntil_) {
            render(now);
        }
        if (closed_) {
            break;
        }
        if (shutdownPending_ && !run_.active && pending_.empty()) {
            closeSession("shutdown", kExitSuccess, "");
            break;
        }
        pumpMessages();
        waitForWork(now);
    }
    teardown();
    return exitCode_;
}

void LiveSession::drainInbound() {
    while (!closed_) {
        LiveFrame frame;
        {
            std::lock_guard<std::mutex> lock(inbound_->mutex);
            if (inbound_->queue.empty()) {
                return;
            }
            frame = std::move(inbound_->queue.front());
            inbound_->queue.pop_front();
        }
        handleFrame(std::move(frame));
    }
}

/// 退出前的兜底 drain：读线程可能已经把帧放进 inbound_->queue，而主循环还没搬进
/// pending_ 就走到 break。这里逐条取出，只给 command 帧补一条 Cancelled 终态，
/// 控制帧（ping/status/sync/cancel/shutdown/probe）直接丢弃——会话正在关闭，
/// 再分发它们既没有意义，也容易和正常关闭流程冲突。
/// 已开始执行的 run_ 由 cancelAll() 负责回执，这里不重复。
void LiveSession::drainCanceledInbound(const std::string& reason) {
    for (;;) {
        LiveFrame frame;
        {
            std::lock_guard<std::mutex> lock(inbound_->mutex);
            if (inbound_->queue.empty()) {
                return;
            }
            frame = std::move(inbound_->queue.front());
            inbound_->queue.pop_front();
        }
        if (frame.op == LiveOp::Command) {
            emitError(frame.hasId, frame.id, "Cancelled", reason);
        }
    }
}

void LiveSession::handleFrame(LiveFrame&& frame) {
    lastInputAt_ = nowMs();
    switch (frame.op) {
        case LiveOp::Ping:
            writeLine("{\"type\":\"pong\"," + idJson(frame.hasId, frame.id) +
                      ",\"now\":" + number(lastInputAt_) + "}");
            break;
        case LiveOp::Command:
            if (pending_.size() >= kMaxPendingCommands) {
                emitError(frame.hasId, frame.id, "QueueFull",
                          "排队命令超过 " + std::to_string(kMaxPendingCommands) + " 条");
            } else {
                pending_.push_back(std::move(frame));
            }
            break;
        case LiveOp::Sync:
            writeSync(frame);
            break;
        case LiveOp::Status:
            writeStatus();
            break;
        case LiveOp::Cancel:
            cancelAll("收到 cancel");
            writeLine("{\"type\":\"ack\"," + idJson(frame.hasId, frame.id) +
                      ",\"ok\":true,\"queueDepth\":0}");
            break;
        case LiveOp::Shutdown:
            if (frame.force) {
                cancelAll("收到 shutdown");
                writeLine("{\"type\":\"ack\"," + idJson(frame.hasId, frame.id) +
                          ",\"ok\":true,\"graceful\":false}");
                closeSession("shutdown", kExitSuccess, "");
                break;
            }
            shutdownPending_ = true;
            writeLine("{\"type\":\"ack\"," + idJson(frame.hasId, frame.id) +
                      ",\"ok\":true,\"graceful\":true}");
            break;
        case LiveOp::Probe:
            probe(frame);
            break;
        case LiveOp::Invalid:
            break;
    }
}

void LiveSession::waitForWork(double now) {
    const bool idle = !run_.active && pending_.empty();
    const double frameWait = std::clamp(tailUntil_ - now, 1.0, 10.0);
    if (idle) {
        std::unique_lock<std::mutex> lock(inbound_->mutex);
        if (inbound_->eof && inbound_->queue.empty()) {
            if (!eofHandled_) {
                eofHandled_ = true;
                lock.unlock();
                onEof();
                return;
            }
            if (now + 0.5 < tailUntil_) {
                lock.unlock();
                timer_.sleepMs(frameWait);
                return;
            }
            lock.unlock();
            if (!closed_) {
                closeSession("eof", kExitSuccess, "");
            }
            return;
        }
        inbound_->cv.wait_for(lock, std::chrono::milliseconds(static_cast<long long>(frameWait)),
                              [&] { return !inbound_->queue.empty() || inbound_->eof; });
        return;
    }

    if (run_.active && run_.base > now + 1.0) {
        const double wait = std::min(run_.base - now, 20.0);
        std::unique_lock<std::mutex> lock(inbound_->mutex);
        inbound_->cv.wait_for(lock, std::chrono::milliseconds(static_cast<long long>(wait)),
                              [&] { return !inbound_->queue.empty(); });
        return;
    }
    if (!drawing_) {
        // 不渲染时没有帧节拍：等到输入到达或下一次可执行时刻即可，避免忙等。
        // 这里刻意不把 eof 当作唤醒条件——流结束时只要命令还在跑，就应继续按时执行。
        double wait = frameWait;
        if (run_.active) {
            const std::vector<Action>& actions = run_.timeline.actions();
            if (run_.nextAction < actions.size()) {
                wait = std::clamp(run_.base + actions[run_.nextAction].atMs - now, 1.0, 10.0);
            }
        }
        std::unique_lock<std::mutex> lock(inbound_->mutex);
        inbound_->cv.wait_for(lock, std::chrono::milliseconds(static_cast<long long>(wait)),
                              [&] { return !inbound_->queue.empty(); });
        return;
    }
    nextFrameAt_ += kFrameMs;
    if (nextFrameAt_ < now + 1.0) {
        nextFrameAt_ = now + 1.0;
    }
    const auto deadline = sessionStart_ + std::chrono::duration_cast<Clock::duration>(
                                              std::chrono::duration<double, std::milli>(nextFrameAt_));
    timer_.sleepUntil(deadline);
}

void LiveSession::onEof() {
    cancelAll("输入流结束");
}

// ---------------------------------------------------------------- 执行

bool LiveSession::startNext(double now) {
    LiveFrame frame = std::move(pending_.front());
    pending_.pop_front();

    std::string code;
    std::string message;
    if (!validateStepState(frame.step, code, message)) {
        emitError(frame.hasId, frame.id, code, message);
        return false;
    }

    PointI point{};
    bool hasPoint = false;
    if (frame.step.target.has_value()) {
        const TargetResult result = resolveTarget(*frame.step.target, live_.targetCache);
        if (!result.ok) {
            emitError(frame.hasId, frame.id, result.code, result.detail);
            return false;
        }
        point = result.point;
        hasPoint = true;
    }

    Script mini;
    mini.version = 1;
    mini.options = options_;
    mini.options.autoMouse.enabled = false;
    mini.options.swarm.enabled = false;
    mini.options.animations.fadeMs = 0.0;
    mini.options.animations.teleportMs = 0.0;
    mini.options.backend = kind_;
    mini.steps.push_back(frame.step);

    std::map<int, PointI> targetPoints;
    if (hasPoint) {
        targetPoints.emplace(0, point);
    }
    Timeline timeline;
    std::string error;
    if (!timeline.build(mini, cursorX_, cursorY_, targetPoints, error)) {
        emitError(frame.hasId, frame.id, "InvalidScript",
                  error.empty() ? "时间轴构建失败" : error);
        return false;
    }

    const double duration = std::max(0.0, timeline.visualDurationMs());
    double requested = now;
    if (frame.hasAt) {
        requested = frame.atMs;
    } else if (!frame.now) {
        requested = scheduledEnd_ + (frame.hasAfter ? frame.afterMs : 0.0);
    }
    requested = std::max(requested, 0.0);

    RunState& state = run_;
    state.active = true;
    state.acked = false;
    state.hasId = frame.hasId;
    state.id = frame.id;
    state.actionName = stepKindName(frame.step.kind);
    state.requestedMs = requested;
    state.base = std::max(requested, std::max(scheduledEnd_, now));
    state.endMs = state.base + duration;
    state.startedAt = state.base;
    state.nextAction = 0;
    state.awaitVisual = frame.awaitVisual;
    state.awaitNone = frame.awaitNone;
    state.timeline = std::move(timeline);
    scheduledEnd_ = state.endMs;
    tailUntil_ = std::max(tailUntil_, state.endMs);
    applyStepState(frame.step);
    ++commands_;

    writeLine("{\"type\":\"event\",\"event\":\"commandStarted\",\"id\":" +
              (frame.hasId ? frame.id : std::string("null")) +
              ",\"action\":\"" + state.actionName + "\",\"startedAt\":" + number(state.base) +
              ",\"scheduledAt\":" + number(requested) + ",\"lateMs\":" +
              number(std::max(0.0, state.base - requested)) + ",\"visualEndAt\":" +
              number(state.endMs) + ",\"queueDepth\":" + std::to_string(pending_.size()) + "}");

    if (state.awaitNone) {
        ackStart(now);
    }
    return true;
}

void LiveSession::advance(double now) {
    while (!closed_) {
        if (!run_.active) {
            if (pending_.empty()) {
                return;
            }
            if (!startNext(now)) {
                continue;
            }
        }
        if (run_.base > now + 0.001) {
            return;
        }
        if (!dispatchDue(now)) {
            continue;
        }
        if (now + 0.001 >= run_.endMs) {
            finishRun(now);
            continue;
        }
        return;
    }
}

bool LiveSession::dispatchDue(double now) {
    RunState& state = run_;
    const std::vector<Action>& actions = state.timeline.actions();
    while (state.nextAction < actions.size() &&
           state.base + actions[state.nextAction].atMs <= now + 0.001) {
        const Action& action = actions[state.nextAction];
        ++state.nextAction;
        std::string error;
        if (!dispatch(action, error)) {
            abortRun(error);
            return false;
        }
    }
    if (!state.acked && !state.awaitVisual && state.nextAction >= actions.size()) {
        ackStart(now);
    }
    return true;
}

bool LiveSession::dispatch(const Action& action, std::string& error) {
    bool ok = true;
    switch (action.kind) {
        case ActionKind::KeyDown:
            heldKeys_.push_back(action.key);
            ok = !displayKeys_ || ensureKeyOverlay(error);
            if (ok && displayKeys_) {
                ok = keyOverlay_.update(heldKeys_, error);
            }
            if (ok) {
                ok = backend_->keyDown(action.key, action.x, action.y, error);
            }
            break;
        case ActionKind::KeyUp:
            ok = backend_->keyUp(action.key, error);
            if (ok) {
                std::erase_if(heldKeys_,
                              [&](const Key& key) { return key.code == action.key.code; });
                if (displayKeys_) {
                    ok = keyOverlay_.update(heldKeys_, error);
                }
            }
            break;
        case ActionKind::Move:
            ok = backend_->move(action.x, action.y, action.buttonsMask, error);
            break;
        case ActionKind::ButtonDown:
            ok = backend_->buttonDown(action.x, action.y, action.button, action.multiClick, error);
            if (ok) {
                heldButtons_.insert(action.button);
            }
            break;
        case ActionKind::ButtonUp:
            ok = backend_->buttonUp(action.x, action.y, action.button, error);
            if (ok) {
                heldButtons_.erase(action.button);
            }
            break;
        case ActionKind::Scroll:
            ok = action.target.has_value()
                     ? backend_->scrollTarget(*action.target, action.dx, action.dy, error)
                     : backend_->scroll(action.x, action.y, action.dx, action.dy, error);
            break;
        case ActionKind::TargetActivate:
            ok = action.target.has_value()
                     ? backend_->activateTarget(*action.target, action.button, action.multiClick,
                                                error)
                     : false;
            break;
    }
    return ok;
}

void LiveSession::finishRun(double now) {
    RunState& state = run_;
    const double local = std::max(0.0, state.timeline.durationMs());
    lastPose_ = state.timeline.frameAt(local);
    cursorX_ = lastPose_.x;
    cursorY_ = lastPose_.y;
    scheduledEnd_ = state.base + state.timeline.visualDurationMs();
    tailUntil_ = std::max(tailUntil_, scheduledEnd_ + state.timeline.rippleLifeMs());

    rippleScratch_.clear();
    state.timeline.collectRipples(local, rippleScratch_);
    for (const Ripple* ripple : rippleScratch_) {
        Ripple copy = *ripple;
        copy.atMs += state.base;
        carried_.push_back(copy);
    }

    if (!state.acked) {
        ackStart(now);
    }
    state.active = false;
    resyncPredicted();
}

void LiveSession::abortRun(const std::string& message) {
    RunState& state = run_;
    if (!state.acked) {
        emitError(state.hasId, state.id, "Backend", "注入失败：" + message);
        state.acked = true;
    }
    releaseInput();
    state.active = false;
    cancelPending("当前命令失败后取消排队命令");
    resyncPredicted();
    const double now = nowMs();
    scheduledEnd_ = now;
    tailUntil_ = now;
}

// ---------------------------------------------------------------- 渲染

void LiveSession::render(double now) {
    if (!drawing_) {
        return;
    }
    std::erase_if(carried_, [now](const Ripple& ripple) {
        return now - ripple.atMs >= ripple.lifeMs;
    });

    frameRipples_.clear();
    Frame frame;
    double renderTime = now;
    if (run_.active && now >= run_.base) {
        const double local = std::clamp(now - run_.base, 0.0, run_.timeline.durationMs());
        frame = run_.timeline.frameAt(local);
        renderTime = run_.base + local;
        rippleScratch_.clear();
        run_.timeline.collectRipples(local, rippleScratch_);
        for (const Ripple* ripple : rippleScratch_) {
            Ripple copy = *ripple;
            copy.atMs += run_.base;
            frameRipples_.push_back(copy);
        }
        lastPose_ = frame;
        tailUntil_ = std::max(tailUntil_, renderTime + run_.timeline.rippleLifeMs());
    } else {
        if (now >= tailUntil_) {
            return;
        }
        frame = lastPose_;
    }

    ripplePointers_.clear();
    for (const Ripple& ripple : carried_) {
        if (now - ripple.atMs < ripple.lifeMs) {
            ripplePointers_.push_back(&ripple);
        }
    }
    for (const Ripple& ripple : frameRipples_) {
        ripplePointers_.push_back(&ripple);
    }

    SceneBounds bounds;
    std::string error;
    if (!renderer_.render(drawDc_, frame, renderTime, ripplePointers_, screen_, bounds, error)) {
        closeSession("error", kExitExecutionFailed, "渲染失败：" + error);
        return;
    }
    if (!overlay_.present(bounds.x, bounds.y, bounds.width, bounds.height)) {
        closeSession("error", kExitExecutionFailed, "提交画面失败");
        return;
    }
    if (!noticePresented_ && notice_.hwnd() != nullptr) {
        notice_.present(screen_);
        noticePresented_ = true;
    }
}

// ---------------------------------------------------------------- 状态同步

bool LiveSession::ensureKeyOverlay(std::string& error) {
    if (!displayKeys_ || keyOverlayReady_) {
        return true;
    }
    if (!keyOverlay_.initialize(options_.keyOverlay.fontSize,
                                options_.keyOverlay.backgroundOpacity, error)) {
        return false;
    }
    keyOverlayReady_ = true;
    if (keyOverlay_.hwnd() != nullptr) {
        backend_->excludeWindow(keyOverlay_.hwnd());
    }
    return true;
}

bool LiveSession::validateStepState(const Step& step, std::string& code, std::string& message) {
    switch (step.kind) {
        case Step::Kind::Down:
            if (predictedButtons_.count(step.button) != 0) {
                code = "AlreadyHeld";
                message = std::string(buttonName(step.button)) + " 已经处于按下状态";
                return false;
            }
            return true;
        case Step::Kind::Up:
            if (predictedButtons_.count(step.button) == 0) {
                code = "NotHeld";
                message = std::string(buttonName(step.button)) + " 当前没有按下，无法抬起";
                return false;
            }
            return true;
        case Step::Kind::KeyDown:
            if (predictedKeys_.count(step.key.code) != 0) {
                code = "AlreadyHeld";
                message = "按键 " + step.key.code + " 已经按下";
                return false;
            }
            return true;
        case Step::Kind::KeyUp:
            if (predictedKeys_.count(step.key.code) == 0) {
                code = "NotHeld";
                message = "按键 " + step.key.code + " 当前没有按下";
                return false;
            }
            return true;
        case Step::Kind::KeyPress:
            if (predictedKeys_.count(step.key.code) != 0) {
                code = "AlreadyHeld";
                message = "按键 " + step.key.code + " 已经按下";
                return false;
            }
            return true;
        default:
            return true;
    }
}

void LiveSession::applyStepState(const Step& step) {
    switch (step.kind) {
        case Step::Kind::Down: predictedButtons_.insert(step.button); break;
        case Step::Kind::Up: predictedButtons_.erase(step.button); break;
        case Step::Kind::KeyDown: predictedKeys_.insert(step.key.code); break;
        case Step::Kind::KeyUp: predictedKeys_.erase(step.key.code); break;
        default: break;
    }
}

void LiveSession::resyncPredicted() {
    predictedButtons_ = heldButtons_;
    predictedKeys_.clear();
    for (const Key& key : heldKeys_) {
        predictedKeys_.insert(key.code);
    }
}

void LiveSession::releaseInput() {
    std::string error;
    for (const Key& key : heldKeys_) {
        backend_->keyUp(key, error);
    }
    heldKeys_.clear();
    const int x = static_cast<int>(cursorX_);
    const int y = static_cast<int>(cursorY_);
    for (const MouseButton button : heldButtons_) {
        backend_->buttonUp(x, y, button, error);
    }
    heldButtons_.clear();
    backend_->releasePendingMouse(error);
    if (keyOverlayReady_) {
        keyOverlay_.update(heldKeys_, error);
    }
}

void LiveSession::cancelPending(const std::string& reason) {
    for (const LiveFrame& frame : pending_) {
        emitError(frame.hasId, frame.id, "Cancelled", reason);
    }
    pending_.clear();
}

void LiveSession::cancelAll(const std::string& reason) {
    if (run_.active) {
        if (!run_.acked) {
            emitError(run_.hasId, run_.id, "Cancelled", reason);
        }
        run_.active = false;
    }
    cancelPending(reason);
    releaseInput();
    resyncPredicted();
    const double now = nowMs();
    scheduledEnd_ = now;
    tailUntil_ = now;
}

void LiveSession::closeSession(const char* reason, int exitCode, std::string message) {
    if (closed_) {
        return;
    }
    closed_ = true;
    exitCode_ = exitCode;
    const std::string held = heldJson();
    const std::size_t buttons = heldButtons_.size();
    const std::size_t keys = heldKeys_.size();
    releaseInput();
    std::string line = "{\"type\":\"closed\",\"reason\":\"" + escapeJson(reason) +
                       "\",\"commands\":" + std::to_string(commands_) +
                       ",\"frames\":" + std::to_string(frames_) +
                       ",\"elapsedMs\":" + number(nowMs()) + ",\"held\":" + held +
                       ",\"released\":{\"buttons\":" + std::to_string(buttons) +
                       ",\"keys\":" + std::to_string(keys) + "}";
    if (!message.empty()) {
        line += ",\"message\":\"" + escapeJson(message) + "\"";
    }
    line += "}";
    writeLine(line);
}

void LiveSession::emitError(bool hasId, const std::string& id, const std::string& code,
                            const std::string& message) {
    writeLine("{\"type\":\"ack\"," + idJson(hasId, id) +
              ",\"ok\":false,\"error\":{\"code\":\"" + escapeJson(code) +
              "\",\"message\":\"" + escapeJson(message) + "\"},\"queueDepth\":" +
              std::to_string(pending_.size()) + "}");
}

void LiveSession::ackStart(double now) {
    (void)now;
    RunState& state = run_;
    state.acked = true;
    writeLine("{\"type\":\"ack\"," + idJson(state.hasId, state.id) +
              ",\"ok\":true,\"action\":\"" + state.actionName + "\",\"startedAt\":" +
              number(state.startedAt) + ",\"scheduledAt\":" + number(state.requestedMs) +
              ",\"lateMs\":" + number(std::max(0.0, state.startedAt - state.requestedMs)) +
              ",\"visualEndAt\":" + number(state.endMs) +
              ",\"queueDepth\":" + std::to_string(pending_.size()) + ",\"cursor\":" +
              cursorJson(cursorX_, cursorY_) + ",\"held\":" + heldJson() + "}");
}

void LiveSession::writeReady() {
    std::string line = "{\"type\":\"ready\",\"protocol\":" + std::to_string(kProtocolVersion) +
                       ",\"pid\":" +
                       std::to_string(static_cast<long long>(GetCurrentProcessId())) +
                       ",\"backend\":\"" + backendName(kind_) + "\",\"render\":" +
                       (drawing_ ? "true" : "false") + ",\"screen\":{\"x\":" +
                       std::to_string(screen_.x) + ",\"y\":" + std::to_string(screen_.y) +
                       ",\"width\":" + std::to_string(screen_.width) + ",\"height\":" +
                       std::to_string(screen_.height) + "},\"cursor\":" +
                       cursorJson(cursorX_, cursorY_) + ",\"capabilities\":{\"target\":" +
                       (supportsTarget_ ? "true" : "false") +
                       ",\"targetCache\":true,\"keyboard\":true}" +
                       ",\"options\":{\"speed\":" + number(options_.speed) +
                       ",\"userActivity\":\"ignore\",\"idleTimeoutMs\":" +
                       std::to_string(live_.idleTimeoutMs) + ",\"targetWaitMs\":" +
                       std::to_string(live_.targetWaitMs) + ",\"targetTimeoutMs\":" +
                       std::to_string(live_.targetTimeoutMs) + "}}";
    writeLine(line);
}

void LiveSession::writeStatus() {
    std::string line = "{\"type\":\"status\",\"active\":";
    line += run_.active ? "true" : "false";
    line += ",\"id\":";
    line += run_.active && run_.hasId ? run_.id : std::string("null");
    line += ",\"pending\":" + std::to_string(pending_.size());
    line += ",\"now\":" + number(nowMs());
    line += ",\"cursor\":" + cursorJson(cursorX_, cursorY_);
    line += ",\"held\":" + heldJson();
    if (run_.active) {
        line += ",\"base\":" + number(run_.base);
        line += ",\"endMs\":" + number(run_.endMs);
        line += ",\"progressMs\":" + number(std::max(0.0, nowMs() - run_.base));
    }
    line += ",\"commands\":" + std::to_string(commands_);
    line += ",\"frames\":" + std::to_string(frames_);
    line += "}";
    writeLine(line);
}

void LiveSession::writeSync(const LiveFrame& frame) {
    writeLine("{\"type\":\"ack\"," + idJson(frame.hasId, frame.id) +
              ",\"ok\":true,\"cursor\":" + cursorJson(cursorX_, cursorY_) + ",\"held\":" +
              heldJson() + ",\"queueDepth\":" + std::to_string(pending_.size()) +
              ",\"active\":" + (run_.active ? "true" : "false") + ",\"now\":" +
              number(nowMs()) + "}");
}

void LiveSession::probe(const LiveFrame& frame) {
    const TargetResult result = resolveTarget(frame.target, false);
    if (!result.ok) {
        writeLine("{\"type\":\"probe\"," + idJson(frame.hasId, frame.id) +
                  ",\"ok\":false,\"error\":{\"code\":\"" + escapeJson(result.code) +
                  "\",\"message\":\"" + escapeJson(result.detail) + "\"},\"elapsedMs\":" +
                  number(result.elapsedMs) + "}");
        return;
    }
    writeLine("{\"type\":\"probe\"," + idJson(frame.hasId, frame.id) + ",\"ok\":true,\"point\":" +
              "{\"x\":" + std::to_string(result.point.x) + ",\"y\":" +
              std::to_string(result.point.y) + "},\"elapsedMs\":" + number(result.elapsedMs) +
              ",\"detail\":\"" + escapeJson(result.detail) + "\"}");
}

TargetResult LiveSession::resolveTarget(const TargetSelector& target, bool useCache) {
    TargetResult result;
    const std::string key = std::to_string(static_cast<int>(target.by)) + '\x1f' + target.window +
                            '\x1f' + target.value;
    if (useCache) {
        const auto cached = targetCache_.find(key);
        if (cached != targetCache_.end()) {
            if (targetCacheEntryValid(cached->second)) {
                result.ok = true;
                result.point = cached->second.point;
                result.cached = true;
                result.detail = "命中缓存";
                return result;
            }
            // 窗口已关闭、位置变了或超过 TTL：丢弃旧条目重新解析。
            // 重新解析的耗时会计进本次 elapsedMs，调用方看到的是真实代价。
            targetCache_.erase(cached);
        }
    }
    const std::string backendName = backend_->name() != nullptr ? backend_->name() : "";
    if (backendName == "uia" && target.by == TargetBy::Selector) {
        result.code = "Unsupported";
        result.detail = "selector 目标需要 cdp 后端";
        return result;
    }
    if (backendName == "cdp" && target.by != TargetBy::Selector) {
        result.code = "Unsupported";
        result.detail = "automationId/name 目标需要 uia 后端";
        return result;
    }

    const auto started = Clock::now();
    PointI point{};
    std::string detail;
    const bool ok = backend_->resolveTarget(target, point, detail);
    result.elapsedMs =
        std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    result.detail = detail;
    if (result.elapsedMs > static_cast<double>(live_.targetTimeoutMs)) {
        result.ok = false;
        result.code = "TargetTimeout";
        result.overBudget = true;
        result.detail = "元素定位耗时 " + number(result.elapsedMs) + "ms，超过 --target-timeout " +
                        std::to_string(live_.targetTimeoutMs) + "ms：" + detail;
        return result;
    }
    if (!ok) {
        const BackendFailureKind kind = classifyBackendError(detail);
        result.code = kind == BackendFailureKind::Unsupported ? "Unsupported" : "TargetUnavailable";
        return result;
    }
    result.ok = true;
    result.point = point;
    if (useCache) {
        TargetCacheEntry entry;
        if (makeTargetCacheEntry(target, point, entry)) {
            targetCache_[key] = entry;
        }
    }
    return result;
}

}  // namespace

int runLiveSession(const Options& options, const LiveOptions& live, BackendKind kind,
                   const std::atomic<bool>& cancelRequested) {
    // 协议输出用纯 LF 的字节流：文本模式会把 \n 翻译成 \r\n，破坏 JSONL 的整洁。
    _setmode(_fileno(stdout), _O_BINARY);
    LiveSession session(options, live, kind, cancelRequested);
    return session.run();
}
