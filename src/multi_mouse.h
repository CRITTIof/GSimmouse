#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <string>
#include "script.h"

// 一次运行内的输入仲裁。持有者可继续原事务，其他请求按到达顺序等待。
class InputArbiter {
public:
    bool acquire(std::size_t mouse, const std::string& resource);
    void release(std::size_t mouse);
private:
    struct Slot { std::optional<std::size_t> owner; std::deque<std::size_t> waiting; };
    std::map<std::string, Slot> slots_;
};

struct MultiMouseRunOptions {
    bool dryRun = false;
    bool render = true;
    int cancelAfterMs = -1;
    std::string snapshot;
    bool profile = false;
};

struct SwarmFlight { PointI entry, exit; };
SwarmFlight swarmFlight(const ScreenMetrics& screen, unsigned seed, std::size_t task);

int runMultiMouse(const Script& script, const MultiMouseRunOptions& options,
                  const std::atomic<bool>& cancelRequested, const std::string& svgPath);
