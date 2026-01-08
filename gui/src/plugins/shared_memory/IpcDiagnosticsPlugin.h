/**
 * IpcDiagnosticsPlugin - IPC 诊断与监控插件
 * 
 * 显示 IPC 连接健康状态、Watchdog 统计信息
 * 支持手动触发软重启和重连
 * 
 * 这是共享内存后端专用插件
 */

#ifndef CRUST_GUI_IPC_DIAGNOSTICS_PLUGIN_H
#define CRUST_GUI_IPC_DIAGNOSTICS_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include <ipc/IpcWatchdog.h>
#include <chrono>

namespace crust {
namespace gui {

// 前向声明
class SharedMemoryBackend;

/**
 * IpcDiagnosticsPlugin - IPC 诊断插件
 * 
 * 功能:
 * - 显示 IPC 健康状态 (HEALTHY/DEGRADED/CORRUPTED/DISCONNECTED)
 * - 显示 Watchdog 统计信息 (检查次数、失败次数、软重启次数)
 * - 显示 RingBuffer 指针状态
 * - 提供手动恢复按钮
 */
class IpcDiagnosticsPlugin : public IGuiPlugin {
public:
    explicit IpcDiagnosticsPlugin(SharedMemoryBackend* backend = nullptr);
    ~IpcDiagnosticsPlugin() override = default;
    
    // ========================================================================
    // IGuiPlugin 接口
    // ========================================================================
    
    PluginInfo getInfo() const override {
        return PluginInfo{
            "IPC Diagnostics",  // name
            "ipc_diagnostics",  // id
            "Connection",       // category
            "1.0.0",           // version
            visible_           // isVisible
        };
    }
    
    void initialize(IVoxelSource* source) override;
    void shutdown() override;
    void render(float deltaTime) override;
    
    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }
    
    // ========================================================================
    // 后端设置
    // ========================================================================
    
    /**
     * 设置共享内存后端
     * 必须设置才能显示诊断信息
     */
    void setBackend(SharedMemoryBackend* backend) { backend_ = backend; }

private:
    void renderHealthStatus();
    void renderDiagnostics();
    void renderRecoveryControls();
    void renderHeaderInfo();
    
    const char* getHealthStatusColor(ipc::IpcHealthStatus status);
    
    SharedMemoryBackend* backend_ = nullptr;
    bool visible_ = true;
    
    // 状态变化时间
    ipc::IpcHealthStatus lastStatus_ = ipc::IpcHealthStatus::DISCONNECTED;
    std::chrono::steady_clock::time_point lastStatusChangeTime_;
    
    // 恢复操作状态
    bool isRecovering_ = false;
    std::string lastRecoveryResult_;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_IPC_DIAGNOSTICS_PLUGIN_H
