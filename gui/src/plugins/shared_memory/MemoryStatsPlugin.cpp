/**
 * MemoryStatsPlugin 实现
 * 使用 AsyncIpcService 异步获取统计数据
 */

#include "MemoryStatsPlugin.h"
#include <imgui.h>

namespace crust {
namespace gui {

void MemoryStatsPlugin::render(float deltaTime) {
    if (!visible_ || !source_) return;
    
    // 定时提交异步请求
    updateTimer_ += deltaTime;
    if (updateTimer_ >= UPDATE_INTERVAL && asyncIpcService_) {
        updateTimer_ = 0.0f;
        asyncIpcService_->requestWorldStats();
        asyncIpcService_->requestPoolStats();
    }
    
    // 从异步服务获取缓存数据 (不阻塞)
    if (asyncIpcService_) {
        if (asyncIpcService_->hasWorldStatsUpdate(lastSeenWorldStatsId_)) {
            const auto& cache = asyncIpcService_->getWorldStatsCache();
            if (cache.valid) {
                worldStats_ = cache.stats;
                lastSeenWorldStatsId_ = asyncIpcService_->getWorldStatsUpdateId();
                
                // 更新历史 (使用共享内存 arena 的使用量)
                if (memoryHistory_.size() < HISTORY_SIZE) {
                    memoryHistory_.resize(HISTORY_SIZE, 0.0f);
                }
                memoryHistory_[historyIndex_] = static_cast<float>(worldStats_.usedMemory) / (1024 * 1024);
                historyIndex_ = (historyIndex_ + 1) % HISTORY_SIZE;
            }
        }
        
        if (asyncIpcService_->hasPoolStatsUpdate(lastSeenPoolStatsId_)) {
            const auto& cache = asyncIpcService_->getPoolStatsCache();
            if (cache.valid) {
                poolStats_ = cache.stats;
                lastSeenPoolStatsId_ = asyncIpcService_->getPoolStatsUpdateId();
            }
        }
    }
    
    // 渲染窗口
    ImGui::Begin("Memory Stats", &visible_);
    
    // 连接状态
    if (source_->isConnected()) {
        ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "● Connected");
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "● Disconnected");
    }
    
    ImGui::Separator();
    
    // 世界统计
    ImGui::Text("World ID: %d", worldStats_.worldId);
    ImGui::Text("Loaded Chunks: %u", worldStats_.loadedChunks);
    ImGui::Text("Loaded Sections: %u", worldStats_.loadedSections);
    
    ImGui::Separator();
    
    // 共享内存概览
    float usedMB = static_cast<float>(worldStats_.usedMemory) / (1024 * 1024);
    float totalMB = static_cast<float>(worldStats_.totalPoolMemory) / (1024 * 1024);
    
    ImGui::Text("Shared Memory: %.2f / %.2f MB", usedMB, totalMB);
    
    if (totalMB > 0) {
        float ratio = usedMB / totalMB;
        ImGui::ProgressBar(ratio, ImVec2(-1, 0));
    }
    
    // 内存历史图表
    if (!memoryHistory_.empty()) {
        ImGui::Text("Shared Memory History (MB)");
        
        // 重新排列数据用于绘图
        std::vector<float> plotData(HISTORY_SIZE);
        for (size_t i = 0; i < HISTORY_SIZE; ++i) {
            plotData[i] = memoryHistory_[(historyIndex_ + i) % HISTORY_SIZE];
        }
        
        ImGui::PlotLines("##memory", plotData.data(), 
                         static_cast<int>(plotData.size()),
                         0, nullptr, 0.0f, totalMB, ImVec2(-1, 80));
    }
    
    ImGui::Separator();
    
    // 内存池详情
    if (ImGui::CollapsingHeader("Pool Details", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginTable("pools", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg);
        
        ImGui::TableSetupColumn("Pool");
        ImGui::TableSetupColumn("Used");
        ImGui::TableSetupColumn("Allocated");
        ImGui::TableSetupColumn("Usage");
        ImGui::TableHeadersRow();
        
        for (const auto& pool : poolStats_) {
            ImGui::TableNextRow();
            
            ImGui::TableNextColumn();
            ImGui::Text("%s", pool.name ? pool.name : "Unknown");
            
            ImGui::TableNextColumn();
            ImGui::Text("%u / %u", pool.usedSlots, pool.allocatedSlots);
            
            ImGui::TableNextColumn();
            ImGui::Text("%.2f MB", static_cast<float>(pool.allocatedBytes) / (1024 * 1024));
            
            ImGui::TableNextColumn();
            if (pool.allocatedSlots > 0) {
                float usage = static_cast<float>(pool.usedSlots) / pool.allocatedSlots;
                ImGui::ProgressBar(usage, ImVec2(-1, 0));
            }
        }
        
        ImGui::EndTable();
    }
    
    ImGui::End();
}

} // namespace gui
} // namespace crust
