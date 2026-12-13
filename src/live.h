//! 实时模式：stdin 逐行接收单步命令，串行排队并即时执行。
//!
//! 每条命令只描述一步动作（或一次 wait），由主线程按到达顺序执行；
//! 所有输入注入都在本进程内完成，渲染与批量模式共用同一套 Timeline/Renderer。

#pragma once

#include <atomic>
#include <string>

#include "script.h"

/// 实时会话自身的运行选项（与脚本里的 Options 区分）。
struct LiveOptions {
    bool render = true;          // --no-render 关闭全部绘制
    bool allowPhysical = false;  // --allow-physical 才允许 physical 后端
    int idleTimeoutMs = 0;       // 0 = 不因空闲退出
    int targetWaitMs = 500;      // 单次元素定位的等待预算
    int targetTimeoutMs = 2000;  // 单条命令定位的总时限
    bool targetCache = true;     // 重复目标复用上次坐标
};

/// 运行实时会话，返回进程退出码（0/2/3/4/130）。
int runLiveSession(const Options& options, const LiveOptions& live, BackendKind kind,
                   const std::atomic<bool>& cancelRequested);
