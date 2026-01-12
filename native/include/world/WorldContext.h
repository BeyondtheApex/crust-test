/**
 * WorldContext - Per-World 资源上下文
 * 
 * 设计目标：
 * - 每个 World 拥有独立的内存池、脏追踪器、共享内存区域
 * - 消除全局单例，实现完全的世界隔离
 * - Section/ChunkColumn 等结构不存储 World 引用
 * 
 * 资源隔离：
 * - SectionPool: Per-World Section 对象池
 * - SectionDataPool: Per-World SectionData 数据池
 * - ChunkColumnPool: Per-World ChunkColumn 对象池
 * - SharedMemoryArena: Per-World 共享内存区域
 * - DirtyTracker: Per-World 脏状态追踪
 * - RegionTable: Per-World Region 页表
 * 
 * 仍然共享：
 * - IpcRingBuffer: 全局 IPC 通信通道
 * - GlobalPools: 空气 Section 等共享只读数据
 * - BlockStateRegistry: 方块状态注册表
 */

#ifndef CRUST_WORLD_CONTEXT_H
#define CRUST_WORLD_CONTEXT_H

#include <cstdint>
#include <string>
#include <memory>

namespace crust {

// 前向声明
class SectionPool;
class SectionDataPool;
class ChunkColumnPool;
class DirtyTracker;
class UnifiedComplexDataStore;
class ContainerPagePool;
class BlobStore;
class SectionTickDataPool;
class EntityRegistry;
class BlockEntityRegistry;

namespace memory {
class SharedMemoryArena;
}

namespace world {
class RegionTable;
}

/**
 * Per-World 共享内存配置
 */
struct WorldMemoryConfig {
    size_t arenaSegmentSize = 512 * 1024 * 1024;  // 512MB per segment
    size_t maxSegments = 16;                       // Max 16 segments = 8GB
    bool enableSharedMemory = true;                // 是否启用跨进程共享
    
    // 池配置
    // 注意: Section slot=64B, 最多65536 slots/arena，所以最大4MB
    // 注意: 16分片设计，每个分片可能独立分配arena，总内存 = 分片数 × arena大小
    size_t sectionArenaSize = 4 * 1024 * 1024;     // 4MB per Section arena (64B * 65536)
    size_t sectionDataArenaSize = 64 * 1024 * 1024; // 64MB per SectionData arena (16分片 × 64MB = 1GB max)
    size_t columnArenaSize = 8 * 1024 * 1024;      // 8MB per Column arena
    
    WorldMemoryConfig() = default;
};

/**
 * WorldContext - Per-World 资源管理器
 * 
 * 每个 World 实例拥有一个 WorldContext，提供该世界的所有资源访问。
 * 这使得不同世界（维度）完全隔离，互不干扰。
 */
class WorldContext {
public:
    /**
     * 构造函数
     * @param worldId 世界 ID
     * @param worldName 世界名称（用于共享内存命名）
     * @param config 内存配置
     */
    WorldContext(int worldId, const std::string& worldName, 
                 const WorldMemoryConfig& config = WorldMemoryConfig());
    
    /**
     * 析构函数 - 释放所有 per-world 资源
     */
    ~WorldContext();
    
    // 禁止拷贝
    WorldContext(const WorldContext&) = delete;
    WorldContext& operator=(const WorldContext&) = delete;
    
    // ========================================================================
    // 属性
    // ========================================================================
    
    int getWorldId() const { return worldId_; }
    const std::string& getWorldName() const { return worldName_; }
    bool isInitialized() const { return initialized_; }
    
    /**
     * 获取共享内存名称
     * 格式: "Local\\crust_world_{id}_{pid}_memory"
     */
    const std::string& getSharedMemoryName() const { return sharedMemoryName_; }
    
    // ========================================================================
    // 资源访问
    // ========================================================================
    
    /**
     * 获取 Section 对象池
     */
    SectionPool& getSectionPool();
    const SectionPool& getSectionPool() const;
    
    /**
     * 获取 SectionData 数据池
     */
    SectionDataPool& getSectionDataPool();
    const SectionDataPool& getSectionDataPool() const;
    
    /**
     * 获取 ChunkColumn 对象池
     */
    ChunkColumnPool& getChunkColumnPool();
    const ChunkColumnPool& getChunkColumnPool() const;
    
    /**
     * 获取共享内存 Arena
     */
    memory::SharedMemoryArena& getSharedMemory();
    const memory::SharedMemoryArena& getSharedMemory() const;
    
    /**
     * 获取脏状态追踪器
     */
    DirtyTracker& getDirtyTracker();
    const DirtyTracker& getDirtyTracker() const;
    
    /**
     * 获取 Region 页表
     */
    world::RegionTable& getRegionTable();
    const world::RegionTable& getRegionTable() const;
    
    // ========================================================================
    // Per-World 数据池 (替代全局单例)
    // ========================================================================
    
    /**
     * 获取统一复杂数据存储 (替代 UnifiedComplexDataStore::instance())
     */
    UnifiedComplexDataStore& getComplexDataStore();
    const UnifiedComplexDataStore& getComplexDataStore() const;
    
    /**
     * 获取容器页池 (替代 ContainerPagePool::instance())
     */
    ContainerPagePool& getContainerPagePool();
    const ContainerPagePool& getContainerPagePool() const;
    
    /**
     * 获取 Blob 存储 (替代 BlobStore::instance())
     */
    BlobStore& getBlobStore();
    const BlobStore& getBlobStore() const;
    
    /**
     * 获取 Tick 数据池 (替代 SectionTickDataPool::instance())
     */
    SectionTickDataPool& getTickDataPool();
    const SectionTickDataPool& getTickDataPool() const;
    
    /**
     * 获取实体注册表 (替代 EntityRegistry::getInstance())
     */
    EntityRegistry& getEntityRegistry();
    const EntityRegistry& getEntityRegistry() const;
    
    /**
     * 获取方块实体注册表 (替代 BlockEntityRegistry::getInstance())
     */
    BlockEntityRegistry& getBlockEntityRegistry();
    const BlockEntityRegistry& getBlockEntityRegistry() const;
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    /**
     * 初始化所有 per-world 资源
     * @return 是否成功
     */
    bool initialize();
    
    /**
     * 关闭并释放所有资源
     */
    void shutdown();
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    /**
     * 获取内存使用量（字节）
     */
    size_t getMemoryUsage() const;
    
    /**
     * 获取 Section 数量
     */
    size_t getSectionCount() const;
    
    /**
     * 获取 ChunkColumn 数量
     */
    size_t getColumnCount() const;

private:
    int worldId_;
    std::string worldName_;
    std::string sharedMemoryName_;  // 缓存的共享内存名称
    WorldMemoryConfig config_;
    bool initialized_ = false;
    
    // Per-World 资源（使用 unique_ptr 延迟初始化）
    std::unique_ptr<memory::SharedMemoryArena> sharedMemory_;
    std::unique_ptr<SectionPool> sectionPool_;
    std::unique_ptr<SectionDataPool> sectionDataPool_;
    std::unique_ptr<ChunkColumnPool> columnPool_;
    std::unique_ptr<DirtyTracker> dirtyTracker_;
    std::unique_ptr<world::RegionTable> regionTable_;
    
    // Per-World 数据池 (替代全局单例)
    std::unique_ptr<UnifiedComplexDataStore> complexDataStore_;
    std::unique_ptr<ContainerPagePool> containerPagePool_;
    std::unique_ptr<BlobStore> blobStore_;
    std::unique_ptr<SectionTickDataPool> tickDataPool_;
    std::unique_ptr<EntityRegistry> entityRegistry_;
    std::unique_ptr<BlockEntityRegistry> blockEntityRegistry_;
    
    // 生成共享内存名称
    std::string makeSharedMemoryName() const;
};

} // namespace crust

#endif // CRUST_WORLD_CONTEXT_H
