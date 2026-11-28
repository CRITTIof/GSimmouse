#include "timeline.h"

#include <algorithm>
#include <cmath>
#include <set>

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
    segments_.clear();
    actions_.clear();
    ripples_.clear();
    stepSpans_.clear();

    const Options& options = script.options;
    const Easing defaultEasing = options.easing;
    const double speed = std::max(options.speed, 0.1);
    rippleLifeMs_ = kDefaultRippleMs / speed;

    std::set<MouseButton> pressed;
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
        segments_.push_back(segment);
        time += duration;
        x = toX;
        y = toY;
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
        actions_.push_back(action);
    };

    for (std::size_t index = 0; index < script.steps.size(); ++index) {
        const Step& step = script.steps[index];
        const double stepStart = time;
        const int stepIndex = static_cast<int>(index);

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
                if (step.kind == Step::Kind::KeyPress) {
                    addIdle(scaled(step.holdMs.value_or(options.clickHoldMs)));
                    keyAction(ActionKind::KeyUp);
                }
                break;
            }
            case Step::Kind::Move:
                addSegment(scaled(step.duration), step.x, step.y,
                           isHeld ? Phase::Dragging : Phase::Moving, held,
                           step.easing.value_or(defaultEasing));
                addAction(ActionKind::Move, time, step.x, step.y, held, false, 0, 0, std::nullopt);
                break;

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
        stepSpans_.push_back(span);
    }

    // 末尾补零时长片段，保证采样到最后一刻时状态是静止。
    if (segments_.empty()) {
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
        segments_.push_back(last);
    }

    durationMs_ = time;
    return true;
}

Frame Timeline::frameAt(double timeMs) const {
    Frame frame;
    frame.x = startX_;
    frame.y = startY_;
    if (segments_.empty()) {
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
    return frame;
}

void Timeline::collectRipples(double timeMs, std::vector<const Ripple*>& out) const {
    out.clear();
    for (const Ripple& ripple : ripples_) {
        if (timeMs >= ripple.atMs && timeMs < ripple.atMs + ripple.lifeMs) {
            out.push_back(&ripple);
        }
    }
}
