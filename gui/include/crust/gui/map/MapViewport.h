/**
 * MapViewport.h - 地图视口/相机
 * 
 * 处理世界坐标与屏幕坐标的转换，管理缩放和平移
 */

#ifndef CRUST_GUI_MAP_VIEWPORT_H
#define CRUST_GUI_MAP_VIEWPORT_H

#include <imgui.h>
#include <cmath>
#include <algorithm>

namespace crust {
namespace gui {

/**
 * MapViewport - 地图视口
 * 
 * 坐标系统:
 * - 世界坐标: Minecraft 方块坐标 (X-东, Z-南)
 * - 屏幕坐标: ImGui 像素坐标 (原点在窗口左上角)
 * 
 * 缩放定义:
 * - zoom = 像素/方块
 * - zoom=1.0: 1方块=1像素
 * - zoom=16.0: 1方块=16像素
 * - zoom=0.5: 2方块=1像素
 */
class MapViewport {
public:
    // 中心点 (世界坐标)
    double centerX = 0.0;
    double centerZ = 0.0;
    
    // 缩放 (像素/方块)
    double zoom = 4.0;  // 默认 1方块=4像素
    
    // 缩放限制
    double minZoom = 0.5;     // 2方块=1像素 (最小)
    double maxZoom = 64.0;    // 1方块=64像素
    
    // 屏幕区域 (ImGui 窗口坐标)
    ImVec2 screenPos = {0.0f, 0.0f};   // 左上角位置
    ImVec2 screenSize = {800.0f, 600.0f};  // 尺寸
    
    // ========================================================================
    // 坐标变换
    // ========================================================================
    
    /**
     * 世界坐标 → 屏幕坐标
     */
    ImVec2 worldToScreen(double wx, double wz) const {
        double sx = screenPos.x + screenSize.x * 0.5 + (wx - centerX) * zoom;
        double sy = screenPos.y + screenSize.y * 0.5 + (wz - centerZ) * zoom;
        return ImVec2(static_cast<float>(sx), static_cast<float>(sy));
    }
    
    /**
     * 屏幕坐标 → 世界坐标
     */
    void screenToWorld(float sx, float sy, double& outX, double& outZ) const {
        outX = centerX + (sx - screenPos.x - screenSize.x * 0.5) / zoom;
        outZ = centerZ + (sy - screenPos.y - screenSize.y * 0.5) / zoom;
    }
    
    /**
     * 获取可见的世界范围
     */
    void getVisibleBounds(double& minX, double& minZ,
                          double& maxX, double& maxZ) const {
        double halfW = (screenSize.x / zoom) * 0.5;
        double halfH = (screenSize.y / zoom) * 0.5;
        minX = centerX - halfW;
        maxX = centerX + halfW;
        minZ = centerZ - halfH;
        maxZ = centerZ + halfH;
    }
    
    /**
     * 获取可见的区块范围 (整数边界)
     */
    void getVisibleChunkRange(int& minCx, int& minCz,
                              int& maxCx, int& maxCz) const {
        double minX, minZ, maxX, maxZ;
        getVisibleBounds(minX, minZ, maxX, maxZ);
        minCx = static_cast<int>(std::floor(minX / 16.0));
        minCz = static_cast<int>(std::floor(minZ / 16.0));
        maxCx = static_cast<int>(std::floor(maxX / 16.0));
        maxCz = static_cast<int>(std::floor(maxZ / 16.0));
    }
    
    // ========================================================================
    // 控制
    // ========================================================================
    
    /**
     * 平移 (屏幕像素)
     */
    void pan(float deltaScreenX, float deltaScreenY) {
        centerX -= deltaScreenX / zoom;
        centerZ -= deltaScreenY / zoom;
    }
    
    /**
     * 缩放到指定级别，以屏幕上某点为中心
     */
    void zoomTo(double newZoom, float pivotScreenX, float pivotScreenY) {
        // 限制缩放范围
        newZoom = std::clamp(newZoom, minZoom, maxZoom);
        if (newZoom == zoom) return;
        
        // 获取缩放前的世界坐标
        double pivotWorldX, pivotWorldZ;
        screenToWorld(pivotScreenX, pivotScreenY, pivotWorldX, pivotWorldZ);
        
        // 应用新缩放
        double oldZoom = zoom;
        zoom = newZoom;
        
        // 调整中心点，使 pivot 点保持在屏幕相同位置
        double newPivotWorldX, newPivotWorldZ;
        screenToWorld(pivotScreenX, pivotScreenY, newPivotWorldX, newPivotWorldZ);
        
        centerX += pivotWorldX - newPivotWorldX;
        centerZ += pivotWorldZ - newPivotWorldZ;
    }
    
    /**
     * 缩放 (倍率，以屏幕中心为中心)
     */
    void zoomBy(double factor) {
        float cx = screenPos.x + screenSize.x * 0.5f;
        float cy = screenPos.y + screenSize.y * 0.5f;
        zoomTo(zoom * factor, cx, cy);
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_MAP_VIEWPORT_H
