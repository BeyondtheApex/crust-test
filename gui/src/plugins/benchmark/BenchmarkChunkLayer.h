/**
 * BenchmarkChunkLayer.h - 基准测试区块图层
 *
 * 根据 benchmark 数据状态给区块着色:
 *   - 两者都有 (vanilla + GPU): 绿色
 *   - 仅 vanilla: 蓝色
 *   - 仅 GPU: 橙色
 *   - 有 beardifier 数据: 红色边框 / 交叉线
 */

#ifndef CRUST_GUI_BENCHMARK_CHUNK_LAYER_H
#define CRUST_GUI_BENCHMARK_CHUNK_LAYER_H

#include <crust/gui/map/IMapLayer.h>
#include "../../backends/benchmark/BenchmarkBackend.h"
#include <imgui.h>

namespace crust {
namespace gui {

class BenchmarkChunkLayer : public IMapLayer {
public:
    explicit BenchmarkChunkLayer(BenchmarkBackend* backend)
        : backend_(backend) {}
    ~BenchmarkChunkLayer() override = default;

    const char* getName() const override { return "Benchmark Chunks"; }
    int getZOrder() const override { return 0; }

    bool isEnabled() const override { return enabled_; }
    void setEnabled(bool enabled) override { enabled_ = enabled; }

    void renderToolbarInfo() override {
        if (!backend_ || !backend_->isConnected()) return;
        const auto& chunks = backend_->getAllChunks();
        int both = 0, vanOnly = 0, gpuOnly = 0, beard = 0;
        for (auto& [k, info] : chunks) {
            if (info.hasVanilla && info.hasGpu) both++;
            else if (info.hasVanilla) vanOnly++;
            else if (info.hasGpu) gpuOnly++;
            if (info.hasBeardifier) beard++;
        }
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Both:%d", both);
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.4f, 0.6f, 1.0f, 1.0f), "Van:%d", vanOnly);
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "GPU:%d", gpuOnly);
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Beard:%d", beard);
    }

    void render(const MapViewport& viewport,
                const MapRenderContext& ctx) override {
        if (!ctx.drawList || !backend_ || !backend_->isConnected()) return;

        int minCx, minCz, maxCx, maxCz;
        viewport.getVisibleChunkRange(minCx, minCz, maxCx, maxCz);

        // 限制绘制范围
        int32_t bMinCx, bMinCz, bMaxCx, bMaxCz;
        backend_->getChunkBounds(bMinCx, bMinCz, bMaxCx, bMaxCz);
        minCx = (std::max)(minCx, bMinCx - 1);
        minCz = (std::max)(minCz, bMinCz - 1);
        maxCx = (std::min)(maxCx, bMaxCx + 1);
        maxCz = (std::min)(maxCz, bMaxCz + 1);

        ImDrawList* dl = ctx.drawList;

        for (int cz = minCz; cz <= maxCz; ++cz) {
            for (int cx = minCx; cx <= maxCx; ++cx) {
                ImVec2 p1 = viewport.worldToScreen(cx * 16, cz * 16);
                ImVec2 p2 = viewport.worldToScreen((cx + 1) * 16, (cz + 1) * 16);

                const auto* info = backend_->getChunkStatus(cx, cz);
                if (!info) {
                    // 无数据区块: 暗灰
                    if (viewport.zoom >= 0.5)
                        dl->AddRectFilled(p1, p2, IM_COL32(25, 25, 30, 255));
                    continue;
                }

                // 根据状态选色
                ImU32 color;

                // GPU 生成进度叠加层
                const auto& overlay = backend_->gpuOverlay();
                bool overlayApplied = false;
                if (overlay.active && overlay.totalChunks > 0) {
                    int genIdx = backend_->getChunkGenIndex(cx, cz);
                    if (genIdx >= 0 && genIdx < overlay.totalChunks) {
                        overlayApplied = true;
                        if (genIdx < overlay.chunksProcessed) {
                            // 已完成: pass1=青色, pass2=黄色
                            if (overlay.currentPass == 0)
                                color = IM_COL32(30, 160, 160, 255);
                            else
                                color = IM_COL32(180, 170, 40, 255);
                        } else {
                            // 未处理: 暗色
                            color = IM_COL32(35, 35, 40, 255);
                        }
                    }
                }

                if (!overlayApplied) {
                    if (info->hasVanilla && info->hasGpu) {
                        // 两者都有: 绿色 + 轻微 hash 变化
                        int r = 40 + ((cx * 17 + cz * 31) & 0x0F);
                        int g = 120 + ((cx * 13 + cz * 23) & 0x1F);
                        int b = 40 + ((cx * 7 + cz * 11) & 0x0F);
                        color = IM_COL32(r, g, b, 255);
                    } else if (info->hasVanilla) {
                        // 仅 vanilla: 蓝色
                        int r = 40, g = 60 + ((cx * 7) & 0x1F);
                        int b = 160 + ((cz * 11) & 0x1F);
                        color = IM_COL32(r, g, b, 255);
                    } else {
                        // 仅 GPU: 橙色
                        int r = 180 + ((cx * 7) & 0x1F);
                        int g = 100 + ((cz * 11) & 0x1F);
                        color = IM_COL32(r, g, 30, 255);
                    }
                }
                dl->AddRectFilled(p1, p2, color);

                // Beardifier 标记: 对角线
                if (info->hasBeardifier && showBeardifier_) {
                    ImU32 beardColor = IM_COL32(255, 60, 60, 120);
                    dl->AddLine(p1, p2, beardColor, 1.5f);
                    dl->AddLine(ImVec2(p1.x, p2.y), ImVec2(p2.x, p1.y),
                                beardColor, 1.5f);
                }
            }
        }
    }

    bool onHover(double worldX, double worldZ) override {
        hoverCx_ = static_cast<int>(std::floor(worldX / 16.0));
        hoverCz_ = static_cast<int>(std::floor(worldZ / 16.0));
        return backend_ && backend_->getChunkStatus(hoverCx_, hoverCz_) != nullptr;
    }

    void renderTooltip(double, double) override {
        if (!backend_) return;
        const auto* info = backend_->getChunkStatus(hoverCx_, hoverCz_);
        if (!info) return;
        ImGui::BeginTooltip();
        ImGui::Text("Chunk (%d, %d)", hoverCx_, hoverCz_);
        ImGui::Text("Vanilla: %s", info->hasVanilla ? "Yes" : "No");
        ImGui::Text("GPU:     %s", info->hasGpu ? "Yes" : "No");
        ImGui::Text("Beardifier: %s", info->hasBeardifier ? "Yes" : "No");
        ImGui::EndTooltip();
    }

    void renderConfigUI() override {
        ImGui::Checkbox("Show Beardifier", &showBeardifier_);
    }

private:
    BenchmarkBackend* backend_ = nullptr;
    bool enabled_ = true;
    bool showBeardifier_ = true;
    int hoverCx_ = 0, hoverCz_ = 0;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_BENCHMARK_CHUNK_LAYER_H
