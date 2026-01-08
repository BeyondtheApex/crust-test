/**
 * SectionMarkLayer.h - Section 标记图层
 * 
 * 显示指定 Y 层的 Section 标记
 * - 可切换显示哪个 Section Y 层
 * - 只显示标记符号，背景透明
 * - 标记类型和颜色可在 UI 中配置
 */

#ifndef CRUST_GUI_SECTION_MARK_LAYER_H
#define CRUST_GUI_SECTION_MARK_LAYER_H

#include <crust/gui/map/IMapLayer.h>
#include <crust/gui/map/ISectionMarkProvider.h>
#include <imgui.h>
#include <vector>
#include <string>

namespace crust {
namespace gui {

/**
 * 标记显示配置 (用户可调)
 */
struct MarkDisplayConfig {
    bool enabled = true;
    ImVec4 color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    std::string symbol = "*";
    
    MarkDisplayConfig() = default;
    MarkDisplayConfig(bool e, ImVec4 c, const char* s) 
        : enabled(e), color(c), symbol(s) {}
};

/**
 * SectionMarkLayer - Section 标记图层
 */
class SectionMarkLayer : public IMapLayer {
public:
    SectionMarkLayer();
    ~SectionMarkLayer() override = default;
    
    /**
     * 设置标记数据提供者
     */
    void setMarkProvider(ISectionMarkProvider* provider);
    
    /**
     * 获取标记数据提供者
     */
    ISectionMarkProvider* getMarkProvider() const { return provider_; }
    
    /**
     * 获取当前选择的 Section Y
     */
    int getSectionY() const { return sectionY_; }
    void setSectionY(int sy) { sectionY_ = sy; }
    
    // ========================================================================
    // IMapLayer 实现
    // ========================================================================
    
    const char* getName() const override { return "Section Marks"; }
    int getZOrder() const override { return 50; }  // Terrain(0) 之上, Grid(100) 之下
    
    bool isEnabled() const override { return enabled_; }
    void setEnabled(bool enabled) override { enabled_ = enabled; }
    
    // ========================================================================
    // 刷新控制
    // ========================================================================
    
    float getRefreshRate() const override { return refreshRate_; }
    void setRefreshRate(float fps) override { refreshRate_ = fps; }
    
    float getRefreshTimer() const override { return refreshTimer_; }
    void setRefreshTimer(float t) override { refreshTimer_ = t; }
    
    /**
     * 刷新时从共享内存读取标记
     * 不需要 IPC，返回 false
     */
    bool refresh(const MapViewport& viewport, MapRenderContext& ctx) override {
        (void)viewport; (void)ctx;
        // Mark 图层直接从共享内存读取，不需要 IPC
        return false;
    }
    
    // ========================================================================
    // Toolbar UI
    // ========================================================================
    
    void renderToolbarInfo() override;
    void renderToolbarControls() override;
    
    void render(const MapViewport& viewport, 
                const MapRenderContext& ctx) override;
    
    void renderConfigUI() override;

private:
    ISectionMarkProvider* provider_ = nullptr;
    bool enabled_ = true;
    
    // 刷新控制
    float refreshRate_ = 0.0f;    // 默认 0 = 每帧刷新
    float refreshTimer_ = 0.0f;
    
    // Y 层选择
    int sectionY_ = 4;  // 默认 sy=4 (Y=64~79)
    
    // 显示阈值
    float minSectionPixels_ = 16.0f;  // Section 小于此像素时隐藏标记
    
    // 标记显示配置 (与 provider 的 markTypes 对应)
    std::vector<MarkDisplayConfig> markConfigs_;
    
    // 渲染单个 Section 的标记
    void renderSectionMarks(const MapViewport& viewport,
                            const MapRenderContext& ctx,
                            int sx, int sz, uint64_t marks,
                            float maxWidth);
    
    // 同步配置 (当 provider 改变时)
    void syncConfigs();
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_SECTION_MARK_LAYER_H
