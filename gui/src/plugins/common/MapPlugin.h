/**
 * MapPlugin.h - 2D 地图插件
 * 
 * 显示世界的俯视图，支持多图层渲染
 * 
 * 异步IPC架构:
 * - 使用 AsyncIpcService 后台线程处理IPC请求
 * - 渲染线程只读取缓存，不阻塞
 * - 视口变化时才提交新请求
 */

#ifndef CRUST_GUI_MAP_PLUGIN_H
#define CRUST_GUI_MAP_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include <crust/gui/map/MapViewport.h>
#include <crust/gui/map/IMapLayer.h>
#include <crust/gui/map/ISectionMarkProvider.h>
#include <crust/gui/map/MapSelection.h>
#include "../shared_memory/AsyncIpcService.h"
#include <vector>
#include <memory>
#include <algorithm>

namespace crust {
namespace gui {

// 前向声明
class SectionMarkLayer;

/**
 * MapPlugin - 2D 地图插件
 * 
 * 功能:
 * - 管理多个图层
 * - 处理视口交互 (拖拽、缩放)
 * - 定时刷新数据
 */
class MapPlugin : public IGuiPlugin {
public:
    explicit MapPlugin(IVoxelSource* source = nullptr);
    ~MapPlugin() override = default;
    
    // ========================================================================
    // IGuiPlugin 接口
    // ========================================================================
    
    PluginInfo getInfo() const override {
        return PluginInfo{
            "2D Map",           // name
            "map_2d",           // id
            "World",            // category
            "1.0.0",            // version
            visible_            // isVisible
        };
    }
    
    void initialize(IVoxelSource* source) override;
    void shutdown() override;
    void render(float deltaTime) override;
    
    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }
    
    // ========================================================================
    // 图层管理
    // ========================================================================
    
    /** 添加图层 (按 zOrder 自动排序) */
    void addLayer(std::unique_ptr<IMapLayer> layer);
    
    /** 移除图层 */
    void removeLayer(const char* name);
    
    /** 获取图层 */
    IMapLayer* getLayer(const char* name);
    
    /** 获取所有图层 */
    const std::vector<IMapLayer*> getLayers() const;
    
    // ========================================================================
    // 视口控制
    // ========================================================================
    
    MapViewport& getViewport() { return viewport_; }
    const MapViewport& getViewport() const { return viewport_; }
    
    void centerOn(double worldX, double worldZ);
    void setZoom(double zoom);
    
    // ========================================================================
    // 异步IPC配置
    // ========================================================================
    
    /** 设置异步IPC服务 (由主程序提供的共享服务) */
    void setAsyncIpcService(AsyncIpcService* service) {
        asyncIpcService_ = service;
    }
    
    /** 强制刷新区块数据 */
    void forceRefresh();
    
    // ========================================================================
    // Section 标记
    // ========================================================================
    
    /** 设置 Section 标记提供者 */
    void setMarkProvider(ISectionMarkProvider* provider);
    
    /** 获取 SectionMarkLayer (用于配置) */
    SectionMarkLayer* getSectionMarkLayer() { return sectionMarkLayer_; }

    // ========================================================================
    // 选择和右键菜单
    // ========================================================================

    /** 设置选择事件处理器 */
    void setSelectionHandler(IMapSelectionHandler* handler) {
        selectionHandler_ = handler;
    }

    /** 获取当前选择 */
    const ChunkSelection& getSelection() const { return selection_; }

private:
    IVoxelSource* source_ = nullptr;
    bool visible_ = true;
    
    // 视口
    MapViewport viewport_;
    MapViewport lastViewport_;  // 上次请求时的视口 (用于脏检查)
    
    // 图层 (按 zOrder 排序)
    std::vector<std::unique_ptr<IMapLayer>> layers_;
    
    // SectionMarkLayer 快速访问指针 (由 layers_ 管理生命周期)
    SectionMarkLayer* sectionMarkLayer_ = nullptr;
    
    // 异步IPC服务 (由主程序管理生命周期)
    AsyncIpcService* asyncIpcService_ = nullptr;
    uint64_t lastSeenChunkListId_ = 0;  // 上次看到的区块列表更新ID
    
    // 本地区块缓存 (从异步服务复制)
    ChunkCache localChunkCache_;
    
    // 帧计数
    uint64_t frameNumber_ = 0;
    
    // 选择状态
    IMapSelectionHandler* selectionHandler_ = nullptr;
    ChunkSelection selection_;
    bool isDraggingSelection_ = false;
    bool rightDragged_ = false;
    double dragStartWorldX_ = 0, dragStartWorldZ_ = 0;

    // 私有方法
    void handleInput();
    void submitViewportRequest();  // 提交视口请求 (如果视口变化)
    void refreshLayers(float deltaTime);  // 遍历图层调用 refresh
    void renderLayers(float deltaTime);
    void renderToolbar();
    void renderLayerConfig();
    void renderSelectionOverlay();
    void renderContextMenu();
    void sortLayers();
    
    // 检查视口是否变化
    bool isViewportDirty() const;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_MAP_PLUGIN_H
