/**
 * VoxExporter.h - MagicaVoxel .vox 格式导出器
 *
 * 高性能 C++ 实现，从 benchmark 二进制数据直接导出 .vox 文件
 * 支持 vanilla / gpu / diff 三种模式
 */

#ifndef CRUST_GUI_VOX_EXPORTER_H
#define CRUST_GUI_VOX_EXPORTER_H

#include <cstdint>
#include <string>
#include <vector>
#include <fstream>
#include <filesystem>
#include <cstring>
#include <algorithm>
#include <cmath>
#include "DataMatrixDebugLayer.h"

namespace crust {
namespace gui {

// Minecraft 常量
static constexpr int MC_SECTION_COUNT = 24;
static constexpr int MC_BLOCKS_PER_SECTION = 4096;
static constexpr int MC_BLOCKS_PER_CHUNK = MC_SECTION_COUNT * MC_BLOCKS_PER_SECTION;
static constexpr int MC_MIN_Y = -64;
static constexpr int MC_MAX_Y = 320;
static constexpr int VOX_MAX_DIM = 256;

enum class VoxSource { Vanilla, Gpu, Diff };

/**
 * VoxExporter - 高性能 .vox 文件导出器
 */
class VoxExporter {
public:
    struct ExportParams {
        std::string benchDir;
        VoxSource source = VoxSource::Vanilla;
        int32_t minCx = 0, minCz = 0;
        int32_t maxCx = 0, maxCz = 0;
        int yMin = MC_MIN_Y;
        int yMax = MC_MIN_Y + VOX_MAX_DIM;
        bool enableDebugLayer = false;   // 在 Y=-66 添加 Data Matrix 调试层
        std::string outputPath;
    };

    struct ExportResult {
        bool success = false;
        int voxelCount = 0;
        std::string error;
    };

    /**
     * 导出 .vox 文件
     * @param params 导出参数
     * @return 导出结果
     */
    static ExportResult exportVox(const ExportParams& params) {
        namespace fs = std::filesystem;
        ExportResult result;

        // 计算维度
        int xBlocks = (params.maxCx - params.minCx + 1) * 16;
        int zBlocks = (params.maxCz - params.minCz + 1) * 16;
        int yMin = (std::max)(params.yMin, MC_MIN_Y);
        if (params.enableDebugLayer) {
            // 允许在世界底部以下包含调试层 (Y=-66)
            yMin = (std::min)(yMin, DM_DEBUG_LAYER_Y);
        }
        int yMax = (std::min)(params.yMax, MC_MAX_Y);
        int yBlocks = yMax - yMin;

        // 裁剪到 VOX 最大尺寸
        xBlocks = (std::min)(xBlocks, VOX_MAX_DIM);
        zBlocks = (std::min)(zBlocks, VOX_MAX_DIM);
        yBlocks = (std::min)(yBlocks, VOX_MAX_DIM);
        yMax = yMin + yBlocks;

        // VOX 坐标映射: MC_X -> vox_x, MC_Z -> vox_y, MC_Y -> vox_z
        int voxSizeX = xBlocks;
        int voxSizeY = zBlocks;
        int voxSizeZ = yBlocks;

        // 确定目录
        fs::path vanDir = fs::path(params.benchDir) / "block_results";
        fs::path gpuDir = fs::path(params.benchDir) / "gpu_block_results";
        fs::path srcDir = (params.source == VoxSource::Gpu) ? gpuDir : vanDir;

        if (!fs::is_directory(srcDir)) {
            result.error = "Source directory not found: " + srcDir.string();
            return result;
        }

        // 加载区块数据
        struct ChunkData {
            std::vector<int16_t> blocks;  // MC_BLOCKS_PER_CHUNK entries
        };
        std::vector<std::pair<std::pair<int,int>, ChunkData>> vanChunks;
        std::vector<std::pair<std::pair<int,int>, ChunkData>> gpuChunks;

        auto loadChunk = [](const fs::path& path) -> ChunkData {
            ChunkData cd;
            std::ifstream f(path, std::ios::binary);
            if (!f) return cd;
            cd.blocks.resize(MC_BLOCKS_PER_CHUNK);
            f.read(reinterpret_cast<char*>(cd.blocks.data()),
                   MC_BLOCKS_PER_CHUNK * sizeof(int16_t));
            if (f.gcount() != MC_BLOCKS_PER_CHUNK * sizeof(int16_t))
                cd.blocks.clear();
            return cd;
        };

        // 第一遍: 加载数据 + 收集唯一 block ID
        uint8_t idUsed[65536] = {};  // 位图: 哪些 block ID 出现了
        int secMin = (std::max)(0, (yMin - MC_MIN_Y) / 16);
        int secMax = (std::min)(MC_SECTION_COUNT, (yMax - MC_MIN_Y + 15) / 16);

        for (int cz = params.minCz; cz <= params.maxCz; ++cz) {
            for (int cx = params.minCx; cx <= params.maxCx; ++cx) {
                char fname[64];
                snprintf(fname, sizeof(fname), "chunk_%d_%d.bin", cx, cz);

                auto cd = loadChunk(srcDir / fname);
                if (cd.blocks.empty()) continue;

                // 收集 block IDs
                for (int si = secMin; si < secMax; ++si) {
                    const int16_t* sec = cd.blocks.data() + si * MC_BLOCKS_PER_SECTION;
                    for (int i = 0; i < MC_BLOCKS_PER_SECTION; ++i) {
                        uint16_t bid = static_cast<uint16_t>(sec[i]);
                        if (bid != 0) idUsed[bid] = 1;
                    }
                }
                vanChunks.push_back({{cx, cz}, std::move(cd)});
            }
        }

        // Diff 模式: 加载 GPU 数据
        if (params.source == VoxSource::Diff) {
            if (!fs::is_directory(gpuDir)) {
                result.error = "GPU directory not found for diff mode";
                return result;
            }
            for (auto& [key, _] : vanChunks) {
                char fname[64];
                snprintf(fname, sizeof(fname), "chunk_%d_%d.bin",
                         key.first, key.second);
                auto cd = loadChunk(gpuDir / fname);
                gpuChunks.push_back({key, std::move(cd)});
            }
        }

        // 构建 block ID -> palette index LUT
        uint8_t idLut[65536] = {};
        int paletteCount = 0;
        for (int i = 0; i < 65536; ++i) {
            if (idUsed[i]) {
                idLut[i] = static_cast<uint8_t>((paletteCount % 255) + 1);
                paletteCount++;
            }
        }

        // 构建调色板 (256 x RGBA)
        uint8_t palette[256][4];
        memset(palette, 0, sizeof(palette));

        // 为每个 palette index 生成确定性颜色
        {
            int idx = 0;
            for (int bid = 0; bid < 65536; ++bid) {
                if (!idUsed[bid]) continue;
                uint8_t pi = static_cast<uint8_t>((idx % 255) + 1);
                auto [r, g, b] = blockIdToRgb(static_cast<uint16_t>(bid));
                // palette[i] = color for palette index (i+1)
                palette[pi - 1][0] = r;
                palette[pi - 1][1] = g;
                palette[pi - 1][2] = b;
                palette[pi - 1][3] = 255;
                idx++;
            }
        }

        // Diff 模式特殊调色板
        if (params.source == VoxSource::Diff) {
            palette[0][0] = 255; palette[0][1] = 50;  palette[0][2] = 50;  palette[0][3] = 255;
            palette[1][0] = 50;  palette[1][1] = 255; palette[1][2] = 50;  palette[1][3] = 255;
            palette[2][0] = 50;  palette[2][1] = 50;  palette[2][2] = 255; palette[2][3] = 255;
        }

        // 第二遍: 生成体素数据
        std::vector<uint8_t> voxels;  // 每 4 字节: x, y, z, palette_index
        voxels.reserve(1024 * 1024);  // 预分配

        for (size_t ci = 0; ci < vanChunks.size(); ++ci) {
            auto& [key, vData] = vanChunks[ci];
            int cx = key.first, cz = key.second;
            if (vData.blocks.empty()) continue;

            const int16_t* gBlocks = nullptr;
            if (params.source == VoxSource::Diff && ci < gpuChunks.size() &&
                !gpuChunks[ci].second.blocks.empty()) {
                gBlocks = gpuChunks[ci].second.blocks.data();
            }

            int ox = (cx - params.minCx) * 16;
            int oz = (cz - params.minCz) * 16;

            for (int si = secMin; si < secMax; ++si) {
                int secYBase = MC_MIN_Y + si * 16;
                int lyStart = (std::max)(0, yMin - secYBase);
                int lyEnd = (std::min)(16, yMax - secYBase);
                if (lyStart >= lyEnd) continue;

                const int16_t* secV = vData.blocks.data() + si * MC_BLOCKS_PER_SECTION;
                const int16_t* secG = gBlocks ? gBlocks + si * MC_BLOCKS_PER_SECTION : nullptr;

                for (int ly = lyStart; ly < lyEnd; ++ly) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            int idx = (ly << 8) | (lz << 4) | lx;
                            uint16_t bv = static_cast<uint16_t>(secV[idx]);

                            uint8_t vx = static_cast<uint8_t>(ox + lx);
                            uint8_t vy = static_cast<uint8_t>(oz + lz);
                            uint8_t vz = static_cast<uint8_t>(secYBase + ly - yMin);

                            if (vx >= VOX_MAX_DIM || vy >= VOX_MAX_DIM ||
                                vz >= VOX_MAX_DIM) continue;

                            if (params.source == VoxSource::Diff && secG) {
                                uint16_t bg = static_cast<uint16_t>(secG[idx]);
                                if (bv == bg) continue;  // 相同 = 不显示
                                uint8_t pi;
                                if (bv != 0 && bg != 0) pi = 1;       // 两者不同
                                else if (bv != 0 && bg == 0) pi = 2;  // 仅 vanilla
                                else pi = 3;                          // 仅 GPU
                                voxels.push_back(vx);
                                voxels.push_back(vy);
                                voxels.push_back(vz);
                                voxels.push_back(pi);
                            } else {
                                if (bv == 0) continue;  // 跳过空气
                                voxels.push_back(vx);
                                voxels.push_back(vy);
                                voxels.push_back(vz);
                                voxels.push_back(idLut[bv]);
                            }
                        }
                    }
                }
            }
        }

        // Data Matrix 调试层 (Y=-66)
        if (params.enableDebugLayer && DM_DEBUG_LAYER_Y >= yMin) {
            uint8_t dmVz = static_cast<uint8_t>(DM_DEBUG_LAYER_Y - yMin);
            // 使用 palette index 1 作为白色背景, index 2 作为黑色模块
            // 如果不是 Diff 模式，palette slot 254 = white, 255 = dm black
            // 在 Diff 模式下复用现有颜色即可
            uint8_t bgIdx, fgIdx;
            if (params.source != VoxSource::Diff) {
                bgIdx = 254;  // 白色背景
                fgIdx = 255;  // 黑色模块
                palette[bgIdx - 1][0] = 255; palette[bgIdx - 1][1] = 255;
                palette[bgIdx - 1][2] = 255; palette[bgIdx - 1][3] = 255;
                palette[fgIdx - 1][0] = 20;  palette[fgIdx - 1][1] = 20;
                palette[fgIdx - 1][2] = 20;  palette[fgIdx - 1][3] = 255;
            } else {
                bgIdx = 254;
                fgIdx = 255;
                palette[bgIdx - 1][0] = 255; palette[bgIdx - 1][1] = 255;
                palette[bgIdx - 1][2] = 255; palette[bgIdx - 1][3] = 255;
                palette[fgIdx - 1][0] = 20;  palette[fgIdx - 1][1] = 20;
                palette[fgIdx - 1][2] = 20;  palette[fgIdx - 1][3] = 255;
            }

            for (int cz = params.minCz; cz <= params.maxCz; ++cz) {
                for (int cx = params.minCx; cx <= params.maxCx; ++cx) {
                    int ox = (cx - params.minCx) * 16;
                    int oz = (cz - params.minCz) * 16;

                    // 生成 Data Matrix
                    bool dmGrid[16][16];
                    bool ok = generateChunkDataMatrix(cx, cz, dmGrid);

                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            uint8_t vx = static_cast<uint8_t>(ox + lx);
                            uint8_t vy = static_cast<uint8_t>(oz + lz);
                            if (vx >= VOX_MAX_DIM || vy >= VOX_MAX_DIM) continue;

                            uint8_t pi = (ok && dmGrid[lz][lx]) ? fgIdx : bgIdx;
                            voxels.push_back(vx);
                            voxels.push_back(vy);
                            voxels.push_back(dmVz);
                            voxels.push_back(pi);
                        }
                    }
                }
            }
        }

        int numVoxels = static_cast<int>(voxels.size() / 4);
        result.voxelCount = numVoxels;

        // 写入 .vox 文件
        return writeVoxFile(params.outputPath, voxSizeX, voxSizeY, voxSizeZ,
                            voxels, palette, numVoxels, result);
    }

private:
    static std::tuple<uint8_t, uint8_t, uint8_t> blockIdToRgb(uint16_t blockId) {
        uint32_t h = static_cast<uint32_t>(blockId) * 2654435761u;
        uint8_t r = static_cast<uint8_t>((h >> 0) & 0xFF);
        uint8_t g = static_cast<uint8_t>((h >> 8) & 0xFF);
        uint8_t b = static_cast<uint8_t>((h >> 16) & 0xFF);
        if (r < 40) r = 40;
        if (g < 40) g = 40;
        if (b < 40) b = 40;
        return {r, g, b};
    }

    static ExportResult& writeVoxFile(const std::string& path,
                                       int sizeX, int sizeY, int sizeZ,
                                       const std::vector<uint8_t>& voxels,
                                       const uint8_t palette[256][4],
                                       int numVoxels,
                                       ExportResult& result) {
        std::ofstream f(path, std::ios::binary);
        if (!f) {
            result.error = "Cannot open output file: " + path;
            return result;
        }

        // SIZE chunk
        uint8_t sizeContent[12];
        writeLE32(sizeContent + 0, sizeX);
        writeLE32(sizeContent + 4, sizeY);
        writeLE32(sizeContent + 8, sizeZ);

        // XYZI chunk
        uint8_t xyziHeader[4];
        writeLE32(xyziHeader, numVoxels);
        uint32_t xyziContentLen = 4 + static_cast<uint32_t>(voxels.size());

        // RGBA chunk
        uint32_t rgbaContentLen = 256 * 4;

        // 计算子块总大小
        uint32_t sizeChunkLen = 4 + 4 + 4 + 12;          // id + content_len + children_len + content
        uint32_t xyziChunkLen = 4 + 4 + 4 + xyziContentLen;
        uint32_t rgbaChunkLen = 4 + 4 + 4 + rgbaContentLen;
        uint32_t childrenLen = sizeChunkLen + xyziChunkLen + rgbaChunkLen;

        // VOX 文件头
        f.write("VOX ", 4);
        uint32_t version = 150;
        f.write(reinterpret_cast<const char*>(&version), 4);

        // MAIN chunk
        f.write("MAIN", 4);
        uint32_t zero = 0;
        f.write(reinterpret_cast<const char*>(&zero), 4);
        f.write(reinterpret_cast<const char*>(&childrenLen), 4);

        // SIZE chunk
        f.write("SIZE", 4);
        uint32_t sizeLen = 12;
        f.write(reinterpret_cast<const char*>(&sizeLen), 4);
        f.write(reinterpret_cast<const char*>(&zero), 4);
        f.write(reinterpret_cast<const char*>(sizeContent), 12);

        // XYZI chunk
        f.write("XYZI", 4);
        f.write(reinterpret_cast<const char*>(&xyziContentLen), 4);
        f.write(reinterpret_cast<const char*>(&zero), 4);
        f.write(reinterpret_cast<const char*>(xyziHeader), 4);
        if (!voxels.empty())
            f.write(reinterpret_cast<const char*>(voxels.data()), voxels.size());

        // RGBA chunk
        f.write("RGBA", 4);
        f.write(reinterpret_cast<const char*>(&rgbaContentLen), 4);
        f.write(reinterpret_cast<const char*>(&zero), 4);
        f.write(reinterpret_cast<const char*>(palette), 256 * 4);

        f.close();
        result.success = true;
        return result;
    }

    static void writeLE32(void* dst, int32_t val) {
        uint32_t v = static_cast<uint32_t>(val);
        auto* p = static_cast<uint8_t*>(dst);
        p[0] = v & 0xFF;
        p[1] = (v >> 8) & 0xFF;
        p[2] = (v >> 16) & 0xFF;
        p[3] = (v >> 24) & 0xFF;
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_VOX_EXPORTER_H