/**
 * Section - 16x16x16 方块存储单元
 * 
 * 这是 Crust 的核心数据结构，存储一个 16³ 的方块区域。
 * 支持调色板压缩、COW (Copy-on-Write)、内容去重。
 */

#ifndef CRUST_SECTION_H
#define CRUST_SECTION_H

#include "crust_core.h"
#include "BlockStateRegistry.h"
#include <atomic>
#include <cstring>

namespace crust {

// 前向声明
class Palette;

/**
 * Section 存储单元
 * 
 * 内存布局:
 * - blocks: 4096 个 uint16_t (8KB) 或 调色板压缩数据
 * - blockLight: 4096 个 4-bit 值 (2KB, 可选)
 * - skyLight: 4096 个 4-bit 值 (2KB, 可选)
 * - biomes: 64 个 uint16_t (128B)
 */
class Section {
public:
    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    Section();
    ~Section();
    
    // 禁止拷贝（使用 COW）
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
    
    // 允许移动
    Section(Section&& other) noexcept;
    Section& operator=(Section&& other) noexcept;
    
    // ========================================================================
    // 方块访问
    // ========================================================================
    
    /**
     * 获取指定位置的方块状态 ID
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    uint16_t getBlock(int x, int y, int z) const;
    
    /**
     * 设置指定位置的方块状态 ID
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    void setBlock(int x, int y, int z, uint16_t blockId);
    
    /**
     * 用指定 ID 填充整个 Section
     */
    void fill(uint16_t blockId);
    
    /**
     * 获取原始方块数据指针（用于 FFM 直接访问）
     * @return 指向 4096 个 uint16_t 的数组
     */
    uint16_t* getBlockDataPtr() { return blocks_; }
    const uint16_t* getBlockDataPtr() const { return blocks_; }
    
    // ========================================================================
    // 光照访问
    // ========================================================================
    
    /**
     * 获取方块光照
     * @return 光照等级 (0-15)
     */
    uint8_t getBlockLight(int x, int y, int z) const;
    
    /**
     * 设置方块光照
     */
    void setBlockLight(int x, int y, int z, uint8_t level);
    
    /**
     * 获取天空光照
     */
    uint8_t getSkyLight(int x, int y, int z) const;
    
    /**
     * 设置天空光照
     */
    void setSkyLight(int x, int y, int z, uint8_t level);
    
    /**
     * 分配光照数据（按需分配）
     */
    void allocateLightData();
    
    /**
     * 释放光照数据
     */
    void freeLightData();
    
    // ========================================================================
    // 生物群系
    // ========================================================================
    
    /**
     * 获取生物群系 ID (4x4x4 分辨率)
     * @param x 局部 X (0-3)
     * @param y 局部 Y (0-3)
     * @param z 局部 Z (0-3)
     */
    uint16_t getBiome(int x, int y, int z) const;
    
    /**
     * 设置生物群系 ID
     */
    void setBiome(int x, int y, int z, uint16_t biomeId);
    
    // ========================================================================
    // 元数据
    // ========================================================================
    
    /**
     * 获取透明度状态
     */
    Transparency getTransparency() const { return transparency_; }
    
    /**
     * 更新透明度状态（在方块修改后调用）
     */
    void updateTransparency();
    
    /**
     * 获取 Section 内最低非空气 Y
     */
    int8_t getHeightMin() const { return heightMin_; }
    
    /**
     * 获取 Section 内最高非空气 Y
     */
    int8_t getHeightMax() const { return heightMax_; }
    
    /**
     * 更新局部高度信息
     */
    void updateHeightInfo();
    
    // ========================================================================
    // 脏标记
    // ========================================================================
    
    bool isDirty() const { return dirty_; }
    void markDirty() { dirty_ = true; }
    void clearDirty() { dirty_ = false; }
    
    bool needsLightUpdate() const { return needsLightUpdate_; }
    void markNeedsLightUpdate() { needsLightUpdate_ = true; }
    void clearNeedsLightUpdate() { needsLightUpdate_ = false; }
    
    // ========================================================================
    // 引用计数 (COW 支持)
    // ========================================================================
    
    void addRef() { refCount_.fetch_add(1, std::memory_order_relaxed); }
    void release();
    uint32_t getRefCount() const { return refCount_.load(std::memory_order_relaxed); }
    bool isShared() const { return getRefCount() > 1; }
    
    // ========================================================================
    // 内容哈希 (去重支持)
    // ========================================================================
    
    /**
     * 计算内容哈希
     */
    uint64_t computeHash() const;
    
    /**
     * 获取缓存的哈希值
     */
    uint64_t getContentHash() const { return contentHash_; }
    
    /**
     * 更新内容哈希
     */
    void updateContentHash() { contentHash_ = computeHash(); }
    
    // ========================================================================
    // 工具方法
    // ========================================================================
    
    /**
     * 检查 Section 是否全是空气
     */
    bool isEmpty() const { return nonEmptyBlockCount_ == 0; }
    
    /**
     * 【新增】获取计数器
     */
    uint16_t getNonEmptyCount() const { return nonEmptyBlockCount_; }
    uint16_t getTickingCount() const { return tickingBlockCount_; }
    uint16_t getFluidCount() const { return tickingFluidCount_; }
    
    /**
     * 创建深拷贝
     */
    Section* clone() const;
    
private:
    // ========================================================================
    // 【性能优化】内存布局：计数器放在结构体头部
    // ========================================================================
    // 原因：Java FFM 可以直接通过固定偏移量访问计数器，无需调用 C API
    // 布局：[计数器 8 字节] [padding 8 字节] [指针和元数据...]
    //       0x00: nonEmptyBlockCount (uint16_t)
    //       0x02: tickingBlockCount  (uint16_t)
    //       0x04: tickingFluidCount  (uint16_t)
    //       0x06: padding            (uint16_t) - 保留未来扩展
    //       0x08: 对齐边界 (8 字节)
    
    // 计数器 - 游戏逻辑需要（必须位于结构体开头）
    uint16_t nonEmptyBlockCount_;  // 非空方块数量 [偏移 0x00]
    uint16_t tickingBlockCount_;   // 需要随机刻的方块数量 [偏移 0x02]
    uint16_t tickingFluidCount_;   // 需要流体刻的方块数量 [偏移 0x04]
    uint16_t padding_;             // 保留字段，确保 8 字节对齐 [偏移 0x06]
    
    // ========================================================================
    // 数据指针和元数据
    // ========================================================================
    
    // 方块数据 (4096 个 uint16_t)
    uint16_t* blocks_;
    
    // 光照数据 (按需分配)
    uint8_t* blockLight_;  // 2048 字节 (每个方块 4 位)
    uint8_t* skyLight_;    // 2048 字节 (每个方块 4 位)
    
    // 生物群系 (64 个 uint16_t)
    uint16_t* biomes_;
    
    // 元数据
    Transparency transparency_;
    int8_t heightMin_;
    int8_t heightMax_;
    
    // 状态标记
    bool dirty_;
    bool needsLightUpdate_;
    
    // COW 引用计数
    std::atomic<uint32_t> refCount_;
    
    // 内容哈希 (用于去重)
    uint64_t contentHash_;
    
    // 获取光照数据的辅助函数
    static uint8_t getLightNibble(const uint8_t* data, int index);
    static void setLightNibble(uint8_t* data, int index, uint8_t value);
    
    // 【新增】更新计数器
    void updateCounters(uint16_t oldId, uint16_t newId);
};

} // namespace crust

#endif // CRUST_SECTION_H
