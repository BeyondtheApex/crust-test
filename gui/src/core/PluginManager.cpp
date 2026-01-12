/**
 * PluginManager 实现
 */

#include "PluginManager.h"
#include <imgui.h>
#include <algorithm>

namespace crust {
namespace gui {

// ============================================================================
// 析构
// ============================================================================

PluginManager::~PluginManager() {
    shutdownAll();
}

// ============================================================================
// 静态插件注册
// ============================================================================

void PluginManager::registerPlugin(IGuiPlugin* plugin) {
    if (!plugin) return;
    
    plugins_.push_back(plugin);
    updateCategories();
}

// ============================================================================
// DLL 动态加载
// ============================================================================

bool PluginManager::loadPlugin(const char* dllPath) {
#ifdef _WIN32
    HMODULE handle = LoadLibraryA(dllPath);
    if (!handle) {
        return false;
    }
    
    auto createFunc = reinterpret_cast<CreatePluginFunc>(
        GetProcAddress(handle, "CreatePlugin")
    );
    auto destroyFunc = reinterpret_cast<DestroyPluginFunc>(
        GetProcAddress(handle, "DestroyPlugin")
    );
    
    if (!createFunc || !destroyFunc) {
        FreeLibrary(handle);
        return false;
    }
    
    IGuiPlugin* plugin = createFunc();
    if (!plugin) {
        FreeLibrary(handle);
        return false;
    }
    
    // 如果已初始化数据源，立即初始化插件
    if (dataSource_) {
        plugin->initialize(dataSource_);
    }
    
    DynamicPlugin dp;
    dp.path = dllPath;
    dp.plugin = plugin;
    dp.destroy = destroyFunc;
    dp.handle = handle;
    
    dynamicPlugins_.push_back(dp);
    plugins_.push_back(plugin);
    updateCategories();
    
    return true;
#else
    void* handle = dlopen(dllPath, RTLD_NOW);
    if (!handle) {
        return false;
    }
    
    auto createFunc = reinterpret_cast<CreatePluginFunc>(dlsym(handle, "CreatePlugin"));
    auto destroyFunc = reinterpret_cast<DestroyPluginFunc>(dlsym(handle, "DestroyPlugin"));
    
    if (!createFunc || !destroyFunc) {
        dlclose(handle);
        return false;
    }
    
    IGuiPlugin* plugin = createFunc();
    if (!plugin) {
        dlclose(handle);
        return false;
    }
    
    if (dataSource_) {
        plugin->initialize(dataSource_);
    }
    
    DynamicPlugin dp;
    dp.path = dllPath;
    dp.plugin = plugin;
    dp.destroy = destroyFunc;
    dp.handle = handle;
    
    dynamicPlugins_.push_back(dp);
    plugins_.push_back(plugin);
    updateCategories();
    
    return true;
#endif
}

void PluginManager::unloadPlugin(const char* pluginId) {
    for (auto it = dynamicPlugins_.begin(); it != dynamicPlugins_.end(); ++it) {
        if (strcmp(it->plugin->getInfo().id, pluginId) == 0) {
            // 从插件列表移除
            plugins_.erase(
                std::remove(plugins_.begin(), plugins_.end(), it->plugin),
                plugins_.end()
            );
            
            // 关闭并销毁
            it->plugin->shutdown();
            it->destroy(it->plugin);
            
            // 卸载 DLL
#ifdef _WIN32
            FreeLibrary(it->handle);
#else
            dlclose(it->handle);
#endif
            
            dynamicPlugins_.erase(it);
            updateCategories();
            return;
        }
    }
}

bool PluginManager::reloadPlugin(const char* pluginId) {
    // 找到插件
    for (auto& dp : dynamicPlugins_) {
        if (strcmp(dp.plugin->getInfo().id, pluginId) == 0) {
            std::string path = dp.path;
            unloadPlugin(pluginId);
            return loadPlugin(path.c_str());
        }
    }
    return false;
}

// ============================================================================
// 生命周期
// ============================================================================

void PluginManager::initializeAll(IVoxelSource* source) {
    dataSource_ = source;
    for (auto* plugin : plugins_) {
        plugin->initialize(source);
    }
}

void PluginManager::shutdownAll() {
    // 先关闭静态插件
    for (auto* plugin : plugins_) {
        plugin->shutdown();
    }
    
    // 卸载动态插件
    for (auto& dp : dynamicPlugins_) {
        dp.destroy(dp.plugin);
#ifdef _WIN32
        FreeLibrary(dp.handle);
#else
        dlclose(dp.handle);
#endif
    }
    
    // 删除静态插件 (非动态的)
    for (auto* plugin : plugins_) {
        bool isDynamic = false;
        for (const auto& dp : dynamicPlugins_) {
            if (dp.plugin == plugin) {
                isDynamic = true;
                break;
            }
        }
        if (!isDynamic) {
            delete plugin;
        }
    }
    
    plugins_.clear();
    dynamicPlugins_.clear();
    categories_.clear();
    dataSource_ = nullptr;
}

// ============================================================================
// 渲染
// ============================================================================

void PluginManager::renderAll(float deltaTime) {
    for (auto* plugin : plugins_) {
        if (plugin->isVisible()) {
            plugin->render(deltaTime);
        }
    }
}

// ============================================================================
// 菜单
// ============================================================================

void PluginManager::renderViewMenu() {
    if (ImGui::BeginMenu("View")) {
        for (auto& [category, categoryPlugins] : categories_) {
            if (ImGui::BeginMenu(category.c_str())) {
                for (auto* plugin : categoryPlugins) {
                    auto info = plugin->getInfo();
                    bool visible = plugin->isVisible();
                    if (ImGui::MenuItem(info.name, nullptr, &visible)) {
                        plugin->setVisible(visible);
                    }
                }
                ImGui::EndMenu();
            }
        }
        ImGui::EndMenu();
    }
}

// ============================================================================
// 查询
// ============================================================================

IGuiPlugin* PluginManager::getPlugin(const char* id) {
    for (auto* plugin : plugins_) {
        if (strcmp(plugin->getInfo().id, id) == 0) {
            return plugin;
        }
    }
    return nullptr;
}

// ============================================================================
// 辅助
// ============================================================================

void PluginManager::updateCategories() {
    categories_.clear();
    for (auto* plugin : plugins_) {
        auto info = plugin->getInfo();
        const char* cat = info.category ? info.category : "Other";
        categories_[cat].push_back(plugin);
    }
}

} // namespace gui
} // namespace crust
