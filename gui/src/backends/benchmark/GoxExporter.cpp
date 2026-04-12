/**
 * GoxExporter.cpp - Goxel .gox 格式导出器实现
 */

#include "GoxExporter.h"
#include "DataMatrixDebugLayer.h"
#include "../../../third_party/stb_image_write.h"
#include <fstream>
#include <cstring>
#include <algorithm>
#include <cstdio>

namespace crust {
namespace gui {

// ============================================================================
// 辅助函数
// ============================================================================

std::tuple<uint8_t, uint8_t, uint8_t> GoxExporter::blockIdToRgb(uint16_t blockId) {
    uint32_t h = static_cast<uint32_t>(blockId) * 2654435761u;
    uint8_t r = static_cast<uint8_t>((h >> 0) & 0xFF);
    uint8_t g = static_cast<uint8_t>((h >> 8) & 0xFF);
    uint8_t b = static_cast<uint8_t>((h >> 16) & 0xFF);
    if (r < 40) r = 40;
    if (g < 40) g = 40;
    if (b < 40) b = 40;
    return {r, g, b};
}

static void pngWriteCallback(void* context, void* data, int size) {
    auto* vec = static_cast<std::vector<uint8_t>*>(context);
    auto* bytes = static_cast<const uint8_t*>(data);
    vec->insert(vec->end(), bytes, bytes + size);
}

std::vector<uint8_t> GoxExporter::encodePng(const uint8_t* rgba, int w, int h) {
    std::vector<uint8_t> result;
    result.reserve(w * h * 4);  // 预分配，PNG 通常更小
    stbi_write_png_to_func(pngWriteCallback, &result, w, h, 4, rgba, w * 4);
    return result;
}

void GoxExporter::writeU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(v & 0xFF);
    buf.push_back((v >> 8) & 0xFF);
    buf.push_back((v >> 16) & 0xFF);
    buf.push_back((v >> 24) & 0xFF);
}

void GoxExporter::writeI32(std::vector<uint8_t>& buf, int32_t v) {
    writeU32(buf, static_cast<uint32_t>(v));
}

void GoxExporter::writeBytes(std::vector<uint8_t>& buf, const void* data, size_t len) {
    auto* p = static_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + len);
}

void GoxExporter::writeChunk(std::vector<uint8_t>& buf, const char* type,
                              const uint8_t* data, uint32_t len) {
    writeBytes(buf, type, 4);       // chunk type
    writeU32(buf, len);             // data length
    if (len > 0 && data)
        writeBytes(buf, data, len); // data
    writeU32(buf, 0);               // CRC (always 0)
}

void GoxExporter::writeDictEntry(std::vector<uint8_t>& buf, const char* key,
                                  const void* value, uint32_t valueLen) {
    uint32_t keyLen = static_cast<uint32_t>(strlen(key));
    writeU32(buf, keyLen);
    writeBytes(buf, key, keyLen);
    writeU32(buf, valueLen);
    writeBytes(buf, value, valueLen);
}

void GoxExporter::writeDictEnd(std::vector<uint8_t>& buf) {
    writeU32(buf, 0);  // key_size = 0 → end of dict
}

// ============================================================================
// 加载区块数据
// ============================================================================

struct ChunkBlocks {
    std::vector<int16_t> blocks;  // GOX_MC_BLOCKS_PER_CHUNK entries
};

static ChunkBlocks loadChunk(const std::filesystem::path& path) {
    ChunkBlocks cd;
    std::ifstream f(path, std::ios::binary);
    if (!f) return cd;
    cd.blocks.resize(GOX_MC_BLOCKS_PER_CHUNK);
    f.read(reinterpret_cast<char*>(cd.blocks.data()),
           GOX_MC_BLOCKS_PER_CHUNK * sizeof(int16_t));
    if (f.gcount() != GOX_MC_BLOCKS_PER_CHUNK * static_cast<std::streamsize>(sizeof(int16_t)))
        cd.blocks.clear();
    return cd;
}

// ============================================================================
// 主导出函数
// ============================================================================

GoxExporter::ExportResult GoxExporter::exportGox(const ExportParams& params) {
    namespace fs = std::filesystem;
    ExportResult result;

    fs::path vanDir = fs::path(params.benchDir) / "block_results";
    fs::path gpuDir = fs::path(params.benchDir) / "gpu_block_results";

    bool needVan = params.layerVanilla || params.layerDiff;
    bool needGpu = params.layerGpu || params.layerDiff;

    if (needVan && !fs::is_directory(vanDir)) {
        result.error = "Vanilla directory not found: " + vanDir.string();
        return result;
    }
    if (needGpu && !fs::is_directory(gpuDir)) {
        result.error = "GPU directory not found: " + gpuDir.string();
        return result;
    }

    int yMin = params.yMin;
    int yMax = params.yMax;
    int secMin = (std::max)(0, (yMin - GOX_MC_MIN_Y) / 16);
    int secMax = (std::min)(GOX_MC_SECTION_COUNT, (yMax - GOX_MC_MIN_Y + 15) / 16);

    // BL16 块存储 (去重)
    std::vector<std::vector<uint8_t>> bl16PngData;  // PNG 编码后的块
    std::unordered_map<uint64_t, int> blockHashMap;  // hash → block index

    // Layer 数据
    Layer vanLayer{"Vanilla", {}};
    Layer gpuLayer{"GPU", {}};
    Layer diffLayer{"Diff", {}};

    // FNV-1a hash for 16KB block
    auto hashBlock = [](const uint8_t* data, size_t len) -> uint64_t {
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < len; ++i) {
            h ^= data[i];
            h *= 1099511628211ull;
        }
        return h;
    };

    // 注册一个 BL16 块 (去重)，返回 block index
    auto registerBlock = [&](const BlockData& block) -> int {
        uint64_t h = hashBlock(block.rgba, sizeof(block.rgba));
        auto it = blockHashMap.find(h);
        if (it != blockHashMap.end()) return it->second;

        int idx = static_cast<int>(bl16PngData.size());
        bl16PngData.push_back(encodePng(block.rgba, 64, 64));
        blockHashMap[h] = idx;
        return idx;
    };

    // 处理每个区块的每个 section
    for (int cz = params.minCz; cz <= params.maxCz; ++cz) {
        for (int cx = params.minCx; cx <= params.maxCx; ++cx) {
            char fname[64];
            snprintf(fname, sizeof(fname), "chunk_%d_%d.bin", cx, cz);

            ChunkBlocks vanData, gpuData;
            if (needVan) vanData = loadChunk(vanDir / fname);
            if (needGpu) gpuData = loadChunk(gpuDir / fname);

            bool hasVan = !vanData.blocks.empty();
            bool hasGpu = !gpuData.blocks.empty();

            // tile 坐标: goxel (tx, ty, tz)
            // MC_X → gox_x, MC_Z → gox_y, MC_Y → gox_z
            int tx = cx - params.minCx;  // tile X
            int ty = cz - params.minCz;  // tile Y

            for (int si = secMin; si < secMax; ++si) {
                int tz = si - secMin;  // tile Z (Y offset)

                // Vanilla layer block
                if (params.layerVanilla && hasVan) {
                    BlockData block;
                    memset(block.rgba, 0, sizeof(block.rgba));
                    const int16_t* sec = vanData.blocks.data() + si * GOX_MC_BLOCKS_PER_SECTION;
                    bool hasContent = false;

                    for (int i = 0; i < GOX_MC_BLOCKS_PER_SECTION; ++i) {
                        uint16_t bid = static_cast<uint16_t>(sec[i]);
                        if (bid == 0) continue;
                        hasContent = true;
                        // voxel(x,y,z) → linear = z*256 + y*16 + x
                        // goxel block stores as data[z][y][x] = pixel[z*256+y*16+x]
                        auto [r, g, b] = blockIdToRgb(bid);
                        int pi = i * 4;  // pixel index in RGBA buffer
                        block.rgba[pi + 0] = r;
                        block.rgba[pi + 1] = g;
                        block.rgba[pi + 2] = b;
                        block.rgba[pi + 3] = 255;
                    }

                    if (hasContent) {
                        int idx = registerBlock(block);
                        vanLayer.tiles.push_back({idx, tx, ty, tz});
                        result.totalVoxels += GOX_MC_BLOCKS_PER_SECTION;
                    }
                }

                // GPU layer block
                if (params.layerGpu && hasGpu) {
                    BlockData block;
                    memset(block.rgba, 0, sizeof(block.rgba));
                    const int16_t* sec = gpuData.blocks.data() + si * GOX_MC_BLOCKS_PER_SECTION;
                    bool hasContent = false;

                    for (int i = 0; i < GOX_MC_BLOCKS_PER_SECTION; ++i) {
                        uint16_t bid = static_cast<uint16_t>(sec[i]);
                        if (bid == 0) continue;
                        hasContent = true;
                        auto [r, g, b] = blockIdToRgb(bid);
                        int pi = i * 4;
                        block.rgba[pi + 0] = r;
                        block.rgba[pi + 1] = g;
                        block.rgba[pi + 2] = b;
                        block.rgba[pi + 3] = 255;
                    }

                    if (hasContent) {
                        int idx = registerBlock(block);
                        gpuLayer.tiles.push_back({idx, tx, ty, tz});
                    }
                }

                // Diff layer block
                if (params.layerDiff && hasVan && hasGpu) {
                    BlockData block;
                    memset(block.rgba, 0, sizeof(block.rgba));
                    const int16_t* secV = vanData.blocks.data() + si * GOX_MC_BLOCKS_PER_SECTION;
                    const int16_t* secG = gpuData.blocks.data() + si * GOX_MC_BLOCKS_PER_SECTION;
                    bool hasContent = false;

                    for (int i = 0; i < GOX_MC_BLOCKS_PER_SECTION; ++i) {
                        uint16_t bv = static_cast<uint16_t>(secV[i]);
                        uint16_t bg = static_cast<uint16_t>(secG[i]);
                        if (bv == bg) continue;  // 相同则跳过
                        hasContent = true;
                        int pi = i * 4;
                        if (bv != 0 && bg != 0) {
                            // 两者不同 → 红色
                            block.rgba[pi + 0] = 255; block.rgba[pi + 1] = 50;
                            block.rgba[pi + 2] = 50;  block.rgba[pi + 3] = 255;
                        } else if (bv != 0) {
                            // 仅 vanilla → 绿色
                            block.rgba[pi + 0] = 50;  block.rgba[pi + 1] = 255;
                            block.rgba[pi + 2] = 50;  block.rgba[pi + 3] = 255;
                        } else {
                            // 仅 GPU → 蓝色
                            block.rgba[pi + 0] = 50;  block.rgba[pi + 1] = 50;
                            block.rgba[pi + 2] = 255; block.rgba[pi + 3] = 255;
                        }
                    }

                    if (hasContent) {
                        int idx = registerBlock(block);
                        diffLayer.tiles.push_back({idx, tx, ty, tz});
                    }
                }
            }
        }
    }

    // Data Matrix 调试层
    Layer dmLayer{"DataMatrix", {}};
    if (params.enableDebugLayer) {
        // Y=-66 相对于 secMin 的 tile Z 偏移
        // 每个 tile 覆盖 16 blocks, secMin 对应 yMin 的 section
        // DM_DEBUG_LAYER_Y=-66, GOX_MC_MIN_Y=-64
        // 实际 section index: (DM_DEBUG_LAYER_Y - GOX_MC_MIN_Y) / 16 向下取整
        // = (-66 - (-64)) / 16 = -2/16 = -1 (向下取整)
        int dmTz = -1 - secMin;  // section -1 相对于 secMin 的偏移

        for (int cz = params.minCz; cz <= params.maxCz; ++cz) {
            for (int cx = params.minCx; cx <= params.maxCx; ++cx) {
                int tx = cx - params.minCx;
                int ty = cz - params.minCz;

                // 生成 Data Matrix 图案
                bool dmGrid[16][16];
                bool ok = generateChunkDataMatrix(cx, cz, dmGrid);

                // 创建一个 16³ tile, 只在 localY=14 处放置 (Y=-66 在 section[-80..-64] 中是 localY=14)
                // section -1 覆盖 Y=-80..-64
                // Y=-66 → localY = -66 - (-80) = 14
                int localY = DM_DEBUG_LAYER_Y - (-80);  // = 14

                BlockData block;
                memset(block.rgba, 0, sizeof(block.rgba));

                for (int lz = 0; lz < 16; ++lz) {
                    for (int lx = 0; lx < 16; ++lx) {
                        // goxel block index: (localY << 8) | (lz << 4) | lx
                        int pi = ((localY << 8) | (lz << 4) | lx) * 4;

                        if (ok && dmGrid[lz][lx]) {
                            // 黑色模块
                            block.rgba[pi + 0] = 20;
                            block.rgba[pi + 1] = 20;
                            block.rgba[pi + 2] = 20;
                            block.rgba[pi + 3] = 255;
                        } else {
                            // 白色背景
                            block.rgba[pi + 0] = 255;
                            block.rgba[pi + 1] = 255;
                            block.rgba[pi + 2] = 255;
                            block.rgba[pi + 3] = 255;
                        }
                    }
                }

                int idx = registerBlock(block);
                dmLayer.tiles.push_back({idx, tx, ty, dmTz});
            }
        }
    }

    result.blockCount = static_cast<int>(bl16PngData.size());

    // ========================================================================
    // 写入 .gox 文件
    // ========================================================================
    std::vector<uint8_t> fileData;
    fileData.reserve(4 * 1024 * 1024);  // 预分配 4MB

    // 文件头: "GOX " + version 2
    writeBytes(fileData, "GOX ", 4);
    writeI32(fileData, 2);

    // IMG chunk (空的 dict)
    {
        std::vector<uint8_t> imgData;
        writeDictEnd(imgData);
        writeChunk(fileData, "IMG ", imgData.data(), static_cast<uint32_t>(imgData.size()));
    }

    // BL16 chunks
    for (auto& pngData : bl16PngData) {
        writeChunk(fileData, "BL16", pngData.data(), static_cast<uint32_t>(pngData.size()));
    }

    // LAYR chunks
    auto writeLayer = [&](const Layer& layer) {
        if (layer.tiles.empty()) return;
        std::vector<uint8_t> layrData;
        writeI32(layrData, static_cast<int32_t>(layer.tiles.size()));

        for (auto& tile : layer.tiles) {
            writeI32(layrData, tile.blockIndex);
            writeI32(layrData, tile.tx);
            writeI32(layrData, tile.ty);
            writeI32(layrData, tile.tz);
            writeI32(layrData, 0);  // reserved
        }

        // Dict with layer name
        writeDictEntry(layrData, "name", layer.name.c_str(),
                       static_cast<uint32_t>(layer.name.size()));
        writeDictEnd(layrData);

        writeChunk(fileData, "LAYR", layrData.data(),
                   static_cast<uint32_t>(layrData.size()));
    };

    writeLayer(vanLayer);
    writeLayer(gpuLayer);
    writeLayer(diffLayer);
    writeLayer(dmLayer);

    // 写入文件
    std::ofstream f(params.outputPath, std::ios::binary);
    if (!f) {
        result.error = "Cannot open output file: " + params.outputPath;
        return result;
    }
    f.write(reinterpret_cast<const char*>(fileData.data()), fileData.size());
    f.close();

    result.success = true;
    return result;
}

} // namespace gui
} // namespace crust