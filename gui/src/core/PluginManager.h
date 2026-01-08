/**
 * PluginManager - 插件管理器
 * 
 * 功能：
 * - 注册/注销插件
 * - 管理插件生命周期
 * - 提供菜单渲染
 * - 支持 DLL 动态加载
 */

#ifndef CRUST_GUI_PLUGIN_MANAGER_H
#define CRUST_GUI_PLUGIN_MANAGER_H

#include <crust/gui/IGuiPlugin.h>
#include <crust/gui/IVoxelSource.h>
#include <vector>
#include <memory>
#include <string>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace crust {
namespace gui {

/**
 * 动态加载的插件信息
 */
struct DynamicPlugin {
    std::string path;         // DLL 路径
    IGuiPlugin* plugin;       // 插件实例
    DestroyPluginFunc destroy; // 销毁函数
#ifdef _WIN32
    HMODULE handle;
#else
    void* handle;
#endif
};

/**
 * PluginManager - 插件管家
 */
class PluginManager {
public:
    PluginManager() = default;
    ~PluginManager();
    
    // 禁止拷贝
    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;
    
    // ========================================================================
    // 插件注册
    // ========================================================================
    
    /**
     * 注册静态链接的插件 (编译时链接)
     * @param plugin 插件实例 (PluginManager 获取所有权)
     */
    void registerPlugin(IGuiPlugin* plugin);
    
    /**
     * 从 DLL 加载插件
     * @param dllPath DLL 文件路径
     * @return 是否成功
     */
    bool loadPlugin(const char* dllPath);
    
    /**
     * 卸载动态插件
     * @param pluginId 插件 ID
     */
    void unloadPlugin(const char* pluginId);
    
    /**
     * 重新加载动态插件 (Hot Reload)
     * @param pluginId 插件 ID
     */
    bool reloadPlugin(const char* pluginId);
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    /**
     * 初始化所有插件
     * @param source 数据源
     */
    void initializeAll(IVoxelSource* source);
    
    /**
     * 关闭所有插件
     */
    void shutdownAll();
    
    /**
     * 渲染所有可见插件
     */
    void renderAll(float deltaTime);
    
    // ========================================================================
    // 菜单
    // ========================================================================
    
    /**
     * 渲染 View 菜单 (用于显示/隐藏插件)
     */
    void renderViewMenu();
    
    // ========================================================================
    // 查询
    // ========================================================================
    
    IGuiPlugin* getPlugin(const char* id);
    const std::vector<IGuiPlugin*>& getAllPlugins() const { return plugins_; }
    
private:
    std::vector<IGuiPlugin*> plugins_;
    std::vector<DynamicPlugin> dynamicPlugins_;
    IVoxelSource* dataSource_ = nullptr;
    
    // 按分类组织的插件 (用于菜单渲染)
    std::unordered_map<std::string, std::vector<IGuiPlugin*>> categories_;
    
    void updateCategories();
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_PLUGIN_MANAGER_H
