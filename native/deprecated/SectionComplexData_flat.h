/**
 * SectionComplexData - Section 级别的复杂对象存储
 * 
 * 设计目标:
 * 1. 存储 BlockEntity NBT 数据（作为原始字节流）
 * 2. Section 级别分散存储，运行时按 Chunk 聚合
 * 3. C++ 只负责存储/检索，不解析 NBT 结构
 * 4. Java 通过 FFM 直接读写，零拷贝
 * 
 * 存储架构:
 * - 每个 Section 可以有一个 SectionComplexData
 * - 通过 SectionData.header.complex_id 索引到 GlobalComplexDataStore
 * - BlockEntity 按 (localX, localY, localZ) 索引
 */

#ifndef CRUST_SECTION_COMPLEX_DATA_H
#define CRUST_SECTION_COMPLEX_DATA_H

#include <cstdint>
#include <vector>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <memory>
#include <atomic>
#include <unordered_map>
#include "Allocator.h"

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

/** 最大 BlockEntity 数量 (每 Section) */
constexpr uint16_t MAX_BLOCK_ENTITIES_PER_SECTION = 256;

/** 默认暂存区大小 (thread-local 全局共享，不属于每个 Section) */
constexpr uint32_t DEFAULT_SCRATCHPAD_SIZE = 64 * 1024;  // 64KB

// ============================================================================
// BlockEntityEntry - 单个 BlockEntity 的索引
// ============================================================================

/**
 * BlockEntity 条目 (16 字节)
 * 
 * 存储位置、NBT 数据引用和容器页引用
 */
#pragma pack(push, 1)
struct BlockEntityEntry {
    // 位置信息 (2 字节)
    uint8_t local_xyz;      // 低4位=X, 高4位=Y
    uint8_t local_z_flags;  // 低4位=Z, 高4位=标志位
    
    // NBT 数据引用 (6 字节)
    uint32_t nbt_offset;    // 在数据区的偏移量
    uint16_t nbt_size;      // NBT 数据大小 (最大 64KB)
    
    // 容器页引用 (4 字节)
    uint32_t container_page_id;  // ContainerPagePool 中的页 ID (NULL_REF = 无容器)
    
    // 保留 (4 字节)
    uint32_t reserved;
    
    BlockEntityEntry() 
        : local_xyz(0), local_z_flags(0)
        , nbt_offset(0), nbt_size(0)
        , container_page_id(0xFFFFFFFF), reserved(0) {}
    
    // 位置访问器
    uint8_t getLocalX() const { return local_xyz & 0xF; }
    uint8_t getLocalY() const { return (local_xyz >> 4) & 0xF; }
    uint8_t getLocalZ() const { return local_z_flags & 0xF; }
    uint8_t getFlags() const { return (local_z_flags >> 4) & 0xF; }
    
    void setLocalX(uint8_t x) { local_xyz = (local_xyz & 0xF0) | (x & 0xF); }
    void setLocalY(uint8_t y) { local_xyz = (local_xyz & 0x0F) | ((y & 0xF) << 4); }
    void setLocalZ(uint8_t z) { local_z_flags = (local_z_flags & 0xF0) | (z & 0xF); }
    void setFlags(uint8_t f) { local_z_flags = (local_z_flags & 0x0F) | ((f & 0xF) << 4); }
    
    /** 打包坐标为单个索引 (用于快速查找) */
    uint16_t getPackedPos() const {
        return (static_cast<uint16_t>(getLocalY()) << 8) | 
               (static_cast<uint16_t>(getLocalZ()) << 4) | 
               static_cast<uint16_t>(getLocalX());
    }
    
    /** 设置坐标 */
    void setPos(int x, int y, int z) {
        setLocalX(x & 0xF);
        setLocalY(y & 0xF);
        setLocalZ(z & 0xF);
    }
    
    /** 检查是否有容器 */
    bool hasContainer() const { return container_page_id != 0xFFFFFFFF; }
    
    /** 清除容器引用 */
    void clearContainer() { container_page_id = 0xFFFFFFFF; }
};
#pragma pack(pop)

static_assert(sizeof(BlockEntityEntry) == 16, "BlockEntityEntry must be 16 bytes");

// ============================================================================
// BlockEntityFlags
// ============================================================================

namespace BlockEntityFlags {
    constexpr uint8_t NONE = 0x00;
    constexpr uint8_t DIRTY = 0x01;           // 需要同步到 Java
    constexpr uint8_t PENDING_REMOVE = 0x02;  // 待删除
    constexpr uint8_t TICKING = 0x04;         // 需要 tick
}

// ============================================================================
// SectionComplexData - Section 的完整复杂数据
// ============================================================================

/**
 * Section 复杂数据容器
 * 
 * 内存布局:
 * ┌──────────────────────────────────────────┐
 * │ SectionComplexDataHeader (16 字节)       │
 * ├──────────────────────────────────────────┤
 * │ BlockEntityEntry[entry_count]            │
 * │  (每个 12 字节)                           │
 * ├──────────────────────────────────────────┤
 * │ NBT 数据区 (可变大小)                     │
 * │  - 紧凑存储，按 entry 的 offset/size 索引 │
 * └──────────────────────────────────────────┘
 */

struct SectionComplexDataHeader {
    uint16_t entry_count;        // BlockEntity 数量
    uint16_t entry_capacity;     // 预分配的条目数
    uint32_t data_size;          // NBT 数据区总大小
    uint32_t data_capacity;      // NBT 数据区容量
    uint32_t reserved;           // 保留
};

static_assert(sizeof(SectionComplexDataHeader) == 16, "Header must be 16 bytes");

/**
 * Section 复杂数据管理器
 * 
 * 管理单个 Section 的所有 BlockEntity
 * 支持动态增长和碎片整理
 */
class SectionComplexData {
public:
    SectionComplexData();
    ~SectionComplexData();
    
    // 禁止拷贝
    SectionComplexData(const SectionComplexData&) = delete;
    SectionComplexData& operator=(const SectionComplexData&) = delete;
    
    // 允许移动
    SectionComplexData(SectionComplexData&& other) noexcept;
    SectionComplexData& operator=(SectionComplexData&& other) noexcept;
    
    // ========================================================================
    // BlockEntity 操作
    // ========================================================================
    
    /**
     * 添加或更新 BlockEntity
     * 
     * @param localX, localY, localZ Section 内坐标 (0-15)
     * @param nbtData NBT 二进制数据
     * @param nbtSize NBT 数据大小
     * @return 成功返回 true
     */
    bool setBlockEntity(int localX, int localY, int localZ, 
                        const void* nbtData, uint32_t nbtSize);
    
    /**
     * 获取 BlockEntity NBT 数据
     * 
     * 警告：返回的指针指向内部 buffer，可能因其他线程扩容而失效！
     * 建议使用 copyBlockEntityNbt() 代替
     * 
     * @param localX, localY, localZ Section 内坐标 (0-15)
     * @param outSize [out] 输出数据大小
     * @return NBT 数据指针，不存在返回 nullptr
     */
    const void* getBlockEntity(int localX, int localY, int localZ, 
                               uint32_t* outSize) const;
    
    /**
     * 安全地拷贝 BlockEntity NBT 数据到用户 buffer
     * 
     * 这是线程安全的获取方式，推荐使用
     * 
     * @param localX, localY, localZ Section 内坐标 (0-15)
     * @param outBuffer 输出缓冲区
     * @param maxSize 缓冲区最大大小
     * @param outActualSize [out] 输出实际大小
     * @return true=成功，false=不存在或缓冲区太小
     */
    bool copyBlockEntityNbt(int localX, int localY, int localZ,
                            uint8_t* outBuffer, uint32_t maxSize,
                            uint32_t* outActualSize) const;
    
    /**
     * 移除 BlockEntity
     * 
     * @return 成功返回 true
     */
    bool removeBlockEntity(int localX, int localY, int localZ);
    
    /**
     * 检查是否存在 BlockEntity
     */
    bool hasBlockEntity(int localX, int localY, int localZ) const;

    /**
     * 按坐标获取 BlockEntity 条目 (只读)
     * @return 条目指针，不存在返回 nullptr
     */
    const BlockEntityEntry* getEntry(int localX, int localY, int localZ) const;
    
    /**
     * 按坐标获取 BlockEntity 条目 (可写)
     * @return 条目指针，不存在返回 nullptr
     */
    BlockEntityEntry* getEntryMutable(int localX, int localY, int localZ);

    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /** 获取 BlockEntity 数量 */
    uint16_t getCount() const { return header_.entry_count; }
    
    /** 检查是否为空 */
    bool isEmpty() const { return header_.entry_count == 0; }
    
    /** 获取所有条目（用于枚举） */
    const BlockEntityEntry* getEntries() const { return entries_.data(); }
    
    /** 获取指定索引的条目 */
    const BlockEntityEntry* getEntry(int index) const {
        if (index < 0 || index >= header_.entry_count) return nullptr;
        return &entries_[index];
    }
    
    /** 获取指定条目的 NBT 数据 */
    const void* getEntryNbtData(const BlockEntityEntry* entry) const {
        if (!entry || entry->nbt_offset + entry->nbt_size > data_.size()) {
            return nullptr;
        }
        return data_.data() + entry->nbt_offset;
    }
    
    // ========================================================================
    // Scratchpad API (用于 Java 零拷贝写入)
    // 注意: Scratchpad 使用 thread-local 存储，不属于每个 Section
    // ========================================================================
    
    /**
     * 分配暂存区供 Java 直接写入 (使用 thread-local 存储)
     * 
     * @param size 需要的字节数
     * @return 可写内存地址，失败返回 nullptr
     */
    static void* allocateScratchpad(uint32_t size);
    
    /**
     * 获取当前线程的暂存区指针
     */
    static void* getScratchpadPtr();
    
    /**
     * 获取当前线程暂存区已用大小
     */
    static uint32_t getScratchpadUsed();
    
    /**
     * 提交暂存区数据为 BlockEntity
     * 
     * @param localX, localY, localZ 坐标
     * @param actualSize 实际写入的字节数
     * @return 成功返回 true
     */
    bool commitScratchpad(int localX, int localY, int localZ, uint32_t actualSize);
    
    /**
     * 放弃暂存区
     */
    static void discardScratchpad();
    
    // ========================================================================
    // 内存管理
    // ========================================================================
    
    /** 获取总内存使用量 */
    size_t getMemoryUsage() const;
    
    /** 碎片整理（合并空洞） */
    void compact();
    
    /** 清空所有数据 */
    void clear();
    
    // ========================================================================
    // 序列化（用于落盘，暂时留空）
    // ========================================================================
    
    /** 获取序列化大小 */
    size_t getSerializedSize() const;
    
    /** 序列化到缓冲区 */
    size_t serialize(void* buffer, size_t bufferSize) const;
    
    /** 从缓冲区反序列化 */
    bool deserialize(const void* buffer, size_t bufferSize);
    
    /** 重映射容器 ID (反序列化后调用) */
    void remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping);

private:
    /** 查找条目索引，不存在返回 -1 */
    int findEntry(int localX, int localY, int localZ) const;
    
    /** 确保有足够的条目容量 */
    void ensureEntryCapacity(uint16_t needed);
    
    /** 确保有足够的数据容量 */
    void ensureDataCapacity(uint32_t needed);
    
private:
    SectionComplexDataHeader header_;
    std::vector<BlockEntityEntry> entries_;
    std::vector<uint8_t> data_;
    
    // 碎片追踪
    uint32_t fragmented_bytes_ = 0;  // 由删除操作产生的空洞
    
    // 线程安全 (使用 SpinLock 节省内存)
    mutable SpinLock mutex_;
};

// ============================================================================
// [废弃] SectionComplexDataPool - 已被 UnifiedComplexDataStore 替代
// 请使用 Section::getOrCreateBlockEntityData() 访问 BlockEntity 数据
// ============================================================================

} // namespace crust

#endif // CRUST_SECTION_COMPLEX_DATA_H
