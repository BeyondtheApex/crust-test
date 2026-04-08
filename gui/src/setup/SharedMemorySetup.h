/**
 * SharedMemorySetup.h - 共享内存后端安装
 *
 * 创建 SharedMemoryBackend 并注册对应的插件
 */

#ifndef CRUST_GUI_SHARED_MEMORY_SETUP_H
#define CRUST_GUI_SHARED_MEMORY_SETUP_H

#include <crust/gui/IBackendSetup.h>
#include <crust/gui/map/MapSelection.h>
#include "../backends/shared_memory/SharedMemoryBackend.h"
#include "../plugins/shared_memory/AsyncIpcService.h"
#include "../plugins/shared_memory/MemoryStatsPlugin.h"
#include "../plugins/shared_memory/InstanceListPlugin.h"
#include "../plugins/shared_memory/IpcDiagnosticsPlugin.h"
#include "../plugins/common/MapPlugin.h"
#include <crust/gui/map/SharedMemoryMarkProvider.h>
#include "../core/PluginManager.h"
#include <memory>

namespace crust {
namespace gui {

class SharedMemorySetup : public IBackendSetup {
public:
    SharedMemorySetup() = default;
    ~SharedMemorySetup() override = default;

    const char* getName() const override { return "Shared Memory"; }

    void install(PluginManager& pm) override {
        backend_ = std::make_unique<SharedMemoryBackend>();
        auto* shmPtr = backend_.get();

        asyncIpcService_ = std::make_unique<AsyncIpcService>(shmPtr);

        auto instancePlugin = new InstanceListPlugin(shmPtr);
        pm.registerPlugin(instancePlugin);

        auto memoryPlugin = new MemoryStatsPlugin(shmPtr);
        memoryPlugin->setAsyncIpcService(asyncIpcService_.get());
        pm.registerPlugin(memoryPlugin);

        auto mapPlugin = new MapPlugin(shmPtr);
        mapPlugin->setAsyncIpcService(asyncIpcService_.get());
        mapPlugin->setSelectionHandler(&selHandler_);
        pm.registerPlugin(mapPlugin);

        auto ipcDiagPlugin = new IpcDiagnosticsPlugin(shmPtr);
        pm.registerPlugin(ipcDiagPlugin);

        pm.initializeAll(shmPtr);
        shmPtr->connect();

        markProvider_ = std::make_unique<SharedMemoryMarkProvider>();
        markProvider_->setTracker(&shmPtr->getDirtyTracker());
        mapPlugin->setMarkProvider(markProvider_.get());

        asyncIpcService_->start();
    }

    void shutdown() override {
        markProvider_.reset();
        if (asyncIpcService_) {
            asyncIpcService_->stop();
            asyncIpcService_.reset();
        }
        backend_.reset();
    }

    bool isConnected() const override {
        return backend_ && backend_->isConnected();
    }

    const char* getStatusText() const override {
        return isConnected() ? "Game Active" : "No Game";
    }

    IMapSelectionHandler* getSelectionHandler() override {
        return &selHandler_;
    }

private:
    // ---- 简单选择处理器 ----
    struct ShmSelectionHandler : IMapSelectionHandler {
        std::vector<ContextMenuItem> getContextMenuItems(
            const ChunkSelection& sel) override {
            std::vector<ContextMenuItem> items;
            char buf[128];
            snprintf(buf, sizeof(buf), "Selection: (%d,%d) to (%d,%d)",
                     sel.minCx, sel.minCz, sel.maxCx, sel.maxCz);
            items.push_back(ContextMenuItem::makeInfo(buf));
            snprintf(buf, sizeof(buf), "Size: %dx%d (%d chunks)",
                     sel.width(), sel.height(), sel.count());
            items.push_back(ContextMenuItem::makeInfo(buf));
            return items;
        }
    };
    ShmSelectionHandler selHandler_;

    std::unique_ptr<SharedMemoryBackend> backend_;
    std::unique_ptr<AsyncIpcService> asyncIpcService_;
    std::unique_ptr<SharedMemoryMarkProvider> markProvider_;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_SHARED_MEMORY_SETUP_H
