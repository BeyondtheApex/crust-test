/**
 * BenchmarkInfoPlugin.h - 基准测试信息面板
 *
 * 显示 benchmark 元数据、文件夹选择、统计信息
 */

#ifndef CRUST_GUI_BENCHMARK_INFO_PLUGIN_H
#define CRUST_GUI_BENCHMARK_INFO_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include "../../backends/benchmark/BenchmarkBackend.h"
#include "../../backends/benchmark/GpuGenerationRunner.h"
#include <imgui.h>
#include <string>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#endif

namespace crust {
namespace gui {

class BenchmarkInfoPlugin : public IGuiPlugin {
public:
    explicit BenchmarkInfoPlugin(BenchmarkBackend* backend)
        : backend_(backend) {}
    ~BenchmarkInfoPlugin() override = default;

    void setRefreshCallback(std::function<void()> cb) { refreshCallback_ = std::move(cb); }

    PluginInfo getInfo() const override {
        return PluginInfo{
            "Benchmark Info",
            "benchmark_info",
            "Benchmark",
            "1.0.0",
            visible_
        };
    }

    void initialize(IVoxelSource* source) override {
        (void)source;
    }

    void shutdown() override {}

    bool isVisible() const override { return visible_; }
    void setVisible(bool visible) override { visible_ = visible; }

    void render(float) override {
        if (!visible_) return;

        ImGui::SetNextWindowSize(ImVec2(360, 400), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Benchmark Info", &visible_)) {
            ImGui::End();
            return;
        }

        renderFolderPicker();
        ImGui::Separator();

        if (backend_ && backend_->isConnected()) {
            renderMetadata();
            ImGui::Separator();
            renderStats();
            ImGui::Separator();
            renderPerformance();
            ImGui::Separator();
            renderGpuGeneration();
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f),
                               "No benchmark data loaded.");
            ImGui::TextWrapped(
                "Click 'Browse...' to select a benchmark export directory "
                "containing metadata.json.");
        }

        ImGui::End();
    }

private:
    BenchmarkBackend* backend_ = nullptr;
    bool visible_ = true;
    char pathBuf_[512] = {};
    GpuGenerationRunner gpuRunner_;
    bool recordTasks_ = true;  // 默认启用任务记录
    std::function<void()> refreshCallback_; // 生成完成后刷新地图

    void renderFolderPicker() {
        ImGui::Text("Benchmark Directory:");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 80);
        ImGui::InputText("##dir", pathBuf_, sizeof(pathBuf_));
        ImGui::SameLine();

        if (ImGui::Button("Browse...")) {
            std::string folder = openFolderDialog();
            if (!folder.empty()) {
                strncpy(pathBuf_, folder.c_str(), sizeof(pathBuf_) - 1);
                pathBuf_[sizeof(pathBuf_) - 1] = '\0';
                connectToDir(pathBuf_);
            }
        }

        // 按 Enter 加载
        if (ImGui::IsItemDeactivatedAfterEdit() || 
            (ImGui::IsKeyPressed(ImGuiKey_Enter) && pathBuf_[0])) {
            connectToDir(pathBuf_);
        }
    }

    void connectToDir(const char* dir) {
        if (!backend_) return;
        backend_->disconnect();
        backend_->setBenchmarkDir(dir);
        backend_->connect();
    }

    void renderMetadata() {
        const auto& m = backend_->getMetadata();
        ImGui::Text("Mode:   %s", m.mode.c_str());
        ImGui::Text("Seed:   %lld", static_cast<long long>(m.seed));
        ImGui::Text("Center: (%d, %d)", m.centerX, m.centerZ);
        ImGui::Text("Radius: %d chunks", m.radius);
        ImGui::Text("Total:  %d chunks", m.chunkCount);
        if (m.chunksWithBeardifier > 0) {
            ImGui::Text("Beardifier: %d chunks", m.chunksWithBeardifier);
        }
    }

    void renderStats() {
        ImGui::Text("Loaded Data Statistics:");
        const auto& chunks = backend_->getAllChunks();
        int both = 0, vanOnly = 0, gpuOnly = 0, beard = 0;
        for (auto& [k, info] : chunks) {
            if (info.hasVanilla && info.hasGpu) both++;
            else if (info.hasVanilla) vanOnly++;
            else if (info.hasGpu) gpuOnly++;
            if (info.hasBeardifier) beard++;
        }
        ImGui::BulletText("Both vanilla+GPU: %d", both);
        ImGui::BulletText("Vanilla only:     %d", vanOnly);
        ImGui::BulletText("GPU only:         %d", gpuOnly);
        ImGui::BulletText("With beardifier:  %d", beard);

        int32_t minCx, minCz, maxCx, maxCz;
        backend_->getChunkBounds(minCx, minCz, maxCx, maxCz);
        ImGui::Separator();
        ImGui::Text("Bounds: (%d,%d) to (%d,%d)", minCx, minCz, maxCx, maxCz);
        ImGui::Text("Size: %dx%d chunks", maxCx - minCx + 1, maxCz - minCz + 1);
    }

    // ---- 性能对比 ----
    void renderPerformance() {
        if (!ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        auto benchDir = backend_->getBenchmarkDir();
        // 读取 metadata.json 中的 vanilla 性能
        loadVanillaPerf(benchDir);
        // 读取 GPU 性能
        loadGpuPerf(benchDir);

        if (vanPerfLoaded_) {
            ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "Vanilla (Java):");
            ImGui::BulletText("Wall time: %.1f ms", vanWallTimeMs_);
            ImGui::BulletText("Throughput: %.0f chunks/sec", vanChunksPerSec_);
        } else {
            ImGui::TextDisabled("Vanilla perf: N/A");
        }

        if (gpuPerfLoaded_) {
            ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "GPU (Native):");
            ImGui::BulletText("Total time: %.1f ms", gpuTotalTimeMs_);
            ImGui::BulletText("Throughput: %.0f chunks/sec", gpuChunksPerSec_);
            ImGui::BulletText("Throughput: %.0f sections/sec", gpuSectionsPerSec_);
        } else {
            ImGui::TextDisabled("GPU perf: N/A");
        }

        if (vanPerfLoaded_ && gpuPerfLoaded_ && vanChunksPerSec_ > 0) {
            float speedup = static_cast<float>(gpuChunksPerSec_ / vanChunksPerSec_);
            ImVec4 col = speedup >= 1.0f ? ImVec4(0.2f, 1.0f, 0.2f, 1.0f)
                                         : ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
            ImGui::TextColored(col, "Speedup: %.1fx", speedup);
        }
    }

    // ---- GPU 生成按钮 ----
    void renderGpuGeneration() {
        if (!ImGui::CollapsingHeader("GPU Generation", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        auto runnerStatus = gpuRunner_.getStatus();

        // 检查是否已有 GPU 数据
        bool hasGpuData = false;
        for (auto& [k, info] : backend_->getAllChunks()) {
            if (info.hasGpu) { hasGpuData = true; break; }
        }

        if (hasGpuData && runnerStatus != GpuRunnerStatus::Running) {
            backend_->gpuOverlay().active = false;
            ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "GPU data available");
            if (runnerStatus == GpuRunnerStatus::Complete) {
                auto prog = gpuRunner_.getProgress();
                if (prog.pass1ThroughputChunks > 0)
                    ImGui::Text("Pass1: %.0f chunks/sec", prog.pass1ThroughputChunks);
                if (prog.pass2ThroughputChunks > 0)
                    ImGui::Text("Pass2: %.0f chunks/sec", prog.pass2ThroughputChunks);
                // 刷新数据
                if (!gpuGenRefreshed_) {
                    gpuGenRefreshed_ = true;
                    backend_->disconnect();
                    backend_->connect();
                    gpuPerfLoaded_ = false;
                    if (refreshCallback_) refreshCallback_();
                }
            }
            ImGui::Spacing();
            ImGui::Checkbox("Record Tasks##regen", &recordTasks_);
            if (ImGui::Button("Regenerate Data", ImVec2(-1, 0))) {
                gpuRunner_.destroy();
                gpuGenRefreshed_ = false;
                startGpuGeneration(GpuRunMode::Pass1Only);
            }
            ImGui::SetItemTooltip("Re-run pass 1 only (generate + export blocks)");
            if (ImGui::Button("Retest Speed", ImVec2(-1, 0))) {
                gpuRunner_.destroy();
                gpuGenRefreshed_ = false;
                startGpuGeneration(GpuRunMode::Pass2Only);
            }
            ImGui::SetItemTooltip("Re-run pass 2 only (performance benchmark)");
            if (!gpuStartError_.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                   "Start failed: %s", gpuStartError_.c_str());
            }
            return;
        }

        if (runnerStatus == GpuRunnerStatus::Running) {
            auto prog = gpuRunner_.getProgress();

            // 更新地图叠加层
            auto& ov = backend_->gpuOverlay();
            ov.active = true;
            ov.currentPass = (prog.phase == GpuRunnerPhase::Pass2Perf) ? 1 : 0;
            ov.chunksProcessed = prog.chunksProcessed;
            ov.totalChunks = prog.totalChunks;

            // 显示当前阶段
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.4f, 1.0f), "%s",
                               gpuPhaseString(prog.phase));

            // 只有进入批处理阶段才显示进度条
            if (prog.phase == GpuRunnerPhase::Pass1Gen ||
                prog.phase == GpuRunnerPhase::Pass2Perf) {
                float frac = prog.progressFraction();
                char overlay[80];
                snprintf(overlay, sizeof(overlay), "%d / %d chunks (batch %d/%d)",
                         prog.chunksProcessed, prog.totalChunks,
                         prog.currentBatch + 1, prog.totalBatches);
                ImGui::ProgressBar(frac, ImVec2(-1, 0), overlay);
            } else {
                // 初始化阶段显示加载动画
                ImGui::ProgressBar(-1.0f * (float)ImGui::GetTime(), ImVec2(-1, 0), "");
            }
            ImGui::Text("Elapsed: %.1f s", prog.elapsedMs / 1000.0);
        } else if (runnerStatus == GpuRunnerStatus::Complete) {
            backend_->gpuOverlay().active = false;
            auto prog = gpuRunner_.getProgress();
            ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.2f, 1.0f), "Generation complete!");
            if (prog.pass1ThroughputChunks > 0)
                ImGui::Text("Pass1: %.0f chunks/sec", prog.pass1ThroughputChunks);
            if (prog.pass2ThroughputChunks > 0)
                ImGui::Text("Pass2: %.0f chunks/sec", prog.pass2ThroughputChunks);
            // 刷新数据
            if (!gpuGenRefreshed_) {
                gpuGenRefreshed_ = true;
                backend_->disconnect();
                backend_->connect();
                gpuPerfLoaded_ = false;
                if (refreshCallback_) refreshCallback_();
            }
            ImGui::Spacing();
            ImGui::Checkbox("Record Tasks##complete", &recordTasks_);
            if (ImGui::Button("Regenerate Data", ImVec2(-1, 0))) {
                gpuRunner_.destroy();
                startGpuGeneration(GpuRunMode::Pass1Only);
            }
            ImGui::SetItemTooltip("Re-run pass 1 only (generate + export blocks)");
            if (ImGui::Button("Retest Speed", ImVec2(-1, 0))) {
                gpuRunner_.destroy();
                startGpuGeneration(GpuRunMode::Pass2Only);
            }
            ImGui::SetItemTooltip("Re-run pass 2 only (performance benchmark)");
        } else if (runnerStatus == GpuRunnerStatus::Error) {
            backend_->gpuOverlay().active = false;
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                               "Error: %s", gpuRunner_.getError().c_str());
            if (ImGui::Button("Retry", ImVec2(-1, 0))) {
                gpuRunner_.destroy();
                gpuGenRefreshed_ = false;
            }
        } else {
            backend_->gpuOverlay().active = false;
            // Idle — 显示生成按钮
            ImGui::Checkbox("Record Tasks", &recordTasks_);
            ImGui::SetItemTooltip("Export task bin files to task_dumps/ for debugging");
            if (ImGui::Button("Generate GPU Data", ImVec2(-1, 30))) {
                startGpuGeneration(GpuRunMode::BothPasses);
            }
            if (!gpuStartError_.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                                   "Start failed: %s", gpuStartError_.c_str());
            }
            if (!gpuRunner_.isLoaded()) {
                ImGui::TextDisabled("(Will load crust_native.dll)");
            }
            ImGui::TextWrapped("Run GPU world generation for this benchmark area. "
                               "Results will be saved to gpu_block_results/ and gpu_biome_results/.");
        }
    }

    bool gpuGenRefreshed_ = false;
    std::string gpuStartError_;

    void startGpuGeneration(GpuRunMode mode = GpuRunMode::BothPasses) {
        gpuStartError_.clear();
        gpuGenRefreshed_ = false;
        if (!backend_ || !backend_->isConnected()) {
            gpuStartError_ = "Backend not connected";
            return;
        }
        if (!gpuRunner_.isLoaded()) {
            auto benchDir = backend_->getBenchmarkDir();
            auto tryPath = std::filesystem::path(benchDir) / "../native/crust_native.dll";
            if (std::filesystem::exists(tryPath)) {
                gpuRunner_.setDllPath(tryPath.string());
            }
            if (!gpuRunner_.loadDll()) {
                gpuStartError_ = gpuRunner_.getError();
                return;
            }
        }
        if (!gpuRunner_.create(backend_->getBenchmarkDir())) {
            gpuStartError_ = gpuRunner_.getError();
            return;
        }
        gpuRunner_.setMode(mode);
        gpuRunner_.setRecordTasks(recordTasks_);
        if (!gpuRunner_.start()) {
            gpuStartError_ = gpuRunner_.getError();
            return;
        }
    }

    // ---- 性能数据加载 ----
    bool vanPerfLoaded_ = false;
    double vanWallTimeMs_ = 0, vanChunksPerSec_ = 0;

    bool gpuPerfLoaded_ = false;
    double gpuTotalTimeMs_ = 0, gpuChunksPerSec_ = 0, gpuSectionsPerSec_ = 0;

    std::string lastPerfDir_;  // 用于缓存，目录变化时重新加载

    void loadVanillaPerf(const std::string& dir) {
        if (vanPerfLoaded_ && lastPerfDir_ == dir) return;
        vanPerfLoaded_ = false;
        lastPerfDir_ = dir;
        // metadata.json 中的 statistics.wallTimeMs 和 effectiveChunksPerSec
        auto path = std::filesystem::path(dir) / "metadata.json";
        if (!std::filesystem::exists(path)) return;
        std::ifstream f(path);
        if (!f) return;
        std::string json((std::istreambuf_iterator<char>(f)), {});
        vanWallTimeMs_ = 0; vanChunksPerSec_ = 0;
        // 简单查找 statistics 段
        auto pos = json.find("\"wallTimeMs\":");
        if (pos != std::string::npos) {
            auto v = jsonValue(json, "wallTimeMs");
            if (!v.empty()) { try { vanWallTimeMs_ = std::stod(v); } catch(...) {} }
        }
        pos = json.find("\"effectiveChunksPerSec\":");
        if (pos != std::string::npos) {
            auto v = jsonValue(json, "effectiveChunksPerSec");
            if (!v.empty()) { try { vanChunksPerSec_ = std::stod(v); } catch(...) {} }
        }
        vanPerfLoaded_ = (vanWallTimeMs_ > 0 || vanChunksPerSec_ > 0);
    }

    void loadGpuPerf(const std::string& dir) {
        if (gpuPerfLoaded_) return;
        // 尝试 performance_stats_scheduler.json 或 performance_stats.json
        for (const char* name : {"performance_stats_scheduler.json", "performance_stats.json"}) {
            auto path = std::filesystem::path(dir) / name;
            if (!std::filesystem::exists(path)) continue;
            std::ifstream f(path);
            if (!f) continue;
            std::string json((std::istreambuf_iterator<char>(f)), {});
            // 从 pass1 或 pass2 读取吞吐量
            auto readTp = [&](const std::string& section) -> bool {
                auto sp = json.find("\"" + section + "\":");
                if (sp == std::string::npos) return false;
                auto se = json.find("}", sp);
                if (se == std::string::npos) return false;
                auto sub = json.substr(sp, se - sp + 1);
                auto tv = jsonValue(sub, "totalTimeMs");
                auto cv = jsonValue(sub, "throughputChunks");
                auto sv = jsonValue(sub, "throughputSections");
                if (tv.empty() && cv.empty()) return false;
                try {
                    if (!tv.empty()) gpuTotalTimeMs_ = std::stod(tv);
                    if (!cv.empty()) gpuChunksPerSec_ = std::stod(cv);
                    if (!sv.empty()) gpuSectionsPerSec_ = std::stod(sv);
                } catch (...) { return false; }
                return true;
            };
            if (readTp("pass1") || readTp("pass2")) {
                gpuPerfLoaded_ = true;
                return;
            }
        }
    }

    static std::string jsonValue(const std::string &json, const std::string &key) {
        std::string sk = "\"" + key + "\":";
        auto pos = json.find(sk);
        if (pos == std::string::npos) return "";
        pos += sk.size();
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) pos++;
        if (pos >= json.size()) return "";
        if (json[pos] == '"') {
            auto end = json.find('"', pos + 1);
            return end == std::string::npos ? "" : json.substr(pos + 1, end - pos - 1);
        }
        auto end = pos;
        while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n') end++;
        return json.substr(pos, end - pos);
    }

    static std::string openFolderDialog() {
#ifdef _WIN32
        char path[MAX_PATH] = {};
        BROWSEINFOA bi = {};
        bi.lpszTitle = "Select Benchmark Directory";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
        if (pidl) {
            SHGetPathFromIDListA(pidl, path);
            CoTaskMemFree(pidl);
            return std::string(path);
        }
#endif
        return "";
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_BENCHMARK_INFO_PLUGIN_H
