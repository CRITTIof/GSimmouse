#include "key_overlay.h"
#include "reicon_font.inc"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cmath>

KeyOverlay::~KeyOverlay() {
    if (font_) DeleteObject(font_);
    if (fontResource_) RemoveFontMemResourceEx(fontResource_);
}

bool KeyOverlay::initialize(int fontSize, double backgroundOpacity, std::string& error) {
    fontSize_ = std::clamp(fontSize, 12, 128);
    backgroundOpacity_ = std::clamp(backgroundOpacity, 0.0, 1.0);
    DWORD count=0;
    fontResource_=AddFontMemResourceEx(const_cast<unsigned char*>(kReiconFont),sizeof(kReiconFont),nullptr,&count);
    if (!fontResource_ || !count) { error="无法加载内嵌 ReiconFont v1.8.1"; return false; }
    font_=CreateFontW(-fontSize_,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_TT_ONLY_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"ReiconFont");
    if (!font_) { error="无法创建键帽字体"; return false; }
    if (!window_.create(1,1,L"GSimmouse 当前按键",error)) return false;
    ShowWindow(window_.hwnd(),SW_HIDE);
    return true;
}

bool KeyOverlay::update(const std::vector<Key>& keys, std::string& error) {
    if (keys.empty()) { ShowWindow(window_.hwnd(),SW_HIDE); return true; }
    // 使用主显示器工作区，避免跨屏间隙和任务栏；长组合按实际字宽换行。
    MONITORINFO monitor{}; monitor.cbSize=sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY),&monitor)) {
        error="无法取得按键窗口所在显示器"; return false;
    }
    const RECT work=monitor.rcWork;
    const int maxWidth=std::max(100,std::min(1000,static_cast<int>(work.right-work.left)-32));
    Canvas measure;
    if (!measure.create(1,1,error)) return false;
    const auto previous=SelectObject(measure.dc(),font_);
    struct Glyph { wchar_t ch; int x; int y; };
    std::vector<Glyph> glyphs;
    int x=18, y=12, width=0;
    const int rowHeight=fontSize_+14;
    for (const Key& key : keys) {
        SIZE size{};
        if (!GetTextExtentPoint32W(measure.dc(),&key.glyph,1,&size)) {
            SelectObject(measure.dc(),previous); error="无法测量键帽字形"; return false;
        }
        if (x>18 && x+size.cx+18>maxWidth) { width=std::max(width,x+6); x=18; y+=rowHeight; }
        glyphs.push_back({key.glyph,x,y});
        x+=size.cx+10;
    }
    SelectObject(measure.dc(),previous);
    width=std::min(maxWidth,std::max(width,x+8));
    const int height=y+rowHeight;
    Canvas canvas;
    if (!canvas.create(width,height,error)) return false;
    std::memset(canvas.bits(),0,static_cast<std::size_t>(width)*height*4);
    const auto oldFont=SelectObject(canvas.dc(),font_);
    SetTextColor(canvas.dc(),RGB(255,255,255));
    SetBkMode(canvas.dc(),TRANSPARENT);
    bool drawn=true;
    for (const auto& glyph : glyphs) drawn=TextOutW(canvas.dc(),glyph.x,glyph.y,&glyph.ch,1)!=0 && drawn;
    GdiFlush();
    SelectObject(canvas.dc(),oldFont);
    if (!drawn) { error="键帽绘制失败"; return false; }
    auto* pixels=static_cast<std::uint8_t*>(canvas.bits());
    for (int py=0; py<height; ++py) for (int px=0; px<width; ++px) {
        auto* p=pixels+(static_cast<std::size_t>(py)*width+px)*4;
        const unsigned coverage=std::max({p[0],p[1],p[2]});
        const int radius=std::max(8,fontSize_/4);
        const int cx=std::clamp(px,radius,width-radius-1), cy=std::clamp(py,radius,height-radius-1);
        const bool inside=(px-cx)*(px-cx)+(py-cy)*(py-cy)<=radius*radius;
        const unsigned bg=inside ? static_cast<unsigned>(std::lround(backgroundOpacity_*255.0)) : 0;
        const unsigned alpha=coverage+bg*(255-coverage)/255;
        const unsigned color=coverage*242/255+24*bg*(255-coverage)/(255*255);
        p[0]=p[1]=p[2]=static_cast<std::uint8_t>(color);
        p[3]=static_cast<std::uint8_t>(alpha);
    }
    if (!window_.present(work.left+(work.right-work.left-width)/2,work.bottom-height-28,width,height,canvas.bits())) {
        error="按键窗口提交失败（错误码 "+std::to_string(GetLastError())+"）"; return false;
    }
    return true;
}
