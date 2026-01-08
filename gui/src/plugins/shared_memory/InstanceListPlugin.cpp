/**
 * InstanceListPlugin 实现
 */

#include "InstanceListPlugin.h"
#include <imgui.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust {
namespace gui {

// 从 SharedRegistry.h 复制必要的定义
namespace {
    constexpr uint32_t REGISTRY_MAGIC = 0x43525247;
    constexpr size_t MAX_REGISTERED_WORLDS = 64;
    constexpr size_t MAX_SHARED_NAME_LEN = 48;
    
#ifdef _WIN32
    constexpr const char* REGISTRY_NAME = "Local\\crust_registry";
#else
    constexpr const char* REGISTRY_NAME = "/crust_registry";
#endif

    struct alignas(64) WorldEntryRaw {
        uint32_t processId;
        int32_t worldId;
        char sharedMemoryName[MAX_SHARED_NAME_LEN];
        uint32_t flags;
        uint32_t reserved;
    };
    
    struct RegistryHeaderRaw {
        uint32_t magic;
        uint32_t version;
        uint32_t worldCount;
        uint32_t ownerPid;
        uint64_t creationTime;
        char padding[256 - 24];
    };
    
    struct SharedRegistryRaw {
        RegistryHeaderRaw header;
        WorldEntryRaw worlds[MAX_REGISTERED_WORLDS];
    };
}

void InstanceListPlugin::refreshInstances() {
    instances_.clear();
    
#ifdef _WIN32
    // 打开注册表共享内存
    HANDLE hMapFile = OpenFileMappingA(
        FILE_MAP_READ,
        FALSE,
        REGISTRY_NAME
    );
    
    if (!hMapFile) {
        return;  // 注册表不存在
    }
    
    // 映射视图
    void* pBuf = MapViewOfFile(
        hMapFile,
        FILE_MAP_READ,
        0, 0, 0
    );
    
    if (!pBuf) {
        CloseHandle(hMapFile);
        return;
    }
    
    // 读取注册表
    auto* registry = static_cast<const SharedRegistryRaw*>(pBuf);
    
    if (registry->header.magic == REGISTRY_MAGIC) {
        for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
            const auto& entry = registry->worlds[i];
            
            // 检查槽位是否被占用
            if (entry.processId != 0) {
                InstanceInfo info;
                info.worldId = entry.worldId;
                info.processId = entry.processId;
                info.sharedMemoryName = entry.sharedMemoryName;
                info.isClient = (entry.flags & 1) != 0;
                
                // 检查进程是否还活着
                HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                              FALSE, entry.processId);
                if (hProcess) {
                    DWORD exitCode = 0;
                    GetExitCodeProcess(hProcess, &exitCode);
                    info.isConnected = (exitCode == STILL_ACTIVE);
                    CloseHandle(hProcess);
                } else {
                    info.isConnected = false;
                }
                
                instances_.push_back(info);
            }
        }
    }
    
    UnmapViewOfFile(pBuf);
    CloseHandle(hMapFile);
    
#else
    // Unix 实现
    int fd = shm_open(REGISTRY_NAME, O_RDONLY, 0666);
    if (fd == -1) {
        return;
    }
    
    void* pBuf = mmap(nullptr, sizeof(SharedRegistryRaw),
                      PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    
    if (pBuf == MAP_FAILED) {
        return;
    }
    
    auto* registry = static_cast<const SharedRegistryRaw*>(pBuf);
    
    if (registry->header.magic == REGISTRY_MAGIC) {
        for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
            const auto& entry = registry->worlds[i];
            
            if (entry.processId != 0) {
                InstanceInfo info;
                info.worldId = entry.worldId;
                info.processId = entry.processId;
                info.sharedMemoryName = entry.sharedMemoryName;
                info.isClient = (entry.flags & 1) != 0;
                
                // 检查进程是否存在 (通过 kill(pid, 0))
                info.isConnected = (kill(entry.processId, 0) == 0);
                
                instances_.push_back(info);
            }
        }
    }
    
    munmap(pBuf, sizeof(SharedRegistryRaw));
#endif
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
    ImGui::Text("%zu instances found", instances_.size());
    
    ImGui::Separator();
    
    // 实例列表
    if (instances_.empty()) {
        ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), 
                           "No Minecraft instances detected.");
        ImGui::TextWrapped("Make sure a Minecraft instance with Crust mod is running.");
    } else {
        // 表格显示
        if (ImGui::BeginTable("instances", 4, 
                              ImGuiTableFlags_Borders | 
                              ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_Resizable)) {
            
            ImGui::TableSetupColumn("World ID", ImGuiTableColumnFlags_WidthFixed, 80);
            ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 80);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 80);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            
            for (const auto& inst : instances_) {
                ImGui::TableNextRow();
                
                // 检查是否是当前活动世界
                bool isCurrentlyActive = false;
                if (source_) {
                    isCurrentlyActive = (inst.worldId == source_->getActiveWorld());
                }
                
                // 选中高亮
                bool isSelected = (inst.worldId == selectedWorldId_);
                
                ImGui::TableNextColumn();
                
                // 构建显示文本（当前活动的加星号）
                char label[64];
                if (isCurrentlyActive) {
                    snprintf(label, sizeof(label), "* %d", inst.worldId);
                } else {
                    snprintf(label, sizeof(label), "%d", inst.worldId);
                }
                
                if (ImGui::Selectable(label, isSelected, ImGuiSelectableFlags_SpanAllColumns)) {
                    selectedWorldId_ = inst.worldId;
                }
                
                ImGui::TableNextColumn();
                ImGui::Text("%u", inst.processId);
                
                ImGui::TableNextColumn();
                ImGui::Text("%s", inst.isClient ? "Client" : "Server");
                
                ImGui::TableNextColumn();
                if (isCurrentlyActive) {
                    ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.3f, 1.0f), "Current");
                } else if (inst.isConnected) {
                    ImGui::TextColored(ImVec4(0.0f, 0.8f, 0.0f, 1.0f), "Active");
                } else {
                    ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Stale");
                }
            }
            
            ImGui::EndTable();
        }
    }
    
    // 选中实例的详情
    if (selectedWorldId_ != -1) {
        ImGui::Separator();
        ImGui::Text("Selected: World %d", selectedWorldId_);
        
        // 查找选中实例
        for (const auto& inst : instances_) {
            if (inst.worldId == selectedWorldId_) {
                ImGui::Text("Shared Memory: %s", inst.sharedMemoryName.c_str());
                
                // 检查是否是当前活动的世界
                bool isCurrentlyActive = false;
                if (source_) {
                    isCurrentlyActive = (inst.worldId == source_->getActiveWorld());
                }
                
                if (isCurrentlyActive) {
                    ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Currently Active");
                    ImGui::TextWrapped("Select another instance from the list above to switch.");
                } else {
                    if (inst.isConnected) {
                        if (ImGui::Button("Switch to This Instance")) {
                            if (source_) {
                                if (source_->connectToInstance(inst.sharedMemoryName.c_str())) {
                                    // 切换成功，设置活动世界
                                    source_->setActiveWorld(inst.worldId);
                                } else {
                                    // 切换失败 - 可以显示错误提示
                                }
                            }
                        }
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Instance not available (process ended)");
                    }
                }
                break;
            }
        }
    } else {
        ImGui::Separator();
        ImGui::TextDisabled("Click on an instance above to select it.");
    }
    
    ImGui::End();
}

} // namespace gui
} // namespace crust
