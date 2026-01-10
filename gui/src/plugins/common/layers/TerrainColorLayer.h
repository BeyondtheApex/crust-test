/**
 * TerrainColorLayer.h - 地形颜色图层
 * 
 * 显示已加载/未加载区块的状态
 * 通过 IVoxelSource 接口查询区块状态
 */

#ifndef CRUST_GUI_TERRAIN_COLOR_LAYER_H
#define CRUST_GUI_TERRAIN_COLOR_LAYER_H

#include <crust/gui/map/IMapLayer.h>
#include <crust/gui/IVoxelSource.h>
#include <imgui.h>
#include <cstdint>

namespace crust {
namespace gui {

class TerrainColorLayer : public IMapLayer {
public:
    explicit TerrainColorLayer(IVoxelSource* source = nullptr)
        : source_(source) {}
    ~TerrainColorLayer() override = default;
    
    void setSource(IVoxelSource* source) { source_ = source; }
    
    const char* getName() const override { return "Terrain"; }
    int getZOrder() const override { return 0; }  // 最底层
    
    bool isEnabled() const override { return enabled_; }
    void setEnabled(bool enabled) override { enabled_ = enabled; }
    
    // ========================================================================
    // Toolbar UI
    // ========================================================================
    
    void renderToolbarInfo() override {
        ImGui::Text("Loaded: %d", loadedCount_);
    }
    
    void render(const MapViewport& viewport, 
                const MapRenderContext& ctx) override {
        if (!ctx.drawList) return;
        
        // 检查数据源
        if (!source_) {
            ImVec2 center = viewport.worldToScreen(viewport.centerX, viewport.centerZ);
            ctx.drawList->AddText(center, IM_COL32(255, 100, 100, 255), "No data source");
            return;
        }
        
        if (!source_->isConnected()) {
            ImVec2 center = viewport.worldToScreen(viewport.centerX, viewport.centerZ);
            ctx.drawList->AddText(center, IM_COL32(255, 100, 100, 255), "Not connected - select a world");
            return;
        }
        
        // 获取可见区块范围
        int minCx, minCz, maxCx, maxCz;
        viewport.getVisibleChunkRange(minCx, minCz, maxCx, maxCz);
        
        loadedCount_ = 0;
        
        // 遍历可见区块
        for (int cz = minCz; cz <= maxCz; ++cz) {
            for (int cx = minCx; cx <= maxCx; ++cx) {
                uint32_t handle = source_->getChunkHandle(cx, cz);
                bool loaded = (handle != INVALID_HANDLE);
                
                if (loaded) {
                    renderLoadedChunk(viewport, ctx, cx, cz);
                    loadedCount_++;
                } else if (viewport.zoom >= 0.5) {
                    // 只在较高缩放级别显示未加载区块
                    renderUnloadedChunk(viewport, ctx, cx, cz);
                }
            }
        }
    }
    
    void renderConfigUI() override {
        ImGui::SliderInt("Sample Y", &sampleY_, -64, 320);
        ImGui::Checkbox("Use Heightmap", &useHeightmap_);
    }

private:
    IVoxelSource* source_ = nullptr;
    bool enabled_ = true;
    int sampleY_ = 64;
    bool useHeightmap_ = true;
    int loadedCount_ = 0;
    
    void renderLoadedChunk(const MapViewport& viewport, 
                           const MapRenderContext& ctx,
                           int cx, int cz) {
        ImDrawList* drawList = ctx.drawList;
        
        ImVec2 p1 = viewport.worldToScreen(cx * 16, cz * 16);
        ImVec2 p2 = viewport.worldToScreen((cx + 1) * 16, (cz + 1) * 16);
        
        // 已加载区块：草地绿 + 轻微变化
        int r = 50 + ((cx * 17 + cz * 31) & 0x1F);
        int g = 100 + ((cx * 13 + cz * 23) & 0x3F);
        int b = 50 + ((cx * 7 + cz * 11) & 0x1F);
        
        ImU32 color = IM_COL32(r, g, b, 255);
        drawList->AddRectFilled(p1, p2, color);
    }
    
    void renderUnloadedChunk(const MapViewport& viewport, 
                             const MapRenderContext& ctx,
                             int cx, int cz) {
        ImDrawList* drawList = ctx.drawList;
        
        ImVec2 p1 = viewport.worldToScreen(cx * 16, cz * 16);
        ImVec2 p2 = viewport.worldToScreen((cx + 1) * 16, (cz + 1) * 16);
        
        // 未加载区块：暗灰色
        drawList->AddRectFilled(p1, p2, IM_COL32(25, 25, 30, 255));
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_TERRAIN_COLOR_LAYER_H
