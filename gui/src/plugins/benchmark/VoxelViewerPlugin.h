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
#include <dmtx.h>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <algorithm>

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
            ImGui::Spacing();
            renderDataMatrixScanner();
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

    // Data Matrix scanner state
    bool dmScanDone_ = false;
    bool dmScanOk_ = false;
    std::string dmStatusMsg_;
    std::string dmDecodedText_;
    int32_t dmChunkX_ = 0;
    int32_t dmChunkZ_ = 0;
    int dmImageW_ = 0, dmImageH_ = 0;
    int dmPayloadLen_ = 0;

    // Task lookup state
    bool dmTaskFound_ = false;
    uint32_t dmTaskId_ = 0;
    std::string dmDataBinPath_;
    std::string dmTaskBinPath_;
    int32_t dmTaskSectionCount_ = 0;
    int64_t dmTaskTimestamp_ = 0;
    struct TaskSectionEntry { int32_t chunkX, chunkZ, sectionY; };
    std::vector<TaskSectionEntry> dmTaskSections_;
    std::string dmCopyText_;  // 预构建的复制文本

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
                        p.enableDebugLayer = true;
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
                    gp.enableDebugLayer = true;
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

    // ---- Data Matrix Scanner ----
    void renderDataMatrixScanner() {
        if (!ImGui::CollapsingHeader("Data Matrix Scanner"))
            return;

        if (ImGui::Button("Scan Clipboard Image")) {
            scanClipboardDataMatrix();
        }

        if (dmScanDone_) {
            if (dmScanOk_) {
                ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Decoded OK");
                ImGui::Text("Chunk: (%d, %d)", dmChunkX_, dmChunkZ_);
                ImGui::Text("Block: (%d~%d, %d~%d)",
                    dmChunkX_ * 16, dmChunkX_ * 16 + 15,
                    dmChunkZ_ * 16, dmChunkZ_ * 16 + 15);

                if (dmTaskFound_) {
                    ImGui::Separator();
                    ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "Task ID: %u", dmTaskId_);
                    ImGui::Text("Data: %s", dmDataBinPath_.c_str());
                    ImGui::Text("Task: %s", dmTaskBinPath_.c_str());
                    ImGui::Text("Sections: %d", dmTaskSectionCount_);
                    if (dmTaskTimestamp_ > 0) {
                        ImGui::Text("Timestamp: %lld", static_cast<long long>(dmTaskTimestamp_));
                    }

                    // 列出该任务中的唯一 chunk 坐标
                    if (!dmTaskSections_.empty()) {
                        if (ImGui::TreeNode("Task Chunks")) {
                            int32_t prevCx = INT32_MIN, prevCz = INT32_MIN;
                            for (auto& s : dmTaskSections_) {
                                if (s.chunkX != prevCx || s.chunkZ != prevCz) {
                                    bool isTarget = (s.chunkX == dmChunkX_ && s.chunkZ == dmChunkZ_);
                                    if (isTarget) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1,1,0,1));
                                    ImGui::Text("  (%d, %d)", s.chunkX, s.chunkZ);
                                    if (isTarget) ImGui::PopStyleColor();
                                    prevCx = s.chunkX; prevCz = s.chunkZ;
                                }
                            }
                            ImGui::TreePop();
                        }
                    }

                    ImGui::Spacing();
                    if (ImGui::Button("Copy Info")) {
                        setClipboardText(dmCopyText_);
                    }
                } else {
                    ImGui::TextDisabled("No task index found");
                }
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", dmStatusMsg_.c_str());
            }
        } else {
            ImGui::TextDisabled("Click button to scan clipboard image");
        }
    }

    void scanClipboardDataMatrix() {
        dmScanDone_ = true;
        dmScanOk_ = false;
        dmDecodedText_.clear();
        dmTaskFound_ = false;
        dmTaskSections_.clear();
        dmCopyText_.clear();
        dmPayloadLen_ = 0;

        // Get clipboard image as grayscale pixels
        int width = 0, height = 0;
        std::vector<uint8_t> gray;
        if (!getClipboardImageGray(gray, width, height)) {
            dmStatusMsg_ = "No image in clipboard (clipboard empty or not an image)";
            return;
        }
        dmImageW_ = width;
        dmImageH_ = height;

        // Preprocess: binarize with Otsu threshold for cleaner decoding
        binarizeGray(gray, width, height);

        // Try all 4 flip orientations to handle mirrored/upside-down barcodes
        // (DataMatrix L-shape finder can be mirrored in ways rotation alone can't fix)
        bool decoded = tryDmtxDecode(gray, width, height);
        if (!decoded) {
            auto gfx = flipX(gray, width, height);
            decoded = tryDmtxDecode(gfx, width, height);
        }
        if (!decoded) {
            auto gfy = flipY(gray, width, height);
            decoded = tryDmtxDecode(gfy, width, height);
        }
        if (!decoded) {
            auto gfxy = flipX(flipY(gray, width, height), width, height);
            decoded = tryDmtxDecode(gfxy, width, height);
        }
        if (decoded) {
            lookupTaskInfo(dmChunkX_, dmChunkZ_);
        }
    }

    static std::vector<uint8_t> flipX(const std::vector<uint8_t>& gray, int w, int h) {
        std::vector<uint8_t> out(w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                out[y * w + x] = gray[y * w + (w - 1 - x)];
        return out;
    }

    static std::vector<uint8_t> flipY(const std::vector<uint8_t>& gray, int w, int h) {
        std::vector<uint8_t> out(w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                out[y * w + x] = gray[(h - 1 - y) * w + x];
        return out;
    }

    static void binarizeGray(std::vector<uint8_t>& gray, int w, int h) {
        // Compute Otsu threshold
        int histogram[256] = {};
        int total = w * h;
        for (int i = 0; i < total; ++i) histogram[gray[i]]++;

        double sum = 0;
        for (int i = 0; i < 256; ++i) sum += i * histogram[i];

        double sumB = 0;
        int wB = 0;
        double maxVariance = 0;
        int threshold = 128;

        for (int i = 0; i < 256; ++i) {
            wB += histogram[i];
            if (wB == 0) continue;
            int wF = total - wB;
            if (wF == 0) break;
            sumB += i * histogram[i];
            double mB = sumB / wB;
            double mF = (sum - sumB) / wF;
            double variance = static_cast<double>(wB) * wF * (mB - mF) * (mB - mF);
            if (variance > maxVariance) {
                maxVariance = variance;
                threshold = i;
            }
        }

        for (int i = 0; i < total; ++i)
            gray[i] = (gray[i] > threshold) ? 255 : 0;
    }

    bool tryDmtxDecode(const std::vector<uint8_t>& gray, int width, int height) {
        DmtxImage* img = dmtxImageCreate(const_cast<uint8_t*>(gray.data()), width, height, DmtxPack8bppK);
        if (!img) {
            char buf[128];
            snprintf(buf, sizeof(buf), "Failed to create dmtx image (%dx%d)", width, height);
            dmStatusMsg_ = buf;
            return false;
        }

        // Image data is top-down, but libdmtx expects bottom-left origin
        dmtxImageSetProp(img, DmtxPropImageFlip, DmtxFlipY);

        DmtxDecode* dec = dmtxDecodeCreate(img, 1);
        if (!dec) {
            dmtxImageDestroy(&img);
            dmStatusMsg_ = "Failed to create dmtx decoder";
            return false;
        }

        dmtxDecodeSetProp(dec, DmtxPropScanGap, 1);
        dmtxDecodeSetProp(dec, DmtxPropEdgeThresh, 5);

        DmtxRegion* reg = dmtxRegionFindNext(dec, nullptr);
        if (!reg) {
            dmtxDecodeDestroy(&dec);
            dmtxImageDestroy(&img);
            char buf[128];
            snprintf(buf, sizeof(buf), "No Data Matrix found in %dx%d image", width, height);
            dmStatusMsg_ = buf;
            return false;
        }

        DmtxMessage* msg = dmtxDecodeMatrixRegion(dec, reg, DmtxUndefined);
        dmtxRegionDestroy(&reg);

        if (!msg) {
            dmtxDecodeDestroy(&dec);
            dmtxImageDestroy(&img);
            dmStatusMsg_ = "Region found but decode failed (msg=null)";
            return false;
        }
        if (msg->outputIdx == 0) {
            dmtxMessageDestroy(&msg);
            dmtxDecodeDestroy(&dec);
            dmtxImageDestroy(&img);
            dmStatusMsg_ = "Region found but decoded 0 bytes";
            return false;
        }

        dmPayloadLen_ = static_cast<int>(msg->outputIdx);

        // Store raw hex for display (always, even if not 6 bytes)
        {
            char hex[256] = {};
            int len = (std::min)(static_cast<int>(msg->outputIdx), 80);
            for (int i = 0; i < len; ++i)
                snprintf(hex + i * 3, 4, "%02X ", msg->output[i]);
            dmDecodedText_ = hex;
        }

        // Try to parse as 6-byte packed chunk coordinates
        if (msg->outputIdx >= 6) {
            uint8_t* payload = msg->output;
            uint64_t packed = 0;
            packed |= static_cast<uint64_t>(payload[0]);
            packed |= static_cast<uint64_t>(payload[1]) << 8;
            packed |= static_cast<uint64_t>(payload[2]) << 16;
            packed |= static_cast<uint64_t>(payload[3]) << 24;
            packed |= static_cast<uint64_t>(payload[4]) << 32;
            packed |= static_cast<uint64_t>(payload[5]) << 40;

            uint32_t rawCx = static_cast<uint32_t>((packed >> 22) & 0x3FFFFFu);
            uint32_t rawCz = static_cast<uint32_t>(packed & 0x3FFFFFu);

            // Sign-extend from 22-bit
            dmChunkX_ = (rawCx & 0x200000u) ? static_cast<int32_t>(rawCx | 0xFFC00000u) : static_cast<int32_t>(rawCx);
            dmChunkZ_ = (rawCz & 0x200000u) ? static_cast<int32_t>(rawCz | 0xFFC00000u) : static_cast<int32_t>(rawCz);
            dmScanOk_ = true;
        } else {
            char buf[128];
            snprintf(buf, sizeof(buf), "Decoded %d bytes but need >= 6 for chunk coords", dmPayloadLen_);
            dmStatusMsg_ = buf;
            dmtxMessageDestroy(&msg);
            dmtxDecodeDestroy(&dec);
            dmtxImageDestroy(&img);
            return false;
        }

        dmtxMessageDestroy(&msg);
        dmtxDecodeDestroy(&dec);
        dmtxImageDestroy(&img);
        return true;
    }

    // ---- Task info lookup ----
    void lookupTaskInfo(int32_t cx, int32_t cz) {
        dmTaskFound_ = false;
        if (!backend_ || !backend_->isConnected()) return;
        std::string benchDir = backend_->getBenchmarkDir();
        if (benchDir.empty()) return;

        std::string indexPath = benchDir + "/task_dumps/task_index.csv";
        std::ifstream idxFile(indexPath);
        if (!idxFile) return;

        std::string line;
        std::getline(idxFile, line); // skip header
        while (std::getline(idxFile, line)) {
            int32_t rx, rz;
            uint32_t tid;
            char dataBin[128] = {}, taskBin[64] = {};
            if (sscanf(line.c_str(), "%d,%d,%u,%127[^,],%63s",
                       &rx, &rz, &tid, dataBin, taskBin) >= 5) {
                if (rx == cx && rz == cz) {
                    dmTaskFound_ = true;
                    dmTaskId_ = tid;
                    dmDataBinPath_ = benchDir + "/gpu_block_results/" + dataBin;
                    dmTaskBinPath_ = benchDir + "/task_dumps/" + taskBin;
                    break;
                }
            }
        }

        if (dmTaskFound_) {
            parseTaskBin(dmTaskBinPath_);
            buildCopyText(cx, cz);
        }
    }

    void parseTaskBin(const std::string& path) {
        dmTaskSections_.clear();
        dmTaskSectionCount_ = 0;
        dmTaskTimestamp_ = 0;

        std::ifstream f(path, std::ios::binary);
        if (!f) return;

        uint32_t magic, version, taskId, sectionCount;
        int64_t timestamp;
        f.read(reinterpret_cast<char*>(&magic), 4);
        f.read(reinterpret_cast<char*>(&version), 4);
        f.read(reinterpret_cast<char*>(&taskId), 4);
        f.read(reinterpret_cast<char*>(&sectionCount), 4);
        f.read(reinterpret_cast<char*>(&timestamp), 8);

        if (magic != 0x4B534443u || version != 1) return;

        dmTaskSectionCount_ = static_cast<int32_t>(sectionCount);
        dmTaskTimestamp_ = timestamp;
        dmTaskSections_.reserve(sectionCount);

        for (uint32_t i = 0; i < sectionCount; ++i) {
            int32_t cx, cz, sy, reserved;
            f.read(reinterpret_cast<char*>(&cx), 4);
            f.read(reinterpret_cast<char*>(&cz), 4);
            f.read(reinterpret_cast<char*>(&sy), 4);
            f.read(reinterpret_cast<char*>(&reserved), 4);
            if (!f) break;
            dmTaskSections_.push_back({cx, cz, sy});
        }
    }

    void buildCopyText(int32_t cx, int32_t cz) {
        std::string s;
        s += "Chunk: (" + std::to_string(cx) + ", " + std::to_string(cz) + ")\n";
        s += "Block: (" + std::to_string(cx * 16) + "~" + std::to_string(cx * 16 + 15);
        s += ", " + std::to_string(cz * 16) + "~" + std::to_string(cz * 16 + 15) + ")\n";
        s += "Task ID: " + std::to_string(dmTaskId_) + "\n";
        s += "Data: " + dmDataBinPath_ + "\n";
        s += "Task: " + dmTaskBinPath_ + "\n";
        s += "Sections in task: " + std::to_string(dmTaskSectionCount_) + "\n";
        if (dmTaskTimestamp_ > 0)
            s += "Timestamp: " + std::to_string(dmTaskTimestamp_) + "\n";
        dmCopyText_ = std::move(s);
    }

    static void setClipboardText(const std::string& text) {
#ifdef _WIN32
        if (!OpenClipboard(nullptr)) return;
        EmptyClipboard();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
        if (hMem) {
            char* p = static_cast<char*>(GlobalLock(hMem));
            if (p) {
                std::memcpy(p, text.c_str(), text.size() + 1);
                GlobalUnlock(hMem);
                SetClipboardData(CF_TEXT, hMem);
            }
        }
        CloseClipboard();
#endif
    }

    // ---- Clipboard image (platform-specific) ----
    static bool getClipboardImageGray(std::vector<uint8_t>& outGray, int& outW, int& outH) {
#ifdef _WIN32
        return getClipboardImageGrayWin32(outGray, outW, outH);
#else
        (void)outGray; (void)outW; (void)outH;
        return false; // TODO: Linux/Mac support
#endif
    }

#ifdef _WIN32
    static bool getClipboardImageGrayWin32(std::vector<uint8_t>& outGray, int& outW, int& outH) {
        if (!OpenClipboard(nullptr)) return false;

        HBITMAP hBmp = nullptr;
        bool fromDIB = false;

        // Try CF_DIB first (most screenshot tools use this)
        HANDLE hDib = GetClipboardData(CF_DIB);
        if (hDib) {
            fromDIB = true;
            auto* bih = static_cast<BITMAPINFOHEADER*>(GlobalLock(hDib));
            if (!bih) { CloseClipboard(); return false; }

            int w = bih->biWidth;
            int h = std::abs(bih->biHeight);
            bool topDown = (bih->biHeight < 0);
            int bpp = bih->biBitCount;

            if (bpp != 24 && bpp != 32) {
                GlobalUnlock(hDib);
                CloseClipboard();
                return false;
            }

            int colorsUsed = bih->biClrUsed;
            int paletteSize = colorsUsed * sizeof(RGBQUAD);
            auto* pixels = reinterpret_cast<uint8_t*>(bih) + bih->biSize + paletteSize;

            int stride = ((w * (bpp / 8) + 3) & ~3);
            outW = w;
            outH = h;
            outGray.resize(w * h);

            for (int y = 0; y < h; ++y) {
                int srcRow = topDown ? y : (h - 1 - y);
                uint8_t* row = pixels + srcRow * stride;
                for (int x = 0; x < w; ++x) {
                    uint8_t b = row[x * (bpp / 8) + 0];
                    uint8_t g = row[x * (bpp / 8) + 1];
                    uint8_t r = row[x * (bpp / 8) + 2];
                    outGray[y * w + x] = static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
                }
            }

            GlobalUnlock(hDib);
            CloseClipboard();
            return true;
        }

        // Fallback: CF_BITMAP
        hBmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
        if (!hBmp) { CloseClipboard(); return false; }

        BITMAP bm;
        GetObject(hBmp, sizeof(bm), &bm);
        int w = bm.bmWidth;
        int h = bm.bmHeight;

        BITMAPINFOHEADER bi = {};
        bi.biSize = sizeof(bi);
        bi.biWidth = w;
        bi.biHeight = -h; // top-down
        bi.biPlanes = 1;
        bi.biBitCount = 32;
        bi.biCompression = BI_RGB;

        std::vector<uint8_t> buf(w * h * 4);
        HDC hdc = GetDC(nullptr);
        GetDIBits(hdc, hBmp, 0, h, buf.data(), reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);
        ReleaseDC(nullptr, hdc);
        CloseClipboard();

        outW = w;
        outH = h;
        outGray.resize(w * h);
        for (int i = 0; i < w * h; ++i) {
            uint8_t b = buf[i * 4 + 0];
            uint8_t g = buf[i * 4 + 1];
            uint8_t r = buf[i * 4 + 2];
            outGray[i] = static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
        }
        return true;
    }
#endif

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