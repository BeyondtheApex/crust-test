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
#include <vector>
#include <atomic>
#include <mutex>

namespace crust
{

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
  class VERequestQueue; // VE 请求队列
  struct VERequest;     // VE 请求结构

  namespace generator
  {
    class DensityIR;        // 密度函数 IR
    struct BiomeSearchTree; // 群系搜索树
  }

  namespace gpu
  {
    class SectionBatchQueue; // Section 批处理队列 (新设计)
    class WorldGenerator;    // 统一世界生成器
  }

  namespace memory
  {
    class SharedMemoryArena;
  }

  namespace world
  {
    class RegionTable;
  }

} // namespace crust

// CrustVEResult 在 crust_api.h 中定义，需要 include
#include "crust_api.h"

namespace crust
{

  /**
   * Per-World 共享内存配置
   */
  struct WorldMemoryConfig
  {
    size_t arenaSegmentSize = 512 * 1024 * 1024; // 512MB per segment
    size_t maxSegments = 16;                     // Max 16 segments = 8GB
    bool enableSharedMemory = true;              // 是否启用跨进程共享

    // 池配置
    // 注意: Section slot=64B, 最多65536 slots/arena，所以最大4MB
    // 注意: 16分片设计，每个分片可能独立分配arena，总内存 = 分片数 × arena大小
    size_t sectionArenaSize = 4 * 1024 * 1024;      // 4MB per Section arena (64B * 65536)
    size_t sectionDataArenaSize = 64 * 1024 * 1024; // 64MB per SectionData arena (16分片 × 64MB = 1GB max)
    size_t columnArenaSize = 8 * 1024 * 1024;       // 8MB per Column arena

    WorldMemoryConfig() = default;
  };

  /**
   * WorldContext - Per-World 资源管理器
   *
   * 每个 World 实例拥有一个 WorldContext，提供该世界的所有资源访问。
   * 这使得不同世界（维度）完全隔离，互不干扰。
   */
  class WorldContext
  {
  public:
    /**
     * 构造函数
     * @param worldId 世界 ID
     * @param worldName 世界名称（用于共享内存命名）
     * @param config 内存配置
     */
    WorldContext(int worldId, const std::string &worldName,
                 const WorldMemoryConfig &config = WorldMemoryConfig());

    /**
     * 析构函数 - 释放所有 per-world 资源
     */
    ~WorldContext();

    // 禁止拷贝
    WorldContext(const WorldContext &) = delete;
    WorldContext &operator=(const WorldContext &) = delete;

    // ========================================================================
    // 属性
    // ========================================================================

    int getWorldId() const { return worldId_; }
    const std::string &getWorldName() const { return worldName_; }
    bool isInitialized() const { return initialized_; }

    /**
     * 获取共享内存名称
     * 格式: "Local\\crust_world_{id}_{pid}_memory"
     */
    const std::string &getSharedMemoryName() const { return sharedMemoryName_; }

    // ========================================================================
    // 资源访问
    // ========================================================================

    /**
     * 获取 Section 对象池
     */
    SectionPool &getSectionPool();
    const SectionPool &getSectionPool() const;

    /**
     * 获取 SectionData 数据池
     */
    SectionDataPool &getSectionDataPool();
    const SectionDataPool &getSectionDataPool() const;

    /**
     * 获取 ChunkColumn 对象池
     */
    ChunkColumnPool &getChunkColumnPool();
    const ChunkColumnPool &getChunkColumnPool() const;

    /**
     * 获取共享内存 Arena
     */
    memory::SharedMemoryArena &getSharedMemory();
    const memory::SharedMemoryArena &getSharedMemory() const;

    /**
     * 获取脏状态追踪器
     */
    DirtyTracker &getDirtyTracker();
    const DirtyTracker &getDirtyTracker() const;

    /**
     * 获取 Region 页表
     */
    world::RegionTable &getRegionTable();
    const world::RegionTable &getRegionTable() const;

    // ========================================================================
    // Per-World 数据池 (替代全局单例)
    // ========================================================================

    /**
     * 获取统一复杂数据存储 (替代 UnifiedComplexDataStore::instance())
     */
    UnifiedComplexDataStore &getComplexDataStore();
    const UnifiedComplexDataStore &getComplexDataStore() const;

    /**
     * 获取容器页池 (替代 ContainerPagePool::instance())
     */
    ContainerPagePool &getContainerPagePool();
    const ContainerPagePool &getContainerPagePool() const;

    /**
     * 获取 Blob 存储 (替代 BlobStore::instance())
     */
    BlobStore &getBlobStore();
    const BlobStore &getBlobStore() const;

    /**
     * 获取 Tick 数据池 (替代 SectionTickDataPool::instance())
     */
    SectionTickDataPool &getTickDataPool();
    const SectionTickDataPool &getTickDataPool() const;

    /**
     * 获取实体注册表 (替代 EntityRegistry::getInstance())
     */
    EntityRegistry &getEntityRegistry();
    const EntityRegistry &getEntityRegistry() const;

    /**
     * 获取方块实体注册表 (替代 BlockEntityRegistry::getInstance())
     */
    BlockEntityRegistry &getBlockEntityRegistry();
    const BlockEntityRegistry &getBlockEntityRegistry() const;

    // ========================================================================
    // GPU 相关
    // ========================================================================

    /**
     * 获取 VE 请求队列
     * 用于 Java 直接写入 VE 请求
     */
    VERequestQueue &getVERequestQueue();
    const VERequestQueue &getVERequestQueue() const;

    /**
     * 获取 VE 队列共享内存地址
     * Java 通过 FFM 直接写入此地址
     */
    void *getVEQueueMemory();
    size_t getVEQueueMemorySize() const;

    /**
     * 启动 VE 后台处理线程
     * 在 Java 设置 DensityIR 后调用
     */
    void startVEProcessing();

    /**
     * 停止 VE 后台处理线程
     */
    void stopVEProcessing();

    // ========================================================================
    // DensityIR 管理
    // ========================================================================

    /**
     * 初始化 DensityIR
     * 解析序列化数据并编译 GPU Shader
     * @param irData 序列化的 IR 二进制数据
     * @param irSize 数据大小
     * @return 是否成功
     */
    bool initDensityIR(const uint8_t *irData, size_t irSize);

    /**
     * 检查 DensityIR 是否已初始化
     */
    bool isDensityIRInitialized() const { return densityIRInitialized_; }

    /**
     * 获取 DensityIR (用于 GPU 执行)
     * @return IR 指针，未初始化时返回 nullptr
     */
    const generator::DensityIR *getDensityIR() const;

    /**
     * 初始化 VE 阶段专用 DensityIR
     * @param irType IR 类型 (0=erosion, 1=depth, 2=lavaNoise, 3=floodedness, 4=initialDensity)
     * @param irData 序列化的 IR 二进制数据
     * @param irSize 数据大小
     * @return 是否成功
     */
    bool initVEDensityIR(int irType, const uint8_t *irData, size_t irSize);

    /**
     * 检查所有 VE IR 是否已初始化
     */
    bool isVEDensityIRInitialized() const;

    /**
     * 检查 Aquifer IR 是否已初始化 (barrierNoise, fluidSpread)
     */
    bool isAquiferIRInitialized() const;

    /**
     * 检查 OreVein IR 是否已初始化 (veinToggle, veinRidged, veinGap)
     */
    bool isOreVeinIRInitialized() const;

    /**
     * 获取 VE 专用 IR
     * @param irType IR 类型
     * @return IR 指针，未初始化时返回 nullptr
     */
    const generator::DensityIR *getVEDensityIR(int irType) const;

    /**
     * 获取统一世界生成器
     * @return 生成器指针，未初始化时返回 nullptr
     */
    gpu::WorldGenerator *getWorldGenerator() const;

    /**
     * 检查世界生成器是否已初始化
     */
    bool isWorldGeneratorInitialized() const;

    /**
     * 获取 Section 批处理队列共享内存地址
     */
    void *getSectionBatchQueueAddress() const;

    /**
     * 获取 Section 批处理队列共享内存大小
     */
    size_t getSectionBatchQueueSize() const;

    /**
     * 获取 Section 批处理队列
     */
    gpu::SectionBatchQueue *getSectionBatchQueue() const;

    // ========================================================================
    // WorldGenerator 配置设置
    // ========================================================================

    /**
     * 设置世界种子
     * @param seed 世界种子
     */
    void setWorldSeed(int64_t seed);

    /**
     * 设置 Aquifer positionalRandomFactory 种子
     * @param loX, loY, hiX, hiY 种子值
     */
    void setAquiferSeeds(uint32_t loX, uint32_t loY, uint32_t hiX, uint32_t hiY);

    /**
     * 设置 OreVein positionalRandomFactory 种子
     * @param loX, loY, hiX, hiY 种子值
     */
    void setOreVeinSeeds(uint32_t loX, uint32_t loY, uint32_t hiX, uint32_t hiY);

    /**
     * 设置方块 ID 映射
     * @param air, stone, ... 各方块的状态 ID
     */
    void setBlockIds(uint16_t air, uint16_t stone, uint16_t bedrock,
                     uint16_t water, uint16_t lava, uint16_t deepslate,
                     uint16_t copperOre, uint16_t rawCopperBlock, uint16_t granite,
                     uint16_t deepslateIronOre, uint16_t rawIronBlock, uint16_t tuff);

    /**
     * 设置群系搜索树
     * @param data BiomeEntry 数组的二进制数据
     * @param size 数据大小 (字节)
     * @param count BiomeEntry 数量
     * @return 是否成功
     */
    bool setBiomeSearchTree(const uint8_t *data, size_t size, uint32_t count);

    // ========================================================================
    // VE 完成结果追踪 (Timeline Semaphore 模式)
    // ========================================================================

    /**
     * 获取当前 VE Timeline 值
     * 每个批次完成后递增
     */
    uint64_t getVETimelineValue() const;

    /**
     * 获取已完成的 VE 结果数量
     */
    uint32_t getVECompletedCount() const;

    /**
     * 批量获取已完成的 VE 结果
     * @param outBuffer 输出缓冲区
     * @param maxCount 最大数量
     * @return 实际返回的数量
     */
    uint32_t drainVEResults(::CrustVEResult *outBuffer, uint32_t maxCount);

    /**
     * 获取 VE 结果缓冲区地址
     * Java 可直接读取实现零拷贝
     */
    void *getVEResultBuffer();

    /**
     * 获取 VE 结果缓冲区容量
     */
    uint32_t getVEResultBufferCapacity() const;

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
    std::string sharedMemoryName_; // 缓存的共享内存名称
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

    // GPU 相关
    std::unique_ptr<VERequestQueue> veRequestQueue_;
    std::unique_ptr<gpu::SectionBatchQueue> sectionBatchQueue_; // 新设计
    std::unique_ptr<gpu::WorldGenerator> worldGenerator_;       // 统一世界生成器
    std::unique_ptr<generator::DensityIR> densityIR_;
    bool densityIRInitialized_ = false;

    // WorldGenerator 配置数据 (通过 FFI 设置)
    int64_t worldSeed_ = 0;
    struct
    {
      uint32_t loX = 0;
      uint32_t loY = 0;
      uint32_t hiX = 0;
      uint32_t hiY = 0;
    } aquiferSeeds_;
    struct
    {
      uint32_t loX = 0;
      uint32_t loY = 0;
      uint32_t hiX = 0;
      uint32_t hiY = 0;
    } oreVeinSeeds_;

    // 方块 ID 映射
    struct
    {
      uint16_t air = 0;
      uint16_t stone = 1;
      uint16_t bedrock = 2;
      uint16_t water = 3;
      uint16_t lava = 4;
      uint16_t deepslate = 5;
      uint16_t copperOre = 0;
      uint16_t rawCopperBlock = 0;
      uint16_t granite = 0;
      uint16_t deepslateIronOre = 0;
      uint16_t rawIronBlock = 0;
      uint16_t tuff = 0;
    } blockIds_;

    // 群系搜索树
    std::unique_ptr<generator::BiomeSearchTree> biomeSearchTree_;

    // VE 阶段专用 IR 存储
    // 包含 16 个 DensityFunction IR:
    // 0-7: 2D 噪声 (temperature, humidity, continentalness, erosion, ridges, shift_x, shift_z, offset)
    // 8: initialDensity, 9: lavaNoise, 10: floodedness
    // 11: barrierNoise, 12: fluidSpread, 13: veinToggle, 14: veinRidged, 15: veinGap
    static constexpr size_t VE_IR_COUNT = 16;
    std::unique_ptr<generator::DensityIR> veIRs_[VE_IR_COUNT];
    bool veIRInitialized_[VE_IR_COUNT] = {};

    // Section 输出 Ring Buffer (Host Visible, 用于 GPU 写入)
    static constexpr size_t SECTION_RING_BUFFER_BATCHES = 4;
    static constexpr size_t SECTIONS_PER_BATCH = 64;
    void *sectionRingBuffer_ = nullptr;
    size_t sectionRingBufferSize_ = 0;
    std::atomic<uint32_t> sectionRingWriteIndex_{0};
    std::atomic<uint32_t> sectionRingReadIndex_{0};

    // VE 完成结果追踪 (Timeline Semaphore 模式)
    static constexpr uint32_t VE_RESULT_BUFFER_CAPACITY = 1024; // 结果缓冲区容量
    std::vector<::CrustVEResult> veResultBuffer_;               // 结果缓冲区
    std::atomic<uint64_t> veTimelineValue_{0};                  // VE Timeline 值
    std::atomic<uint32_t> veResultReadIndex_{0};                // 读取索引
    std::atomic<uint32_t> veResultWriteIndex_{0};               // 写入索引
    mutable std::mutex veResultMutex_;                          // 保护结果队列

    // 私有方法
    std::string makeSharedMemoryName() const;
    bool initWorldGenerator();                                // 初始化统一世界生成器
    void processVEBatch(const std::vector<VERequest> &batch); // 处理 VE 批次
    void pushVEResult(const ::CrustVEResult &result);         // 推入 VE 结果
  };

} // namespace crust

#endif // CRUST_WORLD_CONTEXT_H
