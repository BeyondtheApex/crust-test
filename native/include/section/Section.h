/**
 * Section - 16x16x16 方块存储单元 (LOD + CoW 版本)
 * 
 * 核心设计原则:
 * 1. 使用 SectionData 作为底层存储（64字节对齐）
 * 2. LODHeader 始终存在 - 即使在 LOD_ONLY 状态
 * 3. 完整数据按需分配 (INFLATED 状态)
 * 4. 状态机驱动 CoW - 写时复制自动 inflate
 * 
 * 内存布局:
 * - EMPTY/LOD_ONLY/UNIFORM: 只有 Section 对象头部（40字节）
 * - INFLATED: Section 头部 + SectionData (通过32位句柄引用，完整12KB数据)
 */

#ifndef CRUST_SECTION_H
#define CRUST_SECTION_H

#include "crust_core.h"
#include "BlockStateRegistry.h"
#include "memory/LODHeader.h"
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "memory/UnifiedComplexData.h"
#include "memory/UnifiedComplexDataStore.h"
#include <atomic>
#include <cstring>
#include <utility>

namespace crust {

// 前向声明
class SectionPool;  // Per-World Section 对象池
class SectionDataPool;  // Per-World SectionData 对象池
// class Palette;  // 已废弃，移至 deprecated/

/**
 * Section 生成状态 (与 Java ChunkStatus.index 对应)
 * 用于 Section 粒度地形生成系统
 */
enum class GenerationStatus : uint8_t {
    EMPTY = 0,                    // 空区块
    STRUCTURE_STARTS = 1,         // 结构起点
    STRUCTURE_REFERENCES = 2,     // 结构引用
    BIOMES = 3,                   // 群系生成
    NOISE = 4,                    // 噪声填充
    SURFACE = 5,                  // 表面装饰
    CARVERS = 6,                  // 洞穴雕刻
    FEATURES = 7,                 // 地物生成
    INITIALIZE_LIGHT = 8,         // 初始化光照
    LIGHT = 9,                    // 光照传播
    SPAWN = 10,                   // 生物生成
    FULL = 11,                    // 完成
    COUNT = 12                    // 状态总数
};

/**
 * 获取生成状态名称 (用于调试)
 */
inline const char* getGenerationStatusName(GenerationStatus status) {
    switch (status) {
        case GenerationStatus::EMPTY: return "EMPTY";
        case GenerationStatus::STRUCTURE_STARTS: return "STRUCTURE_STARTS";
        case GenerationStatus::STRUCTURE_REFERENCES: return "STRUCTURE_REFERENCES";
        case GenerationStatus::BIOMES: return "BIOMES";
        case GenerationStatus::NOISE: return "NOISE";
        case GenerationStatus::SURFACE: return "SURFACE";
        case GenerationStatus::CARVERS: return "CARVERS";
        case GenerationStatus::FEATURES: return "FEATURES";
        case GenerationStatus::INITIALIZE_LIGHT: return "INITIALIZE_LIGHT";
        case GenerationStatus::LIGHT: return "LIGHT";
        case GenerationStatus::SPAWN: return "SPAWN";
        case GenerationStatus::FULL: return "FULL";
        default: return "UNKNOWN";
    }
}

/**
 * Section 任务类型 (VE 分类结果)
 * 
 * 由 Java 端 SectionTaskClassifier 在 VE 完成后写入 Section 内存。
 * Native 端 SectionQueue 根据此类型决定处理策略。
 * 
 * =============================================================================
 * 简化设计原则 (Phase 1 - 与原版一致)
 * =============================================================================
 * 
 * **首要目标**: 确保与 Minecraft 原版生成结果完全一致。
 * 
 * 原版 NoiseBasedChunkGenerator.doFill() 对每个 Cell 都执行完整的密度计算，
 * 没有跳过任何 Section。因此我们简化为两种类型：
 * 
 * - NORMAL (1): 完整计算，与原版一致
 * - NORMAL_WITH_STRUCT (2): 完整计算 + Beardifier 结构调整
 * 
 * =============================================================================
 * 保留的扩展架构 (Phase 2 - 性能优化)
 * =============================================================================
 * 
 * 以下优化类型保留架构，但当前不使用（值设为 NORMAL 的别名）：
 * 
 * - SKY: 高空填充空气（需验证无浮岛结构时才能启用）
 * - DEEP_UNDERGROUND: 深层简化 Aquifer（需验证 Y < -54 时熔岩逻辑）
 * 
 * 值定义:
 * - UNCLASSIFIED (0): 未分类，需要触发 VE 预计算
 * - NORMAL (1): 完整处理（与原版一致）
 * - NORMAL_WITH_STRUCT (2): 完整处理 + Beardifier
 * 
 * [RESERVED for future optimization]
 * - SKY (3): 天空区域优化
 * - DEEP_UNDERGROUND (4): 深层地下优化
 */
enum class SectionTaskType : uint8_t {
    UNCLASSIFIED = 0,           // 未分类，需要触发 VE
    NORMAL = 1,                 // 完整处理（与原版一致）
    NORMAL_WITH_STRUCT = 2,     // 完整处理 + Beardifier
    
    // === 保留的优化类型（Phase 2）===
    SKY = 3,                    // [RESERVED] 天空区域优化
    DEEP_UNDERGROUND = 4        // [RESERVED] 深层地下优化
};

/**
 * 检查 Section 是否已被 VE 分类
 */
inline bool isSectionClassified(SectionTaskType type) {
    return type != SectionTaskType::UNCLASSIFIED;
}

/**
 * 检查 Section 是否需要 Beardifier (结构处理)
 */
inline bool needsBeardifier(SectionTaskType type) {
    return type == SectionTaskType::NORMAL_WITH_STRUCT;
}

/**
 * 获取任务类型名称 (用于调试)
 */
inline const char* getSectionTaskTypeName(SectionTaskType type) {
    switch (type) {
        case SectionTaskType::UNCLASSIFIED: return "UNCLASSIFIED";
        case SectionTaskType::NORMAL: return "NORMAL";
        case SectionTaskType::NORMAL_WITH_STRUCT: return "NORMAL_WITH_STRUCT";
        case SectionTaskType::SKY: return "SKY";
        case SectionTaskType::DEEP_UNDERGROUND: return "DEEP_UNDERGROUND";
        default: return "UNKNOWN";
    }
}

/**
 * Section 存储单元
 * 
 * 内存布局 (64 字节头部):
 * [0x00] LODHeader       (12 字节) - Java 可直接读取
 * [0x0C] SectionState    (1 字节)
 * [0x0D] flags           (1 字节) - FLAG_UNSAVED(0x01), FLAG_NEEDS_LIGHT_UPDATE(0x02), FLAG_LIGHT_INITIALIZED(0x04)
 * [0x0E] biome_palette_size (2 字节)
 * [0x10] data_handle_    (4 字节) - SectionData 句柄 (仅 INFLATED 状态有效)
 * [0x14] version         (4 字节) - 乐观并发版本号
 * [0x18] dominant_biome  (2 字节)
 * [0x1A] generationStatus (1 字节) - Section 生成状态 (ChunkStatus.index)
 * [0x1B] taskType        (1 字节) - Section 任务类型 (VE 分类后写入)
 * [0x1C] unified_complex_id (4 字节) - 统一复杂数据索引
 * [0x20] reserved2       (32 字节) - 预留给 LOD 扩展
 * 
 * 当 INFLATED 时，data_handle_ 通过 SectionDataPool 转换为指针访问
 */
class Section {
public:
    // ========================================================================
    // Placement new 重载（允许在预分配内存上构造）
    // 注意：不再重载全局 operator new/delete，使用工厂方法 createWithHandle()
    // ========================================================================
    
    void* operator new(size_t size, void* ptr) noexcept { return ptr; }
    void operator delete(void* ptr, void* place) noexcept { /* no-op */ }
    
    // 对齐版本的 placement new (C++17)
    void* operator new(size_t size, std::align_val_t align, void* ptr) noexcept { return ptr; }
    void operator delete(void* ptr, std::align_val_t align, void* place) noexcept { /* no-op */ }
    
    // ========================================================================
    // 静态工厂方法 (Handle-First, 推荐使用)
    // ========================================================================
    
    /**
     * 创建 Section 并同时返回句柄 (使用指定池)
     * 
     * 这是最高效的创建方式：
     * - 直接从 TLS 缓存获取句柄 (O(1))
     * - 通过句柄计算指针 (O(1) 算术运算)
     * - 使用 placement new 构造对象
     * 
     * @param pool 要使用的 SectionPool (从 World::getContext() 获取)
     * @return (Section*, handle) 对
     */
    static std::pair<Section*, uint32_t> createWithHandle(SectionPool& pool);
    
    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    /** 默认构造 - 创建 EMPTY 状态 */
    Section();
    
    /** 从 uniform 方块创建 - 创建 UNIFORM 状态 */
    explicit Section(uint16_t uniformBlockId);
    
    /** 从 LODHeader 创建 - 创建 LOD_ONLY 状态 */
    explicit Section(const LODHeader& lod);
    
    ~Section();
    
    // 禁止拷贝（使用 COW）
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
    
    // 允许移动
    Section(Section&& other) noexcept;
    Section& operator=(Section&& other) noexcept;
    
    // ========================================================================
    // 状态管理
    // ========================================================================
    
    /** 获取当前状态 */
    SectionState getState() const { return state_; }
    
    /** 设置状态 (仅用于反序列化) */
    void setState(SectionState state) { state_ = state; }
    
    /** 获取原始标志位 (用于序列化) */
    uint8_t getFlags() const { return flags_; }
    
    /** 设置原始标志位 (仅用于反序列化) */
    void setFlags(uint8_t flags) { flags_ = flags; }
    
    /** 检查是否需要膨胀 */
    bool needsInflation() const { 
        return state_ == SectionState::EMPTY || 
               state_ == SectionState::LOD_ONLY ||
               state_ == SectionState::UNIFORM;
    }
    
    /**
     * 膨胀 - 将 LOD/UNIFORM/EMPTY 转换为 INFLATED
     * 分配 SectionData 并填充数据
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    void inflate(SectionDataPool& pool);
    
    /**
     * 压缩 - 将 INFLATED 转换回 UNIFORM/LOD_ONLY/EMPTY
     * 释放 SectionData
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    void deflate(SectionDataPool& pool);
    
    /** 检查是否已膨胀 */
    bool isInflated() const { return state_ == SectionState::INFLATED; }
    
    // ========================================================================
    // SectionData 访问（用于 FFM）
    // ========================================================================
    
    /**
     * 获取 SectionData 指针（仅 INFLATED 状态有效）
     * Java FFM 可以通过这个指针访问所有数据
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @return SectionData* 或 nullptr
     */
    SectionData* getSectionData(SectionDataPool& pool) { 
        return (state_ == SectionState::INFLATED) ? getDataPtr(pool) : nullptr; 
    }
    const SectionData* getSectionData(SectionDataPool& pool) const { 
        return (state_ == SectionState::INFLATED) ? getDataPtr(pool) : nullptr; 
    }
    
    /**
     * 确保 INFLATED 并返回 SectionData 指针
     * 用于需要完整数据的场景（渲染、网络等）
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    SectionData* ensureInflated(SectionDataPool& pool) {
        if (state_ != SectionState::INFLATED) {
            inflate(pool);
        }
        return getDataPtr(pool);
    }
    
    // ========================================================================
    // LOD 访问
    // ========================================================================
    
    /** 获取 LOD 摘要 (始终可用) */
    const LODHeader& getLOD() const { return lod_; }
    
    /** 获取可修改的 LOD 引用 (内部使用) */
    LODHeader& getLODMutable() { return lod_; }
    
    /** 
     * 从当前数据重新计算 LODHeader 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    void recomputeLOD(SectionDataPool& pool);
    
    // ========================================================================
    // 方块访问
    // ========================================================================
    
    /**
     * 获取指定位置的方块状态 ID
     * 
     * 零开销读取:
     * - EMPTY: 返回 0
     * - UNIFORM: 返回 lod_.dominant_block_id
     * - INFLATED: 读取 data_->blocks[index]
     * - LOD_ONLY: 返回 lod_.dominant_block_id (近似)
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    uint16_t getBlock(SectionDataPool& pool, int x, int y, int z) const;
    
    /**
     * 设置指定位置的方块状态 ID
     * 自动触发 CoW: 非 INFLATED 状态 → 自动 inflate()
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    void setBlock(SectionDataPool& pool, int x, int y, int z, uint16_t blockId);
    
    /** 
     * 用指定 ID 填充整个 Section 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    void fill(SectionDataPool& pool, uint16_t blockId);
    
    /**
     * 获取原始方块数据指针（用于 FFM 直接访问）
     * 警告: 仅在 INFLATED 状态有效!
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     */
    uint16_t* getBlockDataPtr(SectionDataPool& pool) { 
        SectionData* data = getDataPtr(pool);
        return data ? data->blocks : nullptr; 
    }
    const uint16_t* getBlockDataPtr(SectionDataPool& pool) const { 
        const SectionData* data = getDataPtr(pool);
        return data ? data->blocks : nullptr; 
    }
    
    // ========================================================================
    // 未保存标记 (与原版 ChunkAccess.unsaved 对应)
    // ========================================================================
    
    bool isUnsaved() const { return (flags_ & FLAG_UNSAVED) != 0; }
    
    // ========================================================================
    // 光照初始化标记
    // ========================================================================
    
    /** 检查此Section的光照是否已由引擎初始化 */
    bool isLightInitialized() const { return (flags_ & FLAG_LIGHT_INITIALIZED) != 0; }
    
    // ========================================================================
    // 需要光照更新标记
    // ========================================================================
    
    /** 检查此Section是否需要光照更新 */
    bool needsLightUpdate() const { return (flags_ & FLAG_NEEDS_LIGHT_UPDATE) != 0; }
    
    // ========================================================================
    // 通用 Flag 操作 (供 TypedDirtyTracker 使用)
    // ========================================================================
    
    /** 设置指定的 flag 位 */
    void setFlag(uint8_t flag) { flags_ |= flag; }
    
    /** 清除指定的 flag 位 */
    void clearFlag(uint8_t flag) { flags_ &= ~flag; }
    
    /** 检查指定的 flag 位是否设置 */
    bool hasFlag(uint8_t flag) const { return (flags_ & flag) != 0; }
    
    /**
     * 增量更新计数器（用于 Java 侧直接写入内存后调用）
     */
    void updateCounters(uint16_t oldId, uint16_t newId);

    /**
     * 重新扫描所有 4096 个 block 并重算 LODHeader 计数器
     * 用于 bulkMode 结束后一次性修正计数器
     * 
     * @param pool SectionDataPool 引用
     */
    void rescanCounters(SectionDataPool& pool);
    
    // ========================================================================
    // 工具方法
    // ========================================================================
    
    /** 检查 Section 是否全是空气 */
    bool isEmpty() const { return lod_.isEmpty(); }
    
    /**
     * 查找指定 XZ 列的最高不透明方块的局部 Y 坐标 (0-15)
     * 
     * 用途: 高度图计算
     * 
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @param localX 局部 X 坐标 (0-15)
     * @param localZ 局部 Z 坐标 (0-15)
     * @return 最高不透明方块的局部 Y (0-15), 如果整列透明则返回 -1
     * 
     * 算法: 从 Y=15 到 Y=0 线性扫描
     *      - EMPTY: 直接返回 -1
     *      - UNIFORM: 如果是不透明方块返回 15, 否则返回 -1
     *      - INFLATED: 从上到下扫描 blocks 数组
     */
    int findHighestOpaque(SectionDataPool& pool, int localX, int localZ) const;
    
    /** 获取计数器 (通过 LODHeader) */
    uint16_t getNonEmptyCount() const { return lod_.nonEmptyCount; }
    uint16_t getTickingCount() const { return lod_.tickingCount; }
    uint16_t getFluidCount() const { return lod_.fluidCount; }
    
    // ========================================================================
    // 资源释放 (供 ChunkColumn 调用)
    // ========================================================================
    
    /**
     * 释放 SectionData
     * 
     * 必须在 delete Section 之前调用！
     * 因为析构函数不持有 pool 引用，无法自动释放。
     * 
     * @param pool SectionDataPool 引用
     */
    void freeSectionData(SectionDataPool& pool);
    
    /**
     * 释放 UnifiedComplexData
     * 
     * 必须在 delete Section 之前调用！
     * 因为析构函数不持有 store 引用，无法自动释放。
     * 
     * @param store UnifiedComplexDataStore 引用（从 WorldContext 获取）
     */
    void releaseComplexData(UnifiedComplexDataStore& store);
    
    // ========================================================================
    // 乐观并发控制
    // ========================================================================
    
    /** 开始写入（版本号变为奇数） */
    void beginWrite() {
        version_.fetch_add(1, std::memory_order_acquire);
    }
    
    /** 结束写入（版本号变为偶数） */
    void endWrite() {
        version_.fetch_add(1, std::memory_order_release);
    }
    
    /** 获取版本号 */
    uint32_t getVersion() const {
        return version_.load(std::memory_order_acquire);
    }
    
    /** 检查版本是否稳定（偶数） */
    static bool isVersionStable(uint32_t v) {
        return (v & 1) == 0;
    }
    
    // ========================================================================
    // Biome 访问
    // ========================================================================
    
    /** 是否只有单一 biome */
    bool hasSingleBiome() const { return biome_palette_size_ <= 1; }
    
    /** 获取主导 biome ID */
    uint16_t getDominantBiome() const { return dominant_biome_id_; }
    
    /** 设置主导 biome ID */
    void setDominantBiome(uint16_t biomeId) { dominant_biome_id_ = biomeId; }
    
    /** 获取 biome 调色板大小 */
    uint16_t getBiomePaletteSize() const { return biome_palette_size_; }
    
    /** 设置 biome 调色板大小 */
    void setBiomePaletteSize(uint16_t size) { biome_palette_size_ = size; }
    
    // ========================================================================
    // 生成状态访问 (Section 粒度地形生成系统)
    // ========================================================================
    
    /** 获取生成状态 */
    GenerationStatus getGenerationStatus() const { return generation_status_; }
    
    /** 设置生成状态 */
    void setGenerationStatus(GenerationStatus status) { generation_status_ = status; }
    
    /** 检查是否已达到指定状态 */
    bool hasReachedStatus(GenerationStatus status) const { 
        return static_cast<uint8_t>(generation_status_) >= static_cast<uint8_t>(status); 
    }
    
    /** 检查是否可以推进到指定状态 (不检查依赖，仅检查当前状态) */
    bool canAdvanceTo(GenerationStatus targetStatus) const {
        // 只能向前推进，不能回退
        return static_cast<uint8_t>(generation_status_) < static_cast<uint8_t>(targetStatus);
    }
    
    /** 尝试推进到下一状态 */
    bool advanceStatus() {
        if (generation_status_ < GenerationStatus::FULL) {
            generation_status_ = static_cast<GenerationStatus>(
                static_cast<uint8_t>(generation_status_) + 1);
            return true;
        }
        return false;
    }
    
    // ========================================================================
    // 任务类型访问 (VE 分类结果)
    // ========================================================================
    
    /** 获取任务类型 */
    SectionTaskType getTaskType() const { return task_type_; }
    
    /** 设置任务类型 (由 Java 端 VE 完成回调写入) */
    void setTaskType(SectionTaskType type) { task_type_ = type; }
    
    /** 检查是否已被 VE 分类 */
    bool isClassified() const { return isSectionClassified(task_type_); }
    
    /** 检查是否需要 Beardifier (结构处理) */
    bool needsBeardifier() const { return crust::needsBeardifier(task_type_); }
    
    /** 检查是否完全生成 */
    bool isFullyGenerated() const { 
        return generation_status_ == GenerationStatus::FULL; 
    }
    
    // ========================================================================
    // 统一复杂数据访问 (BlockEntity, Structure, Entity, Tick)
    // ========================================================================
    
    /** 获取统一复杂数据 ID */
    uint32_t getUnifiedComplexId() const { return unified_complex_id_; }
    
    /** 设置统一复杂数据 ID */
    void setUnifiedComplexId(uint32_t id) { unified_complex_id_ = id; }
    
    /** 检查是否有复杂数据 */
    bool hasComplexData() const;
    
    /** 
     * 获取统一复杂数据 (只读，可能为 nullptr)
     * @param store Per-World 的 UnifiedComplexDataStore
     */
    UnifiedComplexData* getComplexData(UnifiedComplexDataStore& store);
    const UnifiedComplexData* getComplexData(const UnifiedComplexDataStore& store) const;
    
    /** 
     * 获取或创建统一复杂数据
     * @param store Per-World 的 UnifiedComplexDataStore
     */
    UnifiedComplexData* getOrCreateComplexData(UnifiedComplexDataStore& store);
    
    // 便捷方法 - BlockEntity (需要传入 store)
    SectionComplexData* getBlockEntityData(UnifiedComplexDataStore& store);
    SectionComplexData* getOrCreateBlockEntityData(UnifiedComplexDataStore& store);
    
    // 便捷方法 - Structure (需要传入 store)
    SectionStructureData* getStructureData(UnifiedComplexDataStore& store);
    SectionStructureData* getOrCreateStructureData(UnifiedComplexDataStore& store);
    
    // 便捷方法 - Entity (需要传入 store)
    SectionEntityData* getEntityData(UnifiedComplexDataStore& store);
    SectionEntityData* getOrCreateEntityData(UnifiedComplexDataStore& store);
    
    // 便捷方法 - Tick (需要传入 store)
    SectionTickData* getTickData(UnifiedComplexDataStore& store);
    SectionTickData* getOrCreateTickData(UnifiedComplexDataStore& store);
    
private:
    // ========================================================================
    // 内存布局 (64 字节，FFM 兼容)
    // ========================================================================
    // 偏移 0x00: LODHeader (12 字节)
    // 偏移 0x0C: SectionState (1 字节)
    // 偏移 0x0D: flags (1 字节)
    // 偏移 0x0E: biome_palette_size (2 字节)
    // 偏移 0x10: data_handle_ (4 字节) - SectionData 句柄
    // 偏移 0x14: version (4 字节)
    // 偏移 0x18: dominant_biome_id (2 字节)
    // 偏移 0x1A: generation_status_ (1 字节) - Section 生成状态
    // 偏移 0x1B: task_type_ (1 字节) - Section 任务类型
    // 偏移 0x1C: unified_complex_id_ (4 字节) - 统一复杂数据索引
    // 偏移 0x20: reserved2_ (32 字节) - 预留给 LOD 扩展
    // 总计: 64 字节
    
    /** LOD 摘要 - 始终有效 */
    LODHeader lod_;
    
    /** 状态机 */
    SectionState state_;
    
    /** 标志位 */
    uint8_t flags_;
    
    /** 生物群系调色板大小 */
    uint16_t biome_palette_size_;
    
    /**
     * 数据句柄 (32位，节省内存)
     * - EMPTY/LOD_ONLY/UNIFORM: INVALID_HANDLE
     * - INFLATED: 有效句柄，通过 SectionDataPool::handleToPtr() 转换为指针
     */
    uint32_t data_handle_;
    
    /** 乐观并发版本号 */
    std::atomic<uint32_t> version_;
    
    /** 主导生物群系 ID */
    uint16_t dominant_biome_id_;
    
    /** Section 生成状态 (与 Java ChunkStatus.index 对应) */
    GenerationStatus generation_status_;
    
    /** 
     * Section 任务类型 (VE 分类结果)
     * - UNCLASSIFIED (0): 未分类，需要触发 VE
     * - SKY ~ UNDERGROUND_STRUCT: 已分类，直接处理
     * 
     * 由 Java 端 SectionTaskClassifier 在 VE 完成后写入
     */
    SectionTaskType task_type_;
    
    /** 统一复杂数据 ID (指向 UnifiedComplexDataStore) */
    uint32_t unified_complex_id_;
    
    /** 保留区域 (32 字节) - 未来扩展使用 */
    uint8_t reserved2_[32];
    
    // ========================================================================
    // 内部辅助方法
    // ========================================================================
    
    /** 计算数组索引 */
    static inline int getIndex(int x, int y, int z) {
        return (y << 8) | (z << 4) | x;
    }
    
    /** 获取 SectionData 指针 (内部使用) */
    SectionData* getDataPtr(SectionDataPool& pool) const {
        return pool.handleToPtr(data_handle_);
    }
    
    /** 检查是否为 uniform (所有方块相同) */
    bool isUniform(const uint16_t* data) const;
    
    /** 从 blocks_ 数据重新计算 LODHeader */
    void computeLODFromBlocks(SectionDataPool& pool);
    
    /** 从 LOD 上采样填充 blocks */
    void upsampleFromLOD(SectionDataPool& pool);
    
    /** 分配 SectionData 并同时设置 data_handle_ (避免 ptrToHandle 转换) */
    SectionData* allocateSectionDataWithHandle(SectionDataPool& pool);
    
public:
    // ========================================================================
    // 标志位常量 (public 供 TypedDirtyTracker 访问)
    // ========================================================================
    
    static constexpr uint8_t FLAG_UNSAVED = 0x01;            // 需要保存到磁盘 (与原版 ChunkAccess.unsaved 对应)
    static constexpr uint8_t FLAG_NEEDS_LIGHT_UPDATE = 0x02; // 需要光照更新
    static constexpr uint8_t FLAG_LIGHT_INITIALIZED = 0x04;  // 光照已由引擎初始化
    
    // ========================================================================
    // 内存布局验证 (Java FFM 安全保证)
    // ========================================================================
    
    /**
     * 验证内存布局偏移量
     * 使用这个函数在编译期检查字段偏移
     */
    static constexpr void verifyLayout() {
        static_assert(offsetof(Section, lod_) == 0x00, 
            "LODHeader must be at offset 0x00");
        static_assert(offsetof(Section, state_) == 0x0C, 
            "state_ must be at offset 0x0C (12 bytes)");
        static_assert(offsetof(Section, flags_) == 0x0D, 
            "flags_ must be at offset 0x0D (13 bytes)");
        static_assert(offsetof(Section, biome_palette_size_) == 0x0E, 
            "biome_palette_size_ must be at offset 0x0E (14 bytes)");
        static_assert(offsetof(Section, data_handle_) == 0x10, 
            "data_handle_ must be at offset 0x10 (16 bytes)");
        static_assert(offsetof(Section, version_) == 0x14, 
            "version_ must be at offset 0x14 (20 bytes)");
        static_assert(offsetof(Section, dominant_biome_id_) == 0x18, 
            "dominant_biome_id_ must be at offset 0x18 (24 bytes)");
        static_assert(offsetof(Section, generation_status_) == 0x1A, 
            "generation_status_ must be at offset 0x1A (26 bytes)");
        static_assert(offsetof(Section, task_type_) == 0x1B, 
            "task_type_ must be at offset 0x1B (27 bytes)");
        static_assert(offsetof(Section, unified_complex_id_) == 0x1C,
            "unified_complex_id_ must be at offset 0x1C (28 bytes)");
        static_assert(offsetof(Section, reserved2_) == 0x20,
            "reserved2_ must be at offset 0x20 (32 bytes)");
    }
};

} // namespace crust

#endif // CRUST_SECTION_H
