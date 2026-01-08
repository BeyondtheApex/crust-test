/**
 * MemoryStatsPlugin - 内存统计插件
 * 
 * 显示内存池使用情况的面板
 * 使用 AsyncIpcService 异步获取统计数据
 * 
 * 这是共享内存后端专用插件
 */

#ifndef CRUST_GUI_MEMORY_STATS_PLUGIN_H
#define CRUST_GUI_MEMORY_STATS_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include "AsyncIpcService.h"
#include <vector>

namespace crust {
namespace gui {

class MemoryStatsPlugin : public IGuiPlugin {
public:
    explicit MemoryStatsPlugin(IVoxelSource* source = nullptr) 
        : source_(source) {}
    ~MemoryStatsPlugin() override = default;
    
    // ========================================================================
    // IGuiPlugin 接口
    // ========================================================================
    
    PluginInfo getInfo() const override {
        return PluginInfo{
            "Memory Stats",     // name
            "memory_stats",     // id
            "Stats",            // category
            "1.0.0",           // version
            visible_           // isVisible
        };
    }
    
    void initialize(IVoxelSource* source) override {
        source_ = source;
    }
    
    void shutdown() override {
        source_ = nullptr;
        asyncIpcService_ = nullptr;
    }
    
    void render(float deltaTime) override;
    
    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }
    
    /** 设置异步IPC服务 */
    void setAsyncIpcService(AsyncIpcService* service) {
        asyncIpcService_ = service;
    }

private:
    IVoxelSource* source_ = nullptr;
    AsyncIpcService* asyncIpcService_ = nullptr;
    bool visible_ = true;
    
    // 更新间隔
    float updateTimer_ = 0.0f;
    static constexpr float UPDATE_INTERVAL = 0.5f;  // 0.5秒请求一次
    
    // 上次看到的更新ID
    uint64_t lastSeenWorldStatsId_ = 0;
    uint64_t lastSeenPoolStatsId_ = 0;
    
    // 缓存的统计数据 (从异步服务复制)
    WorldStats worldStats_;
    std::vector<PoolStats> poolStats_;
    
    // 历史数据 (用于图表)
    static constexpr size_t HISTORY_SIZE = 120;
    std::vector<float> memoryHistory_;
    size_t historyIndex_ = 0;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_MEMORY_STATS_PLUGIN_H
