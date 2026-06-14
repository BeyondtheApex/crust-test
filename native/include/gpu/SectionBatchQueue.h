/**
 * @file SectionBatchQueue.h
 * @brief GPU Section 批处理队列 - 二维数组设计
 * 
 * =============================================================================
 * 设计原理
 * =============================================================================
 * 
 * 1. **二维任务组织**:
 *    - 外层: ChunkColumnGroup (per Chunk column)
 *    - 内层: 24 个 Section 任务 (bit mask 表示)
 *    
 * 2. **数据共享优化**:
 *    - 2D 噪声数据 (VE, climate) 在同一列的所有 Section 间共享
 *    - 3D 数据 (Aquifer, OreVein) 每个 Section 独立计算
 *    
 * 3. **结构依赖处理**:
 *    - 无结构的 Sections: 立即执行 (NORMAL)
 *    - 有结构的 Sections: 等待 Beardifier 数据上传后执行 (NORMAL_WITH_STRUCT)
 *    - 使用两个独立的着色器变体 (Specialization Constants 编译时展开)
 *
 * 4. **任务分类** (Phase 1 - 与原版一致):
 *    - NORMAL: 完整计算（与原版 doFill 一致）
 *    - NORMAL_WITH_STRUCT: 完整计算 + Beardifier
 *    
 *    [RESERVED for Phase 2 optimization]:
 *    - SKY: 填充空气，跳过所有噪声计算
 *    - DEEP_UNDERGROUND: 石头 + 简化流体
 *
 * =============================================================================
 * 噪声维度分析
 * =============================================================================
 * 
 * | 噪声类型 | 维度 | 列级共享 | Section独立 |
 * |----------|------|----------|-------------|
 * | surfaceY, erosion, depth | 2D | ✓ | - |
 * | temperature, humidity    | 2D | ✓ | - |
 * | continentalness, weirdness | 2D | ✓ | - |
 * | Aquifer grid             | 3D | ✗ | ✓ |
 * | OreVeinifier             | 3D | ✗ | ✓ |
 * | Beardifier               | 3D | ✗ | ✓ |
 *
 * =============================================================================
 */

#ifndef CRUST_SECTION_BATCH_QUEUE_H
#define CRUST_SECTION_BATCH_QUEUE_H

#include "gpu/vertical_existence_config.h"
#include "gpu/VerticalExistenceMap.h"  // LightweightVEResult
#include "section/Section.h"
#include <cstdint>
#include <cstring>
#include <atomic>

#ifdef _MSC_VER
#include <intrin.h>  // For MSVC __popcnt
#endif

namespace crust {
namespace gpu {

// 引入 crust::SectionTaskType 到 gpu 命名空间
using ::crust::SectionTaskType;

// =============================================================================
// Section column ABI constants
// =============================================================================

/**
 * Current backend column ABI.
 *
 * These values are intentionally fixed today. ChunkColumnTaskGroup stores a
 * uint32_t sectionMask and a sections[24] array, so supporting a different
 * world height requires changing this ABI first.
 */
namespace SectionColumnABI
{
    constexpr int32_t SECTIONS_PER_COLUMN = 24;
    constexpr uint32_t SECTION_MASK_BITS = 32;
    constexpr int32_t CHUNK_WIDTH = 16;
    constexpr int32_t SECTION_HEIGHT = 16;
    constexpr int32_t BLOCKS_PER_SECTION = CHUNK_WIDTH * SECTION_HEIGHT * CHUNK_WIDTH;
}

/// Legacy aliases kept while callers migrate toward explicit ABI/rules names.
constexpr int32_t SECTIONS_PER_COLUMN = SectionColumnABI::SECTIONS_PER_COLUMN;
constexpr int32_t SECTION_HEIGHT = SectionColumnABI::SECTION_HEIGHT;
constexpr int32_t BLOCKS_PER_SECTION = SectionColumnABI::BLOCKS_PER_SECTION;

static_assert(SectionColumnABI::SECTIONS_PER_COLUMN <=
                  static_cast<int32_t>(SectionColumnABI::SECTION_MASK_BITS),
              "sectionMask cannot represent all sections in the current column ABI");
static_assert(SectionColumnABI::BLOCKS_PER_SECTION == 4096,
              "current shaders and SectionData assume 16x16x16 sections");

/// 队列默认容量 (Chunk columns)
constexpr uint32_t BATCH_QUEUE_DEFAULT_CAPACITY = 512;

/// 最大 Beardifier Rigid 数量 (per section)
constexpr uint32_t MAX_BEARDIFIER_RIGIDS = 64;

/// 最大 Beardifier Junction 数量 (per section)
constexpr uint32_t MAX_BEARDIFIER_JUNCTIONS = 128;

// =============================================================================
// 平台无关的 popcount 实现
// =============================================================================

inline uint32_t popcount32(uint32_t x) {
#ifdef _MSC_VER
    return __popcnt(x);
#else
    return __builtin_popcount(x);
#endif
}

// =============================================================================
// 2D Climate Data (列级共享)
// =============================================================================

/**
 * @struct Climate2DData
 * @brief 2D 气候噪声数据 (32 bytes, 列级共享)
 * 
 * 这些噪声主要是 2D (X, Z)，可以在同一列的所有 Section 间共享。
 * 用于 Biome 查找。
 */
struct alignas(16) Climate2DData {
    float temperature;      ///< [0x00] 温度 (2D)
    float humidity;         ///< [0x04] 湿度 (2D)
    float continentalness;  ///< [0x08] 大陆性 (2D)
    float weirdness;        ///< [0x0C] 奇异度 (2D)
    float peakValley;       ///< [0x10] PV (2D, ridges 变换)
    float reserved[3];      ///< [0x14] 保留
    
    Climate2DData() 
        : temperature(0), humidity(0), continentalness(0),
          weirdness(0), peakValley(0) {
        std::memset(reserved, 0, sizeof(reserved));
    }
};

static_assert(sizeof(Climate2DData) == 32, "Climate2DData must be 32 bytes");

// =============================================================================
// Section Task Entry (每 Section 独立)
// =============================================================================

/**
 * @struct SectionTaskEntry
 * @brief 单个 Section 的任务信息 (8 bytes)
 * 
 * 每个 Section 有自己的任务类型和状态。
 */
struct SectionTaskEntry {
    SectionTaskType taskType;   ///< [0x00] 任务类型
    uint8_t oreVeinFlags;       ///< [0x01] OreVein 标志 (0=skip, 1=copper, 2=iron)
    uint8_t aquiferMode;        ///< [0x02] Aquifer 模式 (0=disabled, 1=simple, 2=full)
    uint8_t beardifierIndex;    ///< [0x03] Beardifier 数据索引 (0=none, 1-255=index)
    uint32_t outputOffset;      ///< [0x04] 在输出 buffer 中的偏移
    
    SectionTaskEntry()
        : taskType(SectionTaskType::UNCLASSIFIED), oreVeinFlags(0),
          aquiferMode(0), beardifierIndex(0), outputOffset(0) {}
          
    bool needsBeardifier() const { return beardifierIndex != 0; }
    bool needsOreVein() const { return oreVeinFlags != 0; }
    bool needsAquifer() const { return aquiferMode != 0; }
};

static_assert(sizeof(SectionTaskEntry) == 8, "SectionTaskEntry must be 8 bytes");

// =============================================================================
// Chunk Column Task Group (外层数组元素)
// =============================================================================

/**
 * @struct ChunkColumnTaskGroup
 * @brief Chunk 列任务组 (256 bytes, cache-aligned)
 * 
 * 代表单个 Chunk Column 的所有 Section 任务。
 * 包含列级共享的 2D 数据和每个 Section 的任务条目。
 * 
 * 内存布局:
 * [0x00 - 0x0F] 坐标和位图 (16 bytes)
 * [0x10 - 0x1F] VE 结果 (16 bytes)
 * [0x20 - 0x3F] Climate 2D (32 bytes)
 * [0x40 - 0xFF] Section 任务 (24 × 8 = 192 bytes)
 */
struct alignas(64) ChunkColumnTaskGroup {
    // === 坐标和位图 (16 bytes) ===
    int32_t chunkX;                     ///< [0x00] Chunk X 坐标
    int32_t chunkZ;                     ///< [0x04] Chunk Z 坐标
    uint32_t sectionMask;               ///< [0x08] 需要生成的 Sections (bit 0 = Y=-64)
    uint32_t structureMask;             ///< [0x0C] 有结构的 Sections (需等待 Beardifier)
    
    // === VE 结果 (16 bytes) ===
    LightweightVEResult veData;         ///< [0x10] VE 预计算结果
    
    // === Climate 2D (32 bytes) ===
    Climate2DData climate2D;            ///< [0x20] 2D 气候噪声
    
    // === Section 任务数组 (192 bytes) ===
    SectionTaskEntry sections[SECTIONS_PER_COLUMN]; ///< [0x40] 每个 Section 的任务
    
    ChunkColumnTaskGroup() 
        : chunkX(0), chunkZ(0), sectionMask(0), structureMask(0) {}
    
    // =========================================================================
    // 便捷方法
    // =========================================================================
    
    /// 获取需要立即执行的 Section 位图 (无结构依赖)
    uint32_t getReadySectionMask() const {
        return sectionMask & ~structureMask;
    }
    
    /// 获取等待 Beardifier 的 Section 位图
    uint32_t getPendingSectionMask() const {
        return sectionMask & structureMask;
    }
    
    /// 检查是否有待处理的 Section
    bool hasReadySections() const {
        return getReadySectionMask() != 0;
    }
    
    /// 检查是否有结构依赖
    bool hasStructureDependency() const {
        return getPendingSectionMask() != 0;
    }
    
    /// 统计需要生成的 Section 数量
    int countSections() const {
        return static_cast<int>(popcount32(sectionMask));
    }
    
    /// 统计无结构依赖的 Section 数量
    int countReadySections() const {
        return static_cast<int>(popcount32(getReadySectionMask()));
    }
    
    /// 标记 Section 完成
    void markSectionDone(int sectionIndex) {
        sectionMask &= ~(1u << sectionIndex);
        structureMask &= ~(1u << sectionIndex);
    }
    
    /// 检查特定 Section 是否需要生成
    bool needsSection(int sectionIndex) const {
        return (sectionMask & (1u << sectionIndex)) != 0;
    }
    
    /// 检查特定 Section 是否需要 Beardifier
    bool sectionNeedsBeardifier(int sectionIndex) const {
        return (structureMask & (1u << sectionIndex)) != 0;
    }
};

static_assert(sizeof(ChunkColumnTaskGroup) == 256, "ChunkColumnTaskGroup must be 256 bytes");

// =============================================================================
// Beardifier Data Structures
// =============================================================================

/**
 * @struct BeardifierRigid
 * @brief Beardifier Rigid 结构件 (32 bytes)
 * 
 * 对应 Minecraft 的 Beardifier.Rigid record:
 * - BoundingBox (minX/Y/Z, maxX/Y/Z)
 * - TerrainAdjustment (BURY, BEARD_THIN, BEARD_BOX, ENCAPSULATE)
 * - groundLevelDelta
 */
struct BeardifierRigid {
    int32_t minX, minY, minZ;       ///< [0x00] BoundingBox 最小坐标
    int32_t maxX, maxY, maxZ;       ///< [0x0C] BoundingBox 最大坐标
    int32_t groundLevelDelta;       ///< [0x18] 地面调整量
    uint32_t terrainAdjustment;     ///< [0x1C] 调整类型 (与 GLSL uint / Java int 一致)
    
    /// TerrainAdjustment 枚举值
    enum TerrainAdjustmentType : uint32_t {
        NONE = 0,
        BURY = 1,
        BEARD_THIN = 2,
        BEARD_BOX = 3,
        ENCAPSULATE = 4
    };
    
    BeardifierRigid()
        : minX(0), minY(0), minZ(0), maxX(0), maxY(0), maxZ(0),
          groundLevelDelta(0), terrainAdjustment(NONE) {}
};

static_assert(sizeof(BeardifierRigid) == 32, "BeardifierRigid must be 32 bytes");

/**
 * @struct BeardifierJunction
 * @brief Jigsaw Junction (用于村庄等结构, 12 bytes)
 */
struct BeardifierJunction {
    int32_t sourceX;            ///< [0x00] 源点 X
    int32_t sourceGroundY;      ///< [0x04] 源点地面 Y
    int32_t sourceZ;            ///< [0x08] 源点 Z
    
    BeardifierJunction() : sourceX(0), sourceGroundY(0), sourceZ(0) {}
};

static_assert(sizeof(BeardifierJunction) == 12, "BeardifierJunction must be 12 bytes");

/**
 * @struct BeardifierChunkData
 * @brief 单个 Chunk 的 Beardifier 数据
 * 
 * Beardifier 影响范围是 ±12 blocks，所以是 per-Chunk 的，
 * 但影响的 Sections 可以通过 Y 范围精确计算。
 */
struct BeardifierChunkData {
    int32_t chunkX;                 ///< Chunk X
    int32_t chunkZ;                 ///< Chunk Z
    uint32_t affectedSectionMask;   ///< 受影响的 Section 位图
    uint32_t rigidCount;            ///< Rigid 数量
    uint32_t junctionCount;         ///< Junction 数量
    uint32_t reserved;              ///< 保留
    
    // 变长数据跟随此 header 之后:
    // BeardifierRigid rigids[rigidCount];
    // BeardifierJunction junctions[junctionCount];
    
    BeardifierChunkData()
        : chunkX(0), chunkZ(0), affectedSectionMask(0),
          rigidCount(0), junctionCount(0), reserved(0) {}
          
    /// 计算完整数据大小
    size_t getTotalSize() const {
        return sizeof(BeardifierChunkData) 
             + rigidCount * sizeof(BeardifierRigid)
             + junctionCount * sizeof(BeardifierJunction);
    }
};

// =============================================================================
// Batch Queue Header (队列控制结构)
// =============================================================================

/**
 * @struct SectionBatchQueueHeader
 * @brief 批处理队列控制头 (64 bytes, cache-line aligned)
 * 
 * Java 和 Native 通过原子操作协调:
 * - Java 写入 writeIndex
 * - Native 读取 readIndex
 */
struct alignas(64) SectionBatchQueueHeader {
    std::atomic<uint32_t> writeIndex;       ///< [0x00] Java 写入位置
    std::atomic<uint32_t> readIndex;        ///< [0x04] Native 读取位置
    uint32_t capacity;                      ///< [0x08] 队列容量 (ChunkColumnTaskGroup 数量)
    int32_t worldId;                        ///< [0x0C] 世界 ID
    
    std::atomic<uint32_t> flags;            ///< [0x10] 状态标志
    std::atomic<uint32_t> completedColumns; ///< [0x14] 已完成 Column 计数
    std::atomic<uint32_t> completedSections;///< [0x18] 已完成 Section 计数
    std::atomic<uint32_t> pendingBeardifiers;///< [0x1C] 待处理 Beardifier 数量
    
    uint64_t beardifierBufferAddr;          ///< [0x20] Beardifier 数据 buffer 地址
    uint32_t beardifierBufferSize;          ///< [0x28] Beardifier buffer 大小
    uint32_t reserved1;                     ///< [0x2C] 保留
    
    uint64_t reserved2;                     ///< [0x30] 保留
    uint64_t reserved3;                     ///< [0x38] 保留
    
    /// 标志位定义
    enum Flags : uint32_t {
        FLAG_ACTIVE         = 0x01,
        FLAG_PAUSED         = 0x02,
        FLAG_SHUTDOWN       = 0x04,
    };
    
    SectionBatchQueueHeader()
        : writeIndex(0), readIndex(0), capacity(0), worldId(-1),
          flags(0), completedColumns(0), completedSections(0), pendingBeardifiers(0),
          beardifierBufferAddr(0), beardifierBufferSize(0), reserved1(0),
          reserved2(0), reserved3(0) {
    }
};

static_assert(sizeof(SectionBatchQueueHeader) == 64, "SectionBatchQueueHeader must be 64 bytes");

// =============================================================================
// GPU Dispatch 参数
// =============================================================================

/**
 * @struct SectionBatchDispatchParams
 * @brief GPU Dispatch 时的批次参数
 * 
 * 一次 GPU Dispatch 处理多个 Sections
 */
struct SectionBatchDispatchParams {
    uint32_t columnCount;           ///< 本批次 Column 数量
    uint32_t totalSections;         ///< 本批次总 Section 数量
    uint32_t hasBeardifier;         ///< 是否有 Beardifier 数据
    uint32_t reserved;
};

// =============================================================================
// 批处理队列类
// =============================================================================

/**
 * @class SectionBatchQueue
 * @brief Section 批处理队列管理器
 * 
 * 管理 ChunkColumnTaskGroup 的队列，支持:
 * 1. 无锁 Java→Native 提交
 * 2. Ready/Pending 队列分离
 * 3. Beardifier 数据关联
 * 
 * 处理流程:
 * ```
 * Java 提交 ChunkColumnTaskGroup
 *        ↓
 * Native 分类:
 *   - Ready (无结构): 立即 GPU 批处理
 *   - Pending (有结构): 等待 Beardifier
 *        ↓
 * Beardifier 上传后:
 *   - Pending → Ready
 *        ↓
 * GPU 批处理完成
 * ```
 */
class SectionBatchQueue {
public:
    /**
     * 创建队列
     * @param worldId 世界 ID
     * @param capacity 队列容量 (ChunkColumnTaskGroup 数量)
     */
    SectionBatchQueue(int32_t worldId, uint32_t capacity = BATCH_QUEUE_DEFAULT_CAPACITY);
    ~SectionBatchQueue();
    
    // 禁止拷贝
    SectionBatchQueue(const SectionBatchQueue&) = delete;
    SectionBatchQueue& operator=(const SectionBatchQueue&) = delete;
    
    // =========================================================================
    // 内存访问 (暴露给 Java FFM)
    // =========================================================================
    
    /// 获取队列共享内存基地址
    void* getSharedMemory() { return sharedMemory_; }
    
    /// 获取队列共享内存大小
    size_t getSharedMemorySize() const { return sharedMemorySize_; }
    
    /// 获取 Header 指针
    SectionBatchQueueHeader* getHeader() { return header_; }
    
    /// 获取 ChunkColumnTaskGroup 数组起始地址
    ChunkColumnTaskGroup* getColumnGroups() { return columnGroups_; }
    
    // =========================================================================
    // 队列操作
    // =========================================================================
    
    /// 检查是否有待处理的 Column
    bool hasPending() const;
    
    /// 获取待处理 Column 数量
    uint32_t getPendingCount() const;
    
    /**
     * 收集可立即执行的 Sections
     * @param outColumns 输出 Column 数组
     * @param maxColumns 最大 Column 数量
     * @param totalSectionsOut 输出总 Section 数量
     * @return 实际收集的 Column 数量
     */
    size_t collectReadyBatch(
        ChunkColumnTaskGroup* outColumns,
        size_t maxColumns,
        uint32_t* totalSectionsOut);
    
    /**
     * 标记 Column 完成
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @param completedMask 已完成的 Section 位图
     */
    void markCompleted(int32_t chunkX, int32_t chunkZ, uint32_t completedMask);
    
    /**
     * 上传 Beardifier 数据
     * @param data Beardifier 数据
     * @return 是否成功
     */
    bool uploadBeardifier(const BeardifierChunkData* data);
    
    // =========================================================================
    // 状态查询
    // =========================================================================
    
    bool isActive() const;
    uint32_t getCompletedColumnCount() const;
    uint32_t getCompletedSectionCount() const;
    int32_t getWorldId() const { return worldId_; }
    
private:
    int32_t worldId_;
    
    // 共享内存布局:
    // [0x00 - 0x3F] Header (64 bytes)
    // [0x40 - ...] ChunkColumnTaskGroup array
    void* sharedMemory_;
    size_t sharedMemorySize_;
    
    // 快速访问指针
    SectionBatchQueueHeader* header_;
    ChunkColumnTaskGroup* columnGroups_;
    
    // Beardifier buffer (独立分配)
    void* beardifierBuffer_;
    size_t beardifierBufferSize_;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_BATCH_QUEUE_H
