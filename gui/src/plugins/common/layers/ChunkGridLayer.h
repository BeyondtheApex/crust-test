/**
 * ChunkGridLayer.h - 区块网格图层
 * 
 * 绘制区块边界网格线
 */

#ifndef CRUST_GUI_CHUNK_GRID_LAYER_H
#define CRUST_GUI_CHUNK_GRID_LAYER_H

#include <crust/gui/map/IMapLayer.h>
#include <imgui.h>

namespace crust {
namespace gui {

class ChunkGridLayer : public IMapLayer {
public:
    ChunkGridLayer() = default;
    ~ChunkGridLayer() override = default;
    
    // ========================================================================
    // IMapLayer 实现
    // ========================================================================
    
    const char* getName() const override { return "Chunk Grid"; }
    int getZOrder() const override { return 100; }  // 在顶层绘制
    
    bool isEnabled() const override { return enabled_; }
    void setEnabled(bool enabled) override { enabled_ = enabled; }
    
    void render(const MapViewport& viewport, 
                const MapRenderContext& ctx) override {
        if (!ctx.drawList) return;
        
        // 获取可见区块范围
        int minCx, minCz, maxCx, maxCz;
        viewport.getVisibleChunkRange(minCx, minCz, maxCx, maxCz);
        
        // 限制绘制数量
        const int MAX_LINES = 200;
        int width = maxCx - minCx + 1;
        int height = maxCz - minCz + 1;
        
        if (width > MAX_LINES || height > MAX_LINES) {
            // 缩放太小，不绘制
            return;
        }
        
        ImDrawList* drawList = ctx.drawList;
        
        // 绘制垂直线 (X 方向区块边界)
        for (int cx = minCx; cx <= maxCx + 1; ++cx) {
            double worldX = cx * 16.0;
            ImVec2 top = viewport.worldToScreen(worldX, minCz * 16.0);
            ImVec2 bottom = viewport.worldToScreen(worldX, (maxCz + 1) * 16.0);
            
            // 原点 (x=0) 用更亮的颜色
            ImU32 color = (cx == 0) ? originLineColor_ : gridColor_;
            float thickness = (cx == 0) ? 2.0f : 1.0f;
            
            drawList->AddLine(top, bottom, color, thickness);
        }
        
        // 绘制水平线 (Z 方向区块边界)
        for (int cz = minCz; cz <= maxCz + 1; ++cz) {
            double worldZ = cz * 16.0;
            ImVec2 left = viewport.worldToScreen(minCx * 16.0, worldZ);
            ImVec2 right = viewport.worldToScreen((maxCx + 1) * 16.0, worldZ);
            
            // 原点 (z=0) 用更亮的颜色
            ImU32 color = (cz == 0) ? originLineColor_ : gridColor_;
            float thickness = (cz == 0) ? 2.0f : 1.0f;
            
            drawList->AddLine(left, right, color, thickness);
        }
    }
    
    void renderConfigUI() override {
        ImGui::ColorEdit4("Grid Color", reinterpret_cast<float*>(&gridColorVec_), 
                          ImGuiColorEditFlags_NoInputs);
        gridColor_ = ImGui::ColorConvertFloat4ToU32(gridColorVec_);
    }
    
private:
    bool enabled_ = true;
    
    // 颜色配置
    ImVec4 gridColorVec_ = ImVec4(0.3f, 0.3f, 0.3f, 0.8f);
    ImU32 gridColor_ = IM_COL32(76, 76, 76, 204);
    ImU32 originLineColor_ = IM_COL32(255, 255, 255, 200);
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_CHUNK_GRID_LAYER_H
