//! 视觉渲染：经典箭头 / Mouse01、渐变、描边、投影、轨迹、波纹。
//!
//! 每帧只渲染光标附近的场景包围盒（轨迹 + 波纹 + 光标），而不是整屏，
//! 这样 4K 下也不需要 33MB 的整屏画布。

#pragma once

#include <d2d1.h>
#include <windows.h>

#include <string>
#include <deque>
#include <vector>

#include "script.h"
#include "svg.h"
#include "timeline.h"

struct SceneBounds {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool initialize(const SvgPath& mouse01, const Options& options, std::string& error);

    /// 绑定离屏画布（32bpp 自上而下 DIB）。
    void attachCanvas(HDC dc, void* bits);
    void resetTrail() { trail_.clear(); lastTrailX_=-1.0e9; lastTrailY_=-1.0e9; }
    bool render(HDC dc, const Frame& frame, double timeMs,
                const std::vector<const Ripple*>& ripples, const ScreenMetrics& screen,
                SceneBounds& bounds, std::string& error);

    int canvasSize() const { return kCanvasSize; }

    /// 把最近一帧画布合成到中灰背景并写成 BMP（调试/文档用）。
    bool saveSnapshot(const std::string& path, const SceneBounds& bounds,
                      std::string& error) const;

private:
    static constexpr int kCanvasSize = 512;

    struct TrailSample {
        double x = 0.0;
        double y = 0.0;
        double timeMs = 0.0;
    };

    bool buildGeometry(const SvgPath& path, ID2D1PathGeometry** geometry, std::string& error);
    void updateTrail(const Frame& frame, double timeMs);
    SceneBounds computeBounds(const Frame& frame, const std::vector<const Ripple*>& ripples,
                              double timeMs, const ScreenMetrics& screen) const;
    void release();

    ID2D1Factory* factory_ = nullptr;
    ID2D1DCRenderTarget* target_ = nullptr;
    ID2D1PathGeometry* mouse01_ = nullptr;
    ID2D1PathGeometry* active_ = nullptr;
    ID2D1GradientStopCollection* stops_ = nullptr;
    ID2D1LinearGradientBrush* gradient_ = nullptr;
    ID2D1SolidColorBrush* outline_ = nullptr;
    ID2D1SolidColorBrush* shadow_ = nullptr;
    ID2D1SolidColorBrush* trailBrush_ = nullptr;
    ID2D1SolidColorBrush* ripple_ = nullptr;
    ID2D1SolidColorBrush* scroll_ = nullptr;

    Options options_;
    double trailLifeMs_ = 260.0;
    double cursorScale_ = 1.0;
    D2D1_RECT_F designBounds_{};
    std::deque<TrailSample> trail_;
    double lastTrailX_ = -1.0e9;
    double lastTrailY_ = -1.0e9;
    HDC canvasDc_ = nullptr;
    void* canvasBits_ = nullptr;
    HDC boundDc_ = nullptr;
};
