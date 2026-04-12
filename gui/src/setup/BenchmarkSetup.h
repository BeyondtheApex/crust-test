/**
 * BenchmarkSetup.h - 基准测试后端安装
 *
 * 创建 BenchmarkBackend 并注册对应的插件
 */

#ifndef CRUST_GUI_BENCHMARK_SETUP_H
#define CRUST_GUI_BENCHMARK_SETUP_H

#include <crust/gui/IBackendSetup.h>
#include <crust/gui/map/MapSelection.h>
#include "../backends/benchmark/BenchmarkBackend.h"
#include "../backends/benchmark/VoxExporter.h"
#include "../backends/benchmark/GoxExporter.h"
#include "../plugins/common/MapPlugin.h"
#include "../plugins/benchmark/BenchmarkChunkLayer.h"
#include "../plugins/benchmark/BenchmarkInfoPlugin.h"
#include "../plugins/benchmark/VoxelViewerPlugin.h"
#include "../core/PluginManager.h"
#include <memory>
#include <string>
#include <cstdio>
#include <chrono>
#include <filesystem>

namespace crust {
namespace gui {

class BenchmarkSetup : public IBackendSetup {
public:
    explicit BenchmarkSetup(const std::string& dir = "")
        : benchDir_(dir), selHandler_(this) {}
    ~BenchmarkSetup() override = default;

    const char* getName() const override { return "Benchmark"; }

    void install(PluginManager& pm) override {
        backend_ = std::make_unique<BenchmarkBackend>();
        auto* benchPtr = backend_.get();

        if (!benchDir_.empty()) {
            benchPtr->setBenchmarkDir(benchDir_);
            benchPtr->connect();
        }

        auto mapPlugin = new MapPlugin(benchPtr);
        mapPlugin->setSelectionHandler(&selHandler_);
        pm.registerPlugin(mapPlugin);

        auto infoPlugin = new BenchmarkInfoPlugin(benchPtr);
        pm.registerPlugin(infoPlugin);

        auto viewerPlugin = new VoxelViewerPlugin(benchPtr);
        pm.registerPlugin(viewerPlugin);

        pm.initializeAll(benchPtr);

        mapPlugin->removeLayer("Terrain");
        mapPlugin->addLayer(std::make_unique<BenchmarkChunkLayer>(benchPtr));

        if (benchPtr->isConnected()) {
            const auto& meta = benchPtr->getMetadata();
            mapPlugin->centerOn(meta.centerX * 16, meta.centerZ * 16);
        }
    }

    void shutdown() override {
        backend_.reset();
    }

    bool isConnected() const override {
        return backend_ && backend_->isConnected();
    }

    const char* getStatusText() const override {
        return isConnected() ? "Benchmark" : "No Data";
    }

    IMapSelectionHandler* getSelectionHandler() override {
        return &selHandler_;
    }

private:
    std::string benchDir_;
    std::unique_ptr<BenchmarkBackend> backend_;

    // ---- Benchmark 选择处理器 ----
    struct BenchSelectionHandler : IMapSelectionHandler {
        BenchmarkSetup* setup;
        explicit BenchSelectionHandler(BenchmarkSetup* s) : setup(s) {}

        std::vector<ContextMenuItem> getContextMenuItems(
            const ChunkSelection& sel) override {
            std::vector<ContextMenuItem> items;
            auto* backend = setup->backend_.get();
            if (!backend || !backend->isConnected()) return items;

            // 范围信息
            char buf[128];
            snprintf(buf, sizeof(buf), "Range: (%d,%d) to (%d,%d)",
                     sel.minCx, sel.minCz, sel.maxCx, sel.maxCz);
            items.push_back(ContextMenuItem::makeInfo(buf));
            snprintf(buf, sizeof(buf), "Size: %dx%d (%d chunks)",
                     sel.width(), sel.height(), sel.count());
            items.push_back(ContextMenuItem::makeInfo(buf));
            items.push_back(ContextMenuItem::makeSeparator());

            // 统计选择区域内的数据
            int both = 0, vanOnly = 0, gpuOnly = 0, beard = 0;
            for (int cz = sel.minCz; cz <= sel.maxCz; ++cz) {
                for (int cx = sel.minCx; cx <= sel.maxCx; ++cx) {
                    auto* info = backend->getChunkStatus(cx, cz);
                    if (!info) continue;
                    if (info->hasVanilla && info->hasGpu) both++;
                    else if (info->hasVanilla) vanOnly++;
                    else if (info->hasGpu) gpuOnly++;
                    if (info->hasBeardifier) beard++;
                }
            }
            snprintf(buf, sizeof(buf), "Both: %d  Van: %d  GPU: %d",
                     both, vanOnly, gpuOnly);
            items.push_back(ContextMenuItem::makeInfo(buf));
            snprintf(buf, sizeof(buf), "Beardifier: %d", beard);
            items.push_back(ContextMenuItem::makeInfo(buf));
            items.push_back(ContextMenuItem::makeSeparator());

            // 导出按钮
            auto dir = setup->benchDir_;
            int totalData = both + vanOnly + gpuOnly;
            if (totalData == 0) return items;

            // 时间戳
            auto now = std::chrono::system_clock::now();
            auto t = std::chrono::system_clock::to_time_t(now);
            struct tm lt;
            localtime_s(&lt, &t);
            char ts[32];
            snprintf(ts, sizeof(ts), "%04d%02d%02d_%02d%02d%02d",
                     lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                     lt.tm_hour, lt.tm_min, lt.tm_sec);

            char regionTag[64];
            snprintf(regionTag, sizeof(regionTag), "%d_%d_%d_%d",
                     sel.minCx, sel.minCz, sel.maxCx, sel.maxCz);

            // VOX 导出: 限制 255 块范围
            int xBlocks = (sel.maxCx - sel.minCx + 1) * 16;
            int zBlocks = (sel.maxCz - sel.minCz + 1) * 16;
            bool voxOk = (xBlocks <= 256 && zBlocks <= 256);

            if (voxOk) {
                items.push_back(ContextMenuItem::makeButton(
                    "Export .vox (3 files)", [=]() {
                        namespace fs = std::filesystem;
                        // 创建目录: {benchDir}/vox/{region}_{timestamp}/
                        char subdir[256];
                        snprintf(subdir, sizeof(subdir), "%s_%s", regionTag, ts);
                        fs::path voxDir = fs::path(dir) / "vox" / subdir;
                        fs::create_directories(voxDir);

                        auto doVox = [&](VoxSource src, const char* name) {
                            VoxExporter::ExportParams p;
                            p.benchDir = dir;
                            p.source = src;
                            p.minCx = sel.minCx; p.minCz = sel.minCz;
                            p.maxCx = sel.maxCx; p.maxCz = sel.maxCz;
                            p.outputPath = (voxDir / (std::string(name) + ".vox")).string();
                            p.enableDebugLayer = true;
                            VoxExporter::exportVox(p);
                        };
                        doVox(VoxSource::Vanilla, "vanilla");
                        doVox(VoxSource::Gpu, "gpu");
                        if (both > 0) doVox(VoxSource::Diff, "diff");
                    }));
            } else {
                char msg[128];
                snprintf(msg, sizeof(msg), ".vox unavailable (%dx%d > 256)", xBlocks, zBlocks);
                items.push_back(ContextMenuItem::makeInfo(msg));
            }

            // GOX 导出: 无尺寸限制
            items.push_back(ContextMenuItem::makeButton(
                "Export .gox (multi-layer)", [=]() {
                    namespace fs = std::filesystem;
                    fs::path goxDir = fs::path(dir) / "gox";
                    fs::create_directories(goxDir);

                    GoxExporter::ExportParams gp;
                    gp.benchDir = dir;
                    gp.minCx = sel.minCx; gp.minCz = sel.minCz;
                    gp.maxCx = sel.maxCx; gp.maxCz = sel.maxCz;
                    gp.layerVanilla = true;
                    gp.layerGpu = true;
                    gp.layerDiff = (both > 0);
                    gp.enableDebugLayer = true;

                    char outName[256];
                    snprintf(outName, sizeof(outName), "%s_%s.gox", regionTag, ts);
                    gp.outputPath = (goxDir / outName).string();
                    GoxExporter::exportGox(gp);
                }));

            return items;
        }
    };
    BenchSelectionHandler selHandler_;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_BENCHMARK_SETUP_H
