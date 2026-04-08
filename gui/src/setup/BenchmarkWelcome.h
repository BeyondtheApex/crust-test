/**
 * BenchmarkWelcome.h - Benchmark 后端欢迎面板
 *
 * 扫描 crust_dumps/benchmark/ 下的存档，记住最近路径
 */

#ifndef CRUST_GUI_BENCHMARK_WELCOME_H
#define CRUST_GUI_BENCHMARK_WELCOME_H

#include <crust/gui/IWelcomePanel.h>
#include "BenchmarkSetup.h"
#include <imgui.h>

#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace crust {
namespace gui {

class BenchmarkWelcome : public IWelcomePanel {
public:
    BenchmarkWelcome() {
        memset(pathBuf_, 0, sizeof(pathBuf_));
        // 自动加载最近路径
        std::string recent = loadRecentPath();
        if (!recent.empty()) {
            strncpy(pathBuf_, recent.c_str(), sizeof(pathBuf_) - 1);
            rescan();
        }
    }

    const char* getName() const override { return "Benchmark"; }

    std::unique_ptr<IBackendSetup> render() override {
        float totalW = ImGui::GetContentRegionAvail().x;
        float leftW = 180;
        float rightW = totalW - leftW - 15;

        // === 左列: 路径管理 ===
        ImGui::BeginChild("##bench_left", ImVec2(leftW, 0), false);
        renderPathControls();
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();

        // === 右列: 存档列表 ===
        ImGui::BeginChild("##bench_right", ImVec2(rightW, 0), false);
        auto result = renderArchiveList();
        ImGui::EndChild();

        return result;
    }

private:
    struct BenchmarkEntry {
        std::string path;
        std::string dirName;
        std::string mode;
        int64_t seed = 0;
        int centerX = 0, centerZ = 0, radius = 0;
        int chunkCount = 0;
        bool hasMetadata = false;
    };

    char pathBuf_[512];
    std::vector<BenchmarkEntry> entries_;
    bool scanned_ = false;

    // ---- 路径控制面板 ----
    void renderPathControls() {
        ImGui::TextDisabled("Benchmark Path");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        bool pathChanged = ImGui::InputTextWithHint("##bpath", "crust_dumps dir...",
            pathBuf_, sizeof(pathBuf_), ImGuiInputTextFlags_EnterReturnsTrue);

        float btnW = ImGui::GetContentRegionAvail().x;
        if (ImGui::Button("Browse...", ImVec2(btnW, 0))) {
#ifdef _WIN32
            char path[MAX_PATH] = {};
            BROWSEINFOA bi = {};
            bi.lpszTitle = "Select crust_dumps Directory";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
            if (pidl) {
                SHGetPathFromIDListA(pidl, path);
                CoTaskMemFree(pidl);
                strncpy(pathBuf_, path, sizeof(pathBuf_) - 1);
                pathChanged = true;
            }
#endif
        }

        if (pathChanged && pathBuf_[0]) {
            saveRecentPath(pathBuf_);
            rescan();
        }

        if (ImGui::Button("Rescan", ImVec2(btnW, 0)) && pathBuf_[0]) {
            rescan();
        }
    }

    // ---- 存档列表 ----
    std::unique_ptr<IBackendSetup> renderArchiveList() {
        if (!scanned_) {
            ImGui::TextDisabled("Enter crust_dumps path to scan");
            return nullptr;
        }
        if (entries_.empty()) {
            ImGui::TextDisabled("No benchmark archives found");
            return nullptr;
        }

        ImGui::TextDisabled("Archives (%d)", static_cast<int>(entries_.size()));
        ImGui::Spacing();

        for (size_t i = 0; i < entries_.size(); ++i) {
            auto& e = entries_[i];
            ImGui::PushID(static_cast<int>(i));

            char label[256];
            if (e.hasMetadata) {
                snprintf(label, sizeof(label),
                    "%s\n  %s | %d chunks | seed %lld | center(%d,%d) r=%d",
                    e.dirName.c_str(), e.mode.c_str(), e.chunkCount,
                    static_cast<long long>(e.seed),
                    e.centerX, e.centerZ, e.radius);
            } else {
                snprintf(label, sizeof(label),
                    "%s\n  (no metadata)", e.dirName.c_str());
            }

            if (ImGui::Selectable(label, false, 0, ImVec2(0, 38))) {
                saveRecentPath(pathBuf_);
                ImGui::PopID();
                return std::make_unique<BenchmarkSetup>(e.path);
            }
            ImGui::Separator();
            ImGui::PopID();
        }

        return nullptr;
    }

    // ---- 扫描 ----
    void rescan() {
        namespace fs = std::filesystem;
        entries_.clear();
        scanned_ = true;

        fs::path benchDir = fs::path(pathBuf_) / "benchmark";
        if (!fs::is_directory(benchDir)) {
            // 尝试 pathBuf_ 本身是单个存档
            if (fs::exists(fs::path(pathBuf_) / "metadata.json")) {
                BenchmarkEntry e;
                e.path = pathBuf_;
                e.dirName = fs::path(pathBuf_).filename().string();
                parseMetadata((fs::path(pathBuf_) / "metadata.json").string(), e);
                entries_.push_back(std::move(e));
            }
            return;
        }

        for (auto& dir : fs::directory_iterator(benchDir)) {
            if (!dir.is_directory()) continue;
            BenchmarkEntry e;
            e.path = dir.path().string();
            e.dirName = dir.path().filename().string();
            auto meta = dir.path() / "metadata.json";
            if (fs::exists(meta))
                parseMetadata(meta.string(), e);
            entries_.push_back(std::move(e));
        }

        std::sort(entries_.begin(), entries_.end(),
            [](const BenchmarkEntry& a, const BenchmarkEntry& b) {
                return a.dirName > b.dirName;
            });
    }

    // ---- metadata.json 轻量解析 ----
    static void parseMetadata(const std::string& path, BenchmarkEntry& e) {
        std::ifstream f(path);
        if (!f) return;
        std::string c((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());
        e.hasMetadata = true;

        auto str = [&](const char* key) -> std::string {
            auto pos = c.find(std::string("\"") + key + "\"");
            if (pos == std::string::npos) return "";
            pos = c.find(':', pos); if (pos == std::string::npos) return "";
            auto q1 = c.find('"', pos + 1); if (q1 == std::string::npos) return "";
            auto q2 = c.find('"', q1 + 1);  if (q2 == std::string::npos) return "";
            return c.substr(q1 + 1, q2 - q1 - 1);
        };
        auto num = [&](const char* key) -> int64_t {
            auto pos = c.find(std::string("\"") + key + "\"");
            if (pos == std::string::npos) return 0;
            pos = c.find(':', pos); if (pos == std::string::npos) return 0;
            pos++;
            while (pos < c.size() && (c[pos] == ' ' || c[pos] == '\t')) pos++;
            return std::atoll(c.c_str() + pos);
        };

        e.mode = str("mode");
        e.seed = num("seed");
        e.centerX = static_cast<int>(num("centerX"));
        e.centerZ = static_cast<int>(num("centerZ"));
        e.radius = static_cast<int>(num("radius"));
        e.chunkCount = static_cast<int>(num("chunkCount"));
    }

    // ---- 配置持久化 ----
    static std::string configPath() {
#ifdef _WIN32
        char buf[512] = {};
        GetModuleFileNameA(nullptr, buf, sizeof(buf));
        std::string p(buf);
        auto s = p.find_last_of("\\/");
        if (s != std::string::npos) p = p.substr(0, s + 1);
        return p + "crust_gui_recent.ini";
#else
        return "crust_gui_recent.ini";
#endif
    }

    static std::string loadRecentPath() {
        std::ifstream f(configPath());
        if (!f) return "";
        std::string line;
        while (std::getline(f, line)) {
            if (line.rfind("dumps_path=", 0) == 0)
                return line.substr(11);
        }
        return "";
    }

    static void saveRecentPath(const std::string& path) {
        std::ofstream f(configPath());
        if (f) f << "dumps_path=" << path << "\n";
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_BENCHMARK_WELCOME_H
