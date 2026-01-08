/**
 * TerrainColorLayer.h - 地形颜色图层
 * 
 * 显示已加载/未加载区块的状态
 * 直接使用 SharedRegionTable 查询 (无限范围，无 IPC 延迟)
 */

#ifndef CRUST_GUI_TERRAIN_COLOR_LAYER_H
#define CRUST_GUI_TERRAIN_COLOR_LAYER_H

#include <crust/gui/map/IMapLayer.h>
#include <backends/shared_memory/SharedMemoryBackend.h>
#include <imgui.h>
#include <cstdint>

namespace crust {
namespace gui {

class TerrainColorLayer : public IMapLayer {
public:
    TerrainColorLayer() = default;
    ~TerrainColorLayer() override = default;
    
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
        
        // 直接访问共享内存中的 RegionTable
        const auto& regionTable = SharedMemoryBackend::getRegionTable();
        if (!regionTable.isAttached()) {
            // 未连接时显示提示
            ImVec2 center = viewport.worldToScreen(viewport.centerX, viewport.centerZ);
            ctx.drawList->AddText(center, IM_COL32(255, 100, 100, 255), "RegionTable not connected");
            return;
        }
        
        // 获取可见区块范围
        int minCx, minCz, maxCx, maxCz;
        viewport.getVisibleChunkRange(minCx, minCz, maxCx, maxCz);
        
        // 计算可见的 Region 范围
        int minRx = minCx >> world::REGION_CHUNK_BITS;
        int minRz = minCz >> world::REGION_CHUNK_BITS;
        int maxRx = maxCx >> world::REGION_CHUNK_BITS;
        int maxRz = maxCz >> world::REGION_CHUNK_BITS;
        
        loadedCount_ = 0;
        
        // 使用 forEachRegionInRange 只遍历可见范围内的 Region
        regionTable.forEachRegionInRange(
            ctx.worldId, minRx, minRz, maxRx, maxRz,
            [&](const world::RegionPage* page, int rx, int rz) {
                // 使用 ChunkBitIterator 高效遍历 Region 中存在的 Chunk
                world::ChunkBitIterator it(*page);
                int localX, localZ;
                while (it.next(localX, localZ)) {
                    int cx = (rx << world::REGION_CHUNK_BITS) + localX;
                    int cz = (rz << world::REGION_CHUNK_BITS) + localZ;
                    
                    // 检查是否在可见范围内
                    if (cx >= minCx && cx <= maxCx && cz >= minCz && cz <= maxCz) {
                        renderLoadedChunk(viewport, ctx, cx, cz);
                        loadedCount_++;
                    }
                }
                return true;  // 继续遍历
            }
        );
        
        // 渲染未加载的区块（可选，根据缩放级别决定是否渲染）
        if (viewport.zoom >= 0.5) {
            // 只在较高缩放级别显示未加载区块格子
            for (int cz = minCz; cz <= maxCz; ++cz) {
                for (int cx = minCx; cx <= maxCx; ++cx) {
                    if (!regionTable.isChunkLoaded(ctx.worldId, cx, cz)) {
                        renderUnloadedChunk(viewport, ctx, cx, cz);
                    }
                }
            }
        }
    }
    
    void renderConfigUI() override {
        ImGui::SliderInt("Sample Y", &sampleY_, -64, 320);
        ImGui::Checkbox("Use Heightmap", &useHeightmap_);
    }

private:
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
