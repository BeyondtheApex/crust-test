/**
 * InstanceListPlugin - 实例列表插件
 * 
 * 显示所有已注册的 Minecraft 世界实例
 */

#ifndef CRUST_GUI_INSTANCE_LIST_PLUGIN_H
#define CRUST_GUI_INSTANCE_LIST_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include <vector>
#include <string>

namespace crust {
namespace gui {

/**
 * 世界实例信息
 */
struct InstanceInfo {
    int32_t worldId;
    uint32_t processId;
    std::string sharedMemoryName;
    bool isConnected;
    bool isClient;
};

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
            "1.0.0",           // version
            visible_           // isVisible
        };
    }
    
    void initialize(IVoxelSource* source) override {
        source_ = source;
        refreshInstances();
    }
    
    void shutdown() override {
        source_ = nullptr;
    }
    
    void render(float deltaTime) override;
    
    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }
    
    // 获取选中的实例 ID (-1 表示未选中)
    int32_t getSelectedWorldId() const { return selectedWorldId_; }
    
private:
    void refreshInstances();
    
    IVoxelSource* source_ = nullptr;
    bool visible_ = true;
    
    // 刷新间隔
    float refreshTimer_ = 0.0f;
    static constexpr float REFRESH_INTERVAL = 2.0f;  // 2秒刷新一次
    
    // 实例列表
    std::vector<InstanceInfo> instances_;
    int32_t selectedWorldId_ = -1;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_INSTANCE_LIST_PLUGIN_H
