/**
 * SectionStructureData - Section 级别的结构数据存储
 * 
 * 设计目标:
 * 1. 原版兼容 - 数据格式完全对应原版 NBT 结构
 * 2. Section 级存储 - 原版是 Chunk 级，我们分散到 Section
 * 3. 聚合查询 - 提供接口聚合到 Chunk 级供原版逻辑使用
 * 4. 零拷贝 - NBT 数据直接存储，Java 可通过 FFM 访问
 * 
 * 原版对应:
 * - ChunkAccess.structureStarts: Map<Structure, StructureStart>
 * - ChunkAccess.structuresRefences: Map<Structure, LongSet>
 * 
 * 存档格式 (原版 NBT):
 * structures:
 *   starts:
 *     "<structure_id>":
 *       id: String
 *       ChunkX: Int
 *       ChunkZ: Int
 *       references: Int
 *       Children: ListTag (StructurePiece 列表)
 *   References:
 *     "<structure_id>": LongArray (区块坐标集合)
 */

#ifndef CRUST_SECTION_STRUCTURE_DATA_H
#define CRUST_SECTION_STRUCTURE_DATA_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <atomic>
#include "Allocator.h"

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

/** 无效的 Structure Data ID */
constexpr uint32_t INVALID_STRUCTURE_DATA_ID = 0xFFFFFFFF;

/** 内联存储的最大结构数量 */
constexpr uint8_t INLINE_STRUCTURE_CAPACITY = 4;

/** 无效的结构类型 ID */
constexpr uint32_t INVALID_STRUCTURE_TYPE_ID = 0xFFFFFFFF;

// ============================================================================
// StructureStartEntry - 结构起点条目 (24 字节)
// ============================================================================

/**
 * 对应原版 StructureStart 的核心数据
 * 
 * 原版字段:
 * - id: 结构类型 (ResourceLocation -> 映射为 uint32_t)
 * - ChunkX, ChunkZ: 结构起始区块
 * - references: 引用计数
 * - Children: StructurePiece 列表 (作为 NBT 存储)
 */
#pragma pack(push, 1)
struct StructureStartEntry {
    // 结构类型 ID (从 ResourceLocation 映射)
    uint32_t structure_type_id;
    
    // 结构起始区块坐标 (对应原版 ChunkX, ChunkZ)
    int32_t start_chunk_x;
    int32_t start_chunk_z;
    
    // 引用计数 (对应原版 references)
    int32_t references;
    
    // Children NBT 数据在 nbt_buffer 中的偏移和大小
    uint32_t children_nbt_offset;
    uint32_t children_nbt_size;
    
    StructureStartEntry()
        : structure_type_id(INVALID_STRUCTURE_TYPE_ID)
        , start_chunk_x(0), start_chunk_z(0)
        , references(0)
        , children_nbt_offset(0), children_nbt_size(0) {}
    
    StructureStartEntry(uint32_t typeId, int32_t chunkX, int32_t chunkZ, 
                        int32_t refs, uint32_t nbtOffset, uint32_t nbtSize)
        : structure_type_id(typeId)
        , start_chunk_x(chunkX), start_chunk_z(chunkZ)
        , references(refs)
        , children_nbt_offset(nbtOffset), children_nbt_size(nbtSize) {}
    
    bool isValid() const { return structure_type_id != INVALID_STRUCTURE_TYPE_ID; }
    void clear() { 
        structure_type_id = INVALID_STRUCTURE_TYPE_ID;
        start_chunk_x = start_chunk_z = 0;
        references = 0;
        children_nbt_offset = children_nbt_size = 0;
    }
};
#pragma pack(pop)

static_assert(sizeof(StructureStartEntry) == 24, "StructureStartEntry must be 24 bytes");

// ============================================================================
// StructureRefEntry - 结构引用条目 (16 字节)
// ============================================================================

/**
 * 对应原版 structuresReferences 中的一个条目
 * 
 * 原版: Map<Structure, LongSet>
 * LongSet 存储所有包含此结构部分的区块坐标 (ChunkPos.toLong())
 */
#pragma pack(push, 1)
struct StructureRefEntry {
    // 结构类型 ID
    uint32_t structure_type_id;
    
    // 引用数据在 refs_buffer 中的偏移
    uint32_t refs_data_offset;
    
    // 引用数量 (LongSet 中的元素数)
    uint32_t refs_count;
    
    // 标志位
    uint32_t flags;
    
    StructureRefEntry()
        : structure_type_id(INVALID_STRUCTURE_TYPE_ID)
        , refs_data_offset(0), refs_count(0), flags(0) {}
    
    StructureRefEntry(uint32_t typeId, uint32_t offset, uint32_t count)
        : structure_type_id(typeId)
        , refs_data_offset(offset), refs_count(count), flags(0) {}
    
    bool isValid() const { return structure_type_id != INVALID_STRUCTURE_TYPE_ID; }
    void clear() {
        structure_type_id = INVALID_STRUCTURE_TYPE_ID;
        refs_data_offset = refs_count = flags = 0;
    }
};
#pragma pack(pop)

static_assert(sizeof(StructureRefEntry) == 16, "StructureRefEntry must be 16 bytes");

// ============================================================================
// StructureRefFlags
// ============================================================================

namespace StructureRefFlags {
    constexpr uint32_t NONE = 0x00;
    constexpr uint32_t DIRTY = 0x01;           // 需要同步
    constexpr uint32_t HAS_START = 0x02;       // 此 Section 包含 StructureStart
}

// ============================================================================
// SectionStructureData - Section 的结构数据容器
// ============================================================================

/**
 * Section 结构数据管理器
 * 
 * 存储此 Section 相关的所有结构信息:
 * 1. StructureStart (如果此 Section 是结构的起点)
 * 2. StructureReferences (此 Section 包含的结构引用)
 * 
 * 内存布局:
 * - 内联数组优化 (4 个条目，适合大多数情况)
 * - 溢出时动态扩展
 * - NBT 数据共享 Buffer
 */
class SectionStructureData {
public:
    SectionStructureData();
    ~SectionStructureData();
    
    // 禁止拷贝
    SectionStructureData(const SectionStructureData&) = delete;
    SectionStructureData& operator=(const SectionStructureData&) = delete;
    
    // 允许移动
    SectionStructureData(SectionStructureData&& other) noexcept;
    SectionStructureData& operator=(SectionStructureData&& other) noexcept;
    
    // ========================================================================
    // StructureStart 操作
    // ========================================================================
    
    /**
     * 设置 StructureStart
     * 
     * @param structureTypeId 结构类型 ID (ResourceLocation 映射)
     * @param startChunkX 起始区块 X
     * @param startChunkZ 起始区块 Z
     * @param references 引用计数
     * @param childrenNbt Children 列表的 NBT 数据
     * @param childrenNbtSize NBT 数据大小
     * @return true=成功
     */
    bool setStructureStart(uint32_t structureTypeId,
                           int32_t startChunkX, int32_t startChunkZ,
                           int32_t references,
                           const void* childrenNbt, uint32_t childrenNbtSize);
    
    /**
     * 获取 StructureStart
     * 
     * @param structureTypeId 结构类型 ID
     * @param outEntry 输出条目
     * @return true=找到
     */
    bool getStructureStart(uint32_t structureTypeId, StructureStartEntry* outEntry) const;
    
    /**
     * 获取 StructureStart 的 Children NBT 数据
     * 
     * @param structureTypeId 结构类型 ID
     * @param outSize 输出数据大小
     * @return NBT 数据指针，不存在返回 nullptr
     */
    const void* getStructureStartChildrenNbt(uint32_t structureTypeId, uint32_t* outSize) const;
    
    /**
     * 移除 StructureStart
     */
    bool removeStructureStart(uint32_t structureTypeId);
    
    /**
     * 更新 StructureStart 的引用计数
     */
    bool updateStructureStartReferences(uint32_t structureTypeId, int32_t newReferences);
    
    /**
     * 检查是否有指定结构的 Start
     */
    bool hasStructureStart(uint32_t structureTypeId) const;
    
    /**
     * 获取所有 StructureStart
     */
    int getStructureStarts(StructureStartEntry* outEntries, int maxCount) const;
    
    /**
     * 获取 StructureStart 数量
     */
    uint16_t getStructureStartCount() const { return start_count_; }
    
    // ========================================================================
    // StructureReferences 操作
    // ========================================================================
    
    /**
     * 添加结构引用
     * 
     * @param structureTypeId 结构类型 ID
     * @param chunkPosLong 包含此结构的区块坐标 (ChunkPos.toLong())
     * @return true=成功
     */
    bool addStructureReference(uint32_t structureTypeId, int64_t chunkPosLong);
    
    /**
     * 移除结构引用
     */
    bool removeStructureReference(uint32_t structureTypeId, int64_t chunkPosLong);
    
    /**
     * 移除指定结构类型的所有引用
     */
    bool removeStructureReferences(uint32_t structureTypeId);
    
    /**
     * 设置结构引用（批量）
     * 
     * @param structureTypeId 结构类型 ID
     * @param chunkPositions 区块坐标数组
     * @param count 数量
     */
    bool setStructureReferences(uint32_t structureTypeId,
                                 const int64_t* chunkPositions, uint32_t count);
    
    /**
     * 获取结构引用
     * 
     * @param structureTypeId 结构类型 ID
     * @param outPositions 输出区块坐标数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int getStructureReferences(uint32_t structureTypeId,
                                int64_t* outPositions, int maxCount) const;
    
    /**
     * 获取结构引用条目
     */
    bool getStructureRefEntry(uint32_t structureTypeId, StructureRefEntry* outEntry) const;
    
    /**
     * 检查是否有任何结构引用
     */
    bool hasAnyStructureReference() const { return ref_count_ > 0; }
    
    /**
     * 检查是否有指定结构的引用
     */
    bool hasStructureReference(uint32_t structureTypeId) const;
    
    /**
     * 获取所有结构引用条目
     */
    int getStructureRefEntries(StructureRefEntry* outEntries, int maxCount) const;
    
    /**
     * 获取结构引用类型数量
     */
    uint16_t getStructureRefCount() const { return ref_count_; }
    
    // ========================================================================
    // 通用操作
    // ========================================================================
    
    /** 检查是否为空 */
    bool isEmpty() const { return start_count_ == 0 && ref_count_ == 0; }
    
    /** 清空所有数据 */
    void clear();
    
    /** 获取内存使用估算 */
    size_t getEstimatedMemoryUsage() const;
    
    /**
     * 压缩内存碎片
     * 
     * 当 NBT 或 Refs 数据有大量碎片时，重新整理数据
     * 返回释放的字节数
     */
    size_t compact();
    
    /**
     * 获取碎片率 (0.0 - 1.0)
     * 
     * 返回废弃数据占总大小的比例
     */
    float getFragmentationRatio() const;
    
    /**
     * 拷贝 Children NBT 数据到用户 Buffer
     * 
     * 这是安全的获取方式，避免返回内部指针后被扩容导致悬垂指针
     * 
     * @param structureTypeId 结构类型 ID
     * @param outBuffer 输出缓冲区
     * @param maxSize 缓冲区最大大小
     * @param outActualSize 输出实际大小
     * @return true=成功，false=未找到或缓冲区太小
     */
    bool copyStructureStartChildrenNbt(uint32_t structureTypeId,
                                       uint8_t* outBuffer, uint32_t maxSize,
                                       uint32_t* outActualSize) const;
    
    // ========================================================================
    // 序列化（用于文件存储）
    // ========================================================================
    
    /**
     * 获取序列化大小
     * 
     * 格式:
     * [Header: 16 bytes]
     *   - start_count: uint16
     *   - ref_count: uint16
     *   - nbt_size: uint32 (NBT 数据总大小)
     *   - refs_size: uint32 (引用数据总大小)
     *   - reserved: uint32
     * [StructureStartEntry[start_count]: N * 24 bytes]
     * [StructureRefEntry[ref_count]: N * 16 bytes]
     * [nbt_buffer: nbt_size bytes]
     * [refs_buffer: refs_size * sizeof(int64_t) bytes]
     */
    size_t getSerializedSize() const;
    
    /**
     * 序列化到缓冲区
     * @return 实际写入的字节数，失败返回 0
     */
    size_t serialize(void* buffer, size_t bufferSize) const;
    
    /**
     * 从缓冲区反序列化
     * @return 成功返回 true
     */
    bool deserialize(const void* buffer, size_t bufferSize);
    
private:
    // ========================================================================
    // 内联存储 (优化小数据量情况)
    // ========================================================================
    
    // StructureStart 内联数组 (4 × 24B = 96B)
    StructureStartEntry inline_starts_[INLINE_STRUCTURE_CAPACITY];
    uint16_t start_count_;
    
    // StructureRef 内联数组 (4 × 16B = 64B)
    StructureRefEntry inline_refs_[INLINE_STRUCTURE_CAPACITY];
    uint16_t ref_count_;
    
    // 溢出存储 (直接存储 vector 而非指针，避免额外堆分配)
    std::vector<StructureStartEntry> overflow_starts_;
    std::vector<StructureRefEntry> overflow_refs_;
    
    // NBT 数据 Buffer (Children 序列化数据)
    std::vector<uint8_t> nbt_buffer_;
    
    // 引用数据 Buffer (int64_t 数组)
    std::vector<int64_t> refs_buffer_;
    
    // 线程安全 (使用 SpinLock 节省内存, 仅 1 字节 vs std::mutex 40-80 字节)
    mutable SpinLock mutex_;
    
    // ========================================================================
    // 内部方法
    // ========================================================================
    
    StructureStartEntry* findStart(uint32_t structureTypeId);
    const StructureStartEntry* findStart(uint32_t structureTypeId) const;
    
    StructureRefEntry* findRef(uint32_t structureTypeId);
    const StructureRefEntry* findRef(uint32_t structureTypeId) const;
    
    bool addStartEntry(const StructureStartEntry& entry);
    bool addRefEntry(const StructureRefEntry& entry);
    
    uint32_t appendToNbtBuffer(const void* data, uint32_t size);
    uint32_t appendToRefsBuffer(const int64_t* data, uint32_t count);
};

// ============================================================================
// [废弃] SectionStructureDataPool - 已被 UnifiedComplexDataStore 替代
// 请使用 Section::getOrCreateStructureData() 访问结构数据
// ============================================================================

} // namespace crust

#endif // CRUST_SECTION_STRUCTURE_DATA_H
