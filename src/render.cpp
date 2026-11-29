#include "render.h"

#include <d2d1helper.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>

namespace {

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

void Renderer::release() {
    if (gradient_ != nullptr) { gradient_->Release(); gradient_ = nullptr; }
    if (stops_ != nullptr) { stops_->Release(); stops_ = nullptr; }
    if (outline_ != nullptr) { outline_->Release(); outline_ = nullptr; }
    if (shadow_ != nullptr) { shadow_->Release(); shadow_ = nullptr; }
    if (trailBrush_ != nullptr) { trailBrush_->Release(); trailBrush_ = nullptr; }
    if (ripple_ != nullptr) { ripple_->Release(); ripple_ = nullptr; }
    if (scroll_ != nullptr) { scroll_->Release(); scroll_ = nullptr; }
    if (target_ != nullptr) { target_->Release(); target_ = nullptr; }
    if (mouse01_ != nullptr) { mouse01_->Release(); mouse01_ = nullptr; }
    if (factory_ != nullptr) { factory_->Release(); factory_ = nullptr; }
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

    const HRESULT factoryResult =
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory_);
    if (FAILED(factoryResult)) {
        error = hresultText("D2D1CreateFactory", factoryResult);
        return false;
    }

    if (!buildGeometry(mouse01, &mouse01_, error)) {
        return false;
    }
    active_ = mouse01_;

    const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    const HRESULT targetResult = factory_->CreateDCRenderTarget(&properties, &target_);
    if (FAILED(targetResult)) {
        error = hresultText("CreateDCRenderTarget", targetResult);
        return false;
    }

    const float opacity = clampOpacity(options);
    const D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, colorOf(options.cursor.primary, opacity)},
        {1.0f, colorOf(options.cursor.secondary, opacity)},
    };
    if (FAILED(target_->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                                     D2D1_EXTEND_MODE_CLAMP, &stops_))) {
        error = "创建渐变失败";
        return false;
    }
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES gradient = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(designBounds_.left, designBounds_.top),
        D2D1::Point2F(designBounds_.right, designBounds_.bottom));
    if (FAILED(target_->CreateLinearGradientBrush(gradient, stops_, &gradient_))) {
        error = "创建渐变画刷失败";
        return false;
    }

    target_->CreateSolidColorBrush(colorOf(options.cursor.outline, opacity), &outline_);
    target_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f * opacity), &shadow_);
    target_->CreateSolidColorBrush(D2D1::ColorF(0.176f, 0.776f, 1.0f, 0.43f * opacity), &trailBrush_);
    target_->CreateSolidColorBrush(D2D1::ColorF(0.176f, 0.776f, 1.0f, 0.55f * opacity), &ripple_);
    target_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.75f, 0.43f, 0.78f * opacity), &scroll_);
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
                                    double timeMs, const ScreenMetrics& screen) const {
    const float scale = static_cast<float>(cursorScale_);
    const float pad = 26.0f * scale;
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
    (void)timeMs;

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

bool Renderer::render(HDC dc, const Frame& frame, double timeMs,
                      const std::vector<const Ripple*>& ripples, const ScreenMetrics& screen,
                      SceneBounds& bounds, std::string& error) {
    if (frame.trail) updateTrail(frame,timeMs);
    else resetTrail();
    bounds = computeBounds(frame, ripples, timeMs, screen);

    if (dc != boundDc_) {
        RECT rect{0, 0, kCanvasSize, kCanvasSize};
        const HRESULT bind = target_->BindDC(dc, &rect);
        if (FAILED(bind)) {
            error = hresultText("BindDC", bind);
            return false;
        }
        boundDc_ = dc;
    }

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    target_->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-bounds.x),
                                                        static_cast<float>(-bounds.y)));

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
            target_->DrawLine(D2D1::Point2F(static_cast<float>(previous.x),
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
        target_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(static_cast<float>(ripple->x),
                                                         static_cast<float>(ripple->y)),
                                           static_cast<float>(radius),
                                           static_cast<float>(radius)),
                             ripple_, 2.2f * scale);
    }

    // 光标：按下时缩小到 93%，拖拽时阴影更远。
    const bool pressed = frame.phase == Phase::Pressed || frame.phase == Phase::Dragging;
    const bool dragging = frame.phase == Phase::Dragging;
    const float pressScale = (pressed ? 0.93f : 1.0f)*static_cast<float>(frame.scale);
    gradient_->SetOpacity(static_cast<float>(frame.opacity));
    shadow_->SetOpacity(static_cast<float>(frame.opacity));
    // 画布已经整体平移了 (-bounds.x, -bounds.y)，光标变换要在此基础上叠加。
    const float canvasX = static_cast<float>(frame.x - bounds.x);
    const float canvasY = static_cast<float>(frame.y - bounds.y);
    const D2D1::Matrix3x2F world =
        D2D1::Matrix3x2F::Scale(scale * pressScale, scale * pressScale) *
        D2D1::Matrix3x2F::Rotation(static_cast<float>(frame.angle)) *
        D2D1::Matrix3x2F::Translation(canvasX, canvasY);

    target_->SetTransform(
        D2D1::Matrix3x2F::Scale(scale * pressScale, scale * pressScale) *
        D2D1::Matrix3x2F::Rotation(static_cast<float>(frame.angle)) *
        D2D1::Matrix3x2F::Translation(canvasX + (dragging ? 7.0f : 2.2f),
                                      canvasY + (dragging ? 9.0f : 3.2f)));
    target_->FillGeometry(active_, shadow_);

    target_->SetTransform(world);
    // 渐变画刷坐标与几何同一坐标系（设计单位），跟随 world 一起变换。
    gradient_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->FillGeometry(active_, gradient_);

    outline_->SetColor(colorOf(options_.cursor.outline, opacity));
    target_->DrawGeometry(active_, outline_, static_cast<float>(options_.cursor.outlineWidth));

    target_->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-bounds.x),
                                                        static_cast<float>(-bounds.y)));
    if (frame.phase == Phase::Scrolling) {
        const float fade = 1.0f - static_cast<float>(frame.progress);
        scroll_->SetColor(D2D1::ColorF(1.0f, 0.75f, 0.43f, 0.78f * fade * opacity));
        const float top = static_cast<float>(frame.y) - 26.0f;
        const float x = static_cast<float>(frame.x);
        const float width = 2.4f * scale;
        target_->DrawLine(D2D1::Point2F(x - 5.0f, top), D2D1::Point2F(x, top - 7.0f), scroll_,
                          width);
        target_->DrawLine(D2D1::Point2F(x + 5.0f, top), D2D1::Point2F(x, top - 7.0f), scroll_,
                          width);
        target_->DrawLine(D2D1::Point2F(x - 5.0f, top - 12.0f), D2D1::Point2F(x, top - 19.0f),
                          scroll_, width);
        target_->DrawLine(D2D1::Point2F(x + 5.0f, top - 12.0f), D2D1::Point2F(x, top - 19.0f),
                          scroll_, width);
    }

    const HRESULT end = target_->EndDraw();
    if (FAILED(end)) {
        error = hresultText("EndDraw", end);
        return false;
    }
    return true;
}

bool Renderer::saveSnapshot(const std::string& path, const SceneBounds& bounds,
                            std::string& error) const {
    if (canvasBits_ == nullptr) {
        error = "画布尚未绑定";
        return false;
    }
    const int width = bounds.width;
    const int height = bounds.height;
    const auto* source = static_cast<const std::uint8_t*>(canvasBits_);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t sourceIndex =
                (static_cast<std::size_t>(y) * kCanvasSize + x) * 4;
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
