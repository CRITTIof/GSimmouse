#include "timeline.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "trace.h"

namespace {

constexpr double kDefaultRippleMs = 320.0;
constexpr double kDragMoveIntervalMs = 16.0;
constexpr int kMaxDragMoves = 120;
constexpr double kTargetTravelMs = 400.0;
constexpr double kScrollNominalMs = 100.0;

unsigned maskOf(const std::set<MouseButton>& pressed) {
    unsigned mask = 0;
    for (MouseButton button : pressed) {
        switch (button) {
            case MouseButton::Left: mask |= 0x0001; break;
            case MouseButton::Right: mask |= 0x0002; break;
            case MouseButton::Middle: mask |= 0x0010; break;
        }
    }
    return mask;
}

}  // namespace

bool Timeline::build(const Script& script, double startX, double startY,
                     const std::map<int, PointI>& targetPoints, std::string& error) {
    (void)error;
    startX_ = startX;
    startY_ = startY;
    cursors_.clear();
    CursorPath initial; initial.startX=initial.endX=startX; initial.startY=initial.endY=startY;
    cursors_.push_back(initial);
    actions_.clear();
    ripples_.clear();
    stepSpans_.clear();

    const Options& options = script.options;
    const Easing defaultEasing = options.easing;
    const double speed = std::max(options.speed, 0.1);
    animations_=options.animations;
    animations_.fadeMs/=speed;
    animations_.teleportMs/=speed;
    rippleLifeMs_ = options.rippleMs / speed;

    std::set<MouseButton> pressed;
    std::set<std::string> pressedKeys;
    std::size_t cursor=0;
    double time = 0.0;
    double x = startX;
    double y = startY;
    MouseButton held = MouseButton::Left;
    bool isHeld = false;

    auto scaled = [speed](double ms) { return ms / speed; };

    auto addSegment = [&](double duration, double toX, double toY, Phase phase,
                          MouseButton button, const Easing& easing) {
        Segment segment;
        segment.startMs = time;
        segment.durationMs = duration;
        segment.fromX = x;
        segment.fromY = y;
        segment.toX = toX;
        segment.toY = toY;
        segment.phase = phase;
        segment.button = button;
        segment.easing = easing;
        cursors_[cursor].segments.push_back(segment);
        time += duration;
        x = toX;
        y = toY;
        cursors_[cursor].endX=x;
        cursors_[cursor].endY=y;
    };

    auto addIdle = [&](double duration) {
        addSegment(duration, x, y, isHeld ? Phase::Pressed : Phase::Idle, held, Easing{});
    };

    auto addAction = [&](ActionKind kind, double atMs, double px, double py, MouseButton button,
                         bool multiClick, int deltaX, int deltaY,
                         const std::optional<TargetSelector>& target) {
        Action action;
        action.atMs = atMs;
        action.kind = kind;
        action.x = static_cast<int>(std::lround(px));
        action.y = static_cast<int>(std::lround(py));
        action.button = button;
        action.buttonsMask = maskOf(pressed);
        action.multiClick = multiClick;
        action.stepIndex = static_cast<int>(stepSpans_.size());
        action.dx = deltaX;
        action.dy = deltaY;
        action.target = target;
        action.cursorId = cursor;
        actions_.push_back(action);
    };

    for (std::size_t index = 0; index < script.steps.size(); ++index) {
        const Step& step = script.steps[index];
        const double stepStart = time;
        const int stepIndex = static_cast<int>(index);

        // 一个组只执行一条顺序时间轴，距离选择可确定性规划；冲突等待冻结整组。
        const auto& automatic=options.autoMouse;
        if (step.kind==Step::Kind::Move && automatic.enabled && pressed.empty() && pressedKeys.empty()) {
            if (!automatic.spawn) { error="自动多鼠标缺少出现点"; return false; }
            auto distance=[&](double px,double py) { return std::hypot(px-step.x,py-step.y); };
            std::size_t nearest=cursor;
            double best=distance(x,y);
            std::size_t living=0;
            for (std::size_t i=0;i<cursors_.size();++i) if (cursors_[i].visibleAt(time)) {
                ++living;
                const double candidate=distance(cursors_[i].endX,cursors_[i].endY);
                if (candidate<best) { best=candidate; nearest=i; }
            }
            if (distance(automatic.spawn->x,automatic.spawn->y)<best) {
                std::size_t slot=living;
                bool create=living<static_cast<std::size_t>(automatic.maxCount);
                if (create) {
                    // 槽位只复用窗口资源，鼠标身份仍单调递增。
                    for (slot=1;slot<static_cast<std::size_t>(automatic.maxCount);++slot) {
                        bool used=false;
                        for (const auto& path : cursors_) if (path.slot==slot && path.visibleAt(time)) { used=true; break; }
                        if (!used) break;
                    }
                }
                if (!create && automatic.replaceOldest) {
                    // 输入全部释放才进入选择，所有派生鼠标此时均可安全卸载。
                    for (std::size_t i=1;i<cursors_.size();++i) if (cursors_[i].visibleAt(time)) {
                        slot=cursors_[i].slot; cursors_[i].retiredMs=time; create=true; break;
                    }
                }
                if (create) {
                    CursorPath generated;
                    generated.slot=slot;
                    generated.bornMs=time;
                    generated.startX=generated.endX=automatic.spawn->x;
                    generated.startY=generated.endY=automatic.spawn->y;
                    cursors_.push_back(generated);
                    nearest=cursors_.size()-1;
                }
            }
            cursor=nearest;
            x=cursors_[cursor].endX; y=cursors_[cursor].endY;
        }

        auto targetPoint = [&](const std::optional<TargetSelector>& target) -> const PointI* {
            if (!target.has_value()) {
                return nullptr;
            }
            auto found = targetPoints.find(stepIndex);
            return found == targetPoints.end() ? nullptr : &found->second;
        };

        switch (step.kind) {
            case Step::Kind::KeyDown:
            case Step::Kind::KeyUp:
            case Step::Kind::KeyPress: {
                auto keyAction = [&](ActionKind kind) {
                    addAction(kind, time, x, y, held, false, 0, 0, std::nullopt);
                    actions_.back().key = step.key;
                };
                keyAction(step.kind == Step::Kind::KeyUp ? ActionKind::KeyUp : ActionKind::KeyDown);
                if (step.kind==Step::Kind::KeyDown) pressedKeys.insert(step.key.code);
                if (step.kind==Step::Kind::KeyUp) pressedKeys.erase(step.key.code);
                if (step.kind == Step::Kind::KeyPress) {
                    addIdle(scaled(step.holdMs.value_or(options.clickHoldMs)));
                    keyAction(ActionKind::KeyUp);
                }
                break;
            }
            case Step::Kind::Move:
                if (animations_.enabled && animations_.teleportMs>0 && step.duration==0 &&
                    pressed.empty() && pressedKeys.empty() && (x!=step.x || y!=step.y))
                    cursors_[cursor].teleports.push_back({time,x,y});
                addSegment(scaled(step.duration), step.x, step.y,
                           isHeld ? Phase::Dragging : Phase::Moving, held,
                           step.easing.value_or(defaultEasing));
                addAction(ActionKind::Move, time, step.x, step.y, held, false, 0, 0, std::nullopt);
                break;

            case Step::Kind::Trace: {
                PreparedTrace prepared;
                std::string traceError;
                const PointI cursorStart{static_cast<int>(std::lround(x)),
                                         static_cast<int>(std::lround(y))};
                const ScreenMetrics screen = virtualScreen();
                if (!prepareTrace(step.trace, cursorStart, screen, prepared, traceError)) {
                    error = traceError;
                    return false;
                }
                TracePoint first;
                const bool hasFirst = traceFirstPoint(prepared, first);
                const std::optional<std::string> window =
                    step.trace.window.empty() ? std::nullopt
                                              : std::optional<std::string>(step.trace.window);
                auto pushMove = [&](double atMs, double px, double py) {
                    addAction(ActionKind::Move, atMs, px, py, held, false, 0, 0, std::nullopt);
                    actions_.back().window = window;
                };
                if (hasFirst && prepared.approachMs > 0.0) {
                    const double approachStartX = x;
                    const double approachStartY = y;
                    const double approach = scaled(prepared.approachMs);
                    addSegment(approach, first.x, first.y,
                               isHeld ? Phase::Dragging : Phase::Moving, held,
                               prepared.approachEasing);
                    if (step.trace.inject != TraceSpec::Inject::None) {
                        const int samples = std::clamp(
                            static_cast<int>(std::ceil(prepared.approachMs / 16.0)), 1, 60);
                        for (int i = 0; i < samples; ++i) {
                            const double f = static_cast<double>(i) / static_cast<double>(samples);
                            const double eased = prepared.approachEasing.evaluate(f);
                            const double px = approachStartX + (first.x - approachStartX) * eased;
                            const double py = approachStartY + (first.y - approachStartY) * eased;
                            pushMove(time - approach + approach * f, px, py);
                        }
                    }
                } else if (hasFirst) {
                    // 瞬移接近：视觉直接从轨迹起点开始，第一次注入即把真实光标放过去。
                    x = first.x;
                    y = first.y;
                }

                const double loop = scaled(prepared.loopMs);
                const Easing loopEasing = step.trace.easing.value_or(Easing{});
                bool afterGap = false;  // 上一片落在断点上：下一个有效点必须瞬移过去
                for (int repeatIndex = 0; repeatIndex < prepared.repeat; ++repeatIndex) {
                    for (int i = 1; i <= prepared.samplesPerLoop; ++i) {
                        const double p = static_cast<double>(i) / static_cast<double>(prepared.samplesPerLoop);
                        TracePoint point = tracePointAtTimeProgress(prepared, p, loopEasing);
                        if (!point.valid) {
                            // onInvalid:"skip" 只跳过注入与画点，采样时间片必须保留：
                            // 推进时间的唯一位置是 addSegment，直接 continue 会让总时长
                            // 短于 duration×repeat，后续步骤与预计时长随之漂移。
                            addIdle(loop / prepared.samplesPerLoop);
                            afterGap = true;
                            continue;
                        }
                        if (afterGap) {
                            // 断点后的第一个有效点在极点另一侧：若按普通插值走完这一片，
                            // 光标会沿直线扫过极点，画出跨越绘图区的竖线。改用零时长
                            // 瞬移，再补一个时间片，保持节奏、注入次数与总时长不变。
                            if (animations_.enabled && animations_.teleportMs > 0.0 &&
                                pressed.empty() && pressedKeys.empty() &&
                                (x != point.x || y != point.y)) {
                                cursors_[cursor].teleports.push_back({time, x, y});
                            }
                            addSegment(0.0, point.x, point.y,
                                       isHeld ? Phase::Dragging : Phase::Moving, held,
                                       Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0});
                            addIdle(loop / prepared.samplesPerLoop);
                            afterGap = false;
                        } else {
                            addSegment(loop / prepared.samplesPerLoop, point.x, point.y,
                                       isHeld ? Phase::Dragging : Phase::Moving, held,
                                       Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0});
                        }
                        if (step.trace.inject == TraceSpec::Inject::Sampled) {
                            pushMove(time, point.x, point.y);
                        }
                    }
                    if (step.trace.inject == TraceSpec::Inject::Final) {
                        TracePoint end = tracePointAtProgress(prepared, 1.0);
                        if (end.valid) {
                            pushMove(time, end.x, end.y);
                        }
                    }
                }
                break;
            }

            case Step::Kind::Click: {
                const PointI* target = targetPoint(step.target);
                if (target != nullptr) {
                    addSegment(scaled(kTargetTravelMs), target->x, target->y, Phase::Moving, held,
                               defaultEasing);
                }

                const double hold = scaled(step.holdMs.value_or(options.clickHoldMs));
                const double gap = scaled(options.doubleClickIntervalMs);
                const int count = std::max(1, step.count);

                for (int clickIndex = 0; clickIndex < count; ++clickIndex) {
                    if (clickIndex > 0) {
                        addIdle(gap);
                    }

                    Ripple ripple;
                    ripple.x = x;
                    ripple.y = y;
                    ripple.atMs = time;
                    ripple.lifeMs = rippleLifeMs_;
                    ripple.scroll = false;
                    ripples_.push_back(ripple);
                    cursors_[cursor].ripples.push_back(ripple);

                    if (target != nullptr) {
                        addAction(ActionKind::TargetActivate, time, x, y, step.button,
                                  clickIndex > 0, 0, 0, step.target);
                    } else {
                        addAction(ActionKind::Move, time, x, y, step.button, false, 0, 0,
                                  std::nullopt);
                        addAction(ActionKind::ButtonDown, time, x, y, step.button,
                                  clickIndex > 0, 0, 0, std::nullopt);
                    }

                    addSegment(hold, x, y, Phase::Pressed, step.button, Easing{});

                    if (target == nullptr) {
                        addAction(ActionKind::ButtonUp, time, x, y, step.button, false, 0, 0,
                                  std::nullopt);
                    }

                    held = step.button;
                }
                break;
            }

            case Step::Kind::Down:
                isHeld = true;
                held = step.button;
                addAction(ActionKind::Move, time, x, y, held, false, 0, 0, std::nullopt);
                addAction(ActionKind::ButtonDown, time, x, y, held, false, 0, 0, std::nullopt);
                pressed.insert(step.button);
                addSegment(0.0, x, y, Phase::Pressed, held, Easing{});
                break;

            case Step::Kind::Up:
                isHeld = false;
                pressed.erase(step.button);
                addAction(ActionKind::ButtonUp, time, x, y, step.button, false, 0, 0, std::nullopt);
                addSegment(0.0, x, y, Phase::Idle, held, Easing{});
                break;

            case Step::Kind::Drag: {
                double fromX = x;
                double fromY = y;

                if (step.from.has_value()) {
                    addSegment(0.0, step.from->x, step.from->y,
                               isHeld ? Phase::Dragging : Phase::Moving, held, Easing{});
                    fromX = step.from->x;
                    fromY = step.from->y;
                }

                Ripple ripple;
                ripple.x = x;
                ripple.y = y;
                ripple.atMs = time;
                ripple.lifeMs = rippleLifeMs_;
                ripple.scroll = false;
                ripples_.push_back(ripple);
                cursors_[cursor].ripples.push_back(ripple);

                addAction(ActionKind::Move, time, x, y, step.button, false, 0, 0, std::nullopt);
                addAction(ActionKind::ButtonDown, time, x, y, step.button, false, 0, 0,
                          std::nullopt);
                pressed.insert(step.button);
                addSegment(0.0, x, y, Phase::Pressed, step.button, Easing{});

                const double duration = scaled(step.dragDuration);
                const double dragStart = time;
                const Easing easing = step.easing.value_or(defaultEasing);
                addSegment(duration, step.to.x, step.to.y, Phase::Dragging, step.button, easing);

                const int moves = duration <= 0.0
                                      ? 0
                                      : std::clamp(static_cast<int>(std::ceil(
                                                       duration / kDragMoveIntervalMs)),
                                                   1, kMaxDragMoves);
                for (int moveIndex = 1; moveIndex <= moves; ++moveIndex) {
                    const double progress = static_cast<double>(moveIndex) / moves;
                    const double eased = easing.evaluate(progress);
                    const double moveX = fromX + ((step.to.x - fromX) * eased);
                    const double moveY = fromY + ((step.to.y - fromY) * eased);
                    addAction(ActionKind::Move, dragStart + duration * progress, moveX, moveY,
                              step.button, false, 0, 0, std::nullopt);
                }

                pressed.erase(step.button);
                addAction(ActionKind::ButtonUp, time, step.to.x, step.to.y, step.button, false, 0,
                          0, std::nullopt);
                addSegment(0.0, step.to.x, step.to.y, Phase::Idle, step.button, Easing{});
                break;
            }

            case Step::Kind::Scroll: {
                const PointI* target = targetPoint(step.target);
                if (target != nullptr) {
                    addSegment(scaled(kTargetTravelMs), target->x, target->y, Phase::Moving, held,
                               defaultEasing);
                }

                Ripple ripple;
                ripple.x = x;
                ripple.y = y;
                ripple.atMs = time;
                ripple.lifeMs = rippleLifeMs_;
                ripple.scroll = true;
                ripples_.push_back(ripple);
                cursors_[cursor].ripples.push_back(ripple);

                addAction(ActionKind::Scroll, time, x, y, held, false, step.dx.value_or(0),
                          step.dy.value_or(0), target != nullptr ? step.target : std::nullopt);
                addSegment(scaled(kScrollNominalMs), x, y, Phase::Scrolling, held, Easing{});
                break;
            }

            case Step::Kind::Wait:
                addIdle(scaled(step.ms));
                break;
        }

        StepSpan span;
        span.index = stepIndex;
        span.startMs = stepStart;
        span.endMs = time;
        span.description = describeStep(step, options);
        span.cursorId = cursor;
        stepSpans_.push_back(span);
    }

    // 末尾补零时长片段，保证采样到最后一刻时状态是静止。
    if (cursors_[cursor].segments.empty()) {
        addSegment(0.0, x, y, Phase::Idle, MouseButton::Left, Easing{});
    } else {
        Segment last;
        last.startMs = time;
        last.durationMs = 0.0;
        last.fromX = x;
        last.fromY = y;
        last.toX = x;
        last.toY = y;
        last.phase = Phase::Idle;
        cursors_[cursor].segments.push_back(last);
    }

    durationMs_ = time;
    finishVisualTiming();
    return true;
}

void Timeline::finishVisualTiming() {
    terminalFadeStartMs_=durationMs_;
    if (animations_.enabled) for (const auto& path : cursors_) if (!std::isfinite(path.retiredMs)) {
        terminalFadeStartMs_=std::max(terminalFadeStartMs_,path.bornMs+animations_.fadeMs);
        for (const auto& effect : path.teleports)
            terminalFadeStartMs_=std::max(terminalFadeStartMs_,effect.atMs+animations_.teleportMs);
    }
    visualEndMs_=terminalFadeStartMs_+(animations_.enabled ? animations_.fadeMs : 0);
    // 涟漪按触发时间递增追加；记录最大存活时长供 collectRipples 反向剪枝。
    rippleMaxLifeMs_=0;
    for (const auto& ripple : ripples_) rippleMaxLifeMs_=std::max(rippleMaxLifeMs_,ripple.lifeMs);
}

bool Timeline::buildSwarm(const Script& task, PointI entry, PointI exit, double travelMs,
                          const std::map<int,PointI>& targetPoints, std::string& error) {
    if (!task.start || task.options.autoMouse.enabled) { error="蜂群任务必须有工作点且不能启用自动鼠标组"; return false; }
    if (!build(task,task.start->x,task.start->y,targetPoints,error)) return false;
    const double travel=travelMs/std::max(task.options.speed,0.1);
    auto& path=cursors_[0];
    for (auto& segment : path.segments) segment.startMs+=travel;
    for (auto& action : actions_) action.atMs+=travel;
    for (auto& span : stepSpans_) { span.startMs+=travel; span.endMs+=travel; }
    for (auto& ripple : ripples_) ripple.atMs+=travel;
    for (auto& ripple : path.ripples) ripple.atMs+=travel;
    for (auto& effect : path.teleports) effect.atMs+=travel;
    Segment inbound; inbound.durationMs=travel; inbound.fromX=entry.x; inbound.fromY=entry.y;
    inbound.toX=task.start->x; inbound.toY=task.start->y; inbound.phase=Phase::Moving; inbound.easing=task.options.easing;
    path.segments.insert(path.segments.begin(),inbound);
    Segment outbound; outbound.startMs=travel+durationMs_; outbound.durationMs=travel;
    outbound.fromX=path.endX; outbound.fromY=path.endY; outbound.toX=exit.x; outbound.toY=exit.y;
    outbound.phase=Phase::Moving; outbound.easing=task.options.easing;
    path.segments.push_back(outbound);
    path.startX=startX_=entry.x; path.startY=startY_=entry.y;
    path.endX=exit.x; path.endY=exit.y;
    durationMs_+=2*travel;
    finishVisualTiming();
    return true;
}

Frame Timeline::frameAt(double timeMs) const {
    // stepSpans_ 按开始时间升序，二分定位最后一个已开始的步骤，避免每帧全表扫描。
    std::size_t cursor=0;
    std::size_t low=0, high=stepSpans_.size();
    while (low<high) {
        const std::size_t middle=(low+high)/2;
        if (stepSpans_[middle].startMs<=timeMs) { cursor=stepSpans_[middle].cursorId; low=middle+1; }
        else high=middle;
    }
    return cursorFrameAt(cursor,timeMs);
}

namespace {

// 转向角度的物理依据是水平速度：光标只在左右移动时倾斜，角度封顶 20°。
// 速度取最近 kTurnWindowMs 的窗口平均，于是起步时角度从 0 连续长到目标值、
// 停下时自然回正，无需再单独插入一段转向补间。
constexpr double kMaxTurnAngle = 20.0;
constexpr double kTurnWindowMs = 140.0;
constexpr double kFullTurnSpeed = 2.5; // px/ms，达到最大角度所需的水平速度

std::size_t segmentIndexAt(const std::vector<Segment>& segments, double timeMs) {
    std::size_t low = 0;
    std::size_t high = segments.size() - 1;
    std::size_t index = 0;
    while (low <= high) {
        const std::size_t middle = (low + high) / 2;
        if (segments[middle].startMs <= timeMs) {
            index = middle;
            low = middle + 1;
        } else {
            if (middle == 0) {
                break;
            }
            high = middle - 1;
        }
    }
    return index;
}

double segmentPositionX(const std::vector<Segment>& segments, double timeMs) {
    if (segments.empty()) {
        return 0.0;
    }
    if (timeMs < segments.front().startMs) {
        return segments.front().fromX;
    }
    const Segment& segment = segments[segmentIndexAt(segments, timeMs)];
    const double progress =
        segment.durationMs <= 0.0
            ? 1.0
            : std::clamp((timeMs - segment.startMs) / segment.durationMs, 0.0, 1.0);
    return segment.fromX + (segment.toX - segment.fromX) * segment.easing.evaluate(progress);
}

// sqrt 曲线让低速时的倾斜更明显，速度达到 kFullTurnSpeed 后封顶 20°。
double turnAngleForHorizontalSpeed(double vx) {
    const double speed = std::fabs(vx);
    if (speed <= 1e-6) {
        return 0.0;
    }
    const double normalized = std::sqrt(std::clamp(speed / kFullTurnSpeed, 0.0, 1.0));
    return (vx < 0.0 ? -1.0 : 1.0) * kMaxTurnAngle * normalized;
}

} // namespace

Frame Timeline::cursorFrameAt(std::size_t cursor, double timeMs) const {
    const auto& path=cursors_.at(cursor);
    const auto& segments_=path.segments;
    Frame frame;
    frame.x = path.startX;
    frame.y = path.startY;
    if (animations_.enabled) {
        if (animations_.fadeMs>0) {
            frame.opacity*=std::clamp((timeMs-path.bornMs)/animations_.fadeMs,0.0,1.0);
            if (!std::isfinite(path.retiredMs))
                frame.opacity*=std::clamp(1-(timeMs-terminalFadeStartMs_)/animations_.fadeMs,0.0,1.0);
        }
        for (auto it=path.teleports.rbegin();it!=path.teleports.rend();++it) if (timeMs>=it->atMs) {
            if (timeMs<it->atMs+animations_.teleportMs) {
                const double p=(timeMs-it->atMs)/animations_.teleportMs;
                frame.opacity*=p;
                frame.scale=0.25+0.75*(1-std::pow(1-p,3));
                frame.trail=false;
            }
            break;
        }
    }
    if (segments_.empty() || timeMs < segments_.front().startMs) {
        return frame;
    }

    const double time = std::clamp(timeMs, 0.0, durationMs_);

    // 找最后一个开始时间不晚于 t 的片段；零时长片段用于状态切换。
    std::size_t low = 0;
    std::size_t high = segments_.size() - 1;
    std::size_t index = 0;
    while (low <= high) {
        const std::size_t middle = (low + high) / 2;
        if (segments_[middle].startMs <= time) {
            index = middle;
            low = middle + 1;
        } else {
            if (middle == 0) {
                break;
            }
            high = middle - 1;
        }
    }

    const Segment& segment = segments_[index];
    const double progress =
        segment.durationMs <= 0.0
            ? 1.0
            : std::clamp((time - segment.startMs) / segment.durationMs, 0.0, 1.0);
    const double eased = segment.easing.evaluate(progress);
    frame.x = segment.fromX + (segment.toX - segment.fromX) * eased;
    frame.y = segment.fromY + (segment.toY - segment.fromY) * eased;
    frame.phase = segment.phase;
    frame.button = segment.button;
    frame.progress = progress;
    const double dx = segment.toX - segment.fromX;
    if (animations_.enabled) {
        // 窗口平均水平速度：跨片段也连续，所以在连续快速移动之间不会闪回 0°。
        const double past = std::max(0.0, time - kTurnWindowMs);
        const double span = time - past;
        if (span > 0.5) {
            const double vx = (segmentPositionX(segments_, time) - segmentPositionX(segments_, past)) / span;
            frame.angle = turnAngleForHorizontalSpeed(vx);
        } else {
            frame.angle = 0.0;
        }
    } else if (segment.durationMs > 0.0) {
        // 关闭动画时不做平滑，直接按该片段的水平速度给出固定角度。
        frame.angle = turnAngleForHorizontalSpeed(dx / segment.durationMs);
    }
    if (time>segment.startMs+segment.durationMs) frame.phase=Phase::Idle;
    return frame;
}

std::vector<CursorPose> Timeline::visualPosesAt(double time) const {
    std::vector<CursorPose> poses;
    visualPosesAt(time, poses);
    return poses;
}

void Timeline::visualPosesAt(double time, std::vector<CursorPose>& poses) const {
    poses.clear();
    if (time<0 || (animations_.enabled && time>visualEndMs_)) return;
    retireScratch_.clear();
    // 同槽位仅保留最近一次卸载残影，零时间反复替换不会无限增加窗口。
    for (std::size_t i=cursors_.size();i-- >0;) {
        const auto& path=cursors_[i];
        if (path.visibleAt(time)) {
            poses.push_back({i*3,i,cursorFrameAt(i,time),true});
            if (animations_.enabled) for (auto effect=path.teleports.rbegin();effect!=path.teleports.rend();++effect) if(time>=effect->atMs) {
                if (time<effect->atMs+animations_.teleportMs) {
                    const double p=(time-effect->atMs)/animations_.teleportMs;
                    Frame ghost; ghost.x=effect->fromX; ghost.y=effect->fromY;
                    ghost.opacity=1-p; ghost.scale=1-0.75*p*p; ghost.trail=false;
                    poses.push_back({i*3+2,i,ghost,false});
                }
                break;
            }
        } else if (animations_.enabled && animations_.fadeMs>0 && time>=path.retiredMs &&
                   time<path.retiredMs+animations_.fadeMs) {
            // 复用成员缓冲替代 std::set，免去每帧堆分配；存活槽位数极少，线性查重即可。
            bool seen=false;
            for (const std::size_t slot : retireScratch_) if (slot==path.slot) { seen=true; break; }
            if (seen) continue;
            retireScratch_.push_back(path.slot);
            Frame ghost=cursorFrameAt(i,path.retiredMs);
            ghost.opacity*=1-(time-path.retiredMs)/animations_.fadeMs;
            ghost.trail=false;
            poses.push_back({i*3+1,i,ghost,false});
        }
    }
    // 稳定顺序使初始鼠标和主姿态优先获得窗口，复用时不会误接旧轨迹。
    std::sort(poses.begin(),poses.end(),[](const CursorPose& a,const CursorPose& b){return a.identity<b.identity;});
}

void Timeline::collectRipples(double timeMs, std::vector<const Ripple*>& out) const {
    out.clear();
    // ripples_ 按触发时间递增追加：从尾部回扫，越过存活窗口立即停止。
    const double earliest=timeMs-rippleMaxLifeMs_;
    for (auto it=ripples_.rbegin();it!=ripples_.rend();++it) {
        if (it->atMs<earliest) break;
        if (it->atMs<=timeMs && timeMs<it->atMs+it->lifeMs) out.push_back(&*it);
    }
    std::reverse(out.begin(),out.end());
}

void Timeline::collectCursorRipples(std::size_t cursor, double timeMs, std::vector<const Ripple*>& out) const {
    out.clear();
    for (const auto& ripple : cursors_.at(cursor).ripples)
        if (timeMs>=ripple.atMs && timeMs<ripple.atMs+ripple.lifeMs) out.push_back(&ripple);
}
