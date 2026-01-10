/**
 * World - 世界管理器
 * 
 * 顶层入口，管理一个世界的所有子系统:
 * - WorldContext: Per-World 资源（内存池、脏追踪、共享内存）
 * - ChunkColumn 管理
 * - 光照引擎
 * - RegionManager 关联 (用于按需加载数据)
 * 
 * V2 架构变更：
 * - 每个 World 拥有独立的 WorldContext
 * - 内存池、脏追踪器、共享内存区域完全隔离
 * - Section/ChunkColumn 结构不存储 World 引用
 */

#ifndef CRUST_WORLD_H
#define CRUST_WORLD_H

#include "crust_core.h"
#include "section/Section.h"
#include "world/ChunkColumn.h"
#include "world/WorldContext.h"
#include "ankerl/unordered_dense.h"
#include <memory>
#include <mutex>
#include <shared_mutex>

namespace crust {

// 前向声明
class LightEngine;
class WorldContext;
class BlobStore;
class ContainerPagePool;
class UnifiedComplexDataStore;
namespace io { class RegionManagerV4; }

/**
 * 世界实例
 */
class World {
public:
    /**
     * 构造函数
     * @param worldId 世界 ID (用于多维度)
     * @param isClient 是否为客户端实例
     * @param worldName 世界名称（用于共享内存命名，默认使用 worldId）
     */
    World(int worldId, bool isClient, const std::string& worldName = "");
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
    // WorldContext 访问 (Per-World 资源)
    // ========================================================================
    
    /**
     * 获取 WorldContext
     */
    WorldContext& getContext() { return *context_; }
    const WorldContext& getContext() const { return *context_; }
    
    // ========================================================================
    // Per-World 资源便捷访问 (委托到 WorldContext)
    // ========================================================================
    
    /**
     * 获取 BlobStore
     */
    BlobStore& getBlobStore() { return context_->getBlobStore(); }
    const BlobStore& getBlobStore() const { return context_->getBlobStore(); }
    
    /**
     * 获取 ContainerPagePool
     */
    ContainerPagePool& getContainerPagePool() { return context_->getContainerPagePool(); }
    const ContainerPagePool& getContainerPagePool() const { return context_->getContainerPagePool(); }
    
    /**
     * 获取 UnifiedComplexDataStore
     */
    UnifiedComplexDataStore& getComplexDataStore() { return context_->getComplexDataStore(); }
    const UnifiedComplexDataStore& getComplexDataStore() const { return context_->getComplexDataStore(); }
    
    // ========================================================================
    // RegionManager 关联 (用于按需从 LMDB 加载数据)
    // ========================================================================
    
    /**
     * 绑定 RegionManager
     * 
     * 绑定后，getSectionDataPtr() 在创建新 Section 时会自动尝试从 LMDB 加载数据。
     * 
     * @param manager RegionManager 指针 (不获取所有权)
     */
    void bindRegionManager(io::RegionManagerV4* manager);
    
    /**
     * 获取绑定的 RegionManager
     * @return RegionManager 指针，未绑定返回 nullptr
     */
    io::RegionManagerV4* getRegionManager() const { return regionManager_; }
    
    /**
     * 检查是否已绑定 RegionManager
     */
    bool hasRegionManager() const { return regionManager_ != nullptr; }
    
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
     * 卸载整个 Chunk（释放 ChunkColumn 及其所有 Section）
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     */
    void unloadChunk(int cx, int cz);
    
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
    // 坐标打包/解包 (Public - 供其他模块使用)
    // ========================================================================
    
    /**
     * 世界坐标转 Section 坐标
     */
    static void worldToSection(int x, int y, int z, int& sx, int& sy, int& sz);
    
    /**
     * 打包方块坐标为 64 位整数 (用于光照引擎队列)
     * 格式: [X: 22 bits signed] [Y: 20 bits signed] [Z: 22 bits signed]
     */
    static void packBlockPos(int x, int y, int z, int64_t& packed);
    
    /**
     * 解包 64 位整数为方块坐标
     */
    static void unpackBlockPos(int64_t packed, int& x, int& y, int& z);
    
private:
    int worldId_;
    bool isClient_;
    std::string worldName_;
    
    // Per-World 资源上下文 (内存池、脏追踪、共享内存)
    std::unique_ptr<WorldContext> context_;
    
    // 关联的 RegionManager (用于按需从 LMDB 加载数据，不获取所有权)
    io::RegionManagerV4* regionManager_ = nullptr;
    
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
    
    ankerl::unordered_dense::map<int, std::unique_ptr<World>> worlds_;
    mutable std::shared_mutex mutex_;  // 读写锁：getWorld 用 shared_lock
};

} // namespace crust

#endif // CRUST_WORLD_H
