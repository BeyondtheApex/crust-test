/**
 * World - 世界管理器
 * 
 * 顶层入口，管理一个世界的所有子系统:
 * - Section 存储 (std::unordered_map)
 * - 类型化脏区块追踪 (TypedDirtyTracker) [服务端]
 */

#ifndef CRUST_WORLD_H
#define CRUST_WORLD_H

#include "crust_core.h"
#include "section/Section.h"
#include "world/ChunkColumn.h"
#include "memory/ChunkColumnPool.h"
#include "ankerl/unordered_dense.h"
#include "sync/TypedDirtyTracker.h"
#include <memory>
#include <mutex>
#include <shared_mutex>

namespace crust {

// 前向声明
class TypedDirtyTracker;
class LightEngine;

/**
 * 世界实例
 */
class World {
public:
    /**
     * 构造函数
     * @param worldId 世界 ID (用于多维度)
     * @param isClient 是否为客户端实例
     */
    World(int worldId, bool isClient);
    ~World();
    
    // 禁止拷贝
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    
    // ========================================================================
    // 属性
    // ========================================================================
    
    int getWorldId() const { return worldId_; }
    bool isClient() const { return isClient_; }
    
    // ========================================================================
    // 方块操作
    // ========================================================================
    
    /**
     * 获取方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @return BlockState ID
     */
    uint16_t getBlock(int x, int y, int z) const;
    
    /**
     * 设置方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @param blockId BlockState ID
     */
    void setBlock(int x, int y, int z, uint16_t blockId);
    
    /**
     * 批量获取方块
     * @param positions 坐标数组 (每个 int64_t 包含 x, y, z)
     * @param count 数量
     * @param outBlocks 输出数组
     */
    void getBlocksBulk(const int64_t* positions, int count, uint16_t* outBlocks) const;
    
    /**
     * 批量设置方块
     * @param positions 坐标数组
     * @param blockIds 方块 ID 数组
     * @param count 数量
     */
    void setBlocksBulk(const int64_t* positions, const uint16_t* blockIds, int count);
    
    // ========================================================================
    // Section 操作
    // ========================================================================
    
    /**
     * 获取 Section
     */
    Section* getSection(int sx, int sy, int sz);
    const Section* getSection(int sx, int sy, int sz) const;
    
    /**
     * 获取或创建 Section
     */
    Section* getOrCreateSection(int sx, int sy, int sz);
    
    /**
     * 获取 SectionData 指针（用于 FFM 直接访问）
     * 会自动 inflate Section 到 INFLATED 状态
     * @return 指向完整 SectionData (12KB)，不存在返回 nullptr
     */
    SectionData* getSectionDataPtr(int sx, int sy, int sz);
    
    /**
     * 加载 Section
     */
    void loadSection(int sx, int sy, int sz);
    
    /**
     * 卸载 Section（释放 SectionData，保留句柄）
     * Section 句柄的生命周期跟随 ChunkColumn
     */
    void unloadSection(int sx, int sy, int sz);
    
    /**
     * 卸载整个 Chunk（释放 ChunkColumn 及其所有 Section）
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     */
    void unloadChunk(int cx, int cz);
    
    /**
     * 填充整个 Section
     * 如果 Section 不存在会先创建
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param blockId 填充的方块 ID
     */
    void fillSection(int sx, int sy, int sz, uint16_t blockId);
    
    /**
     * 检查 Section 是否存在
     */
    bool hasSection(int sx, int sy, int sz) const;
    
    // ========================================================================
    // 高度图
    // ========================================================================
    
    /**
     * 获取指定位置的地表高度
     * @param x 世界 X 坐标
     * @param z 世界 Z 坐标
     * @param type 高度图类型 (0=地表, 1=阻挡移动, 2=海底)
     * @return Y 坐标
     */
    int getHeight(int x, int z, int type = 0) const;
    
    /**
     * 获取区块高度图数组指针
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @return 高度图数组 (int16_t[256])，不存在返回 nullptr
     */
    int16_t* getHeightmapPtr(int chunkX, int chunkZ, int type);
    
    /**
     * 获取区块全部高度图数据的内存指针
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @return 高度图数据指针 (int16_t[1024] = 4类型×256)，不存在返回 nullptr
     * 
     * 内存布局 (2048 字节):
     *   [0x000-0x1FF] WORLD_SURFACE (256 × int16_t)
     *   [0x200-0x3FF] MOTION_BLOCKING (256 × int16_t)
     *   [0x400-0x5FF] OCEAN_FLOOR (256 × int16_t)
     *   [0x600-0x7FF] MOTION_BLOCKING_NO_LEAVES (256 × int16_t)
     */
    int16_t* getHeightmapDataPtr(int chunkX, int chunkZ);
    
    /**
     * 更新单点高度 (setBlock 时调用)
     */
    void updateHeight(int x, int y, int z, uint16_t blockId);
    
    /**
     * 重新计算区块的所有高度图
     */
    void recalculateHeightmap(int chunkX, int chunkZ);
    
    /**
     * 设置区块高度图原始数据 (从存档加载)
     */
    void setHeightmapData(int chunkX, int chunkZ, int type, const int16_t* data);
    
    /**
     * 获取区块高度图原始数据 (保存存档)
     */
    bool getHeightmapData(int chunkX, int chunkZ, int type, int16_t* outData) const;
    
    // ========================================================================
    // 类型化脏标记追踪 (服务端)
    // ========================================================================
    
    /**
     * 获取脏 Section 列表（默认获取 PERSISTENCE 类型）
     * @param outPositions 输出位置数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int getDirtySections(int64_t* outPositions, int maxCount);
    
    /**
     * 获取指定类型的脏 Section 列表
     * @param type 脏标记类型
     * @param outPositions 输出位置数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int getDirtySections(DirtyType type, int64_t* outPositions, int maxCount);
    
    /**
     * 标记 Section 为干净（默认 PERSISTENCE 类型）
     */
    void markSectionClean(int sx, int sy, int sz);
    
    /**
     * 标记 Section 为干净（指定类型）
     */
    void markSectionClean(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 标记 Section 为脏（默认 PERSISTENCE 类型）
     */
    void markSectionDirty(int sx, int sy, int sz);
    
    /**
     * 标记 Section 为脏（指定类型）
     */
    void markSectionDirty(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 标记 Section 光照已更新，需要通知 Java
     * (用于将 LightEngine 的 affectedSections 统一到 TypedDirtyTracker)
     */
    void markSectionLightAffected(int sx, int sy, int sz);
    
    /**
     * 获取光照已更新的 Section 列表 (对应原 LightEngine::consumeAffectedSections)
     */
    int getLightAffectedSections(int64_t* outPositions, int maxCount);
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    /**
     * 获取 Section 数量
     */
    size_t getSectionCount() const;
    
    /**
     * 获取内存使用估算 (字节)
     */
    size_t getEstimatedMemoryUsage() const;
    
    /**
     * 获取 ChunkColumn
     */
    ChunkColumn* getColumn(int cx, int cz);
    const ChunkColumn* getColumn(int cx, int cz) const;
    
    /**
     * 获取或创建 ChunkColumn
     */
    ChunkColumn* getOrCreateColumn(int cx, int cz);
    
    /**
     * 获取光照引擎 (用于手动触发光照更新)
     */
    LightEngine* getLightEngine() { return lightEngine_.get(); }
    const LightEngine* getLightEngine() const { return lightEngine_.get(); }
    
    // ========================================================================
    // 坐标打包/解包 (Public - LightEngine 需要使用)
    // ========================================================================
    
    /**
     * 打包方块坐标 (BlockPos 格式: X 26-bit, Y 12-bit, Z 26-bit)
     */
    static void packBlockPos(int x, int y, int z, int64_t& packed);
    
    /**
     * 解包方块坐标
     */
    static void unpackBlockPos(int64_t packed, int& x, int& y, int& z);
    
    /**
     * 世界坐标转 Section 坐标
     */
    static void worldToSection(int x, int y, int z, int& sx, int& sy, int& sz);
    
private:
    int worldId_;
    bool isClient_;
    
    // 分片锁优化: 16 个独立的 Map，减少锁竞争
    static constexpr size_t SHARD_COUNT = 16;
    static constexpr size_t SHARD_MASK = SHARD_COUNT - 1;
    
    // 无效句柄常量
    static constexpr uint32_t INVALID_COLUMN_HANDLE = 0xFFFFFFFF;
    
    struct ColumnShard {
        ankerl::unordered_dense::map<int64_t, uint32_t> columns;  // key → ChunkColumn 句柄
        mutable std::shared_mutex mutex;  // 读写锁
    };
    
    ColumnShard shards_[SHARD_COUNT];
    
    // 类型化脏区块追踪 (仅服务端)
    std::unique_ptr<TypedDirtyTracker> dirtyTracker_;
    
    // 光照引擎 (客户端和服务端都需要)
    std::unique_ptr<LightEngine> lightEngine_;
    
    // Section 位置打包 (原版格式: 22-bit X, 20-bit Y, 22-bit Z)
    static int64_t packSectionPos(int sx, int sy, int sz);
    
    // Column 位置打包 (32位X + 32位Z)
    static int64_t packColumnPos(int cx, int cz);
    
    // 分片索引计算 (使用空间哈希)
    static size_t getShardIndex(int cx, int cz) {
        // 使用 Knuth 乘法哈希
        constexpr uint32_t HASH_A = 73856093;
        constexpr uint32_t HASH_C = 19349663;
        uint32_t hash = (static_cast<uint32_t>(cx) * HASH_A) ^ (static_cast<uint32_t>(cz) * HASH_C);
        return hash & SHARD_MASK;
    }
};

/**
 * 世界管理器
 * 
 * 管理所有世界实例的创建和销毁
 */
class WorldManager {
public:
    static WorldManager& getInstance();
    
    /**
     * 创建世界
     * @param worldId 世界 ID
     * @param isClient 是否为客户端
     * @return 世界指针
     */
    World* createWorld(int worldId, bool isClient);
    
    /**
     * 获取世界
     * @param worldId 世界 ID
     * @return 世界指针，不存在返回 nullptr
     */
    World* getWorld(int worldId);
    
    /**
     * 销毁世界
     * @param worldId 世界 ID
     */
    void destroyWorld(int worldId);
    
    /**
     * 销毁所有世界
     */
    void destroyAll();
    
    /**
     * 获取世界数量
     */
    size_t getWorldCount() const;
    
private:
    WorldManager() = default;
    ~WorldManager();
    
    std::unordered_map<int, std::unique_ptr<World>> worlds_;
    mutable std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_WORLD_H
