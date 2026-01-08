/**
 * IpcDiagnosticsPlugin 实现
 */

#include "IpcDiagnosticsPlugin.h"
#include "shared_memory/SharedMemoryBackend.h"
#include <imgui.h>
#include <cstring>

namespace crust {
namespace gui {

// ============================================================================
// 构造
// ============================================================================

IpcDiagnosticsPlugin::IpcDiagnosticsPlugin(SharedMemoryBackend* backend)
    : backend_(backend)
    , lastStatusChangeTime_(std::chrono::steady_clock::now()) {
}

// ============================================================================
// IGuiPlugin 接口
// ============================================================================

void IpcDiagnosticsPlugin::initialize(IVoxelSource* source) {
    // 尝试将 source 转换为 SharedMemoryBackend
    // 注意: 这需要动态类型检查，简化起见假设 backend_ 已被设置
    (void)source;
}

void IpcDiagnosticsPlugin::shutdown() {
    backend_ = nullptr;
}

void IpcDiagnosticsPlugin::render(float deltaTime) {
    (void)deltaTime;
    
    if (!visible_) return;
    
    ImGui::SetNextWindowSize(ImVec2(400, 350), ImGuiCond_FirstUseEver);
    
    if (ImGui::Begin("IPC Diagnostics", &visible_)) {
        if (!backend_) {
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), 
                              "Backend not connected");
            ImGui::Text("Set SharedMemoryBackend to enable diagnostics.");
        } else {
            renderHealthStatus();
            ImGui::Separator();
            renderDiagnostics();
            ImGui::Separator();
            renderHeaderInfo();
            ImGui::Separator();
            renderRecoveryControls();
        }
    }
    ImGui::End();
}

// ============================================================================
// 渲染组件
// ============================================================================

void IpcDiagnosticsPlugin::renderHealthStatus() {
    if (!backend_) return;
    
    ipc::IpcHealthStatus status = backend_->getIpcHealthStatus();
    
    // 检测状态变化
    if (status != lastStatus_) {
        lastStatus_ = status;
        lastStatusChangeTime_ = std::chrono::steady_clock::now();
    }
    
    // 计算状态持续时间
    auto now = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::seconds>(
        now - lastStatusChangeTime_).count();
    
    ImGui::Text("Health Status:");
    ImGui::SameLine();
    
    const char* statusName = ipc::getHealthStatusName(status);
    const char* color = getHealthStatusColor(status);
    
    // 根据状态显示不同颜色
    ImVec4 statusColor;
    switch (status) {
        case ipc::IpcHealthStatus::HEALTHY:
            statusColor = ImVec4(0.0f, 1.0f, 0.0f, 1.0f);  // 绿色
            break;
        case ipc::IpcHealthStatus::DEGRADED:
            statusColor = ImVec4(1.0f, 1.0f, 0.0f, 1.0f);  // 黄色
            break;
        case ipc::IpcHealthStatus::UNRESPONSIVE:
        case ipc::IpcHealthStatus::RECOVERING:
            statusColor = ImVec4(1.0f, 0.5f, 0.0f, 1.0f);  // 橙色
            break;
        case ipc::IpcHealthStatus::CORRUPTED:
        case ipc::IpcHealthStatus::DISCONNECTED:
        default:
            statusColor = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);  // 红色
            break;
    }
    
    ImGui::TextColored(statusColor, "%s", statusName);
    ImGui::SameLine();
    ImGui::TextDisabled("(%lld s)", static_cast<long long>(duration));
    
    // 健康指示器
    bool healthy = backend_->isIpcHealthy();
    ImGui::Text("IPC Available:");
    ImGui::SameLine();
    if (healthy) {
        ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "YES");
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "NO");
    }
}

void IpcDiagnosticsPlugin::renderDiagnostics() {
    if (!backend_) return;
    
    ipc::IpcDiagnostics diag = backend_->getIpcDiagnostics();
    
    ImGui::Text("Diagnostics:");
    
    ImGui::Columns(2, "diag_columns", false);
    ImGui::SetColumnWidth(0, 150);
    
    ImGui::Text("Total Checks:"); ImGui::NextColumn();
    ImGui::Text("%llu", static_cast<unsigned long long>(diag.totalChecks)); ImGui::NextColumn();
    
    ImGui::Text("Failed Checks:"); ImGui::NextColumn();
    if (diag.failedChecks > 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), "%llu", 
                          static_cast<unsigned long long>(diag.failedChecks));
    } else {
        ImGui::Text("%llu", static_cast<unsigned long long>(diag.failedChecks));
    }
    ImGui::NextColumn();
    
    ImGui::Text("Soft Resets:"); ImGui::NextColumn();
    if (diag.softResets > 0) {
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.0f, 1.0f), "%llu",
                          static_cast<unsigned long long>(diag.softResets));
    } else {
        ImGui::Text("%llu", static_cast<unsigned long long>(diag.softResets));
    }
    ImGui::NextColumn();
    
    ImGui::Text("Reconnects:"); ImGui::NextColumn();
    ImGui::Text("%llu", static_cast<unsigned long long>(diag.reconnects)); ImGui::NextColumn();
    
    ImGui::Columns(1);
    
    // 错误信息
    if (diag.errorCode != 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), 
                          "Last Error [%u]: %s", diag.errorCode, diag.errorMessage);
    }
}

void IpcDiagnosticsPlugin::renderHeaderInfo() {
    if (!backend_) return;
    
    ipc::IpcDiagnostics diag = backend_->getIpcDiagnostics();
    
    ImGui::Text("RingBuffer Pointers:");
    
    ImGui::Columns(2, "ptr_columns", false);
    ImGui::SetColumnWidth(0, 150);
    
    ImGui::Text("Request Head:"); ImGui::NextColumn();
    ImGui::Text("%u", diag.requestHead); ImGui::NextColumn();
    
    ImGui::Text("Request Tail:"); ImGui::NextColumn();
    ImGui::Text("%u", diag.requestTail); ImGui::NextColumn();
    
    ImGui::Text("Response Head:"); ImGui::NextColumn();
    ImGui::Text("%u", diag.responseHead); ImGui::NextColumn();
    
    ImGui::Text("Response Tail:"); ImGui::NextColumn();
    ImGui::Text("%u", diag.responseTail); ImGui::NextColumn();
    
    ImGui::Columns(1);
    
    // Magic/Version 验证
    ImGui::Text("Header Validation:");
    ImGui::SameLine();
    
    bool magicOk = (diag.magic == 0x49504352);  // "IPCR"
    bool versionOk = (diag.version == 1);
    
    if (magicOk && versionOk) {
        ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "OK");
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "INVALID");
        if (!magicOk) {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), 
                              "  Magic: 0x%08X (expected 0x49504352)", diag.magic);
        }
        if (!versionOk) {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                              "  Version: %u (expected 1)", diag.version);
        }
    }
}

void IpcDiagnosticsPlugin::renderRecoveryControls() {
    if (!backend_) return;
    
    ImGui::Text("Recovery Controls:");
    
    bool healthy = backend_->isIpcHealthy();
    
    // 软重启按钮
    if (ImGui::Button("Soft Reset", ImVec2(120, 0))) {
        isRecovering_ = true;
        if (backend_->tryRecoverIpc()) {
            lastRecoveryResult_ = "Soft reset successful";
        } else {
            lastRecoveryResult_ = "Soft reset failed";
        }
        isRecovering_ = false;
    }
    
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text("Reset RingBuffer head/tail pointers.\n"
                    "This will discard any pending requests/responses.");
        ImGui::EndTooltip();
    }
    
    ImGui::SameLine();
    
    // 重连按钮
    if (ImGui::Button("Reconnect", ImVec2(120, 0))) {
        isRecovering_ = true;
        ipc::IpcWatchdog& watchdog = backend_->getWatchdog();
        if (watchdog.triggerReconnect()) {
            lastRecoveryResult_ = "Reconnect successful";
        } else {
            lastRecoveryResult_ = "Reconnect failed";
        }
        isRecovering_ = false;
    }
    
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text("Close and reopen the IPC shared memory connection.\n"
                    "Use when the server has been restarted.");
        ImGui::EndTooltip();
    }
    
    // 显示恢复结果
    if (!lastRecoveryResult_.empty()) {
        bool success = (lastRecoveryResult_.find("successful") != std::string::npos);
        ImVec4 color = success ? ImVec4(0.0f, 1.0f, 0.0f, 1.0f) 
                               : ImVec4(1.0f, 0.5f, 0.0f, 1.0f);
        ImGui::TextColored(color, "%s", lastRecoveryResult_.c_str());
    }
    
    // 自动恢复状态
    ipc::IpcWatchdog& watchdog = backend_->getWatchdog();
    bool monitoring = watchdog.isMonitoring();
    
    ImGui::Text("Auto-recovery:");
    ImGui::SameLine();
    if (monitoring) {
        ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "ENABLED");
    } else {
        ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "DISABLED");
    }
}

const char* IpcDiagnosticsPlugin::getHealthStatusColor(ipc::IpcHealthStatus status) {
    switch (status) {
        case ipc::IpcHealthStatus::HEALTHY:      return "green";
        case ipc::IpcHealthStatus::DEGRADED:     return "yellow";
        case ipc::IpcHealthStatus::UNRESPONSIVE: return "orange";
        case ipc::IpcHealthStatus::CORRUPTED:    return "red";
        case ipc::IpcHealthStatus::DISCONNECTED: return "red";
        case ipc::IpcHealthStatus::RECOVERING:   return "orange";
        default:                                 return "gray";
    }
}

} // namespace gui
} // namespace crust
