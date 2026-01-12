/**
 * InstanceListPlugin 实现 (v2)
 * 
 * 使用 ProcessRegistryClient 实现两级结构：进程 -> 世界
 */

#include "InstanceListPlugin.h"
#include "../backends/shared_memory/SharedMemoryBackend.h"
#include <imgui.h>
#include <cstdio>

namespace crust {
namespace gui {

void InstanceListPlugin::refreshInstances() {
    // 打开或刷新注册表
    if (!registry_.isOpen()) {
        registry_.open();
    }
    
    // 获取所有注册的进程（不检测心跳，只要共享内存存在就显示）
    processes_ = registry_.getActiveProcesses(true, 0);
    
    // 确保展开状态向量大小匹配
    if (expandedProcesses_.size() != processes_.size()) {
        expandedProcesses_.resize(processes_.size(), true);  // 默认展开
    }
}

void InstanceListPlugin::render(float deltaTime) {
    if (!visible_) return;
    
    // 定时刷新
    refreshTimer_ += deltaTime;
    if (refreshTimer_ >= REFRESH_INTERVAL) {
        refreshTimer_ = 0.0f;
        refreshInstances();
    }
    
    // 渲染窗口
    ImGui::Begin("Instances", &visible_);
    
    // 工具栏
    if (ImGui::Button("Refresh")) {
        refreshInstances();
    }
    ImGui::SameLine();
    
    size_t totalWorlds = 0;
    for (const auto& proc : processes_) {
        totalWorlds += proc.worlds.size();
    }
    ImGui::Text("%zu processes, %zu worlds", processes_.size(), totalWorlds);
    
    ImGui::Separator();
    
    // 渲染进程树
    renderProcessTree();
    
    ImGui::End();
}

void InstanceListPlugin::renderProcessTree() {
    // 显示注册表连接状态
    if (!registry_.isOpen()) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.0f, 1.0f), 
                           "ProcessRegistry not open (no game running?)");
        if (ImGui::Button("Retry Open")) {
            registry_.open();
        }
        return;
    }
    
    if (processes_.empty()) {
        ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), 
                           "No active Minecraft instances.");
        ImGui::TextWrapped("Make sure a Minecraft instance with Crust mod is running.");
        return;
    }
    
    // 遍历所有进程
    for (size_t i = 0; i < processes_.size(); ++i) {
        const auto& proc = processes_[i];
        
        // 进程节点
        char procLabel[128];
        snprintf(procLabel, sizeof(procLabel), "Process %u (%zu worlds)###proc%zu",
                 proc.pid, proc.worlds.size(), i);
        
        bool procSelected = (proc.pid == selectedPid_ && selectedWorldId_ == -1);
        
        // 展开/折叠状态
        ImGuiTreeNodeFlags nodeFlags = ImGuiTreeNodeFlags_OpenOnArrow | 
                                       ImGuiTreeNodeFlags_SpanAvailWidth;
        if (procSelected) {
            nodeFlags |= ImGuiTreeNodeFlags_Selected;
        }
        if (expandedProcesses_[i]) {
            ImGui::SetNextItemOpen(true, ImGuiCond_Once);
        }
        
        bool nodeOpen = ImGui::TreeNodeEx(procLabel, nodeFlags);
        
        // 进程节点点击
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            selectedPid_ = proc.pid;
            selectedWorldId_ = -1;
        }
        
        // 进程状态指示
        ImGui::SameLine();
        if (proc.isAlive()) {
            ImGui::TextColored(ImVec4(0.0f, 0.8f, 0.0f, 1.0f), "[Active]");
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "[Stale]");
        }
        
        if (nodeOpen) {
            expandedProcesses_[i] = true;
            
            // 进程详情
            ImGui::Indent();
            ImGui::TextDisabled("IPC: %s", proc.ipcChannelName.c_str());
            if (!proc.blockRegistryName.empty()) {
                ImGui::TextDisabled("BlockReg: %s", proc.blockRegistryName.c_str());
            }
            ImGui::Unindent();
            
            // 世界列表
            for (const auto& world : proc.worlds) {
                char worldLabel[256];
                snprintf(worldLabel, sizeof(worldLabel), "    World %d: %s",
                         world.worldId, world.worldName.c_str());
                
                bool worldSelected = (proc.pid == selectedPid_ && 
                                      world.worldId == selectedWorldId_);
                
                // 检查是否是当前活动世界
                bool isCurrentlyActive = false;
                if (source_) {
                    isCurrentlyActive = (world.worldId == source_->getActiveWorld());
                }
                
                // 使用 Selectable 替代 TreeNodeEx，更简洁
                if (ImGui::Selectable(worldLabel, worldSelected)) {
                    selectedPid_ = proc.pid;
                    selectedWorldId_ = world.worldId;
                }
                
                // 活动状态（只在当前活动时显示）
                if (isCurrentlyActive) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.3f, 1.0f), "[Current]");
                }
            }
            
            ImGui::TreePop();
        } else {
            expandedProcesses_[i] = false;
        }
    }
    
    // 选中世界的详情和操作
    renderSelectedDetails();
}

void InstanceListPlugin::renderSelectedDetails() {
    if (selectedPid_ == 0) {
        ImGui::Separator();
        ImGui::TextDisabled("Click on a process or world to select it.");
        return;
    }
    
    // 查找选中的进程
    const ProcessSnapshot* selectedProc = nullptr;
    for (const auto& proc : processes_) {
        if (proc.pid == selectedPid_) {
            selectedProc = &proc;
            break;
        }
    }
    
    if (!selectedProc) {
        return;
    }
    
    ImGui::Separator();
    
    if (selectedWorldId_ == -1) {
        // 选中了进程
        ImGui::Text("Selected Process: %u", selectedPid_);
        ImGui::Text("IPC Channel: %s", selectedProc->ipcChannelName.c_str());
        if (!selectedProc->blockRegistryName.empty()) {
            ImGui::Text("Block Registry: %s", selectedProc->blockRegistryName.c_str());
        }
        ImGui::Text("Worlds: %zu", selectedProc->worlds.size());
    } else {
        // 选中了世界
        const WorldSnapshot* selectedWorld = nullptr;
        for (const auto& world : selectedProc->worlds) {
            if (world.worldId == selectedWorldId_) {
                selectedWorld = &world;
                break;
            }
        }
        
        if (!selectedWorld) {
            return;
        }
        
        ImGui::Text("Selected: %s (World %d)", selectedWorld->worldName.c_str(), 
                    selectedWorld->worldId);
        ImGui::Text("Process: %u", selectedPid_);
        ImGui::Text("Shared Memory: %s", selectedWorld->sharedMemoryName.c_str());
        ImGui::Text("Sections: %u, Columns: %u", 
                    selectedWorld->sectionCount, selectedWorld->columnCount);
        
        // 检查是否是当前活动世界
        bool isCurrentlyActive = false;
        if (source_) {
            isCurrentlyActive = (selectedWorld->worldId == source_->getActiveWorld());
        }
        
        if (isCurrentlyActive) {
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Currently Active");
        } else if (selectedProc->isAlive()) {
            if (ImGui::Button("Connect to This World")) {
                connectToWorld(*selectedProc, *selectedWorld);
            }
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), 
                               "Process not available (ended)");
        }
    }
}

void InstanceListPlugin::connectToWorld(const ProcessSnapshot& proc, 
                                        const WorldSnapshot& world) {
    if (!source_) return;
    
    // 获取 SharedMemoryBackend 以便调用 connectToIpcChannel
    auto* shmBackend = dynamic_cast<SharedMemoryBackend*>(source_);
    
    // 1. 连接到世界的共享内存
    if (!source_->connectToInstance(world.sharedMemoryName.c_str())) {
        // TODO: 显示错误
        return;
    }
    
    // 2. 连接到进程的 IPC 通道
    if (shmBackend && !proc.ipcChannelName.empty()) {
        shmBackend->connectToIpcChannel(proc.ipcChannelName.c_str());
    }
    
    // 3. 连接到进程的 Block Registry
    if (shmBackend && !proc.blockRegistryName.empty()) {
        shmBackend->connectToBlockRegistry(proc.blockRegistryName.c_str());
    }
    
    // 4. 设置活动世界
    source_->setActiveWorld(world.worldId);
}

} // namespace gui
} // namespace crust
