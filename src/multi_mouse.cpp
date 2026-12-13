#include "multi_mouse.h"
#include "backends.h"
#include "key_overlay.h"
#include "render.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <thread>
#include <numeric>

SwarmFlight swarmFlight(const ScreenMetrics& screen, unsigned seed, std::size_t task) {
    std::seed_seq sequence{seed,static_cast<unsigned>(task)};
    std::mt19937 random(sequence);
    auto point=[&]() {
        const int side=std::uniform_int_distribution<int>(0,3)(random);
        const int x=std::uniform_int_distribution<int>(screen.x,screen.x+std::max(1,screen.width)-1)(random);
        const int y=std::uniform_int_distribution<int>(screen.y,screen.y+std::max(1,screen.height)-1)(random);
        switch(side) {
            case 0: return PointI{screen.x-64,y};
            case 1: return PointI{screen.x+screen.width+64,y};
            case 2: return PointI{x,screen.y-64};
            default: return PointI{x,screen.y+screen.height+64};
        }
    };
    return {point(),point()};
}

bool InputArbiter::acquire(std::size_t mouse, const std::string& resource) {
    // 命中目标改变时撤销旧请求，防止幽灵队首阻塞原资源。
    for (auto& [name, slot] : slots_) if (name!=resource) std::erase(slot.waiting,mouse);
    auto& slot=slots_[resource];
    if (slot.owner==mouse) return true;
    if (std::find(slot.waiting.begin(),slot.waiting.end(),mouse)==slot.waiting.end()) slot.waiting.push_back(mouse);
    if (slot.owner || slot.waiting.front()!=mouse) return false;
    slot.waiting.pop_front();
    slot.owner=mouse;
    return true;
}

void InputArbiter::release(std::size_t mouse) {
    for (auto it=slots_.begin();it!=slots_.end();) {
        auto& slot=it->second;
        if (slot.owner==mouse) slot.owner.reset();
        std::erase(slot.waiting,mouse);
        if (!slot.owner && slot.waiting.empty()) it=slots_.erase(it);
        else ++it;
    }
}

namespace {
using Clock=std::chrono::steady_clock;

bool envFlag(const wchar_t* name) {
    return GetEnvironmentVariableW(name,nullptr,0)!=0;
}

struct CursorVisual {
    Canvas canvas;
    Renderer renderer;
    std::unique_ptr<LayeredWindow> overlay=std::make_unique<LayeredWindow>();
    std::optional<std::size_t> identity;
    std::optional<CursorPose> pose;
    std::vector<const Ripple*> ripples;
    // 合并呈现需要知道"上一次画在哪里"，才能把移动/消失留下的旧像素擦掉。
    SceneBounds lastBounds{};
    bool shown=false;
};

struct Track {
    const Script* script=nullptr;
    Timeline timeline;
    std::unique_ptr<Backend> backend;
    std::vector<std::unique_ptr<CursorVisual>> visuals;
    std::size_t next=0;
    double time=0;
    double lastRenderMs=-1.0e9;
    double launchMs=0;
    bool finished=false;
    bool waiting=false;
    long long renderCount=0;
    double renderMs=0;
    long long presentCount=0;
    double waitMs=0;
    double waitStart=0;
    bool pendingPresent=false;
    std::string resource;
    std::vector<Action> held;
    int x=0, y=0;
    std::vector<CursorPose> poseScratch;
    std::vector<unsigned char> assignedScratch;
    std::vector<std::optional<std::size_t>> mappingScratch;
    std::vector<const Ripple*> rippleScratch;
    ~Track() { release(); }

    bool release() {
        bool ok=true;
        if (backend) for (auto it=held.rbegin();it!=held.rend();++it) {
            std::string error;
            const bool released=it->kind==ActionKind::KeyDown
                ? backend->keyUp(it->key,error) : backend->buttonUp(x,y,it->button,error);
            if (!released) { std::fprintf(stderr,"错误：鼠标 %s 退出释放失败：%s\n",script->id.c_str(),error.c_str()); ok=false; }
        }
        held.clear();
        std::string error;
        if (backend && !backend->releasePendingMouse(error)) {
            std::fprintf(stderr,"错误：鼠标 %s 补发释放失败：%s\n",script->id.c_str(),error.c_str()); ok=false;
        }
        return ok;
    }
};

bool isKey(const Action& a) { return a.kind==ActionKind::KeyDown || a.kind==ActionKind::KeyUp; }
bool isRelease(const Action& a) { return a.kind==ActionKind::KeyUp || a.kind==ActionKind::ButtonUp; }

bool dispatch(Track& track, const Action& a, std::string& error) {
    Backend& backend=*track.backend;
    track.x=a.x; track.y=a.y;
    // 先记录，以便部分发送失败时仍尝试补发释放。
    if ((a.kind==ActionKind::ButtonDown || a.kind==ActionKind::KeyDown) &&
        std::none_of(track.held.begin(),track.held.end(),[&](const Action& held) {
            return held.kind==a.kind && (isKey(a) ? held.key.code==a.key.code : held.button==a.button);
        })) track.held.push_back(a);
    bool ok=false;
    switch (a.kind) {
        case ActionKind::Move: ok=a.window ? backend.moveWindow(*a.window,a.x,a.y,a.buttonsMask,error)
                                            : backend.move(a.x,a.y,a.buttonsMask,error); break;
        case ActionKind::ButtonDown: ok=backend.buttonDown(a.x,a.y,a.button,a.multiClick,error); break;
        case ActionKind::ButtonUp: ok=backend.buttonUp(a.x,a.y,a.button,error); break;
        case ActionKind::KeyDown: ok=backend.keyDown(a.key,a.x,a.y,error); break;
        case ActionKind::KeyUp: ok=backend.keyUp(a.key,error); break;
        case ActionKind::Scroll: ok=a.target ? backend.scrollTarget(*a.target,a.dx,a.dy,error)
                                                   : backend.scroll(a.x,a.y,a.dx,a.dy,error); break;
        case ActionKind::TargetActivate: ok=a.target && backend.activateTarget(*a.target,a.button,a.multiClick,error); break;
    }
    if (ok && isRelease(a)) std::erase_if(track.held,[&](const Action& held) {
        return a.kind==ActionKind::KeyUp ? held.kind==ActionKind::KeyDown && held.key.code==a.key.code
                                        : held.kind==ActionKind::ButtonDown && held.button==a.button;
    });
    return ok;
}

/// 计算本帧槽位与姿态的映射（identity 优先复用，其次填空槽）。
bool planTrack(Track& track, double time, std::vector<std::optional<std::size_t>>& mapping,
               std::string& error) {
    auto& poses=track.poseScratch;
    track.timeline.visualPosesAt(time,poses);
    mapping.assign(track.visuals.size(),std::nullopt);
    if (poses.size()>track.visuals.size()) { error="鼠标动画窗口容量不足"; return false; }
    auto& assigned=track.assignedScratch;
    assigned.assign(poses.size(),0);
    // 先保留同身份窗口，再给新姿态分配空闲窗口，防止渐变期间反复清空轨迹。
    for (std::size_t v=0;v<track.visuals.size();++v)
        for (std::size_t p=0;p<poses.size();++p) if (track.visuals[v]->identity==poses[p].identity) { mapping[v]=p; assigned[p]=true; break; }
    for (std::size_t v=0;v<track.visuals.size();++v) if (!mapping[v])
        for (std::size_t p=0;p<poses.size();++p) if (!assigned[p]) { mapping[v]=p; assigned[p]=true; break; }
    return true;
}

bool draw(Track& track, double time, const ScreenMetrics& screen, bool present,
          SceneBounds& bounds, std::string& error) {
    const auto started=Clock::now();
    if (!planTrack(track,time,track.mappingScratch,error)) return false;
    const auto& poses=track.poseScratch;
    for (std::size_t v=0;v<track.visuals.size();++v) {
        auto& visual=*track.visuals[v];
        if (!track.mappingScratch[v]) {
            if (present && visual.overlay && visual.overlay->hwnd()) ShowWindow(visual.overlay->hwnd(),SW_HIDE);
            visual.identity.reset();
            visual.pose.reset();
            continue;
        }
        const auto& pose=poses[*track.mappingScratch[v]];
        if (visual.identity!=pose.identity) { visual.renderer.resetTrail(); visual.ripples.clear(); }
        visual.identity=pose.identity;
        visual.pose=pose;
        visual.ripples.clear();
        if (pose.ripples) track.timeline.collectCursorRipples(pose.cursor,time,visual.ripples);
        // 有覆盖层时直接画进它的 DIB，提交时只上传本帧矩形，不再整幅拷贝。
        const bool useOverlay = present && visual.overlay && visual.overlay->hwnd();
        const HDC targetDc = useOverlay ? visual.overlay->dc() : visual.canvas.dc();
        if (!visual.renderer.render(targetDc,pose.frame,time,visual.ripples,screen,bounds,error)) return false;
        if (useOverlay && !visual.overlay->present(bounds.x,bounds.y,bounds.width,bounds.height)) {
            error="提交鼠标覆盖层失败（错误码 "+std::to_string(GetLastError())+"）"; return false;
        }
        if (present) ++track.presentCount;
    }
    if (present) track.lastRenderMs=time;
    ++track.renderCount;
    track.renderMs += std::chrono::duration<double,std::milli>(Clock::now()-started).count();
    return true;
}

/// 合并呈现：把所有可见光标画进同一块 DirectComposition 表面，一帧只提交一次。
/// 每帧都重画全部光标（成本约 0.03ms/个），避免“擦掉某个光标后它要等下一帧才回来”的闪烁。
/// 返回本帧是否真的做了提交。
bool presentMerged(CompositionOverlay& compositor, std::vector<std::unique_ptr<Track>>& tracks,
                   const ScreenMetrics& screen, std::vector<SceneBounds>& erase, bool force, bool due,
                   long long& frames, double& totalMs, std::string& error) {
    frames=0;
    totalMs=0.0;
    if (!force && !due) return true;  // 未到节拍且没有动作：不提交，省掉整帧合成
    const auto started=Clock::now();
    struct Paint {
        CursorVisual* visual;
        const CursorPose* pose;
        double time;
        SceneBounds bounds;
    };
    std::vector<Paint> paints;
    std::vector<CursorVisual*> clears;
    RECT dirty{INT_MAX,INT_MAX,INT_MIN,INT_MIN};
    auto include=[&](const SceneBounds& b) {
        const LONG left=static_cast<LONG>(b.x-screen.x);
        const LONG top=static_cast<LONG>(b.y-screen.y);
        const LONG right=left+static_cast<LONG>(b.width);
        const LONG bottom=top+static_cast<LONG>(b.height);
        if (right<=0 || bottom<=0 || left>=compositor.width() || top>=compositor.height()) return;
        dirty.left=std::min(dirty.left,left);
        dirty.top=std::min(dirty.top,top);
        dirty.right=std::max(dirty.right,right);
        dirty.bottom=std::max(dirty.bottom,bottom);
    };
    for (std::size_t i=0;i<tracks.size();++i) {
        auto& track=*tracks[i];
        if (track.finished) continue;
        if (!planTrack(track,track.time,track.mappingScratch,error)) return false;
        const auto& poses=track.poseScratch;
        for (std::size_t v=0;v<track.visuals.size();++v) {
            auto& visual=*track.visuals[v];
            if (!track.mappingScratch[v]) {
                if (visual.shown) { clears.push_back(&visual); include(visual.lastBounds); }
                visual.shown=false;
                visual.identity.reset();
                visual.pose.reset();
                continue;
            }
            const auto& pose=poses[*track.mappingScratch[v]];
            if (visual.identity!=pose.identity) { visual.renderer.resetTrail(); visual.ripples.clear(); }
            visual.identity=pose.identity;
            visual.pose=pose;
            visual.ripples.clear();
            if (pose.ripples) track.timeline.collectCursorRipples(pose.cursor,track.time,visual.ripples);
            visual.renderer.beginFrame(pose.frame,track.time);
            const SceneBounds bounds=visual.renderer.planBounds(pose.frame,visual.ripples,screen);
            if (visual.shown) include(visual.lastBounds);
            include(bounds);
            paints.push_back(Paint{&visual,&pose,track.time,bounds});
        }
        track.lastRenderMs=track.time;
        track.pendingPresent=false;
        ++track.presentCount;
    }
    for (const SceneBounds& b : erase) include(b);
    if (paints.empty() && clears.empty() && erase.empty()) return true;
    const RECT full{0, 0, static_cast<LONG>(compositor.width()), static_cast<LONG>(compositor.height())};
    if (!compositor.beginFrame(full, error)) return false;
    // 每次提交把整面清成透明再重画所有可见光标：不依赖各光标包围盒的准确度，
    // 从根上消除“放大更新区域后暴露的旧像素”这类残留与碎片鬼影。
    compositor.clearRect(full);
    for (auto& item : paints) {
        if (!item.visual->renderer.paint(compositor.target(),compositor.originX(),compositor.originY(),
                                         item.pose->frame,item.time,item.visual->ripples,error,true)) {
            compositor.endFrame(error);
            return false;
        }
        item.visual->lastBounds=item.bounds;
        item.visual->shown=true;
    }
    if (!compositor.endFrame(error)) return false;
    erase.clear();
    clears.clear();
    paints.clear();
    for (auto& track : tracks) track->pendingPresent=false;
    ++frames;
    totalMs += std::chrono::duration<double,std::milli>(Clock::now()-started).count();
    return true;
}

bool initializeVisuals(Track& track, const SvgPath& svg, const MultiMouseRunOptions& options,
                       bool composite, std::string& error,
                       std::vector<std::unique_ptr<CursorVisual>>* reusable=nullptr) {
    std::size_t count=1;
    for (const auto& path : track.timeline.cursors()) count=std::max(count,path.slot+1);
    if (track.script->options.animations.enabled) count*=3;
    if (reusable) count=std::max(count,reusable->size());
    for (std::size_t slot=0;slot<count;++slot) {
        auto visual=std::make_unique<CursorVisual>();
        if (composite) {
            // 合并呈现：不建离屏位图，也不需要每光标一个分层窗口。
            if (!visual->renderer.initializeForComposite(svg,track.script->options,error)) return false;
            track.visuals.push_back(std::move(visual));
            continue;
        }
        if (!visual->renderer.initialize(svg,track.script->options,error) ||
            !visual->canvas.create(visual->renderer.canvasSize(),visual->renderer.canvasSize(),error)) return false;
        visual->renderer.attachCanvas(visual->canvas.dc(),visual->canvas.bits());
        if (reusable && slot<reusable->size()) visual->overlay=std::move((*reusable)[slot]->overlay);
        if (options.render && options.snapshot.empty() && !visual->overlay->hwnd() &&
            !visual->overlay->create(visual->renderer.canvasSize(),visual->renderer.canvasSize(),utf8ToWide("GSimmouse 鼠标 "+track.script->id+" 槽 "+std::to_string(slot)),error)) return false;
        if (visual->overlay->hwnd()) ShowWindow(visual->overlay->hwnd(),SW_HIDE);
        track.visuals.push_back(std::move(visual));
    }
    return true;
}

bool snapshot(std::vector<std::unique_ptr<Track>>& tracks, const ScreenMetrics& screen,
              const std::string& path, double duration, std::string& error) {
    const std::size_t count=static_cast<std::size_t>(screen.width)*screen.height;
    if (count>100000000) { error="快照屏幕尺寸过大"; return false; }
    std::vector<unsigned char> pixels(count*4,90);
    for (std::size_t i=3;i<pixels.size();i+=4) pixels[i]=255;
    for (auto& track : tracks) {
        SceneBounds bounds;
        const double at=duration*0.5-track->launchMs;
        if (at<0 || track->visuals.empty()) continue;
        for (double t=0;t<at;t+=1000.0/60.0) if (!draw(*track,t,screen,false,bounds,error)) return false;
        if (!draw(*track,at,screen,false,bounds,error)) return false;
        for (auto& visual : track->visuals) {
            if (!visual->identity) continue;
            // 每个窗口有独立场景边界；重新提交同刻画面取得其位置。
            std::vector<const Ripple*> ripples;
            if (visual->pose->ripples) track->timeline.collectCursorRipples(visual->pose->cursor,at,ripples);
            if (!visual->renderer.render(visual->canvas.dc(),visual->pose->frame,at,ripples,screen,bounds,error)) return false;
            const int size=visual->renderer.canvasSize();
            const auto* source=static_cast<const unsigned char*>(visual->canvas.bits());
            for (int y=0;y<size;++y) for (int x=0;x<size;++x) {
                const int dx=bounds.x-screen.x+x, dy=bounds.y-screen.y+y;
                if (dx<0 || dy<0 || dx>=screen.width || dy>=screen.height) continue;
                const auto* p=source+(static_cast<std::size_t>(y)*size+x)*4;
                auto* q=pixels.data()+(static_cast<std::size_t>(dy)*screen.width+dx)*4;
                for (int channel=0;channel<3;++channel) q[channel]=static_cast<unsigned char>(std::min(255u,p[channel]+q[channel]*(255u-p[3])/255u));
            }
        }
    }
    BITMAPFILEHEADER file{}; file.bfType=0x4D42; file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);
    file.bfSize=file.bfOffBits+static_cast<DWORD>(pixels.size());
    BITMAPINFOHEADER info{}; info.biSize=sizeof(info); info.biWidth=screen.width; info.biHeight=-screen.height;
    info.biPlanes=1; info.biBitCount=32; info.biCompression=BI_RGB;
    std::ofstream output(path,std::ios::binary);
    output.write(reinterpret_cast<const char*>(&file),sizeof(file));
    output.write(reinterpret_cast<const char*>(&info),sizeof(info));
    output.write(reinterpret_cast<const char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));
    if (!output) { error="无法写入多鼠标快照："+path; return false; }
    return true;
}
} // namespace

int runMultiMouse(const Script& script, const MultiMouseRunOptions& options,
                  const std::atomic<bool>& cancelRequested, const std::string& svgData) {
    const ScreenMetrics screen=virtualScreen();
    std::string error;
    SvgPath svg;
    if (!parseSvgPath(svgData,svg,error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
    // 合并呈现（DirectComposition）必须在准备 Track 之前确定：它决定光标是否建分层窗口。
    const bool compositeWanted = options.render && !options.dryRun && options.snapshot.empty() &&
                                 !envFlag(L"GSIM_NO_DCOMP");
    CompositionOverlay compositor;
    bool merged=false;
    if (compositeWanted) {
        std::string compError;
        if (compositor.create(screen.width,screen.height,L"GSimmouse 光标合成层",compError)) merged=true;
        else std::fprintf(stderr,"警告：DirectComposition 合成层不可用，回退为每光标一个分层窗口：%s\n",compError.c_str());
    }
    std::vector<std::unique_ptr<Track>> tracks;
    double duration=0;
    bool showKeys=false;
    const bool swarm=!script.tasks.empty();
    const auto& jobs=swarm ? script.tasks : script.mice;
    const unsigned seed=script.options.swarm.seed.value_or(std::random_device{}());
    if (swarm) std::printf("== 蜂群随机种子：%u，并行上限 %d\n",seed,script.options.swarm.concurrency);
    std::size_t pending=0;
    int prepareResult=0;
    auto prepare=[&](std::size_t index, std::vector<std::unique_ptr<CursorVisual>>* reusable=nullptr) -> std::unique_ptr<Track> {
        const auto& mouse=jobs[index];
        auto track=std::make_unique<Track>();
        track->script=&mouse;
        const bool hasTargets=std::any_of(mouse.steps.begin(),mouse.steps.end(),[](const Step& step){return step.target.has_value();});
        const bool needBackend=options.snapshot.empty() && (!options.dryRun || hasTargets);
        // 快照的元素位置仍需解析，但绝不注入。
        if (needBackend || hasTargets) {
            track->backend=createBackend(chooseBackend(mouse),mouse.options,error);
            if (!track->backend) { std::fprintf(stderr,"错误：鼠标 %s：%s\n",mouse.id.c_str(),error.c_str()); prepareResult=4; return nullptr; }
            track->backend->setKeyboardWindow(mouse.options.keyboardWindow);
        }
        std::map<int,PointI> targetPoints;
        for (std::size_t i=0;i<mouse.steps.size();++i) if (mouse.steps[i].target) {
            PointI point;
            if (!track->backend->resolveTarget(*mouse.steps[i].target,point,error)) {
                std::fprintf(stderr,"错误：鼠标 %s 步骤 %zu：%s\n",mouse.id.c_str(),i+1,error.c_str()); prepareResult=3; return nullptr;
            }
            targetPoints[static_cast<int>(i)]=point;
        }
        const PointI start=mouse.start.value_or(PointI{screen.x+screen.width/2,screen.y+screen.height/2});
        track->x=start.x; track->y=start.y;
        const auto flight=swarmFlight(screen,seed,index);
        const bool built=swarm ? track->timeline.buildSwarm(mouse,flight.entry,flight.exit,script.options.swarm.travelMs,targetPoints,error)
                               : track->timeline.build(mouse,start.x,start.y,targetPoints,error);
        if (!built) { std::fprintf(stderr,"错误：%s\n",error.c_str()); prepareResult=2; return nullptr; }
        std::printf("== 鼠标 %s：%zu 步，%.0fms，后端 %s\n",mouse.id.c_str(),mouse.steps.size(),track->timeline.durationMs(),backendName(chooseBackend(mouse)));
        for (const auto& span : track->timeline.stepSpans()) std::printf("  [%6.0fms] %s\n",span.startMs,span.description.c_str());
        if (mouse.options.autoMouse.enabled) {
            for (std::size_t i=1;i<track->timeline.cursors().size();++i) {
                const auto& path=track->timeline.cursors()[i];
                std::printf("  [%6.0fms] 计划生成 %s#%zu，出现点 (%.0f, %.0f)\n",path.bornMs,mouse.id.c_str(),i,path.startX,path.startY);
                if (std::isfinite(path.retiredMs)) std::printf("  [%6.0fms] 计划卸载 %s#%zu\n",path.retiredMs,mouse.id.c_str(),i);
            }
            for (const auto& span : track->timeline.stepSpans())
                std::printf("  步骤 %d 执行鼠标：%s#%zu\n",span.index+1,mouse.id.c_str(),span.cursorId);
        }
        if (!options.dryRun && options.snapshot.empty() && options.render &&
            !initializeVisuals(*track,svg,options,merged,error,reusable)) {
            std::fprintf(stderr,"错误：%s\n",error.c_str()); prepareResult=4; return nullptr;
        }
        return track;
    };
    for (const auto& job : jobs) showKeys=showKeys || (job.options.showKeys && std::any_of(job.steps.begin(),job.steps.end(),[](const Step& s){
        return s.kind==Step::Kind::KeyDown || s.kind==Step::Kind::KeyPress;
    }));
    const bool planning=options.dryRun || !options.snapshot.empty();
    const std::size_t workers=swarm ? std::min(jobs.size(),static_cast<std::size_t>(script.options.swarm.concurrency)) : jobs.size();
    std::vector<double> lanes(workers,0);
    const std::size_t initialCount=planning ? jobs.size() : workers;
    for (;pending<initialCount;++pending) {
        auto track=prepare(pending);
        if (!track) return prepareResult;
        if (swarm && planning) {
            auto lane=std::min_element(lanes.begin(),lanes.end());
            track->launchMs=*lane;
            *lane+=track->timeline.visualDurationMs();
        }
        duration=std::max(duration,track->launchMs+track->timeline.visualDurationMs());
        tracks.push_back(std::move(track));
    }
    if (options.dryRun) { std::puts("演练完成：多轨计划未产生输入，实际冲突在运行时仲裁。"); return 0; }
    if (!options.snapshot.empty()) {
        for (auto& track : tracks) {
            const double at=duration*0.5-track->launchMs;
            if (swarm && (at<0 || at>=track->timeline.visualDurationMs())) continue;
            if (!initializeVisuals(*track,svg,options,false,error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
        }
        if (!snapshot(tracks,screen,options.snapshot,duration,error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
        std::printf("== 多鼠标快照已写入：%s\n",options.snapshot.c_str()); return 0;
    }
    KeyOverlay keyOverlay;
    AutomationNotice automationNotice;
    showKeys=showKeys && options.render;
    if (showKeys && !keyOverlay.initialize(script.options.keyOverlay.fontSize,
                                           script.options.keyOverlay.backgroundOpacity, error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
    const auto& notice = script.options.automationNotice;
    const unsigned noticeColor = (static_cast<unsigned>(notice.color.r) << 16) |
                                 (static_cast<unsigned>(notice.color.g) << 8) |
                                 notice.color.b;
    if (options.render && !automationNotice.create(screen, notice.enabled, notice.text, noticeColor,
                                                   notice.opacity, notice.width, notice.topHeight,
                                                   notice.fontSize, error)) {
        std::fprintf(stderr,"错误：无法创建自动化提示层：%s\n",error.c_str()); return 4;
    }
    auto excludeOverlays=[&]() {
        for (auto& track : tracks) if (track->backend) {
            for (const auto& other : tracks) for (const auto& visual : other->visuals)
                if (visual->overlay && visual->overlay->hwnd()) track->backend->excludeWindow(visual->overlay->hwnd());
            if (compositor.hwnd()) track->backend->excludeWindow(compositor.hwnd());
            track->backend->excludeWindow(keyOverlay.hwnd());
            track->backend->excludeWindow(automationNotice.hwnd());
        }
    };
    excludeOverlays();
    auto updateKeys=[&]() {
        if (!showKeys) return true;
        std::vector<Key> keys;
        for (const auto& track : tracks) if (track->script->options.showKeys) for (const auto& held : track->held) {
            if (held.kind==ActionKind::KeyDown && std::none_of(keys.begin(),keys.end(),[&](const Key& key){return key.code==held.key.code;})) keys.push_back(held.key);
        }
        return keyOverlay.update(keys,error);
    };
    InputArbiter arbiter;
    const auto start=Clock::now();
    PreciseTimer timer;
    auto previous=start, lastActivity=start-std::chrono::seconds(10);
    unsigned lastTick=lastInputTick();
    double activeTime=0;
    bool automationNoticePresented=false;
    long long mergedFrames=0;
    std::vector<SceneBounds> mergedErase;
    double mergedMs=0;
    double mergedLastPresentMs=-1.0e9;
    int result=0;
    while (true) {
        const auto now=Clock::now();
        const double raw=std::chrono::duration<double,std::milli>(now-start).count();
        const double delta=std::chrono::duration<double,std::milli>(now-previous).count(); previous=now;
        if (cancelRequested.load() || (options.cancelAfterMs>=0 && raw>=options.cancelAfterMs)) { result=130; break; }
        const unsigned tick=lastInputTick();
        const bool newInput=tick!=lastTick;
        if (newInput) { lastTick=tick; lastActivity=now; }
        if (newInput && script.options.userActivity==UserActivityPolicy::Cancel) { result=130; break; }
        if (script.options.userActivity==UserActivityPolicy::Pause && now-lastActivity<std::chrono::milliseconds(500)) {
            pumpMessages(); timer.sleepMs(8.0); continue;
        }
        activeTime+=delta;
        for (auto& track : tracks) if (!track->finished && !track->waiting) track->time+=delta;
        // 一帧内按逻辑到期时间排序；同刻按 mice 顺序。等待中的轨本帧最多尝试一次。
        std::vector<bool> blocked(tracks.size(),false);
        while (true) {
            std::size_t selected=tracks.size();
            double earliest=1e100;
            for (std::size_t i=0;i<tracks.size();++i) {
                const auto& track=*tracks[i];
                if (track.finished || blocked[i] || track.next>=track.timeline.actions().size()) continue;
                const auto& action=track.timeline.actions()[track.next];
                if (action.atMs>track.time) continue;
                const double due=activeTime-(track.time-action.atMs);
                if (due<earliest) { earliest=due; selected=i; }
            }
            if (selected==tracks.size()) break;
            auto& track=*tracks[selected];
            const Action& action=track.timeline.actions()[track.next];
            bool available=true;
            // 释放不因真实鼠标避让而延迟；等待不阻塞其他轨。
            if (script.options.avoidUserCursor && !isRelease(action) && now-lastActivity<std::chrono::milliseconds(500)) {
                const POINT cursor=cursorPosition();
                available=std::hypot(static_cast<double>(cursor.x)-action.x,static_cast<double>(cursor.y)-action.y)>=script.options.conflictRadius;
            }
            std::string resource;
            if (!track.backend->inputResource(action.x,action.y,isKey(action),action.target,resource,error)) { result=3; break; }
            if (!track.resource.empty() && resource!=track.resource) { error="持键事务不能切换目标资源；请先松开全部按键"; result=3; break; }
            if (available) available=arbiter.acquire(selected,resource);
            else if (track.held.empty()) arbiter.release(selected);
            if (!available) {
                if (!track.waiting) {
                    track.waiting=true; track.waitStart=activeTime;
                    std::printf("== 鼠标 %s 等待输入资源\n",track.script->id.c_str());
                }
                track.time=action.atMs;
                    track.waitMs += delta;
                blocked[selected]=true;
                if (activeTime-track.waitStart>=script.options.conflictTimeoutMs) { error="鼠标 "+track.script->id+" 冲突等待超时"; result=3; break; }
                continue;
            }
            if (track.waiting) std::printf("== 鼠标 %s 恢复\n",track.script->id.c_str());
            track.waiting=false;
            if (options.render) {
                if (merged) track.pendingPresent=true;
                else {
                    SceneBounds bounds;
                    if (!draw(track,action.atMs,screen,true,bounds,error)) { result=3; break; }
                }
            }
            if (!dispatch(track,action,error) || (isKey(action) && !updateKeys())) {
                error="鼠标 "+track.script->id+" 步骤 "+std::to_string(action.stepIndex+1)+"："+error; result=3; break;
            }
            ++track.next;
            if (track.held.empty()) { arbiter.release(selected); track.resource.clear(); }
            else track.resource=resource;
        }
        if (result) break;
        bool done=true;
        bool prepared=false;
        for (std::size_t i=0;i<tracks.size();++i) {
            auto& track=tracks[i];
            if (track->finished) continue;
            const double end=track->timeline.visualDurationMs()+(swarm ? 0 : 250);
            const bool complete=track->next==track->timeline.actions().size() && track->held.empty() && track->time>=end;
            if (complete) {
                // 轨道结束或复用：把旧光标和轨迹的矩形记下来交给合成层，与下一帧的绘制一起提交。
                arbiter.release(i);
                if (merged && options.render) {
                    for (auto& visual : track->visuals) if (visual->shown) mergedErase.push_back(visual->lastBounds);
                }
                if (swarm && pending<jobs.size()) {
                    auto next=prepare(pending++,&track->visuals);
                    prepared=true;
                    if (!next) { result=prepareResult; break; }
                    track=std::move(next);
                    excludeOverlays();
                } else {
                    track->finished=true;
                    for (auto& visual : track->visuals) if (visual->overlay) ShowWindow(visual->overlay->hwnd(),SW_HIDE);
                }
                done=false;
                continue;
            }
            done=false;
            if (!merged && options.render &&
                (track->pendingPresent || track->time-track->lastRenderMs>=1000.0/60.0)) {
                SceneBounds bounds;
                if (!draw(*track,track->time,screen,true,bounds,error)) { result=3; break; }
                track->pendingPresent=false;
            }
        }
        double presentCadenceMs=1000.0/60.0;
        if (merged && options.render) {
            // 活动光标超过 8 个时把整屏节拍降到 30fps：所有光标仍在同一帧里一起重画，
            // 不做“这一帧画一半、下一帧画另一半”，否则被跳过的光标会留下空洞和闪烁。
            std::size_t activeVisuals=0;
            for (const auto& track : tracks) for (const auto& visual : track->visuals)
                if (visual->identity) ++activeVisuals;
            const bool stagger = !envFlag(L"GSIM_NO_STAGGER") && activeVisuals>8;
            presentCadenceMs = stagger ? 1000.0/30.0 : 1000.0/60.0;
            bool force=!mergedErase.empty();
            for (const auto& track : tracks) force = force || (!track->finished && track->pendingPresent);
            const bool due=activeTime-mergedLastPresentMs>=presentCadenceMs;
            long long frames=0;
            double totalMs=0;
            if (!presentMerged(compositor,tracks,screen,mergedErase,force,due,frames,totalMs,error)) { result=3; break; }
            mergedFrames+=frames;
            mergedMs+=totalMs;
            if (frames) mergedLastPresentMs=activeTime;
        }
        if (options.render && !automationNoticePresented && !automationNotice.present(screen)) { result=4; error="提交自动化提示层失败"; break; }
        automationNoticePresented = automationNoticePresented || options.render;
        if (result || done) break;
        // 同步解析目标和创建资源的时间不属于任务执行；保持全部按住动作的实际时长。
        if (prepared) previous=Clock::now();
        pumpMessages();
        double nextDueMs=16.7;
        for (const auto& track : tracks) {
            if (track->finished) continue;
            if (track->next < track->timeline.actions().size()) {
                nextDueMs=std::min(nextDueMs, std::max(0.5,
                    track->timeline.actions()[track->next].atMs-track->time));
            }
            if (merged) {
                nextDueMs=std::min(nextDueMs, std::max(0.5,presentCadenceMs-(activeTime-mergedLastPresentMs)));
            } else {
                const double sinceRender = track->time - track->lastRenderMs;
                nextDueMs=std::min(nextDueMs, std::max(0.5,16.7-sinceRender));
            }
        }
        timer.sleepMs(std::clamp(nextDueMs,1.0,8.0));
    }
    if (result==3) std::fprintf(stderr,"错误：%s\n",error.c_str());
    for (auto it=tracks.rbegin();it!=tracks.rend();++it) if (!(*it)->release() && result==0) result=3;
    if (showKeys) keyOverlay.update({},error);
    automationNotice.hide();
    compositor.hide();
    if (result==130) std::puts("已取消，已尝试释放各鼠标持有的输入。");
    else if (!result) std::printf("== 完成：%zu 只鼠标\n",jobs.size());
    if (options.profile) {
        long long renders=0,presents=0; double renderMs=0,waitMs=0;
        for (const auto& track : tracks) { renders+=track->renderCount; presents+=track->presentCount; renderMs+=track->renderMs; waitMs+=track->waitMs; }
        if (merged) presents=mergedFrames;
        std::printf("== 性能：轨道=%zu 绘制=%lld 提交=%lld 绘制耗时=%.1fms 输入等待=%.1fms\n",tracks.size(),renders,presents,renderMs,waitMs);
        if (merged) {
            long long brushBuilds=0;
            for (const auto& track : tracks) for (const auto& visual : track->visuals) brushBuilds+=visual->renderer.brushBuilds();
            std::printf("== 合成：合并模式 帧=%lld 平均=%.3fms 重建画刷=%lld\n",
                        mergedFrames, mergedFrames? mergedMs/mergedFrames : 0.0, brushBuilds);
        }
    }
    return result;
}
