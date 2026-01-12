/**
 * InstanceListPlugin - 实例列表插件 (v2)
 * 
 * 显示所有运行中的游戏进程及其世界实例
 * 支持两级结构：进程 -> 世界
 */

#ifndef CRUST_GUI_INSTANCE_LIST_PLUGIN_H
#define CRUST_GUI_INSTANCE_LIST_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include "../backends/shared_memory/ProcessRegistryClient.h"
#include <vector>
#include <string>

namespace crust {
namespace gui {

class InstanceListPlugin : public IGuiPlugin {
public:
    explicit InstanceListPlugin(IVoxelSource* source = nullptr) 
        : source_(source) {}
    ~InstanceListPlugin() override = default;
    
    // ========================================================================
    // IGuiPlugin 接口
    // ========================================================================
    
    PluginInfo getInfo() const override {
        return PluginInfo{
            "Instance List",    // name
            "instance_list",    // id
            "Connection",       // category
            "2.0.0",           // version
            visible_           // isVisible
        };
    }
    
    void initialize(IVoxelSource* source) override {
        source_ = source;
        refreshInstances();
    }
    
    void shutdown() override {
        source_ = nullptr;
        registry_.close();
    }
    
    void render(float deltaTime) override;
    
    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }
    
    // 获取选中的进程 PID (0 表示未选中)
    uint32_t getSelectedPid() const { return selectedPid_; }
    
    // 获取选中的世界 ID (-1 表示未选中)
    int32_t getSelectedWorldId() const { return selectedWorldId_; }
    
private:
    void refreshInstances();
    void renderProcessTree();
    void renderSelectedDetails();
    void connectToWorld(const ProcessSnapshot& proc, const WorldSnapshot& world);
    
    IVoxelSource* source_ = nullptr;
    bool visible_ = true;
    
    // 进程注册表客户端
    ProcessRegistryClient registry_;
    
    // 刷新间隔
    float refreshTimer_ = 0.0f;
    static constexpr float REFRESH_INTERVAL = 2.0f;  // 2秒刷新一次
    
    // 进程和世界列表
    std::vector<ProcessSnapshot> processes_;
    uint32_t selectedPid_ = 0;
    int32_t selectedWorldId_ = -1;
    
    // 展开状态
    std::vector<bool> expandedProcesses_;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_INSTANCE_LIST_PLUGIN_H
