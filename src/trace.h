//! 轨迹几何：把 TraceSpec 归一化成"按进度取点"的折线，供时间轴采样注入。
//!
//! 几何层只负责把参数曲线离散成屏幕坐标点；时间、缓动、重复在 timeline 里处理。
//! 这样新增形状只需要在 prepareTrace 里补一个参数方程，不触碰时间轴与注入。

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "expr.h"
#include "script.h"

struct TracePoint {
    double x = 0.0;
    double y = 0.0;  // 屏幕坐标（已翻 y、已加原点与偏移）
    bool valid = true;
};

struct PreparedPart {
    std::vector<TracePoint> points;
    std::vector<double> cumulative;  // 顶点累计弧长
    double length = 0.0;
    double duration = 0.0;  // chain 内该段时长；单形状等于整遍时长
    bool reverse = false;   // 该段是否反向走参数域
    TraceSpec::Pace pace = TraceSpec::Pace::Time;  // 该段速度曲线：按时间或按弧长均匀
    std::optional<Easing> easing;  // 该段显式缓动；空表示继承步骤级 easing
    std::shared_ptr<const exprlang::Program> exprX;
    std::shared_ptr<const exprlang::Program> exprY;
    std::shared_ptr<const exprlang::Program> exprR;
};

struct PreparedTrace {
    TraceSpec spec;
    double originX = 0.0;
    double originY = 0.0;
    double loopMs = 0.0;      // 一遍参数域的时长（未乘 repeat）
    int repeat = 1;
    int samplesPerLoop = 1;
    double approachMs = 0.0;  // 0 表示不接近或瞬移
    Easing approachEasing;
    bool hasPartEasing = false;  // 任一段显式 easing 时，逐段施加缓动
    std::vector<PreparedPart> parts;
};

/// 校验并预计算轨迹。失败时 error 为可直接展示的中文原因。
bool prepareTrace(const TraceSpec& spec, PointI cursor, const ScreenMetrics& screen,
                  PreparedTrace& out, std::string& error);

/// 取一遍参数域内进度 progress∈[0,1] 处的屏幕点（内部处理 reverse 与弧长匀速）。
TracePoint tracePointAtProgress(const PreparedTrace& prepared, double progress);

/// 按时间进度取点：逐段应用该段 easing，未显式设置时用 globalEasing；
/// 没有任何段级 easing 时退回原路径，保证既有脚本输出不变。
TracePoint tracePointAtTimeProgress(const PreparedTrace& prepared, double progress,
                                    const Easing& globalEasing);

/// 轨迹第一个有效点；没有有效点返回 false。
bool traceFirstPoint(const PreparedTrace& prepared, TracePoint& out);

/// 一遍的注入采样点数（考虑 16ms 默认与 8ms 下限）。
int traceSamplesPerLoop(const TraceSpec& spec, double loopMs);
