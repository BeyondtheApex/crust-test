#pragma once
/**
 * CrustRegionManagerV4.h - V4 区域文件管理器
 * 
 * 使用 LMDB 作为后端存储，支持：
 * - 单 chunk 随机读写 (真正的随机访问)
 * - mmap 零拷贝读取
 * - 高效压缩存储
 * 
 * 文件结构:
 * - 每个 region 对应一个 LMDB 数据库目录
 * - 路径: {basePath}/r.{rx}.{rz}.crustdb/
 * - 每个 chunk 是数据库中的一条记录
 */

#ifndef CRUST_REGION_MANAGER_V4_H
#define CRUST_REGION_MANAGER_V4_H

#include "CrustRegionV4.h"
#include "CrustRegionManager.h"  // 复用 RegionCoord, REGION_SIZE 等
#include <string>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <mutex>
#include <vector>

namespace crust {

class World;
class ChunkColumn;

namespace io {

// ============================================================================
// V4 区域文件命名
// ============================================================================

/**
 * 生成 V4 区域数据库目录名
 */
inline std::string makeRegionDirNameV4(int32_t regionX, int32_t regionZ) {
    return "r." + std::to_string(regionX) + "." + std::to_string(regionZ) + ".crustdb";
}

// ============================================================================
// RegionManagerV4 - V4 区域文件管理器
// ============================================================================

/**
 * V4 区域文件管理器
 * 
 * 特点:
 * - 每个 region 使用单独的 LMDB 数据库
 * - 支持单 chunk 原地更新 (无需重写整个 region)
 * - mmap 零拷贝读取
 * - thread_local 缓冲优化
 */
class RegionManagerV4 {
public:
    /**
     * 配置选项
     */
    struct Options {
        std::string basePath;           // 区域文件目录路径
        int8_t minSectionY = -4;        // 最小 Section Y
        int8_t maxSectionY = 19;        // 最大 Section Y
        bool createDirs = true;         // 自动创建目录
        CompressionConfig compression = CompressionConfig::balanced();
        
        // LMDB 选项
        size_t mapSize = 256ULL << 20;  // 单个 region 最大 256MB
        bool noSync = true;             // 默认不同步 (性能优先)
        
        Options() = default;
    };
    
    explicit RegionManagerV4(const Options& options);
    ~RegionManagerV4();
    
    // 禁止复制
    RegionManagerV4(const RegionManagerV4&) = delete;
    RegionManagerV4& operator=(const RegionManagerV4&) = delete;
    
    // ========================================================================
    // 路径管理
    // ========================================================================
    
    /**
     * 获取 chunk 所属的区域数据库路径
     */
    std::string getRegionDbPath(int32_t chunkX, int32_t chunkZ) const;
    
    /**
     * 获取区域数据库路径
     */
    std::string getRegionDbPath(const RegionCoord& coord) const;
    
    /**
     * 检查区域数据库是否存在
     */
    bool regionExists(int32_t chunkX, int32_t chunkZ) const;
    bool regionExists(const RegionCoord& coord) const;
    
    // ========================================================================
    // 单 Chunk 操作 (核心 API)
    // ========================================================================
    
    /**
     * 保存单个 chunk (真正的单 chunk 随机写入)
     * 
     * @param chunk 要保存的 Chunk
     * @return 成功返回 true
     */
    bool saveChunk(ChunkColumn* chunk);
    
    /**
     * 加载单个 chunk (真正的单 chunk 随机读取)
     * 
     * @param world 目标 World
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return 成功返回 true
     */
    bool loadChunk(World* world, int32_t chunkX, int32_t chunkZ);
    
    /**
     * 检查 chunk 是否存在
     */
    bool chunkExists(int32_t chunkX, int32_t chunkZ);
    
    /**
     * 删除单个 chunk
     */
    bool deleteChunk(int32_t chunkX, int32_t chunkZ);
    
    // ========================================================================
    // 单 Section 操作 (按需加载)
    // ========================================================================
    
    /**
     * 加载单个 Section (按需从 LMDB 加载)
     * 
     * 如果 Section 在 LMDB 中存在，加载数据到 World 中对应的 Section。
     * 如果不存在，不做任何操作（Section 保持 EMPTY 状态）。
     * 
     * @param world 目标 World
     * @param cx Chunk X 坐标 (= Section X)
     * @param sy Section Y 坐标
     * @param cz Chunk Z 坐标 (= Section Z)
     * @return true 如果成功加载，false 如果不存在或失败
     */
    bool loadSection(World* world, int32_t cx, int8_t sy, int32_t cz);
    
    /**
     * 检查 Section 是否存在于 LMDB
     */
    bool sectionExists(int32_t cx, int8_t sy, int32_t cz);
    
    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /**
     * 保存 World 中的单个 chunk
     * 
     * @param world 源 World
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return 成功返回 true
     */
    bool saveChunkFromWorld(World* world, int32_t chunkX, int32_t chunkZ);
    
    /**
     * 保存指定区域的所有 chunks
     * 
     * @param world 源 World
     * @param regionX 区域 X 坐标
     * @param regionZ 区域 Z 坐标
     * @return 保存的 chunk 数量，失败返回 -1
     */
    int saveRegion(World* world, int32_t regionX, int32_t regionZ);
    
    /**
     * 保存指定范围内的 chunks
     */
    int saveChunksInRange(World* world, int32_t minCx, int32_t minCz, 
                          int32_t maxCx, int32_t maxCz);
    
    /**
     * 加载指定区域的所有 chunks
     */
    int loadRegion(World* world, int32_t regionX, int32_t regionZ);
    
    /**
     * 加载指定范围内的 chunks
     */
    int loadChunksInRange(World* world, int32_t minCx, int32_t minCz, 
                          int32_t maxCx, int32_t maxCz);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 获取区域内所有已保存的 chunk 坐标 (通过遍历 ChunkMeta)
     */
    std::vector<std::pair<int32_t, int32_t>> getChunksInRegion(int32_t regionX, int32_t regionZ);
    
    /**
     * 检查 ChunkMeta 是否存在
     */
    bool chunkMetaExists(int32_t chunkX, int32_t chunkZ);
    
    /**
     * 获取配置
     */
    const Options& getOptions() const { return options_; }
    
    // ========================================================================
    // 缓存管理
    // ========================================================================
    
    /**
     * 刷新所有缓存的数据库
     */
    void flush();
    
    /**
     * 关闭指定区域的数据库
     */
    void closeRegion(int32_t regionX, int32_t regionZ);
    
    /**
     * 关闭所有缓存的数据库
     */
    void closeAll();
    
private:
    Options options_;
    mutable std::mutex mutex_;
    
    // 数据库缓存 (每个 region 一个 LMDB 数据库)
    mutable std::unordered_map<RegionCoord, 
                               std::unique_ptr<CrustDatabaseV4>,
                               RegionCoordHash> dbCache_;
    
    // 获取或打开区域数据库
    CrustDatabaseV4* getOrOpenDb(const RegionCoord& coord);
    CrustDatabaseV4* getOrOpenDb(int32_t chunkX, int32_t chunkZ);
    
    // 确保目录存在
    bool ensureDirectoryExists() const;
    bool ensureRegionDirExists(const RegionCoord& coord) const;
};

} // namespace io
} // namespace crust

#endif // CRUST_REGION_MANAGER_V4_H
