/**
 * IMapLayer.h - 地图图层抽象接口
 * 
 * 所有地图图层都继承此接口
 * 每个图层独立负责自己的渲染逻辑
 */

#ifndef CRUST_GUI_MAP_LAYER_H
#define CRUST_GUI_MAP_LAYER_H

#include <imgui.h>
#include <vector>
#include "MapViewport.h"
#include "../Types.h"  // for INVALID_HANDLE

namespace crust {
namespace gui {

// 前向声明
class IVoxelSource;

/**
 * 缓存的区块信息 (由异步工作器填充)
 */
struct CachedChunkInfo {
    int32_t cx = 0;
    int32_t cz = 0;
    uint32_t handle = INVALID_HANDLE;
    uint32_t sectionMask = 0;
    bool isLoaded = false;
};

/**
 * 区块缓存
 */
struct ChunkCache {
    std::vector<CachedChunkInfo> chunks;
    int32_t minCx = 0, minCz = 0;
    int32_t maxCx = 0, maxCz = 0;
    uint64_t updateTime = 0;
    bool valid = false;
};

/**
 * 渲染上下文
 * 每帧传递给图层，包含所有渲染所需的资源
 */
struct MapRenderContext {
    IVoxelSource* dataSource = nullptr;   // 数据源 (可能为 nullptr)
    ImDrawList* drawList = nullptr;       // ImGui 绘制列表
    const ChunkCache* chunkCache = nullptr;  // 异步IPC缓存 (不阻塞)
    float deltaTime = 0.0f;               // 帧间隔
    uint64_t frameNumber = 0;             // 帧号
    int worldId = 0;                      // 当前活动世界 ID
};

/**
 * IMapLayer - 地图图层接口
 * 
 * 图层职责:
 * 1. 在世界坐标系下绘制内容
 * 2. 管理自己的刷新频率
 * 3. 处理交互事件 (可选)
 */
class IMapLayer {
public:
    virtual ~IMapLayer() = default;
    
    // ========================================================================
    // 基础属性
    // ========================================================================
    
    /** 图层名称 (用于 UI 显示和查找) */
    virtual const char* getName() const = 0;
    
    /** 绘制顺序 (小的在底层先绘制) */
    virtual int getZOrder() const = 0;
    
    // ========================================================================
    // 启用控制
    // ========================================================================
    
    virtual bool isEnabled() const = 0;
    virtual void setEnabled(bool enabled) = 0;
    
    // ========================================================================
    // 核心渲染
    // ========================================================================
    
    /**
     * 渲染图层
     * 
     * @param viewport 视口 (用于坐标变换)
     * @param ctx 渲染上下文
     * 
     * 实现要点:
     * - 使用 viewport.worldToScreen() 转换坐标
     * - 使用 ctx.drawList 绘制
     * - 只绘制可见范围内的内容
     */
    virtual void render(const MapViewport& viewport, 
                        const MapRenderContext& ctx) = 0;
    
    // ========================================================================
    // 更新控制 (可选)
    // ========================================================================
    
    /**
     * 图层刷新方法
     * 在刷新周期到达时调用，用于更新图层内部状态
     * 
     * @param viewport 当前视口
     * @param ctx 渲染上下文（可用于访问数据源等）
     * @return true 如果图层需要 IPC 数据更新（由 MapPlugin 统一处理）
     */
    virtual bool refresh(const MapViewport& viewport, MapRenderContext& ctx) {
        (void)viewport; (void)ctx;
        return false;
    }
    
    /** 
     * 刷新率 (FPS)
     * 0 = 不自动刷新
     * >0 = 每秒刷新次数
     */
    virtual float getRefreshRate() const { return 0.0f; }
    
    /**
     * 设置刷新率 (FPS)
     */
    virtual void setRefreshRate(float fps) { (void)fps; }
    
    /**
     * 获取内部刷新计时器 (用于 MapPlugin 管理刷新周期)
     */
    virtual float getRefreshTimer() const { return 0.0f; }
    virtual void setRefreshTimer(float t) { (void)t; }
    
    /** 标记需要重绘 (下次刷新周期生效) */
    virtual void markDirty() {}
    
    // ========================================================================
    // 交互 (可选)
    // ========================================================================
    
    /** 鼠标悬停在世界坐标 (wx, wz) 上 */
    virtual bool onHover(double worldX, double worldZ) { 
        (void)worldX; (void)worldZ;
        return false; 
    }
    
    /** 鼠标点击世界坐标 (wx, wz) */
    virtual bool onClick(double worldX, double worldZ) { 
        (void)worldX; (void)worldZ;
        return false; 
    }
    
    /** 渲染 tooltip (在 onHover 返回 true 后调用) */
    virtual void renderTooltip(double worldX, double worldZ) {
        (void)worldX; (void)worldZ;
    }
    
    // ========================================================================
    // 配置 UI (可选)
    // ========================================================================
    
    /** 
     * 渲染 Toolbar 信息
     * 图层在 toolbar 中显示只读信息（状态、统计等）
     * 控件应该用 SameLine() 连接
     */
    virtual void renderToolbarInfo() {}
    
    /** 
     * 渲染 Toolbar 控件
     * 图层在 toolbar 中显示可交互控件（滚动条、按钮等）
     * 控件应该用 SameLine() 连接
     */
    virtual void renderToolbarControls() {}
    
    /** 渲染图层配置界面 */
    virtual void renderConfigUI() {}
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_MAP_LAYER_H
