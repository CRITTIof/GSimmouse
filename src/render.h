//! 视觉渲染：经典箭头 / Mouse01、渐变、描边、投影、轨迹、波纹。
//!
//! 每帧只渲染光标附近的场景包围盒（轨迹 + 波纹 + 光标），而不是整屏，
//! 这样 4K 下也不需要 33MB 的整屏画布。

#pragma once

#include <d2d1.h>
#include <windows.h>
#include <wincodec.h>

#include <string>
#include <deque>
#include <vector>

//! 进程级共享的 D2D 工厂；D2D 对象（几何、画刷）必须来自同一工厂实例。
ID2D1Factory* sharedD2dFactory();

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

    /// 画刷在绘制目标的资源域里被重建的次数（诊断用；稳态应只发生一次）。
    long long brushBuilds() const { return brushBuilds_; }

    /// 多光标合并呈现：只准备几何与外观参数，不创建离屏位图。
    /// 画刷在首次 paint 时按共享绘制目标的资源域创建。
    bool initializeForComposite(const SvgPath& mouse01, const Options& options, std::string& error);
    /// 合并呈现第一步：按帧采样轨迹（每帧调用一次，先于 planBounds/paint）。
    void beginFrame(const Frame& frame, double timeMs);
    /// 合并呈现第二步：计算本帧场景包围盒，供调用方汇总脏矩形。
    SceneBounds planBounds(const Frame& frame, const std::vector<const Ripple*>& ripples,
                           const ScreenMetrics& screen) const {
        return computeBounds(frame, ripples, screen);
    }
    /// 合并呈现第三步：把当前帧画进外部目标（调用方负责 BeginDraw/Clear/EndDraw）。
    /// (originX, originY) 是目标 (0,0) 对应的屏幕坐标。
    /// reuseDomain：合并呈现里目标指针每帧由 BeginDraw 重新给出，但资源域不变，
    /// 因此由调用方声明可复用已建画刷，避免每帧重建。
    bool paint(ID2D1RenderTarget* target, double originX, double originY, const Frame& frame,
               double timeMs, const std::vector<const Ripple*>& ripples, std::string& error,
               bool reuseDomain = false);

    /// 把最近一帧画布合成到中灰背景并写成 BMP（调试/文档用）。
    /// bounds 是屏幕坐标：内部会用最近一次 paint() 的原点把它换算成画布 DIB 内的像素偏移
    /// （并裁剪到画布范围），不再假定画布恰好铺满 bounds 那块区域。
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
                              const ScreenMetrics& screen) const;
    void release();
    bool ensureWicTarget();
    bool ensureDcTarget(std::string& error);
    bool createBrushes(ID2D1RenderTarget* rt, std::string& error);
    void releaseBrushes();
    /// 复用资源域前的检查：整套画刷是否都已创建成功（createBrushes 中途失败会留下残缺集合）。
    bool brushesReady() const;
    bool copyWicToDc(HDC dc, int width, int height, std::string& error);
    void releaseWicTarget();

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
    ID2D1GradientStopCollection* haloStops_ = nullptr;
    ID2D1RadialGradientBrush* halo_ = nullptr;

    Options options_;
    double trailLifeMs_ = 260.0;
    double cursorScale_ = 1.0;
    D2D1_RECT_F designBounds_{};
    std::deque<TrailSample> trail_;
    double lastTrailX_ = -1.0e9;
    double lastTrailY_ = -1.0e9;
    long long brushBuilds_ = 0;
    HDC canvasDc_ = nullptr;
    void* canvasBits_ = nullptr;
    // 画布 DIB 的 (0,0) 对应的屏幕坐标，即最近一次成功 paint() 的 (originX, originY)。
    // saveSnapshot 用它把屏幕坐标 bounds 换算成 DIB 内的偏移。
    double canvasOriginX_ = 0.0;
    double canvasOriginY_ = 0.0;
    bool canvasPainted_ = false;
    HDC boundDc_ = nullptr;
    int boundWidth_ = 0;
    int boundHeight_ = 0;
    // WIC 位图渲染目标：EndDraw 只回写包围盒大小的内存位图，之后一次性拷进目标 DIB。
    IWICImagingFactory* wicFactory_ = nullptr;
    IWICBitmap* wicBitmap_ = nullptr;
    ID2D1RenderTarget* wicTarget_ = nullptr;
    ID2D1RenderTarget* brushTarget_ = nullptr;
    int wicWidth_ = 0;
    int wicHeight_ = 0;
    bool wicAvailable_ = true;
    void* copyBits_ = nullptr;
    int copyStride_ = 0;
    HDC copyDc_ = nullptr;
};
