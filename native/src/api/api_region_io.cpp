/**
 * api_region_io.cpp - 区域转储 API 实现 (v3 压缩版本)
 * 
 * 使用 LZ4 压缩的文件格式，支持流式写入和 mmap 读取
 */

#include "crust_api.h"
#include "io/CrustRegionCompressedIO.h"
#include "io/CrustRegionMmapIO.h"
#include "BlockStateRegistry.h"
#include "world/World.h"
#include <cstdio>

using crust::World;
using crust::WorldManager;
using crust::io::CrustRegionCompressedWriter;
using crust::io::CrustRegionCompressedReader;
using crust::io::CrustRegionMmapWriter;
using crust::io::CrustRegionMmapReader;
using crust::BlockStateRegistry;

// ============================================================================
// 区域转储实现 (v3 压缩版本)
// ============================================================================

CRUST_API int crust_dumpRegion(int worldId, 
                                int minCx, int minCz,
                                int maxCx, int maxCz,
                                const char* path)
{
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) {
        return -1;
    }
    
    try {
        CrustRegionCompressedWriter::Options options;
        options.minSectionY = -4;
        options.maxSectionY = 19;
        options.includeComplexData = true;
        options.compression = crust::io::CompressionConfig::balanced();  // LZ4 默认
        
        CrustRegionCompressedWriter writer(path, options);
        return writer.writeFromWorld(world, minCx, minCz, maxCx, maxCz);
        
    } catch (...) {
        return -2;
    }
}

CRUST_API int crust_loadRegion(int worldId,
                                const char* path,
                                int offsetX, int offsetZ)
{
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) {
        return -1;
    }
    
    try {
        // 先尝试 v3 压缩格式
        CrustRegionCompressedReader readerV3(path);
        if (readerV3.isValid()) {
            return readerV3.loadToWorld(world, offsetX, offsetZ);
        }
        
        // 回退到 v2 mmap 格式
        CrustRegionMmapReader readerV2(path);
        if (readerV2.isValid()) {
            return readerV2.loadToWorld(world, offsetX, offsetZ);
        }
        
        return -2;  // 无法识别的格式
        
    } catch (...) {
        return -3;
    }
}

// ============================================================================
// 方块注册表导出
// ============================================================================

/**
 * 导出 BlockStateRegistry 到文件
 * 
 * 文件格式 (.crustregistry):
 * ┌─────────────────────────────────────────┐
 * │ Header (32 bytes)                       │
 * │  [0x00] magic = "CRUSTREG" (8 bytes)    │
 * │  [0x08] version = 2 (4 bytes)           │ ← 版本升级为 2
 * │  [0x0C] maxStateId (4 bytes)            │
 * │  [0x10] reserved (16 bytes)             │
 * ├─────────────────────────────────────────┤
 * │ flags[maxStateId+1] (1 byte each)       │
 * ├─────────────────────────────────────────┤
 * │ emission[65536] (1 byte each)           │
 * ├─────────────────────────────────────────┤
 * │ opacity[65536] (1 byte each)            │
 * ├─────────────────────────────────────────┤
 * │ faceOcclusion[65536] (1 byte each)      │
 * ├─────────────────────────────────────────┤
 * │ mapColorId[65536] (1 byte each)         │ ← 新增: 地图颜色 ID
 * └─────────────────────────────────────────┘
 * │ faceOcclusion[65536] (1 byte each)      │
 * └─────────────────────────────────────────┘
 */
CRUST_API int crust_dumpBlockRegistry(const char* path)
{
    FILE* file = fopen(path, "wb");
    if (!file) {
        return -1;
    }
    
    const auto& registry = BlockStateRegistry::instance();
    
    // 写入 Header
    struct {
        char magic[8];
        uint32_t version;
        uint32_t maxStateId;
        uint8_t reserved[16];
    } header;
    
    std::memset(&header, 0, sizeof(header));
    std::memcpy(header.magic, "CRUSTREG", 8);
    header.version = 2;           // 版本 2: 添加 mapColorId
    header.maxStateId = 65535;    // 固定 65536 个状态
    
    if (fwrite(&header, sizeof(header), 1, file) != 1) {
        fclose(file);
        return -2;
    }
    
    // 写入 flags (从注册表获取)
    // 由于 flags_ 是 private，我们通过 getProperties 逐个获取
    for (uint32_t i = 0; i <= header.maxStateId; i++) {
        uint8_t flags = static_cast<uint8_t>(registry.getProperties(static_cast<uint16_t>(i)));
        if (fwrite(&flags, 1, 1, file) != 1) {
            fclose(file);
            return -2;
        }
    }
    
    // 写入 emission (直接从 LUT)
    for (uint32_t i = 0; i < 65536; i++) {
        uint8_t emission = registry.getEmission(static_cast<uint16_t>(i));
        if (fwrite(&emission, 1, 1, file) != 1) {
            fclose(file);
            return -2;
        }
    }
    
    // 写入 opacity
    for (uint32_t i = 0; i < 65536; i++) {
        uint8_t opacity = registry.getOpacity(static_cast<uint16_t>(i));
        if (fwrite(&opacity, 1, 1, file) != 1) {
            fclose(file);
            return -2;
        }
    }
    
    // 写入 faceOcclusion
    for (uint32_t i = 0; i < 65536; i++) {
        uint8_t occlusion = registry.getFaceOcclusion(static_cast<uint16_t>(i));
        if (fwrite(&occlusion, 1, 1, file) != 1) {
            fclose(file);
            return -2;
        }
    }
    
    // 写入 mapColorId (版本 2 新增)
    for (uint32_t i = 0; i < 65536; i++) {
        uint8_t colorId = registry.getMapColorId(static_cast<uint16_t>(i));
        if (fwrite(&colorId, 1, 1, file) != 1) {
            fclose(file);
            return -2;
        }
    }
    
    fclose(file);
    return 0;  // 成功
}
