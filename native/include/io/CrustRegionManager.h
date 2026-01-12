#pragma once
/**
 * CrustRegionManager.h - 区域文件管理器
 * 
 * 实现二级索引:
 * - 一级索引: (chunkX, chunkZ) → 区域文件路径
 * - 二级索引: (chunkX, chunkZ) → 文件内偏移 (由 CrustRegionCompressedIO 处理)
 * 
 * 文件命名: r.{regionX}.{regionZ}.crust
 * 其中: regionX = floor(chunkX / REGION_SIZE)
 *       regionZ = floor(chunkZ / REGION_SIZE)
 */

#ifndef CRUST_REGION_MANAGER_H
#define CRUST_REGION_MANAGER_H

#include <string>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <mutex>
#include <vector>
#include "CrustRegionCompressedIO.h"

namespace crust {
namespace io {

// ============================================================================
// 区域常量
// ============================================================================

/**
 * 单个区域文件覆盖的范围 (chunks)
 * 与原版 MCA 保持一致: 32x32 chunks
 */
constexpr int32_t REGION_SIZE = 32;

/**
 * 区域坐标位移量 (用于快速计算)
 */
constexpr int32_t REGION_SHIFT = 5;  // 2^5 = 32

/**
 * 区域内偏移掩码
 */
constexpr int32_t REGION_MASK = REGION_SIZE - 1;  // 0x1F

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * 从 chunk 坐标计算 region 坐标
 */
inline int32_t chunkToRegion(int32_t chunkCoord) {
    // 使用算术右移以正确处理负数
    return chunkCoord >> REGION_SHIFT;
}

/**
 * 从 chunk 坐标计算在 region 内的偏移
 */
inline int32_t chunkToRegionLocal(int32_t chunkCoord) {
    // 对于负数需要特殊处理
    return ((chunkCoord % REGION_SIZE) + REGION_SIZE) % REGION_SIZE;
}

/**
 * 生成区域文件名
 */
inline std::string makeRegionFileName(int32_t regionX, int32_t regionZ) {
    return "r." + std::to_string(regionX) + "." + std::to_string(regionZ) + ".crust";
}

// ============================================================================
// RegionCoord - 区域坐标
// ============================================================================

struct RegionCoord {
    int32_t x;
    int32_t z;
    
    RegionCoord() : x(0), z(0) {}
    RegionCoord(int32_t rx, int32_t rz) : x(rx), z(rz) {}
    
    static RegionCoord fromChunk(int32_t cx, int32_t cz) {
        return RegionCoord(chunkToRegion(cx), chunkToRegion(cz));
    }
    
    bool operator==(const RegionCoord& other) const {
        return x == other.x && z == other.z;
    }
    
    std::string getFileName() const {
        return makeRegionFileName(x, z);
    }
    
    // 获取此 region 覆盖的 chunk 范围
    int32_t getMinChunkX() const { return x * REGION_SIZE; }
    int32_t getMinChunkZ() const { return z * REGION_SIZE; }
    int32_t getMaxChunkX() const { return (x + 1) * REGION_SIZE - 1; }
    int32_t getMaxChunkZ() const { return (z + 1) * REGION_SIZE - 1; }
};

// Hash 函数
struct RegionCoordHash {
    size_t operator()(const RegionCoord& coord) const {
        return std::hash<int64_t>()(
            (static_cast<int64_t>(coord.x) << 32) | 
            static_cast<uint32_t>(coord.z)
        );
    }
};

// ============================================================================
// RegionManager - 区域文件管理器
// ============================================================================

// 前向声明使用完整命名空间
} // namespace io
} // namespace crust

namespace crust {
    class World;
    class ChunkColumn;
}

namespace crust {
namespace io {

/**
 * 区域文件管理器
 * 
 * 管理区域文件的读写，实现二级索引
 */
class RegionManager {
public:
    struct Options {
        std::string basePath;           // 区域文件目录路径
        int8_t minSectionY = -4;        // 最小 Section Y
        int8_t maxSectionY = 19;        // 最大 Section Y
        bool createDirs = true;         // 自动创建目录
        CompressionConfig compression = CompressionConfig::balanced();
    };
    
    explicit RegionManager(const Options& options);
    ~RegionManager();
    
    // 禁止复制
    RegionManager(const RegionManager&) = delete;
    RegionManager& operator=(const RegionManager&) = delete;
    
    // ========================================================================
    // 一级索引: Chunk 坐标 → 区域文件
    // ========================================================================
    
    /**
     * 获取 chunk 所属的区域文件路径
     */
    std::string getRegionFilePath(int32_t chunkX, int32_t chunkZ) const;
    
    /**
     * 获取区域文件路径
     */
    std::string getRegionFilePath(const RegionCoord& coord) const;
    
    /**
     * 检查区域文件是否存在
     */
    bool regionFileExists(int32_t chunkX, int32_t chunkZ) const;
    bool regionFileExists(const RegionCoord& coord) const;
    
    // ========================================================================
    // 写入操作 (从 World 保存到文件)
    // ========================================================================
    
    /**
     * 保存单个 chunk 到对应的区域文件
     * 
     * @param world 源 World
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return 成功返回 true
     */
    bool saveChunk(crust::World* world, int32_t chunkX, int32_t chunkZ);
    
    /**
     * 保存指定区域的所有 chunks
     * 
     * @param world 源 World
     * @param regionX 区域 X 坐标
     * @param regionZ 区域 Z 坐标
     * @return 保存的 chunk 数量，失败返回 -1
     */
    int saveRegion(crust::World* world, int32_t regionX, int32_t regionZ);
    
    /**
     * 保存 World 中所有 chunks
     * 
     * @param world 源 World
     * @return 保存的 chunk 数量，失败返回 -1
     */
    int saveAllChunks(crust::World* world);
    
    /**
     * 保存指定范围内的 chunks
     * 
     * @param world 源 World
     * @param minCx, minCz 最小 chunk 坐标
     * @param maxCx, maxCz 最大 chunk 坐标
     * @return 保存的 chunk 数量，失败返回 -1
     */
    int saveChunksInRange(crust::World* world, int32_t minCx, int32_t minCz, 
                          int32_t maxCx, int32_t maxCz);
    
    // ========================================================================
    // 读取操作 (从文件加载到 World)
    // ========================================================================
    
    /**
     * 加载单个 chunk 从对应的区域文件
     * 
     * @param world 目标 World
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return 成功返回 true
     */
    bool loadChunk(crust::World* world, int32_t chunkX, int32_t chunkZ);
    
    /**
     * 加载指定区域的所有 chunks
     * 
     * @param world 目标 World
     * @param regionX 区域 X 坐标
     * @param regionZ 区域 Z 坐标
     * @return 加载的 chunk 数量，失败返回 -1
     */
    int loadRegion(crust::World* world, int32_t regionX, int32_t regionZ);
    
    /**
     * 加载指定范围内的 chunks
     * 
     * @param world 目标 World
     * @param minCx, minCz 最小 chunk 坐标
     * @param maxCx, maxCz 最大 chunk 坐标
     * @return 加载的 chunk 数量，失败返回 -1
     */
    int loadChunksInRange(crust::World* world, int32_t minCx, int32_t minCz, 
                          int32_t maxCx, int32_t maxCz);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 检查 chunk 是否存在于文件中
     */
    bool chunkExistsInFile(int32_t chunkX, int32_t chunkZ);
    
    /**
     * 获取区域内所有已保存的 chunk 坐标
     */
    std::vector<std::pair<int32_t, int32_t>> getChunksInRegion(int32_t regionX, int32_t regionZ);
    
    /**
     * 获取配置
     */
    const Options& getOptions() const { return options_; }
    
private:
    Options options_;
    mutable std::mutex mutex_;
    
    // Reader 缓存 (避免频繁打开文件)
    mutable std::unordered_map<RegionCoord, 
                               std::unique_ptr<CrustRegionCompressedReader>,
                               RegionCoordHash> readerCache_;
    
    // 获取或创建 Reader
    CrustRegionCompressedReader* getReader(const RegionCoord& coord) const;
    
    // 清理 Reader 缓存
    void clearReaderCache();
    
    // 确保目录存在
    bool ensureDirectoryExists() const;
};

} // namespace io
} // namespace crust

#endif // CRUST_REGION_MANAGER_H

