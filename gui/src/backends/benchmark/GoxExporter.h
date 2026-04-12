/**
 * GoxExporter.h - Goxel .gox 格式导出器
 *
 * 高性能 C++ 实现，从 benchmark 二进制数据导出多 layer 的 .gox 文件
 * 支持 vanilla / gpu / diff 作为独立 layer
 * 无尺寸限制 (基于 16³ tile 的分块存储)
 */

#ifndef CRUST_GUI_GOX_EXPORTER_H
#define CRUST_GUI_GOX_EXPORTER_H

#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <filesystem>
#include <functional>
#include <tuple>

namespace crust {
namespace gui {

// Minecraft 常量
static constexpr int GOX_MC_SECTION_COUNT = 24;
static constexpr int GOX_MC_BLOCKS_PER_SECTION = 4096;
static constexpr int GOX_MC_BLOCKS_PER_CHUNK = GOX_MC_SECTION_COUNT * GOX_MC_BLOCKS_PER_SECTION;
static constexpr int GOX_MC_MIN_Y = -64;

class GoxExporter {
public:
    struct ExportParams {
        std::string benchDir;
        int32_t minCx = 0, minCz = 0;
        int32_t maxCx = 0, maxCz = 0;
        int yMin = GOX_MC_MIN_Y;         // 最低 Y (MC 坐标)
        int yMax = GOX_MC_MIN_Y + 384;   // 最高 Y
        std::string outputPath;
        bool layerVanilla = true;
        bool layerGpu = true;
        bool layerDiff = true;
        bool enableDebugLayer = false;   // 在 Y=-66 添加 Data Matrix 调试层
    };

    struct ExportResult {
        bool success = false;
        int blockCount = 0;     // BL16 块数 (去重后)
        int totalVoxels = 0;
        std::string error;
    };

    static ExportResult exportGox(const ExportParams& params);

private:
    // 内部数据结构
    struct BlockData {
        uint8_t rgba[64 * 64 * 4];  // 16³ voxels as 64x64 RGBA image
    };

    struct TileRef {
        int blockIndex;  // BL16 块索引
        int tx, ty, tz;  // tile 坐标 (goxel 单位)
    };

    struct Layer {
        std::string name;
        std::vector<TileRef> tiles;
    };

    static std::tuple<uint8_t, uint8_t, uint8_t> blockIdToRgb(uint16_t blockId);

    // PNG 编码 (通过 stb_image_write)
    static std::vector<uint8_t> encodePng(const uint8_t* rgba, int w, int h);

    // 写入辅助
    static void writeU32(std::vector<uint8_t>& buf, uint32_t v);
    static void writeI32(std::vector<uint8_t>& buf, int32_t v);
    static void writeBytes(std::vector<uint8_t>& buf, const void* data, size_t len);
    static void writeChunk(std::vector<uint8_t>& buf, const char* type,
                           const uint8_t* data, uint32_t len);
    static void writeDictEntry(std::vector<uint8_t>& buf, const char* key,
                               const void* value, uint32_t valueLen);
    static void writeDictEnd(std::vector<uint8_t>& buf);
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_GOX_EXPORTER_H
