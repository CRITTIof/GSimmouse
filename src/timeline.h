//! 时间轴：把脚本编译成「视觉片段 + 输入动作 + 特效」。
//!
//! 与 C# 版 `VisualTimeline` 保持同一套时序语义（含点击按住、拖拽补发移动、
//! 元素目标先飞行再触发），供执行器"先提交画面、再投递输入"。

#pragma once

#include <map>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "script.h"

enum class Phase { Idle, Moving, Pressed, Dragging, Scrolling };

enum class ActionKind { Move, ButtonDown, ButtonUp, Scroll, TargetActivate, KeyDown, KeyUp };

struct Action {
    double atMs = 0.0;
    ActionKind kind = ActionKind::Move;
    int x = 0;
    int y = 0;
    MouseButton button = MouseButton::Left;
    unsigned buttonsMask = 0;
    bool multiClick = false;
    int stepIndex = 0;
    int dx = 0;
    int dy = 0;
    std::optional<TargetSelector> target;
    std::optional<std::string> window;  // trace 固定投递窗口标题；空则按坐标路由
    Key key;
    std::size_t cursorId = 0;
};

struct Segment {
    double startMs = 0.0;
    double durationMs = 0.0;
    double fromX = 0.0;
    double fromY = 0.0;
    double toX = 0.0;
    double toY = 0.0;
    Phase phase = Phase::Idle;
    MouseButton button = MouseButton::Left;
    Easing easing;
};

struct Ripple {
    double x = 0.0;
    double y = 0.0;
    double atMs = 0.0;
    double lifeMs = 320.0;
    bool scroll = false;
};

struct StepSpan {
    int index = 0;
    double startMs = 0.0;
    double endMs = 0.0;
    std::string description;
    std::size_t cursorId = 0;
};

struct Frame {
    double x = 0.0;
    double y = 0.0;
    Phase phase = Phase::Idle;
    MouseButton button = MouseButton::Left;
    double progress = 0.0;
    double opacity = 1.0;
    double scale = 1.0;
    bool trail = true;
    double angle = 0.0;
};

struct TeleportEffect { double atMs=0, fromX=0, fromY=0; };

// 每次生成具有独立身份和生命周期；已淘汰路径仅保留用于演练与快照。
struct CursorPath {
    std::size_t slot = 0;
    double bornMs = 0;
    double retiredMs = std::numeric_limits<double>::infinity();
    double startX = 0, startY = 0;
    double endX = 0, endY = 0;
    std::vector<Segment> segments;
    std::vector<Ripple> ripples;
    std::vector<TeleportEffect> teleports;
    bool visibleAt(double time) const { return time >= bornMs && time < retiredMs; }
};

struct CursorPose {
    std::size_t identity=0;
    std::size_t cursor=0;
    Frame frame;
    bool ripples=true;
};

class Timeline {
public:
    bool build(const Script& script, double startX, double startY,
               const std::map<int, PointI>& targetPoints, std::string& error);
    bool buildSwarm(const Script& task, PointI entry, PointI exit, double travelMs,
                    const std::map<int, PointI>& targetPoints, std::string& error);

    double durationMs() const { return durationMs_; }
    double visualDurationMs() const { return visualEndMs_; }
    double startX() const { return startX_; }
    double startY() const { return startY_; }
    double rippleLifeMs() const { return rippleLifeMs_; }

    Frame frameAt(double timeMs) const;
    Frame cursorFrameAt(std::size_t cursor, double timeMs) const;
    void collectRipples(double timeMs, std::vector<const Ripple*>& out) const;
    void collectCursorRipples(std::size_t cursor, double timeMs, std::vector<const Ripple*>& out) const;
    const std::vector<CursorPath>& cursors() const { return cursors_; }
    std::vector<CursorPose> visualPosesAt(double timeMs) const;
    void visualPosesAt(double timeMs, std::vector<CursorPose>& out) const;

    const std::vector<Action>& actions() const { return actions_; }
    const std::vector<StepSpan>& stepSpans() const { return stepSpans_; }
    const std::vector<Ripple>& ripples() const { return ripples_; }

private:
    double startX_ = 0.0;
    double startY_ = 0.0;
    double durationMs_ = 0.0;
    AnimationOptions animations_;
    double terminalFadeStartMs_=0, visualEndMs_=0;
    void finishVisualTiming();
    double rippleLifeMs_ = 320.0;
    double rippleMaxLifeMs_ = 320.0;
    std::vector<CursorPath> cursors_;
    std::vector<Action> actions_;
    std::vector<Ripple> ripples_;
    mutable std::vector<std::size_t> retireScratch_;
    std::vector<StepSpan> stepSpans_;
};
