/**
 * IBackendSetup.h - 后端安装接口
 *
 * 每种后端实现此接口，自行负责:
 *   1. 创建后端数据源
 *   2. 注册对应的插件到 PluginManager
 *   3. 初始化和清理
 */

#ifndef CRUST_GUI_IBACKEND_SETUP_H
#define CRUST_GUI_IBACKEND_SETUP_H

#include <string>
#include <memory>

namespace crust {
namespace gui {

class PluginManager;
class IMapSelectionHandler;

/**
 * IBackendSetup - 后端安装接口
 *
 * 用法:
 *   auto setup = createBenchmarkSetup("path/to/dir");
 *   setup->install(pluginManager);
 *   // ... main loop ...
 *   setup->shutdown();
 */
class IBackendSetup {
public:
    virtual ~IBackendSetup() = default;

    /** 后端显示名称 */
    virtual const char* getName() const = 0;

    /** 安装: 创建后端 + 注册全部插件 + 初始化 */
    virtual void install(PluginManager& pm) = 0;

    /** 关闭: 停止后台服务等 (在 pluginManager.shutdownAll 之后调用) */
    virtual void shutdown() = 0;

    /** 获取后端连接状态 */
    virtual bool isConnected() const = 0;

    /** 获取状态栏文字 */
    virtual const char* getStatusText() const = 0;

    /** 获取地图选择处理器 (可选) */
    virtual IMapSelectionHandler* getSelectionHandler() { return nullptr; }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_IBACKEND_SETUP_H
