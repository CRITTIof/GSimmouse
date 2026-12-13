// 轨迹几何回归：不模拟真实鼠标，只检查 Timeline 采样出的可视位置与时间剖面。
#include "timeline.h"
#include "trace.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "json.h"

namespace {
int g_failures = 0;

void expectNear(const char* name, double got, double want, double tolerance = 2.0) {
    if (std::fabs(got - want) > tolerance) {
        std::printf("FAIL %s: got %.2f want %.2f (tol %.1f)\n", name, got, want, tolerance);
        ++g_failures;
    } else {
        std::printf("PASS %s (got %.2f)\n", name, got);
    }
}

Script circleScript(double durationMs, double radius, TraceSpec::Origin origin) {
    Script script;
    script.options.speed = 1.0;
    script.options.animations.enabled = false;
    script.options.trail = false;
    Step step;
    step.kind = Step::Kind::Trace;
    TraceSpec& trace = step.trace;
    trace.type = TraceSpec::Type::Circle;
    trace.radius = radius;
    trace.origin = origin;
    trace.startAngle = 0.0;
    trace.durationSet = true;
    trace.duration = durationMs;
    trace.easing = Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0};
    script.steps.push_back(step);
    return script;
}

bool build(const Script& script, Timeline& timeline) {
    std::string error;
    if (!timeline.build(script, 1000.0, 500.0, {}, error)) {
        std::printf("FAIL build: %s\n", error.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

void expectTrue(const char* name, bool value) {
    if (!value) {
        std::printf("FAIL %s\n", name);
        ++g_failures;
    } else {
        std::printf("PASS %s\n", name);
    }
}

bool parseText(const char* text, Script& script) {
    gjson::Value document;
    std::string error;
    if (!gjson::Parser(text).parse(document, error)) {
        std::printf("FAIL parse json: %s\n", error.c_str());
        ++g_failures;
        return false;
    }
    if (!parseScript(document, script, error)) {
        std::printf("FAIL parse script: %s\n", error.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

TraceSpec circlePart(double radius, double durationMs) {
    TraceSpec part;
    part.type = TraceSpec::Type::Circle;
    part.radius = radius;
    part.origin = TraceSpec::Origin::Cursor;
    part.startAngle = 0.0;
    part.durationSet = true;
    part.duration = durationMs;
    return part;
}

Script chainScript(const std::vector<TraceSpec>& parts, int samples) {
    Script script;
    script.options.speed = 1.0;
    script.options.animations.enabled = false;
    script.options.trail = false;
    Step step;
    step.kind = Step::Kind::Trace;
    TraceSpec& chain = step.trace;
    chain.type = TraceSpec::Type::Chain;
    chain.origin = TraceSpec::Origin::Cursor;
    chain.easing = Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0};
    chain.samples = samples;
    for (const TraceSpec& part : parts) {
        chain.parts.push_back(part);
    }
    script.steps.push_back(step);
    return script;
}

void testCircleQuarterPoints() {
    const Script script = circleScript(800.0, 100.0, TraceSpec::Origin::Cursor);
    Timeline timeline;
    if (!build(script, timeline)) return;
    const double approach = 250.0;  // auto
    Frame start = timeline.frameAt(approach);
    expectNear("circle start x", start.x, 1100.0);
    expectNear("circle start y", start.y, 500.0);
    Frame quarter = timeline.frameAt(approach + 200.0);
    expectNear("circle quarter x", quarter.x, 1000.0);
    expectNear("circle quarter y", quarter.y, 400.0);
    Frame half = timeline.frameAt(approach + 400.0);
    expectNear("circle half x", half.x, 900.0);
    expectNear("circle half y", half.y, 500.0);
    Frame finish = timeline.frameAt(approach + 800.0);
    expectNear("circle loop closes x", finish.x, 1100.0);
    expectNear("circle loop closes y", finish.y, 500.0);
    expectNear("circle total duration", timeline.durationMs(), 250.0 + 800.0, 0.5);
}

void testChainAnchor() {
    Script script;
    script.options.speed = 1.0;
    script.options.animations.enabled = false;
    script.options.trail = false;
    Step step;
    step.kind = Step::Kind::Trace;
    TraceSpec& chain = step.trace;
    chain.type = TraceSpec::Type::Chain;
    chain.easing = Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0};

    TraceSpec first;
    first.type = TraceSpec::Type::Circle;
    first.radius = 50.0;
    first.origin = TraceSpec::Origin::Cursor;
    first.startAngle = 0.0;
    first.durationSet = true;
    first.duration = 400.0;
    first.samples = 400;
    TraceSpec second;
    second.type = TraceSpec::Type::Circle;
    second.radius = 50.0;
    second.origin = TraceSpec::Origin::Cursor;
    second.anchor = TraceSpec::Anchor::Previous;
    second.startAngle = 0.0;
    second.durationSet = true;
    second.duration = 400.0;
    second.samples = 400;
    chain.parts.push_back(first);
    chain.parts.push_back(second);
    script.steps.push_back(step);

    Timeline timeline;
    if (!build(script, timeline)) return;
    const double approach = 250.0;
    Frame firstEnd = timeline.frameAt(approach + 400.0);
    expectNear("chain part1 end x", firstEnd.x, 1050.0);
    expectNear("chain part1 end y", firstEnd.y, 500.0);
    Frame secondQuarter = timeline.frameAt(approach + 400.0 + 100.0);
    expectNear("chain part2 quarter x", secondQuarter.x, 1000.0);
    expectNear("chain part2 quarter y", secondQuarter.y, 450.0);
}

void testFunctionFit() {
    Script script = circleScript(800.0, 100.0, TraceSpec::Origin::Cursor);
    TraceSpec& trace = script.steps.front().trace;
    trace.type = TraceSpec::Type::Function;
    trace.form = TraceSpec::Form::YOfX;
    trace.expr = "x * x";
    trace.xMin = -100.0;
    trace.xMax = 100.0;
    trace.scaleX = 1.0;
    trace.scaleY = 1.0;
    trace.fit = true;
    trace.fitWidth = 480.0;
    trace.fitHeight = 320.0;

    Timeline timeline;
    if (!build(script, timeline)) return;
    const double approach = 250.0;
    Frame middle = timeline.frameAt(approach + 400.0);
    expectNear("parabola vertex x", middle.x, 1000.0, 6.0);
    expectNear("parabola vertex y", middle.y, 652.0, 2.0);  // 下方边界（含默认 8px 内边距）
    Frame end = timeline.frameAt(approach + 800.0);
    expectNear("parabola right end inside box x", std::fabs(end.x - 1000.0) <= 240.0 + 2.0 ? 1.0 : 0.0, 1.0);
    expectNear("parabola right end inside box y", std::fabs(end.y - 500.0) <= 160.0 + 2.0 ? 1.0 : 0.0, 1.0);
}
void testSpiralKindParse() {
    Script logScript;
    const char* logJson = R"json(
{
  "version": 1,
  "steps": [
    {"action": "trace", "type": "spiral", "spiralKind": "log", "duration": 800,
     "turns": 3, "startRadius": 20, "endRadius": 180}
  ]
}
)json";
    if (parseText(logJson, logScript)) {
        const TraceSpec& trace = logScript.steps.at(0).trace;
        expectTrue("spiralKind log reaches Logarithmic",
                   trace.spiralKind == TraceSpec::SpiralKind::Logarithmic);
        expectNear("spiralKind log duration", trace.duration, 800.0, 0.0);
    }

    Script legacyScript;
    const char* legacyJson = R"json(
{
  "version": 1,
  "steps": [
    {"action": "trace", "type": "spiral", "spiralKind": "logarithmic", "duration": 800}
  ]
}
)json";
    if (parseText(legacyJson, legacyScript)) {
        expectTrue("spiralKind logarithmic normalizes to log",
                   legacyScript.steps.at(0).trace.spiralKind ==
                       TraceSpec::SpiralKind::Logarithmic);
    }

    Script defaultScript;
    const char* defaultJson = R"json(
{
  "version": 1,
  "steps": [
    {"action": "trace", "type": "spiral", "duration": 800}
  ]
}
)json";
    if (parseText(defaultJson, defaultScript)) {
        expectTrue("spiralKind defaults to archimedean",
                   defaultScript.steps.at(0).trace.spiralKind ==
                       TraceSpec::SpiralKind::Archimedean);
    }
}

void testArcRadius() {
    Script script;
    const char* json = R"json(
{
  "version": 1,
  "steps": [
    {"action": "trace", "type": "arc", "radius": 140, "startAngle": -90,
     "sweep": 300, "duration": 800, "easing": "linear", "origin": "cursor"}
  ]
}
)json";
    if (!parseText(json, script)) {
        return;
    }
    Timeline timeline;
    if (!build(script, timeline)) {
        return;
    }
    const double approach = 250.0;
    Frame start = timeline.frameAt(approach);
    expectNear("arc radius start x", start.x, 1000.0);
    expectNear("arc radius start y", start.y, 640.0);
    Frame half = timeline.frameAt(approach + 400.0);
    expectNear("arc radius half x", half.x, 1070.0);
    expectNear("arc radius half y", half.y, 500.0 - 140.0 * 0.8660254037844386, 2.0);
}

void testArcRadiusExplicitOverride() {
    Script script;
    const char* json = R"json(
{
  "version": 1,
  "steps": [
    {"action": "trace", "type": "arc", "radius": 140, "rx": 200, "duration": 800}
  ]
}
)json";
    if (!parseText(json, script)) {
        return;
    }
    const TraceSpec& trace = script.steps.at(0).trace;
    expectNear("arc explicit rx wins", trace.rx, 200.0, 0.0);
    expectNear("arc radius fills ry", trace.ry, 140.0, 0.0);
}

void testArcSampleRadius() {
    // 直接消费 samples/trace-circles.json:9 的 radius:140，确认该样例按 140 半径的圆弧展开。
    std::ifstream file("samples/trace-circles.json");
    if (!file) {
        std::printf("SKIP arc sample radius: samples/trace-circles.json not found\n");
        return;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();
    Script script;
    if (!parseText(text.c_str(), script)) {
        return;
    }
    const Step* arcStep = nullptr;
    for (const Step& step : script.steps) {
        if (step.kind == Step::Kind::Trace && step.trace.type == TraceSpec::Type::Arc) {
            arcStep = &step;
            break;
        }
    }
    if (arcStep == nullptr) {
        expectTrue("arc sample step exists", false);
        return;
    }
    expectNear("arc sample rx", arcStep->trace.rx, 140.0, 0.0);
    expectNear("arc sample ry", arcStep->trace.ry, 140.0, 0.0);

    // 只重建该步：光标 (1000,500) 距圆弧起点 140 -> auto 接近 250ms，起点应在 (1000,640)。
    Script single;
    single.options.speed = 1.0;
    single.options.animations.enabled = false;
    single.options.trail = false;
    single.steps.push_back(*arcStep);
    Timeline timeline;
    if (!build(single, timeline)) {
        return;
    }
    Frame start = timeline.frameAt(250.0);
    expectNear("arc sample start x", start.x, 1000.0);
    expectNear("arc sample start y", start.y, 640.0);
}

void testChainPartReverse() {
    TraceSpec part = circlePart(50.0, 400.0);
    part.reverse = true;
    const Script script = chainScript({part}, 400);
    Timeline timeline;
    if (!build(script, timeline)) {
        return;
    }
    Frame quarter = timeline.frameAt(350.0);
    expectNear("chain part reverse x", quarter.x, 1000.0);
    expectNear("chain part reverse y", quarter.y, 550.0);
}

void testChainPartPace() {
    TraceSpec part;
    part.type = TraceSpec::Type::Points;
    part.origin = TraceSpec::Origin::Cursor;
    part.points.push_back(PointD{0.0, 0.0});
    part.points.push_back(PointD{100.0, 0.0});
    part.points.push_back(PointD{100.0, 10.0});
    part.durationSet = true;
    part.duration = 400.0;
    part.pace = TraceSpec::Pace::ArcLength;
    part.paceSet = true;
    const Script script = chainScript({part}, 400);
    Timeline timeline;
    if (!build(script, timeline)) {
        return;
    }
    // 起点就在光标处，没有接近段；100ms 对应段内 1/4 进度。
    Frame quarter = timeline.frameAt(100.0);
    expectNear("chain part pace arcLength x", quarter.x, 1027.5);
    expectNear("chain part pace arcLength y", quarter.y, 500.0);

    TraceSpec timePart = part;
    timePart.pace = TraceSpec::Pace::Time;
    const Script timeScript = chainScript({timePart}, 400);
    Timeline timeTimeline;
    if (!build(timeScript, timeTimeline)) {
        return;
    }
    Frame timeQuarter = timeTimeline.frameAt(100.0);
    expectNear("chain part pace time x", timeQuarter.x, 1050.0);
}

void testChainPartEasing() {
    TraceSpec part = circlePart(50.0, 400.0);
    part.easing = Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0};
    Script script = chainScript({part}, 400);
    script.steps.front().trace.easing =
        Easing{EasingPreset::EaseOutCubic, false, 0.0, 0.0, 0.0, 0.0};
    Timeline timeline;
    if (!build(script, timeline)) {
        return;
    }
    Frame quarter = timeline.frameAt(350.0);
    expectNear("chain part easing overrides outer x", quarter.x, 1000.0);
    expectNear("chain part easing overrides outer y", quarter.y, 450.0);

    // 段未写 easing 时继承步骤级 easing：easeOutCubic(0.25) = 0.578125。
    TraceSpec inherited = circlePart(50.0, 400.0);
    Script inheritedScript = chainScript({inherited}, 400);
    inheritedScript.steps.front().trace.easing =
        Easing{EasingPreset::EaseOutCubic, false, 0.0, 0.0, 0.0, 0.0};
    Timeline inheritedTimeline;
    if (!build(inheritedScript, inheritedTimeline)) {
        return;
    }
    Frame inheritedQuarter = inheritedTimeline.frameAt(350.0);
    expectNear("chain part easing inherits outer x", inheritedQuarter.x, 955.9);
    expectNear("chain part easing inherits outer y", inheritedQuarter.y, 523.6);
}

void testTraceInvalidSampleKeepsTimeline() {
    // onInvalid:"skip" 只跳过注入与画点，采样时间片必须保留：
    // 修复前 "1/x" 在 x=0 处被丢弃，总时长会短于 duration×repeat。
    Script script;
    script.options.speed = 1.0;
    script.options.animations.enabled = false;
    script.options.trail = false;
    Step step;
    step.kind = Step::Kind::Trace;
    TraceSpec& trace = step.trace;
    trace.type = TraceSpec::Type::Function;
    trace.form = TraceSpec::Form::YOfX;
    trace.expr = "1/x";
    trace.xMin = -100.0;
    trace.xMax = 100.0;
    trace.segments = 201;  // 顶点 x = -100 + i，i=100 时 x=0 落在定义域外
    trace.samples = 200;
    trace.durationSet = true;
    trace.duration = 800.0;
    trace.repeat = 2;
    trace.origin = TraceSpec::Origin::Cursor;
    trace.easing = Easing{EasingPreset::Linear, false, 0.0, 0.0, 0.0, 0.0};
    trace.approachAuto = false;
    trace.approachMs = 0.0;
    trace.onInvalid = TraceSpec::InvalidPolicy::Skip;
    script.steps.push_back(step);

    Timeline timeline;
    if (!build(script, timeline)) return;
    // 每遍 200 片，其中 i=99、i=100 无效；修复前只累加 198 片 → 1584ms。
    expectNear("invalid sample keeps full duration", timeline.durationMs(), 1600.0, 0.5);

    int moves = 0;
    for (const Action& action : timeline.actions()) {
        if (action.kind == ActionKind::Move) ++moves;
    }
    expectNear("invalid sample skips injection only", static_cast<double>(moves), 396.0, 0.0);

    // 无效片停在 i=98 的末点 (998, 500.5) 上，但时间照常推进。
    Frame idle = timeline.frameAt(394.0);
    expectNear("invalid sample holds x", idle.x, 998.0, 0.5);
    expectNear("invalid sample holds y", idle.y, 500.5, 0.5);
    expectTrue("invalid sample idles phase", idle.phase == Phase::Idle);

    Frame end = timeline.frameAt(timeline.durationMs());
    expectNear("invalid sample ends at last vertex x", end.x, 1100.0, 0.5);
    expectNear("invalid sample ends at last vertex y", end.y, 499.99, 0.5);
}

void testChainInvalidPartKeepsTimeline() {
    // chain 内某个 part 断档时同样不能丢时间片：每遍 2 个无效片 ×80ms 应继续计时。
    TraceSpec first;
    first.type = TraceSpec::Type::Function;
    first.form = TraceSpec::Form::YOfX;
    first.expr = "sqrt(x)";
    first.xMin = -100.0;
    first.xMax = 100.0;
    first.segments = 201;  // x<0 的 100 个顶点落在定义域外
    first.origin = TraceSpec::Origin::Cursor;
    first.durationSet = true;
    first.duration = 400.0;
    first.onInvalid = TraceSpec::InvalidPolicy::Skip;
    const TraceSpec second = circlePart(20.0, 400.0);
    Script script = chainScript({first, second}, 10);
    script.steps.front().trace.repeat = 2;

    Timeline timeline;
    if (!build(script, timeline)) return;
    // 每遍 10 片（80ms/片），part1 的 i=1、i=2 无效；修复前总时长只有 1280ms。
    expectNear("chain invalid part keeps full duration", timeline.durationMs(), 1600.0, 0.5);

    int moves = 0;
    for (const Action& action : timeline.actions()) {
        if (action.kind == ActionKind::Move) ++moves;
    }
    expectNear("chain invalid part skips injection only", static_cast<double>(moves), 16.0, 0.0);

    // 半径 20 的圆回到起点 (1020, 500)，说明第二遍仍然走满。
    Frame end = timeline.frameAt(timeline.durationMs());
    expectNear("chain invalid part ends at circle start x", end.x, 1020.0, 2.0);
    expectNear("chain invalid part ends at circle start y", end.y, 500.0, 2.0);
}

bool prepareFunctionTrace(const char* expression, double xMin, double xMax, int segments, bool fit,
                          PreparedTrace& prepared) {
    TraceSpec spec;
    spec.type = TraceSpec::Type::Function;
    spec.form = TraceSpec::Form::YOfX;
    spec.expr = expression;
    spec.xMin = xMin;
    spec.xMax = xMax;
    spec.segments = segments;
    spec.fit = fit;
    spec.fitWidth = 480.0;
    spec.fitHeight = 320.0;
    spec.onInvalid = TraceSpec::InvalidPolicy::Skip;
    spec.durationSet = true;
    spec.duration = 1000.0;
    spec.origin = TraceSpec::Origin::Cursor;
    spec.approachAuto = false;
    spec.approachMs = 0.0;
    ScreenMetrics screen;
    screen.width = 1920;
    screen.height = 1080;
    std::string error;
    if (!prepareTrace(spec, PointI{1000, 500}, screen, prepared, error)) {
        std::printf("FAIL prepareFunctionTrace(%s): %s\n", expression, error.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

void testFunctionAsymptote() {
    // 1/x：极点两侧必须断开，且 fit 后分支主体仍要有可见高度（修复前被压成 0.15px 细缝）。
    PreparedTrace reciprocal;
    if (prepareFunctionTrace("1/x", -1.0, 1.0, 2000, true, reciprocal)) {
        int valid = 0;
        int invalid = 0;
        int visibleBody = 0;
        double minX = 1e9;
        double maxX = -1e9;
        double maxJump = 0.0;
        bool inside = true;
        const TracePoint* previous = nullptr;
        for (const TracePoint& point : reciprocal.parts.front().points) {
            if (!point.valid) {
                ++invalid;
                previous = nullptr;
                continue;
            }
            ++valid;
            minX = std::min(minX, point.x);
            maxX = std::max(maxX, point.x);
            if (std::fabs(point.y - 500.0) >= 2.0) ++visibleBody;
            if (previous != nullptr) {
                maxJump = std::max(maxJump, std::fabs(point.y - previous->y));
            }
            previous = &point;
            if (std::fabs(point.x - 1000.0) > 240.0 + 2.0 ||
                std::fabs(point.y - 500.0) > 160.0 + 2.0) {
                inside = false;
            }
        }
        expectTrue("1/x cuts the pole", invalid >= 2);
        expectTrue("1/x keeps both branches", valid >= 20 && minX < 1000.0 && maxX > 1000.0);
        expectTrue("1/x body is not flattened", visibleBody >= 10);
        expectTrue("1/x has no spike segment", maxJump <= 60.0);
        expectTrue("1/x fits inside box", inside);
    }

    // tan(x)：两个极点都要断开；修复前跨极点的一对采样会画出 304px 竖线。
    PreparedTrace tangent;
    if (prepareFunctionTrace("tan(x)", -2.0, 2.0, 400, true, tangent)) {
        int invalid = 0;
        double maxJump = 0.0;
        bool inside = true;
        const TracePoint* previous = nullptr;
        for (const TracePoint& point : tangent.parts.front().points) {
            if (!point.valid) {
                ++invalid;
                previous = nullptr;
                continue;
            }
            if (previous != nullptr) {
                maxJump = std::max(maxJump, std::fabs(point.y - previous->y));
            }
            previous = &point;
            if (std::fabs(point.x - 1000.0) > 240.0 + 2.0 ||
                std::fabs(point.y - 500.0) > 160.0 + 2.0) {
                inside = false;
            }
        }
        expectTrue("tan cuts the poles", invalid >= 2);
        expectTrue("tan has no spike segment", maxJump <= 60.0);
        expectTrue("tan fits inside box", inside);
    }

    // 连续无极点：不能被误判成断点（exp 在 [-1,1] 全程有限且单调）。
    PreparedTrace exponential;
    if (prepareFunctionTrace("exp(x)", -1.0, 1.0, 200, false, exponential)) {
        int invalid = 0;
        for (const TracePoint& point : exponential.parts.front().points) {
            if (!point.valid) ++invalid;
        }
        expectTrue("exp has no false break", invalid == 0);
    }

    // 窄而平滑的尖峰有有限最大值，不是极点，不能被断开。
    PreparedTrace sharpPeak;
    if (prepareFunctionTrace("1/(x*x+0.01)", -10.0, 10.0, 400, false, sharpPeak)) {
        int invalid = 0;
        for (const TracePoint& point : sharpPeak.parts.front().points) {
            if (!point.valid) ++invalid;
        }
        expectTrue("sharp peak is not a pole", invalid == 0);
    }
}

}  // namespace

int main() {
    testCircleQuarterPoints();
    testChainAnchor();
    testFunctionFit();
    testFunctionAsymptote();
    testSpiralKindParse();
    testArcRadius();
    testArcRadiusExplicitOverride();
    testArcSampleRadius();
    testChainPartReverse();
    testChainPartPace();
    testChainPartEasing();
    testTraceInvalidSampleKeepsTimeline();
    testChainInvalidPartKeepsTimeline();
    if (g_failures != 0) {
        std::printf("%d trace geometry check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all trace geometry checks passed\n");
    return 0;
}
