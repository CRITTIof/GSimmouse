//! 轨迹几何实现：把 TraceSpec 变成按进度取点的屏幕折线。
//!
//! 约定：形状参数一律“数学坐标、屏幕像素、y 向上、逆时针为正”，
//! 落屏时统一翻 y 并加原点与偏移。原点按步骤开始时的光标位置解析一次。

#include "trace.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>


namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2.0 * kPi;
constexpr int kMaxPoints = 4096;
constexpr int kMaxInjections = 600;
constexpr double kDefaultSampleMs = 16.0;
constexpr double kMaxCoord = 1.0e6;
constexpr double kDefaultApproachMs = 250.0;

double clampDouble(double value, double low, double high) {
    if (!std::isfinite(value)) {
        return low;
    }
    return value < low ? low : (value > high ? high : value);
}

std::string fmt(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.3f", value);
    return std::string(buffer);
}

bool finiteCoord(double value) {
    return std::isfinite(value) && std::abs(value) <= kMaxCoord;
}

double catmullRom(double p0, double p1, double p2, double p3, double t, double tension) {
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double m1 = tension * (p2 - p0);
    const double m2 = tension * (p3 - p1);
    const double h1 = 2.0 * t3 - 3.0 * t2 + 1.0;
    const double h2 = t3 - 2.0 * t2 + t;
    const double h3 = -2.0 * t3 + 3.0 * t2;
    const double h4 = t3 - t2;
    return h1 * p1 + h2 * m1 + h3 * p2 + h4 * m2;
}

struct RawPoint {
    double x = 0.0;
    double y = 0.0;
    bool valid = true;
};

bool resolveOrigin(const TraceSpec& spec, PointI cursor, const ScreenMetrics& screen,
                   PointD& out, std::string& error) {
    switch (spec.origin) {
    case TraceSpec::Origin::Cursor:
        out.x = cursor.x;
        out.y = cursor.y;
        break;
    case TraceSpec::Origin::ScreenCenter:
        out.x = screen.x + screen.width / 2.0;
        out.y = screen.y + screen.height / 2.0;
        break;
    case TraceSpec::Origin::PrimaryCenter: {
        const ScreenMetrics primary = primaryScreen();
        out.x = primary.x + primary.width / 2.0;
        out.y = primary.y + primary.height / 2.0;
        break;
    }
    case TraceSpec::Origin::Point:
        out.x = spec.originX;
        out.y = spec.originY;
        break;
    }
    if (!finiteCoord(out.x) || !finiteCoord(out.y)) {
        error = "轨迹原点坐标不是有限数或超出允许范围。";
        return false;
    }
    out.x += spec.offsetX;
    out.y += spec.offsetY;
    if (!finiteCoord(out.x) || !finiteCoord(out.y)) {
        error = "轨迹原点加偏移后超出允许范围。";
        return false;
    }
    return true;
}

bool compileFunction(const TraceSpec& spec, PreparedPart& part, std::string& error) {
    if (spec.type != TraceSpec::Type::Function) {
        return true;
    }
    if (spec.form == TraceSpec::Form::YOfX) {
        part.exprX = exprlang::Program::compile(spec.expr, spec.vars, error);
        return part.exprX != nullptr;
    }
    if (spec.form == TraceSpec::Form::Parametric) {
        part.exprX = exprlang::Program::compile(spec.xExpr, spec.vars, error);
        if (!part.exprX) {
            return false;
        }
        part.exprY = exprlang::Program::compile(spec.yExpr, spec.vars, error);
        return part.exprY != nullptr;
    }
    part.exprR = exprlang::Program::compile(spec.rExpr, spec.vars, error);
    return part.exprR != nullptr;
}

double angleScale(const TraceSpec& spec) {
    return spec.angleUnit == TraceSpec::AngleUnit::Degrees ? kPi / 180.0 : 1.0;
}

bool evalShape(const TraceSpec& spec, const PreparedPart& part, double t, double& x,
               double& y, std::string& error) {
    const double u = t;
    switch (spec.type) {
    case TraceSpec::Type::Points: {
        const int count = static_cast<int>(spec.points.size());
        if (count < 2) {
            error = "points 至少需要 2 个顶点。";
            return false;
        }
        if (spec.smooth == TraceSpec::Smooth::Catmull) {
            const int segments = spec.closed ? count : count - 1;
            const double position = u * segments;
            int index = static_cast<int>(std::floor(position));
            if (index >= segments) {
                index = segments - 1;
            }
            const double local = position - static_cast<double>(index);
            auto at = [&](int i) {
                if (spec.closed) {
                    i %= count;
                    if (i < 0) {
                        i += count;
                    }
                } else {
                    i = std::clamp(i, 0, count - 1);
                }
                return spec.points[static_cast<std::size_t>(i)];
            };
            const PointD p0 = at(index - 1);
            const PointD p1 = at(index);
            const PointD p2 = at(index + 1);
            const PointD p3 = at(index + 2);
            const double tension = clampDouble(spec.tension, 0.0, 1.0);
            x = catmullRom(p0.x, p1.x, p2.x, p3.x, local, tension);
            y = catmullRom(p0.y, p1.y, p2.y, p3.y, local, tension);
            return true;
        }
        const double position = u * static_cast<double>(count - 1);
        int index = static_cast<int>(std::floor(position));
        index = std::clamp(index, 0, count - 2);
        const double local = position - static_cast<double>(index);
        const PointD a = spec.points[static_cast<std::size_t>(index)];
        const PointD b = spec.points[static_cast<std::size_t>(index + 1)];
        x = a.x + (b.x - a.x) * local;
        y = a.y + (b.y - a.y) * local;
        return true;
    }
    case TraceSpec::Type::Bezier: {
        const double mt = 1.0 - u;
        const double a = mt * mt * mt;
        const double b = 3.0 * mt * mt * u;
        const double c = 3.0 * mt * u * u;
        const double d = u * u * u;
        x = a * spec.p0.x + b * spec.p1.x + c * spec.p2.x + d * spec.p3.x;
        y = a * spec.p0.y + b * spec.p1.y + c * spec.p2.y + d * spec.p3.y;
        return true;
    }
    case TraceSpec::Type::Quadratic: {
        const double mt = 1.0 - u;
        x = mt * mt * spec.p0.x + 2.0 * mt * u * spec.p1.x + u * u * spec.p2.x;
        y = mt * mt * spec.p0.y + 2.0 * mt * u * spec.p1.y + u * u * spec.p2.y;
        return true;
    }
    case TraceSpec::Type::Circle:
    case TraceSpec::Type::Ellipse: {
        const double scale = angleScale(spec);
        const double direction = spec.clockwise ? -1.0 : 1.0;
        const double theta = spec.startAngle * scale + direction * kTau * u;
        const double rx = spec.type == TraceSpec::Type::Circle ? spec.radius : spec.rx;
        const double ry = spec.type == TraceSpec::Type::Circle ? spec.radius : spec.ry;
        const double lx = rx * std::cos(theta);
        const double ly = ry * std::sin(theta);
        const double rot = spec.rotation * scale;
        const double cr = std::cos(rot);
        const double sr = std::sin(rot);
        x = lx * cr - ly * sr;
        y = lx * sr + ly * cr;
        return true;
    }
    case TraceSpec::Type::Arc: {
        const double scale = angleScale(spec);
        const double direction = spec.sweep < 0.0 ? -1.0 : 1.0;
        const double theta = spec.startAngle * scale + direction * std::abs(spec.sweep) * scale * u;
        const double rot = spec.rotation * scale;
        const double lx = spec.rx * std::cos(theta);
        const double ly = spec.ry * std::sin(theta);
        const double cr = std::cos(rot);
        const double sr = std::sin(rot);
        x = lx * cr - ly * sr;
        y = lx * sr + ly * cr;
        return true;
    }
    case TraceSpec::Type::Wave: {
        const double lx = u * spec.length;
        const double envelope = spec.decay == 0.0 ? 1.0 : std::exp(-std::abs(spec.decay) * u);
        const double wave = spec.amplitude * envelope * std::sin(kTau * lx / spec.wavelength + spec.phase);
        if (spec.axis == TraceSpec::Axis::X) {
            x = lx;
            y = wave;
        } else {
            x = wave;
            y = lx;
        }
        return true;
    }
    case TraceSpec::Type::Spiral: {
        const double direction = spec.clockwise ? -1.0 : 1.0;
        const double theta = direction * kTau * spec.turns * u;
        double radius = 0.0;
        if (spec.spiralKind == TraceSpec::SpiralKind::Archimedean) {
            radius = spec.startRadius + (spec.endRadius - spec.startRadius) * u;
        } else {
            const double ratio = spec.endRadius / spec.startRadius;
            radius = spec.startRadius * std::pow(ratio, u);
        }
        x = radius * std::cos(theta);
        y = radius * std::sin(theta);
        return true;
    }
    case TraceSpec::Type::Lissajous: {
        const double theta = kTau * u;
        x = spec.ampX * std::sin(spec.freqX * theta + spec.phase);
        y = spec.ampY * std::sin(spec.freqY * theta);
        return true;
    }
    case TraceSpec::Type::Rose: {
        const double theta = kTau * u;
        const double radius = spec.radius * std::cos(spec.k * theta);
        x = radius * std::cos(theta);
        y = radius * std::sin(theta);
        return true;
    }
    case TraceSpec::Type::Function: {
        exprlang::Variables vars;
        vars.u = t;
        for (const auto& item : spec.vars) {
            vars.named[item.first] = item.second;
        }
        if (spec.form == TraceSpec::Form::YOfX) {
            const double value = spec.xMin + (spec.xMax - spec.xMin) * u;
            vars.x = value;
            vars.t = value;
            bool ok = false;
            const double yValue = part.exprX->evaluate(vars, ok);
            if (!ok) {
                return false;
            }
            x = value;
            y = yValue;
            return true;
        }
        if (spec.form == TraceSpec::Form::Parametric) {
            const double value = spec.tMin + (spec.tMax - spec.tMin) * u;
            vars.t = value;
            bool okX = false;
            bool okY = false;
            x = part.exprX->evaluate(vars, okX);
            y = part.exprY->evaluate(vars, okY);
            return okX && okY;
        }
        const double value = spec.thetaMin + (spec.thetaMax - spec.thetaMin) * u;
        vars.theta = value;
        vars.t = value;
        bool ok = false;
        const double radius = part.exprR->evaluate(vars, ok);
        if (!ok) {
            return false;
        }
        x = radius * std::cos(value);
        y = radius * std::sin(value);
        return true;
    }
    case TraceSpec::Type::Chain:
        break;
    }
    error = "内部错误：chain 不能作为单个形状求值。";
    return false;
}

bool shapeParametersValid(const TraceSpec& spec, std::string& error) {
    switch (spec.type) {
    case TraceSpec::Type::Points:
        if (spec.points.size() < 2) {
            error = "points 至少需要 2 个顶点。";
            return false;
        }
        break;
    case TraceSpec::Type::Bezier:
    case TraceSpec::Type::Quadratic:
        break;
    case TraceSpec::Type::Circle:
        if (!(spec.radius > 0.0)) {
            error = "circle.radius 必须为正。";
            return false;
        }
        break;
    case TraceSpec::Type::Ellipse:
    case TraceSpec::Type::Arc:
        if (!(spec.rx > 0.0) || !(spec.ry > 0.0)) {
            error = "ellipse/arc 的 rx、ry 必须为正。";
            return false;
        }
        if (spec.type == TraceSpec::Type::Arc && spec.sweep == 0.0) {
            error = "arc.sweep 不能为 0。";
            return false;
        }
        break;
    case TraceSpec::Type::Wave:
        if (!(spec.wavelength > 0.0) || !(spec.length > 0.0)) {
            error = "wave 的 wavelength、length 必须为正。";
            return false;
        }
        break;
    case TraceSpec::Type::Spiral:
        if (!(spec.turns > 0.0) || !(spec.startRadius > 0.0) || !(spec.endRadius > 0.0)) {
            error = "spiral 的 turns、startRadius、endRadius 必须为正。";
            return false;
        }
        break;
    case TraceSpec::Type::Lissajous:
        if (!(spec.ampX > 0.0) || !(spec.ampY > 0.0)) {
            error = "lissajous 的 ampX、ampY 必须为正。";
            return false;
        }
        break;
    case TraceSpec::Type::Rose:
        if (!(spec.radius > 0.0)) {
            error = "rose.radius 必须为正。";
            return false;
        }
        break;
    case TraceSpec::Type::Function:
        if (spec.form == TraceSpec::Form::None) {
            error = "function 需要 form：yOfX、parametric 或 polar。";
            return false;
        }
        if (spec.form == TraceSpec::Form::YOfX) {
            if (spec.expr.empty()) {
                error = "function.form=yOfX 需要 expr。";
                return false;
            }
            if (!(spec.xMax > spec.xMin)) {
                error = "function.xMin 必须小于 xMax。";
                return false;
            }
        } else if (spec.form == TraceSpec::Form::Parametric) {
            if (spec.xExpr.empty() || spec.yExpr.empty()) {
                error = "function.form=parametric 需要 xExpr 与 yExpr。";
                return false;
            }
            if (!(spec.tMax > spec.tMin)) {
                error = "function.tMin 必须小于 tMax。";
                return false;
            }
        } else {
            if (spec.rExpr.empty()) {
                error = "function.form=polar 需要 rExpr。";
                return false;
            }
            if (!(spec.thetaMax > spec.thetaMin)) {
                error = "function.thetaMin 必须小于 thetaMax。";
                return false;
            }
        }
        if (spec.fit) {
            if (!(spec.fitWidth > 2.0 * spec.fitPadding) || !(spec.fitHeight > 2.0 * spec.fitPadding)) {
                error = "function.fitPadding 过大，fitWidth/fitHeight 必须大于两倍 padding。";
                return false;
            }
        } else if (spec.scaleX == 0.0 || spec.scaleY == 0.0) {
            error = "function.scaleX/scaleY 不能为 0。";
            return false;
        }
        break;
    case TraceSpec::Type::Chain:
        if (spec.parts.empty()) {
            error = "chain.parts 不能为空。";
            return false;
        }
        for (const TraceSpec& part : spec.parts) {
            if (part.type == TraceSpec::Type::Chain) {
                error = "chain 不能嵌套 chain。";
                return false;
            }
            if (!part.durationSet || !(part.duration > 0.0)) {
                error = "chain 的每个 part 都必须有正的 duration。";
                return false;
            }
            if (!shapeParametersValid(part, error)) {
                return false;
            }
        }
        break;
    }
    return true;
}

// 垂直渐近线探测 -------------------------------------------------------------
//
// 函数形状可能在参数域内带有极点（tan 在 kπ/2、1/x 在 0、1/x² 在 0……）。
// 按参数均匀采样时，极点两侧的采样点各自趋近 ±∞；相邻两点一旦连线，就会画出
// 一条贯穿绘图区的竖线，fit 包围盒也会被这两个离群值撑大，把曲线压成细缝。
// 极点没有通用的代数判据，这里用极限探测：在区间内三分逼近 |f| 的最大值。
// 连续、有界的曲线会收敛到区内有限极值；极点会让幅值随区间收缩持续发散。
// 只有“总体放大 8 倍以上”“末态幅值超过 1e4”且“连续 4 轮持续放大”同时成立，
// 才判为渐近线。绝对幅值条件用来区分极点与有界的窄尖峰：1/(x²+0.01) 的峰值
// 只有 100，而 1/x、tan(x) 在持续收缩的区间内幅值可以远大于 1e4。
constexpr double kAsymptoteMinGrowth = 8.0;
constexpr double kAsymptoteMinMagnitude = 1e4;
constexpr double kAsymptoteStepGrowth = 1.25;
constexpr int kAsymptoteStreak = 4;
constexpr int kAsymptoteRounds = 12;

bool evaluateMagnitude(const TraceSpec& spec, const PreparedPart& part, double u,
                       double& magnitude) {
    double x = 0.0;
    double y = 0.0;
    std::string evalError;
    if (!evalShape(spec, part, u, x, y, evalError)) {
        return false;
    }
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    magnitude = std::max(std::abs(x), std::abs(y));
    return true;
}

// 判断区间 (ua, ub) 内是否有垂直渐近线或定义域空洞；端点本身的无效性由采样阶段处理。
bool intervalHasAsymptote(const TraceSpec& spec, const PreparedPart& part, double ua, double ub) {
    double ma = 0.0;
    double mb = 0.0;
    if (!evaluateMagnitude(spec, part, ua, ma) || !evaluateMagnitude(spec, part, ub, mb)) {
        return false;
    }
    const double base = std::max({ma, mb, 1.0});
    double best = base;
    double previous = base;
    int streak = 0;
    double left = ua;
    double right = ub;
    for (int round = 0; round < kAsymptoteRounds; ++round) {
        const double third = (right - left) / 3.0;
        if (!(third > 0.0)) {
            break;
        }
        double m1 = 0.0;
        double m2 = 0.0;
        if (!evaluateMagnitude(spec, part, left + third, m1) ||
            !evaluateMagnitude(spec, part, right - third, m2)) {
            return true;  // 区间内部落在定义域外，同样必须断开
        }
        if (m1 >= m2) {
            right -= third;
        } else {
            left += third;
        }
        const double roundBest = std::max(m1, m2);
        if (roundBest > previous * kAsymptoteStepGrowth) {
            ++streak;
        } else {
            streak = 0;
        }
        previous = std::max(previous, roundBest);
        best = std::max(best, previous);
    }
    return best > base * kAsymptoteMinGrowth && best > kAsymptoteMinMagnitude &&
           streak >= kAsymptoteStreak;
}

// Tukey 围栏：用四分位距抵抗极点附近的离群采样，给出稳健的拟合窗口。
// 没有离群值时围栏会覆盖全部数据，结果与 min/max 一致。
void tukeyBounds(std::vector<double> values, double& low, double& high) {
    std::sort(values.begin(), values.end());
    const auto quantile = [&values](double q) {
        const double position = q * static_cast<double>(values.size() - 1);
        const auto index = static_cast<std::size_t>(std::floor(position));
        const std::size_t next = std::min(index + 1, values.size() - 1);
        const double fraction = position - static_cast<double>(index);
        return values[index] + (values[next] - values[index]) * fraction;
    };
    const double q1 = quantile(0.25);
    const double q3 = quantile(0.75);
    const double iqr = q3 - q1;
    low = std::max(values.front(), q1 - 3.0 * iqr);
    high = std::min(values.back(), q3 + 3.0 * iqr);
}

bool buildPoints(const TraceSpec& spec, const ScreenMetrics& screen, PreparedPart& part,
                 std::string& error) {
    (void)screen;
    const int count = std::clamp(spec.segments, 2, kMaxPoints);
    std::vector<RawPoint> raw(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(count - 1);
        RawPoint point;
        std::string evalError;
        if (!evalShape(spec, part, t, point.x, point.y, evalError)) {
            if (spec.onInvalid == TraceSpec::InvalidPolicy::Error) {
                const double param = spec.form == TraceSpec::Form::Parametric ? spec.tMin + (spec.tMax - spec.tMin) * t
                                    : spec.form == TraceSpec::Form::Polar    ? spec.thetaMin + (spec.thetaMax - spec.thetaMin) * t
                                    : spec.form == TraceSpec::Form::YOfX     ? spec.xMin + (spec.xMax - spec.xMin) * t
                                                                             : t;
                error = "轨迹在参数 " + fmt(param) + " 处无法求值（" + (evalError.empty() ? "定义域外或结果非有限数" : evalError) + "）。";
                return false;
            }
            point.valid = false;
        } else if (!finiteCoord(point.x) || !finiteCoord(point.y)) {
            if (spec.onInvalid == TraceSpec::InvalidPolicy::Error) {
                error = "轨迹在参数 t=" + fmt(t) + " 处得到非有限或过大的坐标。";
                return false;
            }
            point.valid = false;
        }
        raw[static_cast<std::size_t>(i)] = point;
    }

    bool anyValid = false;
    for (const RawPoint& point : raw) {
        anyValid = anyValid || point.valid;
    }
    if (!anyValid) {
        error = "轨迹没有任何可用的采样点。";
        return false;
    }

    // 函数形状额外做极点探测：折线一旦跨过极点，就会在屏幕上画出一条假竖线。
    int breaks = 0;
    if (spec.type == TraceSpec::Type::Function) {
        for (int i = 0; i + 1 < count; ++i) {
            RawPoint& current = raw[static_cast<std::size_t>(i)];
            RawPoint& next = raw[static_cast<std::size_t>(i + 1)];
            if (!current.valid || !next.valid) {
                continue;
            }
            const double ua = static_cast<double>(i) / static_cast<double>(count - 1);
            const double ub = static_cast<double>(i + 1) / static_cast<double>(count - 1);
            if (!intervalHasAsymptote(spec, part, ua, ub)) {
                continue;
            }
            // 极点两侧都去掉，避免离群值参与绘制与拟合。
            current.valid = false;
            next.valid = false;
            ++breaks;
        }
        if (breaks > 0) {
            bool anyAfterBreak = false;
            for (const RawPoint& point : raw) {
                anyAfterBreak = anyAfterBreak || point.valid;
            }
            if (!anyAfterBreak) {
                error = "轨迹的全部采样点都落在极点附近；请提高 segments 或调整参数区间。";
                return false;
            }
        }
    }

    // 自定义函数支持 scale / fit；内置形状的数值本身就是屏幕像素。
    if (spec.type == TraceSpec::Type::Function) {
        if (spec.fit) {
            std::vector<double> xs;
            std::vector<double> ys;
            xs.reserve(raw.size());
            ys.reserve(raw.size());
            for (const RawPoint& point : raw) {
                if (point.valid) {
                    xs.push_back(point.x);
                    ys.push_back(point.y);
                }
            }
            // 极点附近的采样值可能比曲线主体大几个数量级：直接用 min/max 拟合会把
            // 主体压成一条细缝。Tukey 围栏对离群值稳健，窗外点直接判无效，
            // 让曲线在极值处断开；没有离群值时围栏覆盖全部数据，行为不变。
            double minX = 0.0;
            double maxX = 0.0;
            double minY = 0.0;
            double maxY = 0.0;
            tukeyBounds(xs, minX, maxX);
            tukeyBounds(ys, minY, maxY);
            const double spanX = std::max(1e-9, maxX - minX);
            const double spanY = std::max(1e-9, maxY - minY);
            const double toleranceX = spanX * 1e-9;
            const double toleranceY = spanY * 1e-9;
            for (RawPoint& point : raw) {
                if (!point.valid) {
                    continue;
                }
                if (point.x < minX - toleranceX || point.x > maxX + toleranceX ||
                    point.y < minY - toleranceY || point.y > maxY + toleranceY) {
                    point.valid = false;
                }
            }
            const double width = std::max(0.0, maxX - minX);
            const double height = std::max(0.0, maxY - minY);
            const double availW = std::max(1.0, spec.fitWidth - 2.0 * spec.fitPadding);
            const double availH = std::max(1.0, spec.fitHeight - 2.0 * spec.fitPadding);
            double scale = 1.0;
            if (width > 1e-9) {
                scale = std::min(scale, availW / width);
            }
            if (height > 1e-9) {
                scale = std::min(scale, availH / height);
            }
            const double centerX = (minX + maxX) / 2.0;
            const double centerY = (minY + maxY) / 2.0;
            for (RawPoint& point : raw) {
                if (!point.valid) {
                    continue;
                }
                point.x = (point.x - centerX) * scale;
                point.y = (point.y - centerY) * scale;
            }
        } else {
            for (RawPoint& point : raw) {
                if (!point.valid) {
                    continue;
                }
                point.x *= spec.scaleX;
                point.y *= spec.scaleY;
            }
        }
    }

    part.points.clear();
    part.points.reserve(raw.size());
    for (const RawPoint& point : raw) {
        TracePoint out;
        out.valid = point.valid;
        if (point.valid) {
            out.x = point.x;
            out.y = point.y;
        }
        part.points.push_back(out);
    }
    return true;
}

void toScreen(std::vector<TracePoint>& points, const PointD& origin) {
    for (TracePoint& point : points) {
        if (!point.valid) {
            continue;
        }
        const double mathX = point.x;
        const double mathY = point.y;
        point.x = origin.x + mathX;
        point.y = origin.y - mathY;
    }
}

void checkBounds(const std::vector<TracePoint>& points, const ScreenMetrics& screen, std::string& error) {
    for (const TracePoint& point : points) {
        if (!point.valid) {
            continue;
        }
        if (point.x < screen.x - 1.0 || point.x > screen.x + screen.width + 1.0 ||
            point.y < screen.y - 1.0 || point.y > screen.y + screen.height + 1.0) {
            error = "轨迹点 (" + fmt(point.x) + ", " + fmt(point.y) + ") 超出虚拟屏幕；请改用 point 原点、offset 或缩小尺寸。";
            return;
        }
    }
}

void computeLengths(PreparedPart& part) {
    part.cumulative.assign(part.points.size(), 0.0);
    double total = 0.0;
    for (std::size_t i = 0; i < part.points.size(); ++i) {
        if (i > 0 && part.points[i - 1].valid && part.points[i].valid) {
            total += std::hypot(part.points[i].x - part.points[i - 1].x, part.points[i].y - part.points[i - 1].y);
        } else if (i > 0) {
            total = part.cumulative[i - 1];
        }
        part.cumulative[i] = total;
    }
    part.length = total;
}

bool lastValid(const PreparedPart& part, TracePoint& out) {
    for (std::size_t i = part.points.size(); i-- > 0;) {
        if (part.points[i].valid) {
            out = part.points[i];
            return true;
        }
    }
    return false;
}

bool firstValid(const PreparedPart& part, TracePoint& out) {
    for (const TracePoint& point : part.points) {
        if (point.valid) {
            out = point;
            return true;
        }
    }
    return false;
}

}  // namespace

int traceSamplesPerLoop(const TraceSpec& spec, double loopMs) {
    if (spec.samples > 0) {
        return std::clamp(spec.samples, 2, 1000);
    }
    // 目标 16ms 一个采样；过短轨迹至少 8 个采样，保证曲线形状。
    const int samples = static_cast<int>(std::ceil(loopMs / kDefaultSampleMs));
    return std::clamp(std::max(samples, 8), 8, 1000);
}

bool prepareTrace(const TraceSpec& spec, PointI cursor, const ScreenMetrics& screen,
                  PreparedTrace& out, std::string& error) {
    out = PreparedTrace{};
    out.spec = spec;
    if (!shapeParametersValid(spec, error)) {
        return false;
    }
    if (spec.repeat < 1 || spec.repeat > 1000) {
        error = "repeat 必须在 1..1000 之间。";
        return false;
    }
    if (spec.type != TraceSpec::Type::Chain &&
        (!spec.durationSet || !(spec.duration > 0.0))) {
        error = "trace 需要正的 duration（或 chain 每个 part 的 duration）。";
        return false;
    }
    if (spec.type == TraceSpec::Type::Chain) {
        for (const TraceSpec& part : spec.parts) {
            if (part.repeat != 1) {
                error = "chain 的 part 不能再设 repeat，请用外层 repeat 或拆成多个 trace。";
                return false;
            }
        }
    }

    PointD origin;
    if (!resolveOrigin(spec, cursor, screen, origin, error)) {
        return false;
    }
    out.originX = origin.x;
    out.originY = origin.y;

    const std::vector<const TraceSpec*> sourceParts = [&]() {
        std::vector<const TraceSpec*> list;
        if (spec.type == TraceSpec::Type::Chain) {
            for (const TraceSpec& part : spec.parts) {
                list.push_back(&part);
            }
        } else {
            list.push_back(&spec);
        }
        return list;
    }();

    double totalDuration = 0.0;
    for (std::size_t index = 0; index < sourceParts.size(); ++index) {
        const TraceSpec& partSpec = *sourceParts[index];
        PreparedPart part;
        part.duration = partSpec.type == TraceSpec::Type::Chain ? 0.0 : partSpec.duration;
        if (spec.type == TraceSpec::Type::Chain) {
            part.duration = partSpec.duration;
        }
        // 每段方向、速度与缓动在这里固化：part 省略 pace 时继承外层，
        // 让只写外层 pace 的既有脚本保持原行为；reverse 由外层整遍翻转叠加段内翻转。
        part.reverse = partSpec.reverse;
        part.pace = (spec.type != TraceSpec::Type::Chain || partSpec.paceSet) ? partSpec.pace : spec.pace;
        part.easing = partSpec.easing;
        if (part.easing.has_value()) {
            out.hasPartEasing = true;
        }
        if (!compileFunction(partSpec, part, error)) {
            error = "第 " + std::to_string(index + 1) + " 段轨迹表达式错误：" + error;
            return false;
        }
        if (!buildPoints(partSpec, screen, part, error)) {
            if (spec.type == TraceSpec::Type::Chain) {
                error = "第 " + std::to_string(index + 1) + " 段轨迹：" + error;
            }
            return false;
        }
        PointD partOrigin = origin;
        if (spec.type == TraceSpec::Type::Chain) {
            // chain 的每一段有自己的原点；锚定 previous 时写回会覆盖平移。
            if (!resolveOrigin(partSpec, cursor, screen, partOrigin, error)) {
                return false;
            }
        }
        toScreen(part.points, partOrigin);
        if (index > 0 && partSpec.anchor == TraceSpec::Anchor::Previous) {
            TracePoint previousEnd;
            TracePoint currentStart;
            if (!lastValid(out.parts.back(), previousEnd) || !firstValid(part, currentStart)) {
                error = "chain 锚定失败：上一段或当前段没有有效点。";
                return false;
            }
            const double dx = previousEnd.x - currentStart.x;
            const double dy = previousEnd.y - currentStart.y;
            for (TracePoint& point : part.points) {
                if (point.valid) {
                    point.x += dx;
                    point.y += dy;
                }
            }
        }
        checkBounds(part.points, screen, error);
        if (!error.empty()) {
            return false;
        }
        computeLengths(part);
        totalDuration += part.duration;
        out.parts.push_back(std::move(part));
    }

    if (spec.type == TraceSpec::Type::Chain) {
        out.loopMs = totalDuration;
    } else {
        out.loopMs = spec.duration;
    }
    if (!(out.loopMs > 0.0) || !std::isfinite(out.loopMs)) {
        error = "轨迹总时长必须为正。";
        return false;
    }
    out.repeat = std::clamp(spec.repeat, 1, 1000);
    out.samplesPerLoop = traceSamplesPerLoop(spec, out.loopMs);

    TracePoint start;
    const bool hasStart = traceFirstPoint(out, start);
    const double distance = hasStart ? std::hypot(start.x - cursor.x, start.y - cursor.y) : 0.0;
    if (!spec.approachAuto && spec.approachMs <= 0.0) {
        out.approachMs = 0.0;
    } else if (spec.approachAuto) {
        out.approachMs = distance > 0.5 ? kDefaultApproachMs : 0.0;
    } else {
        out.approachMs = distance > 0.5 ? std::clamp(spec.approachMs, 0.0, 60000.0) : 0.0;
    }
    out.approachEasing = spec.approachEasing.value_or(Easing{});

    int approachSamples = 0;
    if (out.approachMs > 0.0 && spec.inject != TraceSpec::Inject::None) {
        approachSamples = std::clamp(static_cast<int>(std::ceil(out.approachMs / kDefaultSampleMs)), 1, 60);
    }
    int injections = 0;
    switch (spec.inject) {
    case TraceSpec::Inject::Sampled:
        injections = out.repeat * out.samplesPerLoop + approachSamples;
        break;
    case TraceSpec::Inject::Final:
        injections = out.repeat + approachSamples;
        break;
    case TraceSpec::Inject::None:
        injections = approachSamples > 0 ? approachSamples : 1;
        break;
    }
    const int limit = spec.inject == TraceSpec::Inject::None ? kMaxInjections : kMaxInjections - 1;
    if (injections > limit) {
        error = "轨迹会注入 " + std::to_string(injections) + " 次移动，超过上限 " + std::to_string(limit) +
                "；请减少 repeat、segments 或 duration，或改用 inject/payload: \"final\"。";
        return false;
    }
    return true;
}

bool traceFirstPoint(const PreparedTrace& prepared, TracePoint& out) {
    for (const PreparedPart& part : prepared.parts) {
        if (firstValid(part, out)) {
            return true;
        }
    }
    return false;
}

namespace {

// 按段时长定位进度所属段，并给出段内参数进度 local；没有可用段时返回 false。
bool locatePart(const PreparedTrace& prepared, double progress, std::size_t& partIndex,
                double& local) {
    if (prepared.parts.empty() || !(prepared.loopMs > 0.0)) {
        return false;
    }
    std::size_t index = 0;
    double startFraction = 0.0;
    while (index + 1 < prepared.parts.size()) {
        const double next = startFraction + prepared.parts[index].duration / prepared.loopMs;
        if (progress <= next + 1e-12) {
            break;
        }
        startFraction = next;
        ++index;
    }
    const double fraction = prepared.parts[index].duration / prepared.loopMs;
    partIndex = index;
    local = fraction > 0.0 ? clampDouble((progress - startFraction) / fraction, 0.0, 1.0) : 0.0;
    return true;
}

// 取段内参数进度对应的屏幕点：先按该段 reverse 翻转，再按该段 pace 映射到折线位置。
TracePoint pointInPart(const PreparedTrace& prepared, std::size_t partIndex, double local) {
    TracePoint result;
    const PreparedPart& part = prepared.parts[partIndex];
    if (part.points.empty()) {
        result.valid = false;
        return result;
    }
    double parameter = clampDouble(local, 0.0, 1.0);
    if (part.reverse) {
        parameter = 1.0 - parameter;
    }
    if (part.points.size() == 1) {
        return part.points.front();
    }
    double position = parameter * static_cast<double>(part.points.size() - 1);
    if (part.pace == TraceSpec::Pace::ArcLength && part.length > 1e-9) {
        const double target = parameter * part.length;
        auto it = std::lower_bound(part.cumulative.begin(), part.cumulative.end(), target);
        std::size_t high = static_cast<std::size_t>(it - part.cumulative.begin());
        if (high == 0) {
            position = 0.0;
        } else {
            const std::size_t low = high - 1;
            const double span = part.cumulative[high] - part.cumulative[low];
            const double within = span > 1e-12 ? (target - part.cumulative[low]) / span : 0.0;
            position = static_cast<double>(low) + within;
        }
    }
    std::size_t index = static_cast<std::size_t>(std::floor(position));
    if (index >= part.points.size() - 1) {
        index = part.points.size() - 2;
    }
    const double within = clampDouble(position - static_cast<double>(index), 0.0, 1.0);
    const TracePoint& a = part.points[index];
    const TracePoint& b = part.points[index + 1];
    if (!a.valid || !b.valid) {
        result.valid = false;
        return result;
    }
    result.x = a.x + (b.x - a.x) * within;
    result.y = a.y + (b.y - a.y) * within;
    result.valid = true;
    return result;
}

}  // namespace

TracePoint tracePointAtProgress(const PreparedTrace& prepared, double progress) {
    TracePoint result;
    double p = clampDouble(progress, 0.0, 1.0);
    // 只有 chain 有整遍 reverse 语义；单形状的 reverse 记录在唯一的 part 上，避免重复翻转。
    if (prepared.spec.type == TraceSpec::Type::Chain && prepared.spec.reverse) {
        p = 1.0 - p;
    }
    std::size_t partIndex = 0;
    double local = 0.0;
    if (!locatePart(prepared, p, partIndex, local)) {
        result.valid = false;
        return result;
    }
    return pointInPart(prepared, partIndex, local);
}

TracePoint tracePointAtTimeProgress(const PreparedTrace& prepared, double progress,
                                    const Easing& globalEasing) {
    const double p = clampDouble(progress, 0.0, 1.0);
    if (!prepared.hasPartEasing) {
        // 没有段级 easing 时保持原路径：先把整遍进度做全局缓动，再取点。
        return tracePointAtProgress(prepared, globalEasing.evaluate(p));
    }
    double loopProgress = p;
    if (prepared.spec.type == TraceSpec::Type::Chain && prepared.spec.reverse) {
        loopProgress = 1.0 - loopProgress;
    }
    std::size_t partIndex = 0;
    double local = 0.0;
    TracePoint result;
    if (!locatePart(prepared, loopProgress, partIndex, local)) {
        result.valid = false;
        return result;
    }
    const Easing easing = prepared.parts[partIndex].easing.value_or(globalEasing);
    return pointInPart(prepared, partIndex, easing.evaluate(local));
}
