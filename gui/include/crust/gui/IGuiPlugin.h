/**
 * IGuiPlugin.h - GUI 插件抽象接口
 *
 * 每个工具窗口都是一个插件
 */

#ifndef CRUST_GUI_IGUIPLUGIN_H
#define CRUST_GUI_IGUIPLUGIN_H

namespace crust {
namespace gui {

// 前向声明
class IVoxelSource;

/**
 * 插件元信息
 */
struct PluginInfo {
    const char* name;         // 显示名称
    const char* id;           // 唯一标识符
    const char* category;     // 分类 (用于菜单)
    const char* version;
    bool isVisible;           // 是否显示
};

/**
 * IGuiPlugin - GUI 插件接口
 */
class IGuiPlugin {
public:
    virtual ~IGuiPlugin() = default;

    /**
     * 获取插件信息
     */
    virtual PluginInfo getInfo() const = 0;

    /**
     * 初始化 (在 ImGui 上下文可用后调用)
     * @param source 数据源
     */
    virtual void initialize(IVoxelSource* source) = 0;

    /**
     * 关闭 (释放资源)
     */
    virtual void shutdown() = 0;

    /**
     * 每帧渲染
     * @param deltaTime 帧间隔
     */
    virtual void render(float deltaTime) = 0;

    /**
     * 是否可见
     */
    virtual bool isVisible() const = 0;
    virtual void setVisible(bool visible) = 0;
};

// ============================================================================
// 插件工厂 (用于 DLL 动态加载)
// ============================================================================

/**
 * 插件创建函数签名
 * DLL 导出此函数以创建插件实例
 */
typedef IGuiPlugin* (*CreatePluginFunc)();
typedef void (*DestroyPluginFunc)(IGuiPlugin*);

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_IGUIPLUGIN_H
