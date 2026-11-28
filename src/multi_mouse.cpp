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
#include <thread>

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

struct CursorVisual {
    Canvas canvas;
    Renderer renderer;
    LayeredWindow overlay;
    std::optional<std::size_t> identity;
};

struct Track {
    const Script* script=nullptr;
    Timeline timeline;
    std::unique_ptr<Backend> backend;
    std::vector<std::unique_ptr<CursorVisual>> visuals;
    std::size_t next=0;
    double time=0;
    bool waiting=false;
    double waitStart=0;
    std::string resource;
    std::vector<Action> held;
    int x=0, y=0;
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
        case ActionKind::Move: ok=backend.move(a.x,a.y,a.buttonsMask,error); break;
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

bool draw(Track& track, double time, const ScreenMetrics& screen, bool present,
          SceneBounds& bounds, std::string& error) {
    const auto& paths=track.timeline.cursors();
    for (std::size_t slot=0;slot<track.visuals.size();++slot) {
        auto& visual=*track.visuals[slot];
        std::optional<std::size_t> identity;
        for (std::size_t i=0;i<paths.size();++i)
            if (paths[i].slot==slot && paths[i].visibleAt(time)) { identity=i; break; }
        if (!identity) {
            if (present) ShowWindow(visual.overlay.hwnd(),SW_HIDE);
            visual.identity.reset();
            continue;
        }
        if (visual.identity!=identity) visual.renderer.resetTrail();
        visual.identity=identity;
        std::vector<const Ripple*> ripples;
        track.timeline.collectCursorRipples(*identity,time,ripples);
        if (!visual.renderer.render(visual.canvas.dc(),track.timeline.cursorFrameAt(*identity,time),time,ripples,screen,bounds,error)) return false;
        if (present && !visual.overlay.present(bounds.x,bounds.y,visual.renderer.canvasSize(),visual.renderer.canvasSize(),visual.canvas.bits())) {
            error="提交鼠标覆盖层失败（错误码 "+std::to_string(GetLastError())+"）"; return false;
        }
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
        const double at=std::min(duration*0.5,track->timeline.durationMs());
        for (double t=0;t<at;t+=1000.0/60.0) if (!draw(*track,t,screen,false,bounds,error)) return false;
        if (!draw(*track,at,screen,false,bounds,error)) return false;
        for (auto& visual : track->visuals) {
            if (!visual->identity) continue;
            // 每个窗口有独立场景边界；重新提交同刻画面取得其位置。
            std::vector<const Ripple*> ripples;
            track->timeline.collectCursorRipples(*visual->identity,at,ripples);
            if (!visual->renderer.render(visual->canvas.dc(),track->timeline.cursorFrameAt(*visual->identity,at),at,ripples,screen,bounds,error)) return false;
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
    std::vector<std::unique_ptr<Track>> tracks;
    double duration=0;
    bool showKeys=false;
    for (const auto& mouse : script.mice) {
        auto track=std::make_unique<Track>();
        track->script=&mouse;
        const bool hasTargets=std::any_of(mouse.steps.begin(),mouse.steps.end(),[](const Step& step){return step.target.has_value();});
        const bool needBackend=options.snapshot.empty() && (!options.dryRun || hasTargets);
        // 快照的元素位置仍需解析，但绝不注入。
        if (needBackend || hasTargets) {
            track->backend=createBackend(chooseBackend(mouse),mouse.options,error);
            if (!track->backend) { std::fprintf(stderr,"错误：鼠标 %s：%s\n",mouse.id.c_str(),error.c_str()); return 4; }
            track->backend->setKeyboardWindow(mouse.options.keyboardWindow);
        }
        std::map<int,PointI> targetPoints;
        for (std::size_t i=0;i<mouse.steps.size();++i) if (mouse.steps[i].target) {
            PointI point;
            if (!track->backend->resolveTarget(*mouse.steps[i].target,point,error)) {
                std::fprintf(stderr,"错误：鼠标 %s 步骤 %zu：%s\n",mouse.id.c_str(),i+1,error.c_str()); return 3;
            }
            targetPoints[static_cast<int>(i)]=point;
        }
        const PointI start=mouse.start.value_or(PointI{screen.x+screen.width/2,screen.y+screen.height/2});
        track->x=start.x; track->y=start.y;
        if (!track->timeline.build(mouse,start.x,start.y,targetPoints,error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 2; }
        duration=std::max(duration,track->timeline.durationMs());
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
        showKeys=showKeys || (mouse.options.showKeys && std::any_of(track->timeline.actions().begin(),track->timeline.actions().end(),[](const Action& a){return a.kind==ActionKind::KeyDown;}));
        if (!options.dryRun && (options.render || !options.snapshot.empty())) {
            std::size_t count=1;
            for (const auto& path : track->timeline.cursors()) count=std::max(count,path.slot+1);
            for (std::size_t slot=0;slot<count;++slot) {
                auto visual=std::make_unique<CursorVisual>();
                if (!visual->renderer.initialize(svg,mouse.options,error) ||
                    !visual->canvas.create(visual->renderer.canvasSize(),visual->renderer.canvasSize(),error)) {
                    std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4;
                }
                visual->renderer.attachCanvas(visual->canvas.dc(),visual->canvas.bits());
                if (options.render && options.snapshot.empty() && !visual->overlay.create(visual->renderer.canvasSize(),visual->renderer.canvasSize(),utf8ToWide("GSimmouse 鼠标 "+mouse.id+" 槽 "+std::to_string(slot)),error)) {
                    std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4;
                }
                if (visual->overlay.hwnd()) ShowWindow(visual->overlay.hwnd(),SW_HIDE);
                track->visuals.push_back(std::move(visual));
            }
        }
        tracks.push_back(std::move(track));
    }
    if (options.dryRun) { std::puts("演练完成：多轨计划未产生输入，实际冲突在运行时仲裁。"); return 0; }
    if (!options.snapshot.empty()) {
        if (!snapshot(tracks,screen,options.snapshot,duration,error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
        std::printf("== 多鼠标快照已写入：%s\n",options.snapshot.c_str()); return 0;
    }
    KeyOverlay keyOverlay;
    showKeys=showKeys && options.render;
    if (showKeys && !keyOverlay.initialize(error)) { std::fprintf(stderr,"错误：%s\n",error.c_str()); return 4; }
    for (auto& track : tracks) {
        for (const auto& other : tracks) for (const auto& visual : other->visuals) track->backend->excludeWindow(visual->overlay.hwnd());
        track->backend->excludeWindow(keyOverlay.hwnd());
    }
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
    auto previous=start, lastActivity=start-std::chrono::seconds(10);
    unsigned lastTick=lastInputTick();
    double activeTime=0;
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
            pumpMessages(); std::this_thread::sleep_for(std::chrono::milliseconds(8)); continue;
        }
        activeTime+=delta;
        for (auto& track : tracks) if (!track->waiting) track->time+=delta;
        // 一帧内按逻辑到期时间排序；同刻按 mice 顺序。等待中的轨本帧最多尝试一次。
        std::vector<bool> blocked(tracks.size(),false);
        while (true) {
            std::size_t selected=tracks.size();
            double earliest=1e100;
            for (std::size_t i=0;i<tracks.size();++i) {
                const auto& track=*tracks[i];
                if (blocked[i] || track.next>=track.timeline.actions().size()) continue;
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
                blocked[selected]=true;
                if (activeTime-track.waitStart>=script.options.conflictTimeoutMs) { error="鼠标 "+track.script->id+" 冲突等待超时"; result=3; break; }
                continue;
            }
            if (track.waiting) std::printf("== 鼠标 %s 恢复\n",track.script->id.c_str());
            track.waiting=false;
            if (options.render) {
                SceneBounds bounds;
                if (!draw(track,action.atMs,screen,true,bounds,error)) { result=3; break; }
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
        for (auto& track : tracks) {
            done=done && track->next==track->timeline.actions().size() && track->time>=track->timeline.durationMs()+250;
            if (options.render) {
                SceneBounds bounds;
                if (!draw(*track,std::min(track->time,track->timeline.durationMs()),screen,true,bounds,error)) { result=3; break; }
            }
        }
        if (result || done) break;
        pumpMessages();
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    if (result==3) std::fprintf(stderr,"错误：%s\n",error.c_str());
    for (auto it=tracks.rbegin();it!=tracks.rend();++it) if (!(*it)->release() && result==0) result=3;
    if (showKeys) keyOverlay.update({},error);
    if (result==130) std::puts("已取消，已尝试释放各鼠标持有的输入。");
    else if (!result) std::printf("== 完成：%zu 只鼠标\n",tracks.size());
    return result;
}
