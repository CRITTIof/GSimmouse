#include "render.h"

#include <d2d1helper.h>
#include <combaseapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>

namespace {

// 帧内分段计时（仅 GSIMM_PROF=1 时启用）：用来定位 D2D DC 路径里真正的成本大头。
struct FrameProf;
FrameProf& prof();

bool envPresent(const wchar_t* name) {
    return GetEnvironmentVariableW(name, nullptr, 0) != 0;
}

struct FrameProf {
    LARGE_INTEGER freq{};
    double clear = 0, lines = 0, cursor = 0, end = 0, total = 0;
    long long frames = 0;
    bool active = false;
    FrameProf() {
        QueryPerformanceFrequency(&freq);
        active = envPresent(L"GSIM_PROF");
        if (active) std::atexit([]() {
            FrameProf& p = prof();
            if (p.frames == 0) return;
            std::printf("[render-prof] frames=%lld avg: clear=%.3f lines=%.3f cursor=%.3f "
                        "enddraw=%.3f total=%.3f ms\n",
                        p.frames, p.clear / p.frames, p.lines / p.frames,
                        p.cursor / p.frames, p.end / p.frames, p.total / p.frames);
            std::fflush(stdout);
        });
    }
    void add(double& slot, LONGLONG delta) { slot += delta * 1000.0 / freq.QuadPart; }
};

FrameProf& prof() {
    static FrameProf instance;
    return instance;
}

inline LONGLONG qpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

float clampOpacity(const Options& options) {
    return static_cast<float>(std::clamp(options.opacity, 0.0, 1.0));
}

D2D1_COLOR_F colorOf(const Rgba& rgba, float opacity) {
    return D2D1::ColorF(rgba.r / 255.0f, rgba.g / 255.0f, rgba.b / 255.0f,
                        (rgba.a / 255.0f) * opacity);
}

std::string hresultText(const char* action, HRESULT hr) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%s 失败（HRESULT 0x%08lX）", action,
                  static_cast<unsigned long>(hr));
    return buffer;
}

void writeU32(std::ofstream& out, std::uint32_t value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

void writeI32(std::ofstream& out, std::int32_t value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

void writeU16(std::ofstream& out, std::uint16_t value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

}  // namespace

Renderer::~Renderer() {
    release();
}

void Renderer::releaseWicTarget() {
    if (wicTarget_ != nullptr) { wicTarget_->Release(); wicTarget_ = nullptr; }
    if (wicBitmap_ != nullptr) { wicBitmap_->Release(); wicBitmap_ = nullptr; }
    wicWidth_ = 0;
    wicHeight_ = 0;
}

bool Renderer::ensureDcTarget(std::string& error) {
    if (target_ != nullptr) return true;
    if (factory_ == nullptr) { error = "D2D 工厂未就绪"; return false; }
    const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    const HRESULT result = factory_->CreateDCRenderTarget(&properties, &target_);
    if (FAILED(result)) {
        error = hresultText("CreateDCRenderTarget", result);
        return false;
    }
    return true;
}

bool Renderer::ensureWicTarget() {
    // 表面尺寸固定为画布大小：实测 D2D 位图目标的 EndDraw 耗时几乎与面积无关，
    // 而按包围盒重建表面会触发画刷重建和整帧抖动，反而更慢。
    if (wicTarget_ != nullptr) return true;
    if (wicFactory_ == nullptr) {
        const HRESULT created = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                                 CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory_));
        if (FAILED(created)) {
            wicFactory_ = nullptr;
            wicAvailable_ = false;
            return false;
        }
    }
    HRESULT hr = wicFactory_->CreateBitmap(static_cast<UINT>(kCanvasSize),
                                           static_cast<UINT>(kCanvasSize),
                                           GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                           &wicBitmap_);
    if (FAILED(hr)) { wicAvailable_ = false; return false; }
    float dpiX = 96.0f, dpiY = 96.0f;
    if (target_ != nullptr) target_->GetDpi(&dpiX, &dpiY);
    D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpiX, dpiY);
    hr = factory_->CreateWicBitmapRenderTarget(wicBitmap_, &properties, &wicTarget_);
    if (FAILED(hr)) {
        wicAvailable_ = false;
        releaseWicTarget();
        return false;
    }
    wicWidth_ = kCanvasSize;
    wicHeight_ = kCanvasSize;
    return true;
}

void Renderer::releaseBrushes() {
    if (gradient_ != nullptr) { gradient_->Release(); gradient_ = nullptr; }
    if (stops_ != nullptr) { stops_->Release(); stops_ = nullptr; }
    if (outline_ != nullptr) { outline_->Release(); outline_ = nullptr; }
    if (shadow_ != nullptr) { shadow_->Release(); shadow_ = nullptr; }
    if (trailBrush_ != nullptr) { trailBrush_->Release(); trailBrush_ = nullptr; }
    if (ripple_ != nullptr) { ripple_->Release(); ripple_ = nullptr; }
    if (scroll_ != nullptr) { scroll_->Release(); scroll_ = nullptr; }
    if (halo_ != nullptr) { halo_->Release(); halo_ = nullptr; }
    if (haloStops_ != nullptr) { haloStops_->Release(); haloStops_ = nullptr; }
}

bool Renderer::brushesReady() const {
    // createBrushes 要么整套创建成功，要么在中途返回 false；所以只有全部非空才可复用。
    // 用整套判定而不是单个 gradient_，避免中途失败后带着残缺集合跳过重建、永不自愈。
    return gradient_ != nullptr && outline_ != nullptr && shadow_ != nullptr &&
           trailBrush_ != nullptr && ripple_ != nullptr && scroll_ != nullptr &&
           halo_ != nullptr;
}

bool Renderer::createBrushes(ID2D1RenderTarget* rt, std::string& error) {
    ++brushBuilds_;
    releaseBrushes();
    brushTarget_ = nullptr;
    if (rt == nullptr) { error = "渲染目标未就绪"; return false; }
    const float opacity = clampOpacity(options_);
    const D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, colorOf(options_.cursor.primary, opacity)},
        {1.0f, colorOf(options_.cursor.secondary, opacity)},
    };
    if (FAILED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                                D2D1_EXTEND_MODE_CLAMP, &stops_))) {
        error = "创建渐变失败";
        return false;
    }
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES gradient = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(designBounds_.left, designBounds_.top),
        D2D1::Point2F(designBounds_.right, designBounds_.bottom));
    if (FAILED(rt->CreateLinearGradientBrush(gradient, stops_, &gradient_))) {
        error = "创建渐变画刷失败";
        return false;
    }
    // 纯色画刷逐个检查：任何一次创建失败都会让 paint 解引用空指针，
    // 所以必须在这里立即失败，而不是把残缺的画刷集合留到绘制阶段。
    HRESULT brushResult = rt->CreateSolidColorBrush(colorOf(options_.cursor.outline, opacity), &outline_);
    if (FAILED(brushResult)) {
        error = "创建光标描边画刷失败";
        return false;
    }
    brushResult = rt->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f * opacity), &shadow_);
    if (FAILED(brushResult)) {
        error = "创建光标投影画刷失败";
        return false;
    }
    brushResult = rt->CreateSolidColorBrush(D2D1::ColorF(0.176f, 0.776f, 1.0f, 0.43f * opacity),
                                           &trailBrush_);
    if (FAILED(brushResult)) {
        error = "创建轨迹画刷失败";
        return false;
    }
    brushResult = rt->CreateSolidColorBrush(D2D1::ColorF(0.176f, 0.776f, 1.0f, 0.55f * opacity),
                                           &ripple_);
    if (FAILED(brushResult)) {
        error = "创建波纹画刷失败";
        return false;
    }
    brushResult = rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.75f, 0.43f, 0.78f * opacity),
                                           &scroll_);
    if (FAILED(brushResult)) {
        error = "创建滚动指示画刷失败";
        return false;
    }
    // 光晕：中心是光标主色，向外透明；半径取 1 倍缩放下的像素值，
    // 绘制时与光标共用同一缩放变换，因此画刷半径无需再乘缩放。
    const float haloAlpha = static_cast<float>(std::clamp(options_.cursor.halo.opacity, 0.0, 1.0));
    const D2D1_GRADIENT_STOP haloStops[3] = {
        {0.0f, colorOf(options_.cursor.primary, haloAlpha * opacity)},
        {0.55f, colorOf(options_.cursor.primary, haloAlpha * 0.5f * opacity)},
        {1.0f, colorOf(options_.cursor.primary, 0.0f)},
    };
    if (FAILED(rt->CreateGradientStopCollection(haloStops, 3, D2D1_GAMMA_2_2,
                                                D2D1_EXTEND_MODE_CLAMP, &haloStops_))) {
        error = "创建光晕渐变失败";
        return false;
    }
    const float haloRadius = static_cast<float>(std::max(options_.cursor.halo.radius, 0.5));
    const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES halo = D2D1::RadialGradientBrushProperties(
        D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, 0.0f), haloRadius, haloRadius);
    if (FAILED(rt->CreateRadialGradientBrush(halo, haloStops_, &halo_))) {
        error = "创建光晕画刷失败";
        return false;
    }
    brushTarget_ = rt;
    return true;
}

bool Renderer::copyWicToDc(HDC dc, int width, int height, std::string& error) {
    if (dc != copyDc_) {
        HBITMAP bitmap = static_cast<HBITMAP>(GetCurrentObject(dc, OBJ_BITMAP));
        BITMAP info{};
        if (bitmap == nullptr || GetObjectW(bitmap, sizeof(info), &info) != sizeof(info) ||
            info.bmBits == nullptr) {
            error = "无法读取目标 DIB 像素";
            return false;
        }
        copyDc_ = dc;
        copyBits_ = info.bmBits;
        copyStride_ = info.bmWidthBytes;
    }
    WICRect rect{0, 0, width, height};
    IWICBitmapLock* lock = nullptr;
    HRESULT hr = wicBitmap_->Lock(&rect, WICBitmapLockWrite, &lock);
    if (FAILED(hr)) { error = hresultText("WIC Lock", hr); return false; }
    UINT size = 0;
    UINT stride = 0;
    BYTE* data = nullptr;
    hr = lock->GetDataPointer(&size, &data);
    if (SUCCEEDED(hr)) hr = lock->GetStride(&stride);
    if (SUCCEEDED(hr)) {
        unsigned char* destination = static_cast<unsigned char*>(copyBits_);
        for (int y = 0; y < height; ++y) {
            std::memcpy(destination + static_cast<std::size_t>(y) * static_cast<std::size_t>(copyStride_),
                        data + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                        static_cast<std::size_t>(width) * 4);
        }
    }
    lock->Release();
    if (FAILED(hr)) { error = hresultText("WIC 读取像素", hr); return false; }
    return true;
}

void Renderer::release() {
    releaseBrushes();
    releaseWicTarget();
    if (wicFactory_ != nullptr) { wicFactory_->Release(); wicFactory_ = nullptr; }
    copyBits_ = nullptr; copyStride_ = 0; copyDc_ = nullptr;
    if (target_ != nullptr) { target_->Release(); target_ = nullptr; }
    if (mouse01_ != nullptr) { mouse01_->Release(); mouse01_ = nullptr; }
    factory_ = nullptr;  // 共享工厂由进程级单例持有
}

void Renderer::attachCanvas(HDC dc, void* bits) {
    canvasDc_ = dc;
    canvasBits_ = bits;
}

bool Renderer::buildGeometry(const SvgPath& path, ID2D1PathGeometry** geometry,
                             std::string& error) {
    const HRESULT create = factory_->CreatePathGeometry(geometry);
    if (FAILED(create)) {
        error = hresultText("CreatePathGeometry", create);
        return false;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED((*geometry)->Open(&sink))) {
        error = "PathGeometry::Open 失败";
        return false;
    }
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);

    const float scale = 24.0f / std::max(path.maxY - path.minY, 0.001f);
    auto mapX = [&](float value) { return (value - path.minX) * scale; };
    auto mapY = [&](float value) { return (value - path.minY) * scale; };

    bool open = false;
    for (const SvgCommand& command : path.commands) {
        switch (command.kind) {
            case SvgCommand::Kind::Move:
                if (open) {
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                }
                sink->BeginFigure(D2D1::Point2F(mapX(command.x), mapY(command.y)),
                                  D2D1_FIGURE_BEGIN_FILLED);
                open = true;
                break;
            case SvgCommand::Kind::Line:
                if (open) {
                    sink->AddLine(D2D1::Point2F(mapX(command.x), mapY(command.y)));
                }
                break;
            case SvgCommand::Kind::Cubic:
                if (open) {
                    sink->AddBezier(D2D1::BezierSegment(
                        D2D1::Point2F(mapX(command.x1), mapY(command.y1)),
                        D2D1::Point2F(mapX(command.x2), mapY(command.y2)),
                        D2D1::Point2F(mapX(command.x), mapY(command.y))));
                }
                break;
            case SvgCommand::Kind::Quad:
                if (open) {
                    sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
                        D2D1::Point2F(mapX(command.x1), mapY(command.y1)),
                        D2D1::Point2F(mapX(command.x), mapY(command.y))));
                }
                break;
            case SvgCommand::Kind::Close:
                if (open) {
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    open = false;
                }
                break;
        }
    }
    if (open) {
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    }
    sink->Close();
    sink->Release();

    designBounds_ = D2D1::RectF(0.0f, 0.0f,
                               (path.maxX - path.minX) * scale,
                               (path.maxY - path.minY) * scale);
    return true;
}



bool Renderer::initialize(const SvgPath& mouse01, const Options& options, std::string& error) {
    options_ = options;
    trailLifeMs_ = std::clamp(options.trailMs, 0.0, 5000.0) / std::max(options.speed, 0.1);
    cursorScale_ = std::clamp(options.scale, 0.5, 3.0);

    factory_ = sharedD2dFactory();
    if (factory_ == nullptr) {
        error = "创建 D2D 工厂失败";
        return false;
    }

    if (!buildGeometry(mouse01, &mouse01_, error)) {
        return false;
    }
    active_ = mouse01_;

    // 画刷是「设备相关」资源，必须与最终绘制目标处于同一资源域。
    // 优先用可在内存中回写的 WIC 位图目标；取不到时退回 DC 目标（按需创建）。
    std::string brushError;
    if (!ensureWicTarget()) {
        wicAvailable_ = false;
        return true;  // DC 目标与画刷在首次绘制时创建
    }
    if (!createBrushes(wicTarget_, brushError)) {
        error = brushError;
        return false;
    }
    return true;
}

void Renderer::updateTrail(const Frame& frame, double timeMs) {
    if (!options_.trail) {
        trail_.clear();
        return;
    }
    const double dx = frame.x - lastTrailX_;
    const double dy = frame.y - lastTrailY_;
    if (std::fabs(dx) > 0.75 || std::fabs(dy) > 0.75) {
        trail_.push_back(TrailSample{frame.x, frame.y, timeMs});
        lastTrailX_ = frame.x;
        lastTrailY_ = frame.y;
    }
    const double cutoff = timeMs - trailLifeMs_;
    while (!trail_.empty() && trail_.front().timeMs < cutoff) {
        trail_.pop_front();
    }
    while (trail_.size() > 24) {
        trail_.pop_front();
    }
}

SceneBounds Renderer::computeBounds(const Frame& frame, const std::vector<const Ripple*>& ripples,
                                    const ScreenMetrics& screen) const {
    const float scale = static_cast<float>(cursorScale_);
    // 旋转角度（最大 20°）与光晕都会让可视范围超出光标本体，包围盒要一起放大。
    // 光晕圆心在造型中心、离热点有一段距离，因此按「圆心距离 + 半径」计算外沿。
    const float haloRadius = options_.cursor.halo.enabled
        ? static_cast<float>(std::max(0.0, options_.cursor.halo.radius))
        : 0.0f;
    const float haloCenter = options_.cursor.halo.enabled
        ? std::hypot((designBounds_.left + designBounds_.right) * 0.5f,
                     (designBounds_.top + designBounds_.bottom) * 0.5f)
        : 0.0f;
    const float pad = std::max(26.0f * scale, (haloCenter + haloRadius) * scale + 2.0f);
    double left = frame.x + designBounds_.left * scale - pad;
    double top = frame.y + designBounds_.top * scale - pad;
    double right = frame.x + designBounds_.right * scale + pad;
    double bottom = frame.y + designBounds_.bottom * scale + pad;

    for (const TrailSample& sample : trail_) {
        left = std::min(left, sample.x - 10.0);
        top = std::min(top, sample.y - 10.0);
        right = std::max(right, sample.x + 10.0);
        bottom = std::max(bottom, sample.y + 10.0);
    }

    for (const Ripple* ripple : ripples) {
        const double reach = 40.0 * scale;
        left = std::min(left, ripple->x - reach);
        top = std::min(top, ripple->y - reach);
        right = std::max(right, ripple->x + reach);
        bottom = std::max(bottom, ripple->y + reach);
    }

    SceneBounds bounds;
    bounds.x = static_cast<int>(std::floor(left));
    bounds.y = static_cast<int>(std::floor(top));
    bounds.width = std::min(kCanvasSize, static_cast<int>(std::ceil(right)) - bounds.x);
    bounds.height = std::min(kCanvasSize, static_cast<int>(std::ceil(bottom)) - bounds.y);
    bounds.width = std::max(bounds.width, 1);
    bounds.height = std::max(bounds.height, 1);

    // 画布不能超出虚拟屏幕；贴边时只裁内容。
    bounds.x = std::clamp(bounds.x, screen.x, screen.x + std::max(0, screen.width - 1));
    bounds.y = std::clamp(bounds.y, screen.y, screen.y + std::max(0, screen.height - 1));
    bounds.width = std::min(bounds.width, screen.x + screen.width - bounds.x);
    bounds.height = std::min(bounds.height, screen.y + screen.height - bounds.y);
    bounds.width = std::max(bounds.width, 1);
    bounds.height = std::max(bounds.height, 1);
    return bounds;
}

bool Renderer::initializeForComposite(const SvgPath& mouse01, const Options& options,
                                      std::string& error) {
    options_ = options;
    trailLifeMs_ = std::clamp(options.trailMs, 0.0, 5000.0) / std::max(options.speed, 0.1);
    cursorScale_ = std::clamp(options.scale, 0.5, 3.0);

    factory_ = sharedD2dFactory();
    if (factory_ == nullptr) {
        error = "创建 D2D 工厂失败";
        return false;
    }
    if (!buildGeometry(mouse01, &mouse01_, error)) {
        return false;
    }
    active_ = mouse01_;
    // 合并呈现不需要离屏位图：画刷在首次 paint 时按共享目标的资源域创建。
    wicAvailable_ = false;
    return true;
}

void Renderer::beginFrame(const Frame& frame, double timeMs) {
    if (frame.trail) {
        updateTrail(frame, timeMs);
    } else {
        resetTrail();
    }
}

bool Renderer::paint(ID2D1RenderTarget* rt, double originX, double originY, const Frame& frame,
                     double timeMs, const std::vector<const Ripple*>& ripples,
                     std::string& error, bool reuseDomain) {
    FrameProf& profiler = prof();
    if (rt == nullptr) {
        error = "绘制目标为空";
        return false;
    }
    // 目标变了、或当前不允许复用资源域、或整套画刷不齐全时重建。
    // 复用判定必须用 brushesReady() 而不是单个 gradient_：createBrushes 中途失败会留下
    // 残缺集合，若仍跳过重建，残缺状态会一直延续；不齐全时重建即可自愈。
    if (brushTarget_ != rt &&
        !(reuseDomain && brushesReady() && !envPresent(const_cast<wchar_t*>(L"GSIM_NO_BRUSH_REUSE")))) {
        // 多光标共用一块目标时，画刷只在该目标的资源域里创建一次。
        if (!createBrushes(rt, error)) {
            return false;
        }
    }

    // 最后一道防线：重建分支由 createBrushes 保证整套画刷，复用分支也要求 brushesReady()；
    // 这里仍按本帧真正会用到的画刷逐个判空，防止资源域失效等异常路径解引用空指针。
    bool needRipple = false;
    for (const Ripple* item : ripples) {
        if (item != nullptr) {
            needRipple = true;
            break;
        }
    }
    const bool needTrail = frame.trail && trail_.size() >= 2;
    const bool needHalo = options_.cursor.halo.enabled && options_.cursor.halo.radius > 0.0;
    const bool needScroll = frame.phase == Phase::Scrolling;
    if (gradient_ == nullptr || outline_ == nullptr || shadow_ == nullptr ||
        (needTrail && trailBrush_ == nullptr) || (needRipple && ripple_ == nullptr) ||
        (needHalo && halo_ == nullptr) || (needScroll && scroll_ == nullptr)) {
        error = "绘制画刷未就绪：画刷创建失败或资源域已失效";
        return false;
    }

    LONGLONG mark = profiler.active ? qpcNow() : 0;
    rt->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-originX),
                                                   static_cast<float>(-originY)));

    const float opacity = clampOpacity(options_)*static_cast<float>(std::clamp(frame.opacity,0.0,1.0));
    const float scale = static_cast<float>(cursorScale_);

    // 轨迹：越新的线段越粗越亮。
    if (frame.trail && trail_.size() >= 2) {
        for (std::size_t i = 1; i < trail_.size(); ++i) {
            const TrailSample& previous = trail_[i - 1];
            const TrailSample& current = trail_[i];
            const double age = timeMs - current.timeMs;
            const float life = static_cast<float>(std::clamp(1.0 - age / std::max(trailLifeMs_, 1.0), 0.0, 1.0));
            if (life <= 0.02f) {
                continue;
            }
            trailBrush_->SetColor(colorOf(options_.cursor.trail,
                                         static_cast<float>(options_.cursor.trailOpacity) * life * opacity));
            rt->DrawLine(D2D1::Point2F(static_cast<float>(previous.x),
                                            static_cast<float>(previous.y)),
                              D2D1::Point2F(static_cast<float>(current.x),
                                            static_cast<float>(current.y)),
                              trailBrush_, static_cast<float>(options_.cursor.trailWidth) * (0.33f + 0.67f * life));
        }
    }

    // 波纹：点击（青）与滚动（橙）颜色不同。
    for (const Ripple* ripple : ripples) {
        if (ripple == nullptr) {
            continue;
        }
        const double progress = std::clamp((timeMs - ripple->atMs) / ripple->lifeMs, 0.0, 1.0);
        const double startRadius = ripple->scroll ? 5.0 : 7.0;
        const double radius = startRadius + (ripple->scroll ? 13.0 : 26.0) *
                                                   (1.0 - std::pow(1.0 - progress, 2.0));
        const float alpha = static_cast<float>((1.0 - progress) * 0.55 * opacity);
        if (ripple->scroll) {
            ripple_->SetColor(D2D1::ColorF(1.0f, 0.75f, 0.43f, alpha));
        } else {
            ripple_->SetColor(D2D1::ColorF(0.176f, 0.776f, 1.0f, alpha));
        }
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(static_cast<float>(ripple->x),
                                                         static_cast<float>(ripple->y)),
                                           static_cast<float>(radius),
                                           static_cast<float>(radius)),
                             ripple_, 2.2f * scale);
    }

    if (profiler.active) {
        const LONGLONG now = qpcNow();
        profiler.add(profiler.lines, now - mark);
        mark = now;
    }

    // 光标：按下时缩小到 93%，拖拽时阴影更远。
    const bool pressed = frame.phase == Phase::Pressed || frame.phase == Phase::Dragging;
    const bool dragging = frame.phase == Phase::Dragging;
    const float pressScale = (pressed ? 0.93f : 1.0f) * static_cast<float>(frame.scale);
    // 画布已经整体平移了 (-originX, -originY)，光标变换要在此基础上叠加。
    const float canvasX = static_cast<float>(frame.x - originX);
    const float canvasY = static_cast<float>(frame.y - originY);

    // 光晕：与光标同色的圆，画在投影和光标之前。圆心放在光标造型的中心而不是
    // 热点，否则圆形会悬在箭头尖的外侧。
    if (options_.cursor.halo.enabled && options_.cursor.halo.radius > 0.0) {
        const float haloRadius = static_cast<float>(options_.cursor.halo.radius);
        const float haloX = (designBounds_.left + designBounds_.right) * 0.5f;
        const float haloY = (designBounds_.top + designBounds_.bottom) * 0.5f;
        halo_->SetOpacity(static_cast<float>(frame.opacity));
        // 渐变圆心默认在热点 (0,0)，这里随椭圆一起挪到造型中心。
        halo_->SetTransform(D2D1::Matrix3x2F::Translation(haloX, haloY));
        rt->SetTransform(D2D1::Matrix3x2F::Scale(scale * pressScale, scale * pressScale) *
                         D2D1::Matrix3x2F::Rotation(static_cast<float>(frame.angle)) *
                         D2D1::Matrix3x2F::Translation(canvasX, canvasY));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(haloX, haloY), haloRadius, haloRadius), halo_);
        halo_->SetTransform(D2D1::Matrix3x2F::Identity());
        halo_->SetOpacity(1.0f);
    }

    gradient_->SetOpacity(static_cast<float>(frame.opacity));
    shadow_->SetOpacity(static_cast<float>(frame.opacity));
    const D2D1::Matrix3x2F world =
        D2D1::Matrix3x2F::Scale(scale * pressScale, scale * pressScale) *
        D2D1::Matrix3x2F::Rotation(static_cast<float>(frame.angle)) *
        D2D1::Matrix3x2F::Translation(canvasX, canvasY);

    rt->SetTransform(
        D2D1::Matrix3x2F::Scale(scale * pressScale, scale * pressScale) *
        D2D1::Matrix3x2F::Rotation(static_cast<float>(frame.angle)) *
        D2D1::Matrix3x2F::Translation(canvasX + (dragging ? 7.0f : 2.2f),
                                      canvasY + (dragging ? 9.0f : 3.2f)));
    rt->FillGeometry(active_, shadow_);

    rt->SetTransform(world);
    // 渐变画刷坐标与几何同一坐标系（设计单位），跟随 world 一起变换。
    gradient_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt->FillGeometry(active_, gradient_);

    outline_->SetColor(colorOf(options_.cursor.outline, opacity));
    rt->DrawGeometry(active_, outline_, static_cast<float>(options_.cursor.outlineWidth));

    rt->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-originX),
                                                        static_cast<float>(-originY)));
    if (frame.phase == Phase::Scrolling) {
        const float fade = 1.0f - static_cast<float>(frame.progress);
        scroll_->SetColor(D2D1::ColorF(1.0f, 0.75f, 0.43f, 0.78f * fade * opacity));
        const float top = static_cast<float>(frame.y) - 26.0f;
        const float x = static_cast<float>(frame.x);
        const float width = 2.4f * scale;
        rt->DrawLine(D2D1::Point2F(x - 5.0f, top), D2D1::Point2F(x, top - 7.0f), scroll_,
                          width);
        rt->DrawLine(D2D1::Point2F(x + 5.0f, top), D2D1::Point2F(x, top - 7.0f), scroll_,
                          width);
        rt->DrawLine(D2D1::Point2F(x - 5.0f, top - 12.0f), D2D1::Point2F(x, top - 19.0f),
                          scroll_, width);
        rt->DrawLine(D2D1::Point2F(x + 5.0f, top - 12.0f), D2D1::Point2F(x, top - 19.0f),
                          scroll_, width);
    }

    // 记录画布 DIB 的 (0,0) 对应的屏幕坐标。上面的平移把场景从屏幕坐标搬到画布坐标，
    // 而 WIC 回写和 DC 目标都是从 DIB 的 (0,0) 开始贴，落笔点就是本帧原点的负值——
    // 也就是说 DIB 的 (0,0) 恰好对应 (originX, originY)。saveSnapshot 依赖这个对应关系。
    canvasOriginX_ = originX;
    canvasOriginY_ = originY;
    canvasPainted_ = true;

    return true;
}

bool Renderer::render(HDC dc, const Frame& frame, double timeMs,
                      const std::vector<const Ripple*>& ripples, const ScreenMetrics& screen,
                      SceneBounds& bounds, std::string& error) {
    FrameProf& profiler = prof();
    const LONGLONG startMark = profiler.active ? qpcNow() : 0;
    beginFrame(frame, timeMs);
    bounds = computeBounds(frame, ripples, screen);

    // D2D 1.0 的 DC 渲染目标在 EndDraw 时会整块回写绑定的表面，而且有约 1ms 的固定开销。
    // 这里改成画到包围盒大小的 WIC 位图，再一次性拷进目标 DIB，成本只与包围盒面积相关。
    ID2D1RenderTarget* rt = nullptr;
    if (wicAvailable_ && wicTarget_ != nullptr && !envPresent(L"GSIM_NOWIC")) {
        rt = wicTarget_;
    } else {
        if (target_ == nullptr && !ensureDcTarget(error)) return false;
        if (dc != boundDc_) {
            RECT rect{0, 0, kCanvasSize, kCanvasSize};
            const HRESULT bind = target_->BindDC(dc, &rect);
            if (FAILED(bind)) {
                error = hresultText("BindDC", bind);
                return false;
            }
            boundDc_ = dc;
        }
        rt = target_;
    }
    rt->BeginDraw();
    LONGLONG mark = profiler.active ? qpcNow() : 0;
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    // 覆盖窗口每帧只上传 bounds 这一小块，但 D2D 1.0 的 DC 渲染目标没有 COPY 混合，
    // 无法只擦矩形，于是保留整幅透明清零（一次快速填充，成本远低于旧的全窗上传）。
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    if (profiler.active) {
        const LONGLONG now = qpcNow();
        profiler.add(profiler.clear, now - mark);
        mark = now;
    }
    if (!paint(rt, bounds.x, bounds.y, frame, timeMs, ripples, error)) {
        rt->EndDraw();
        return false;
    }

    const HRESULT end = rt->EndDraw();
    if (FAILED(end)) {
        error = hresultText("EndDraw", end);
        return false;
    }
    if (rt != target_ &&
        !copyWicToDc(dc, bounds.width, bounds.height, error)) {
        return false;
    }
    if (profiler.active) {
        const LONGLONG now = qpcNow();
        profiler.add(profiler.end, now - mark);
        profiler.add(profiler.total, now - startMark);
        ++profiler.frames;
    }
    return true;
}


bool Renderer::saveSnapshot(const std::string& path, const SceneBounds& bounds,
                            std::string& error) const {
    if (canvasDc_ == nullptr || canvasBits_ == nullptr) {
        error = "画布尚未绑定";
        return false;
    }
    if (!canvasPainted_) {
        error = "画布尚未绘制任何一帧";
        return false;
    }
    // 行宽取自 DIB 自身，而不是假定的 kCanvasSize：kCanvasSize 只是画布的约定尺寸，
    // 一旦画布尺寸或像素格式变化，硬编码的行宽会静默读出错行的像素。
    BITMAP dib{};
    const HBITMAP bitmap = static_cast<HBITMAP>(GetCurrentObject(canvasDc_, OBJ_BITMAP));
    if (bitmap == nullptr || GetObjectW(bitmap, sizeof(dib), &dib) != sizeof(dib) ||
        dib.bmBits == nullptr || dib.bmBitsPixel != 32) {
        error = "无法读取画布 DIB 布局（需要 32 位 DIB 段）";
        return false;
    }
    const int stride = static_cast<int>(dib.bmWidthBytes);
    // 屏幕坐标 → 画布内偏移。当前实现里落笔点就在 DIB 左上角，画布原点与本帧 bounds 相等，
    // 偏移恒为 0；但换算必须显式写出来：直接把 bounds.x/y 当成 DIB 内坐标，画布一旦小于
    // 屏幕（多显示器、负坐标）就会读出画面之外的内容，负坐标还会让下标回绕。
    const int offsetX = bounds.x - static_cast<int>(std::lround(canvasOriginX_));
    const int offsetY = bounds.y - static_cast<int>(std::lround(canvasOriginY_));
    // 裁剪到画布范围：bounds 来自屏幕坐标（虚拟屏幕左上角可能为负），不保证落在
    // 最近一帧画过的区域里，越界读只会拿到脏像素。
    const int clipLeft = std::max(0, offsetX);
    const int clipTop = std::max(0, offsetY);
    const int clipRight = std::min(static_cast<int>(dib.bmWidth), offsetX + bounds.width);
    const int clipBottom = std::min(static_cast<int>(dib.bmHeight), offsetY + bounds.height);
    const int width = clipRight - clipLeft;
    const int height = clipBottom - clipTop;
    if (width <= 0 || height <= 0) {
        error = "快照区域不在最近一帧的画布内";
        return false;
    }
    const auto* source = static_cast<const std::uint8_t*>(canvasBits_);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            // stride 是行字节数（bmWidthBytes），列偏移必须按字节累加，不能再乘 4。
            const std::size_t sourceIndex =
                static_cast<std::size_t>(y + clipTop) * static_cast<std::size_t>(stride) +
                static_cast<std::size_t>(x + clipLeft) * 4;
            const std::size_t targetIndex = (static_cast<std::size_t>(y) * width + x) * 4;
            const std::uint8_t alpha = source[sourceIndex + 3];
            const std::uint32_t backdrop = 122u * (255u - alpha) / 255u;
            for (int channel = 0; channel < 3; ++channel) {
                pixels[targetIndex + channel] = static_cast<std::uint8_t>(
                    std::min<std::uint32_t>(255u, source[sourceIndex + channel] + backdrop));
            }
            pixels[targetIndex + 3] = 255;
        }
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        error = "无法创建快照文件：" + path;
        return false;
    }
    const std::uint32_t imageSize = static_cast<std::uint32_t>(pixels.size());
    out.write("BM", 2);
    writeU32(out, 54 + imageSize);
    writeU32(out, 0);
    writeU32(out, 54);
    writeU32(out, 40);
    writeI32(out, width);
    writeI32(out, -height);
    writeU16(out, 1);
    writeU16(out, 32);
    writeU32(out, 0);
    writeU32(out, imageSize);
    writeI32(out, 2835);
    writeI32(out, 2835);
    writeU32(out, 0);
    writeU32(out, 0);
    out.write(reinterpret_cast<const char*>(pixels.data()),
              static_cast<std::streamsize>(pixels.size()));
    return static_cast<bool>(out);
}
