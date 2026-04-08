/**
 * VoxelViewerPlugin.h - 体素文件查看器面板
 *
 * 管理 MagicaVoxel / goxel 路径，浏览已导出的 .vox/.gox 文件
 * 支持打开查看和删除操作
 */

#ifndef CRUST_GUI_VOXEL_VIEWER_PLUGIN_H
#define CRUST_GUI_VOXEL_VIEWER_PLUGIN_H

#include <crust/gui/IGuiPlugin.h>
#include "../../backends/benchmark/BenchmarkBackend.h"
#include "../../backends/benchmark/VoxExporter.h"
#include "../../backends/benchmark/GoxExporter.h"
#include <imgui.h>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <commdlg.h>
#endif

namespace crust {
namespace gui {

class VoxelViewerPlugin : public IGuiPlugin {
public:
    explicit VoxelViewerPlugin(BenchmarkBackend* backend)
        : backend_(backend) {
        loadConfig();
    }
    ~VoxelViewerPlugin() override = default;

    PluginInfo getInfo() const override {
        return {"Voxel Viewer", "voxel_viewer", "Benchmark", "1.0.0", visible_};
    }

    void initialize(IVoxelSource*) override {}
    void shutdown() override {}
    bool isVisible() const override { return visible_; }
    void setVisible(bool v) override { visible_ = v; }

    void render(float) override {
        if (!visible_) return;
        ImGui::Begin("Voxel Viewer", &visible_);

        renderExePaths();
        ImGui::Separator();

        if (backend_ && backend_->isConnected()) {
            if (ImGui::Button("Refresh")) rescan();
            ImGui::SameLine();
            ImGui::TextDisabled("(%d vox, %d gox)", (int)voxEntries_.size(), (int)goxEntries_.size());
            ImGui::Separator();

            renderVoxSection();
            ImGui::Spacing();
            renderGoxSection();
        } else {
            ImGui::TextDisabled("No benchmark data loaded");
        }

        ImGui::End();
    }

private:
    BenchmarkBackend* backend_;
    bool visible_ = true;
    bool needRescan_ = true;

    char magicaVoxelPath_[512] = {};
    char goxelPath_[512] = {};

    struct VoxEntry {
        std::string folderName;   // 子文件夹名
        std::string folderPath;   // 完整路径
        bool hasVanilla = false;
        bool hasGpu = false;
        bool hasDiff = false;
    };

    struct GoxEntry {
        std::string fileName;
        std::string filePath;
    };

    std::vector<VoxEntry> voxEntries_;
    std::vector<GoxEntry> goxEntries_;

    /** 从 folderName/fileName 解析区域坐标 (格式: minCx_minCz_maxCx_maxCz_timestamp) */
    static bool parseRegion(const std::string& name, int32_t& minCx, int32_t& minCz,
                            int32_t& maxCx, int32_t& maxCz) {
        // 用 sscanf 解析前 4 个整数
        int a, b, c, d;
        if (sscanf(name.c_str(), "%d_%d_%d_%d", &a, &b, &c, &d) == 4) {
            minCx = a; minCz = b; maxCx = c; maxCz = d;
            return true;
        }
        return false;
    }

    // ---- exe 路径设置 ----
    void renderExePaths() {
        ImGui::TextDisabled("Viewer Paths");

        float w = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(w - 100);
        if (ImGui::InputTextWithHint("##mvpath", "MagicaVoxel.exe path...",
                magicaVoxelPath_, sizeof(magicaVoxelPath_),
                ImGuiInputTextFlags_EnterReturnsTrue)) {
            saveConfig();
        }
        ImGui::SameLine();
        if (ImGui::Button("...##mv", ImVec2(40, 0))) {
            browseExe("Select MagicaVoxel.exe", magicaVoxelPath_, sizeof(magicaVoxelPath_));
            saveConfig();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("MV");

        ImGui::SetNextItemWidth(w - 100);
        if (ImGui::InputTextWithHint("##gxpath", "goxel.exe path...",
                goxelPath_, sizeof(goxelPath_),
                ImGuiInputTextFlags_EnterReturnsTrue)) {
            saveConfig();
        }
        ImGui::SameLine();
        if (ImGui::Button("...##gx", ImVec2(40, 0))) {
            browseExe("Select goxel.exe", goxelPath_, sizeof(goxelPath_));
            saveConfig();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("GX");
    }

    // ---- VOX 文件列表 ----
    void renderVoxSection() {
        if (needRescan_) rescan();

        if (!ImGui::CollapsingHeader("VOX Exports", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        if (voxEntries_.empty()) {
            ImGui::TextDisabled("  No .vox exports found");
            return;
        }

        for (size_t i = 0; i < voxEntries_.size(); ++i) {
            auto& e = voxEntries_[i];
            ImGui::PushID(static_cast<int>(i));

            // 第一行：名称（不换行，截断显示）
            ImGui::TextUnformatted(e.folderName.c_str());

            // 第二行：按钮
            if (e.hasVanilla && magicaVoxelPath_[0]) {
                if (ImGui::SmallButton("V")) openVox(e, "vanilla.vox");
                ImGui::SameLine();
            }
            if (e.hasGpu && magicaVoxelPath_[0]) {
                if (ImGui::SmallButton("G")) openVox(e, "gpu.vox");
                ImGui::SameLine();
            }
            if (e.hasDiff && magicaVoxelPath_[0]) {
                if (ImGui::SmallButton("D")) openVox(e, "diff.vox");
                ImGui::SameLine();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
            if (ImGui::SmallButton("Del")) {
                namespace fs = std::filesystem;
                fs::remove_all(e.folderPath);
                needRescan_ = true;
            }
            ImGui::PopStyleColor();

            // Regen button
            ImGui::SameLine();
            int32_t rMinCx, rMinCz, rMaxCx, rMaxCz;
            if (parseRegion(e.folderName, rMinCx, rMinCz, rMaxCx, rMaxCz)) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.6f, 1.0f));
                if (ImGui::SmallButton("Re")) {
                    auto dir = backend_->getBenchmarkDir();
                    namespace fs = std::filesystem;
                    bool benchHasVanilla = fs::exists(fs::path(dir) / "block_results");
                    bool benchHasGpu = fs::exists(fs::path(dir) / "gpu_block_results");
                    auto doVox = [&](VoxSource src, const char* nm) {
                        VoxExporter::ExportParams p;
                        p.benchDir = dir;
                        p.source = src;
                        p.minCx = rMinCx; p.minCz = rMinCz;
                        p.maxCx = rMaxCx; p.maxCz = rMaxCz;
                        p.outputPath = (std::filesystem::path(e.folderPath) / (std::string(nm) + ".vox")).string();
                        VoxExporter::exportVox(p);
                    };
                    if (benchHasVanilla) doVox(VoxSource::Vanilla, "vanilla");
                    if (benchHasGpu)     doVox(VoxSource::Gpu, "gpu");
                    if (benchHasVanilla && benchHasGpu) doVox(VoxSource::Diff, "diff");
                    needRescan_ = true;
                }
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("Re-export VOX files for this region");
            }

            ImGui::Spacing();
            ImGui::PopID();
        }
    }

    // ---- GOX 文件列表 ----
    void renderGoxSection() {
        if (!ImGui::CollapsingHeader("GOX Exports", ImGuiTreeNodeFlags_DefaultOpen))
            return;

        if (goxEntries_.empty()) {
            ImGui::TextDisabled("  No .gox exports found");
            return;
        }

        for (size_t i = 0; i < goxEntries_.size(); ++i) {
            auto& e = goxEntries_[i];
            ImGui::PushID(static_cast<int>(i) + 10000);

            // 第一行：名称
            ImGui::TextUnformatted(e.fileName.c_str());

            // 第二行：按钮
            if (goxelPath_[0]) {
                if (ImGui::SmallButton("Open")) openGox(e);
                ImGui::SameLine();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
            if (ImGui::SmallButton("Del")) {
                namespace fs = std::filesystem;
                fs::remove(e.filePath);
                needRescan_ = true;
            }
            ImGui::PopStyleColor();

            // Regen button - 从文件名解析区域
            ImGui::SameLine();
            int32_t rMinCx, rMinCz, rMaxCx, rMaxCz;
            if (parseRegion(e.fileName, rMinCx, rMinCz, rMaxCx, rMaxCz)) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.6f, 1.0f));
                if (ImGui::SmallButton("Re")) {
                    auto dir = backend_->getBenchmarkDir();
                    GoxExporter::ExportParams gp;
                    gp.benchDir = dir;
                    gp.minCx = rMinCx; gp.minCz = rMinCz;
                    gp.maxCx = rMaxCx; gp.maxCz = rMaxCz;
                    gp.layerVanilla = true;
                    gp.layerGpu = true;
                    gp.layerDiff = true;
                    gp.outputPath = e.filePath;
                    GoxExporter::exportGox(gp);
                }
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("Re-export GOX file for this region");
            }

            ImGui::Spacing();
            ImGui::PopID();
        }
    }

    // ---- 操作 ----
    void openVox(const VoxEntry& e, const char* file) {
        auto path = (std::filesystem::path(e.folderPath) / file).string();
        char cmd[1024];
        snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", magicaVoxelPath_, path.c_str());
#ifdef _WIN32
        WinExec(cmd, SW_SHOW);
#else
        std::string bg = std::string(cmd) + " &";
        std::system(bg.c_str());
#endif
    }

    void openGox(const GoxEntry& e) {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", goxelPath_, e.filePath.c_str());
#ifdef _WIN32
        WinExec(cmd, SW_SHOW);
#else
        std::string bg = std::string(cmd) + " &";
        std::system(bg.c_str());
#endif
    }

    // ---- 扫描 ----
    void rescan() {
        namespace fs = std::filesystem;
        voxEntries_.clear();
        goxEntries_.clear();
        needRescan_ = false;

        if (!backend_ || !backend_->isConnected()) return;
        std::string benchDir = backend_->getBenchmarkDir();
        if (benchDir.empty()) return;

        // 扫描 vox/ 子文件夹
        fs::path voxDir = fs::path(benchDir) / "vox";
        if (fs::is_directory(voxDir)) {
            for (auto& dir : fs::directory_iterator(voxDir)) {
                if (!dir.is_directory()) continue;
                VoxEntry ve;
                ve.folderName = dir.path().filename().string();
                ve.folderPath = dir.path().string();
                ve.hasVanilla = fs::exists(dir.path() / "vanilla.vox");
                ve.hasGpu = fs::exists(dir.path() / "gpu.vox");
                ve.hasDiff = fs::exists(dir.path() / "diff.vox");
                voxEntries_.push_back(std::move(ve));
            }
            std::sort(voxEntries_.begin(), voxEntries_.end(),
                [](const VoxEntry& a, const VoxEntry& b) { return a.folderName > b.folderName; });
        }

        // 扫描 gox/ 文件
        fs::path goxDir = fs::path(benchDir) / "gox";
        if (fs::is_directory(goxDir)) {
            for (auto& f : fs::directory_iterator(goxDir)) {
                if (!f.is_regular_file()) continue;
                if (f.path().extension() != ".gox") continue;
                GoxEntry ge;
                ge.fileName = f.path().filename().string();
                ge.filePath = f.path().string();
                goxEntries_.push_back(std::move(ge));
            }
            std::sort(goxEntries_.begin(), goxEntries_.end(),
                [](const GoxEntry& a, const GoxEntry& b) { return a.fileName > b.fileName; });
        }
    }

    // ---- 文件浏览 ----
    static void browseExe(const char* title, char* buf, size_t bufSize) {
#ifdef _WIN32
        OPENFILENAMEA ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = "Executable Files\0*.exe\0All Files\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = static_cast<DWORD>(bufSize);
        ofn.lpstrTitle = title;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        GetOpenFileNameA(&ofn);
#endif
    }

    // ---- 配置持久化 ----
    static std::string configPath() {
#ifdef _WIN32
        char buf[512] = {};
        GetModuleFileNameA(nullptr, buf, sizeof(buf));
        std::string p(buf);
        auto s = p.find_last_of("\\/");
        if (s != std::string::npos) p = p.substr(0, s + 1);
        return p + "crust_gui_viewers.ini";
#else
        return "crust_gui_viewers.ini";
#endif
    }

    void loadConfig() {
        std::ifstream f(configPath());
        if (!f) return;
        std::string line;
        while (std::getline(f, line)) {
            if (line.rfind("magicavoxel=", 0) == 0)
                strncpy(magicaVoxelPath_, line.substr(12).c_str(), sizeof(magicaVoxelPath_) - 1);
            else if (line.rfind("goxel=", 0) == 0)
                strncpy(goxelPath_, line.substr(6).c_str(), sizeof(goxelPath_) - 1);
        }
    }

    void saveConfig() {
        std::ofstream f(configPath());
        if (!f) return;
        f << "magicavoxel=" << magicaVoxelPath_ << "\n";
        f << "goxel=" << goxelPath_ << "\n";
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_VOXEL_VIEWER_PLUGIN_H