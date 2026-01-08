/**
 * SectionMarkLayer.cpp - Section 标记图层实现
 */

#include "SectionMarkLayer.h"
#include <algorithm>

namespace crust {
namespace gui {

SectionMarkLayer::SectionMarkLayer() {
    // 默认配置会在 setMarkProvider 时同步
}

void SectionMarkLayer::setMarkProvider(ISectionMarkProvider* provider) {
    provider_ = provider;
    syncConfigs();
}

void SectionMarkLayer::syncConfigs() {
    if (!provider_) {
        markConfigs_.clear();
        return;
    }
    
    const auto& types = provider_->getMarkTypes();
    markConfigs_.resize(types.size());
    
    for (size_t i = 0; i < types.size(); ++i) {
        // 保留用户已设置的配置，只更新新增的
        if (i >= markConfigs_.size() || markConfigs_[i].symbol.empty()) {
            markConfigs_[i].enabled = types[i].enabled;
            markConfigs_[i].color = types[i].color;
            markConfigs_[i].symbol = types[i].symbol;
        }
    }
}

void SectionMarkLayer::render(const MapViewport& viewport, 
                               const MapRenderContext& ctx) {
    if (!enabled_ || !provider_ || !ctx.drawList) return;
    if (!provider_->isAvailable()) return;
    
    // 计算 Section 像素大小 (俯视图中 Section 和 Chunk 大小相同)
    float sectionPixels = static_cast<float>(viewport.zoom * 16.0);
    if (sectionPixels < minSectionPixels_) return;
    
    // 获取可见区域 (sx, sz 与 cx, cz 相同)
    int minSx, minSz, maxSx, maxSz;
    viewport.getVisibleChunkRange(minSx, minSz, maxSx, maxSz);
    
    // 限制渲染数量
    const int MAX_SECTIONS = 4096;
    int count = (maxSx - minSx + 1) * (maxSz - minSz + 1);
    if (count > MAX_SECTIONS) {
        int halfSize = 32;
        int cx = static_cast<int>(viewport.centerX / 16);
        int cz = static_cast<int>(viewport.centerZ / 16);
        minSx = cx - halfSize;
        maxSx = cx + halfSize - 1;
        minSz = cz - halfSize;
        maxSz = cz + halfSize - 1;
    }
    
    // 遍历可见 Section
    for (int sz = minSz; sz <= maxSz; ++sz) {
        for (int sx = minSx; sx <= maxSx; ++sx) {
            uint64_t marks = provider_->getSectionMarks(sx, sectionY_, sz);
            if (marks == 0) continue;
            
            renderSectionMarks(viewport, ctx, sx, sz, marks, sectionPixels);
        }
    }
}

void SectionMarkLayer::renderSectionMarks(const MapViewport& viewport,
                                           const MapRenderContext& ctx,
                                           int sx, int sz, uint64_t marks,
                                           float maxWidth) {
    // Section 左上角屏幕坐标
    ImVec2 pos = viewport.worldToScreen(sx * 16, sz * 16);
    
    // 符号布局参数
    const float MARGIN = 2.0f;
    const float SYMBOL_WIDTH = 10.0f;
    const float SYMBOL_HEIGHT = 12.0f;
    
    float availableWidth = maxWidth - MARGIN * 2;
    int maxSymbolsPerRow = static_cast<int>(availableWidth / SYMBOL_WIDTH);
    if (maxSymbolsPerRow < 1) maxSymbolsPerRow = 1;
    
    float offsetX = MARGIN;
    float offsetY = MARGIN;
    int symbolCount = 0;
    
    const auto& types = provider_->getMarkTypes();
    size_t numTypes = std::min(types.size(), markConfigs_.size());
    
    for (size_t i = 0; i < numTypes; ++i) {
        if (!(marks & (1ULL << i))) continue;
        if (!markConfigs_[i].enabled) continue;
        if (markConfigs_[i].symbol.empty()) continue;
        
        // 检查是否超出行宽
        if (symbolCount > 0 && symbolCount % maxSymbolsPerRow == 0) {
            offsetX = MARGIN;
            offsetY += SYMBOL_HEIGHT;
            
            // 检查是否超出 Section 高度
            if (offsetY + SYMBOL_HEIGHT > maxWidth - MARGIN) break;
        }
        
        ImU32 color = ImGui::ColorConvertFloat4ToU32(markConfigs_[i].color);
        ctx.drawList->AddText(
            ImVec2(pos.x + offsetX, pos.y + offsetY),
            color,
            markConfigs_[i].symbol.c_str()
        );
        
        offsetX += SYMBOL_WIDTH;
        ++symbolCount;
    }
}

void SectionMarkLayer::renderConfigUI() {
    // Y 层选择
    if (ImGui::SliderInt("Section Y", &sectionY_, -8, 23)) {
        // 值改变时可以添加回调
    }
    ImGui::Text("Block Y: %d ~ %d", sectionY_ * 16, sectionY_ * 16 + 15);
    
    ImGui::SliderFloat("Min Size (px)", &minSectionPixels_, 8.0f, 64.0f);
    
    ImGui::Separator();
    
    if (!provider_) {
        ImGui::TextDisabled("No mark provider set");
        return;
    }
    
    if (!provider_->isAvailable()) {
        ImGui::TextDisabled("Provider not available");
        return;
    }
    
    ImGui::Text("Mark Types:");
    
    const auto& types = provider_->getMarkTypes();
    for (size_t i = 0; i < types.size() && i < markConfigs_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        
        // 启用复选框
        ImGui::Checkbox("##enabled", &markConfigs_[i].enabled);
        
        ImGui::SameLine();
        ImGui::Text("%s", types[i].name.c_str());
        
        ImGui::SameLine();
        // 颜色选择器
        ImGui::ColorEdit4("##color", &markConfigs_[i].color.x, 
                          ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        
        ImGui::SameLine();
        // 符号输入
        char buf[16];
        strncpy(buf, markConfigs_[i].symbol.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        ImGui::SetNextItemWidth(40);
        if (ImGui::InputText("##sym", buf, sizeof(buf))) {
            markConfigs_[i].symbol = buf;
        }
        
        ImGui::PopID();
    }
}

void SectionMarkLayer::renderToolbarInfo() {
    // Mark 系统状态指示
    if (provider_ && provider_->isAvailable()) {
        ImGui::TextColored(ImVec4(0.4f, 0.8f, 0.4f, 1.0f), "[Marks: OK]");
    } else {
        ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "[Marks: N/A]");
    }
}

void SectionMarkLayer::renderToolbarControls() {
    // Y 层选择
    ImGui::SetNextItemWidth(60);
    if (ImGui::SliderInt("##SectionY", &sectionY_, -8, 23, "Y%d")) {
        // sectionY_ 已更新
    }
    if (ImGui::IsItemHovered()) {
        int minY = sectionY_ * 16 - 64;
        int maxY = minY + 15;
        ImGui::SetTooltip("Section Y layer: %d (%d~%d)", sectionY_, minY, maxY);
    }
}

} // namespace gui
} // namespace crust
