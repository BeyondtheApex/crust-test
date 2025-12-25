/**
 * ChunkColumn - 区块柱管理器
 * 
 * 管理一个 16x16 方块柱下的所有 Section (最多 256 个)
 * Y 范围: -128 ~ +127 Section = -2048 ~ +2047 方块
 * 
 * 与原版 Minecraft 的对应关系：
 * - 原版 DimensionType: MIN_Y = -2032, MAX_Y = 2031 (block coordinates)
 * - 原版 Section Y 范围: -127 ~ +126
 * - 我们使用略大的范围 (-128 ~ +127) 便于计算，实际由 DimensionType 限制
 * 
 * 核心设计：
 * 1. 两级分页数组 (Multi-level Paged Array)
 *    - L1 Directory: 4 个指针 (每个覆盖 64 Section = 1024 方块高度)
 *    - L2 Page: 64 个指针 (按需分配)
 * 2. 双 Bitmask 系统
 *    - existsMask: 标记 Section 是否存在
 *    - nonEmptyMask: 标记 Section 是否有非空气方块
 * 3. SIMD 加速高度图查询
 *    - 使用 BSR/CLZ 指令在纳秒级时间内定位最高方块
 * 
 * 内存占用：
 * - 空柱: ~100 字节 (Bitmasks + L1 Directory)
 * - 10 个 Section: ~100 + 512 = 612 字节 (1 page allocated)
 */

#ifndef CRUST_CHUNK_COLUMN_H
#define CRUST_CHUNK_COLUMN_H

#include "crust_core.h"
#include "memory/SectionPool.h"
#include <cstdint>
#include <cstring>
#include <array>

// Windows/MSVC intrinsics
#ifdef _MSC_VER
#include <intrin.h>
#pragma intrinsic(_BitScanReverse64)
#endif

namespace crust {

// 前向声明
class Section;

/**
 * 高度图类型 (对应原版 Minecraft Heightmap.Types)
 */
enum class HeightmapType : uint8_t {
    WORLD_SURFACE = 0,        // 世界表面 (所有非空气方块) - NOT_AIR
    MOTION_BLOCKING = 1,      // 阻挡移动 (实心方块 + 流体) - blocksMotion() || !fluidState.isEmpty()
    OCEAN_FLOOR = 2,          // 海底 (实心方块) - blocksMotion()
    MOTION_BLOCKING_NO_LEAVES = 3, // 阻挡移动且非树叶 - (blocksMotion() || !fluidState.isEmpty()) && !isLeaf
    COUNT = 4                 // 类型总数
};

/**
 * 获取高度图类型名称 (用于调试)
 */
inline const char* getHeightmapTypeName(HeightmapType type) {
    switch (type) {
        case HeightmapType::WORLD_SURFACE: return "WORLD_SURFACE";
        case HeightmapType::MOTION_BLOCKING: return "MOTION_BLOCKING";
        case HeightmapType::OCEAN_FLOOR: return "OCEAN_FLOOR";
        default: return "UNKNOWN";
    }
}

/**
 * ChunkColumn - 区块柱管理器
 * 
 * 内存对齐: 整个对象64字节对齐，确保Bitmask和高度图数组都在缓存行边界上
 */
class alignas(64) ChunkColumn {
public:
    // ========================================================================
    // 常量定义 (与原版 Minecraft 一致)
    // ========================================================================
    
    // 原版 Minecraft Y 范围计算:
    // PACKED_Y_LENGTH = 12 bits
    // Y_SIZE = (1 << 12) - 32 = 4064
    // MAX_Y = 4064/2 - 1 = 2031 (block)
    // MIN_Y = 2031 - 4064 + 1 = -2032 (block)
    // 转换为 Section: MIN_SECTION = -127, MAX_SECTION = 126
    // 我们使用 -128 ~ +127 便于 256 对齐
    
    static constexpr int MIN_SECTION_Y = -128;            // 最小 Section Y
    static constexpr int MAX_SECTION_Y = 127;             // 最大 Section Y
    static constexpr int SECTION_COUNT = 256;             // 总 Section 数
    static constexpr int SECTION_SIZE = 16;               // Section 边长
    
    // 世界方块 Y 坐标范围
    static constexpr int MIN_WORLD_Y = MIN_SECTION_Y * SECTION_SIZE;  // -2048
    static constexpr int MAX_WORLD_Y = MAX_SECTION_Y * SECTION_SIZE + 15;  // 2047
    static constexpr int Y_OFFSET = 128;                  // 将 [-128, 127] 映射到 [0, 255]
    
    // 分页参数
    static constexpr int PAGE_SHIFT = 6;                  // 2^6 = 64 per page
    static constexpr int PAGE_SIZE = 1 << PAGE_SHIFT;    // 64
    static constexpr int PAGE_MASK = PAGE_SIZE - 1;      // 0x3F
    static constexpr int DIRECTORY_SIZE = SECTION_COUNT >> PAGE_SHIFT; // 4 pages
    
    // Bitmask 参数
    static constexpr int BITMASK_LONGS = SECTION_COUNT / 64; // 4 uint64_t
    
    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    /**
     * 默认构造
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    ChunkColumn(int chunkX, int chunkZ);
    
    /**
     * 析构 - 释放分配的页
     * 注意：Section* 本身由 World 或 Pool 管理，这里不负责释放
     */
    ~ChunkColumn();
    
    // 禁止拷贝
    ChunkColumn(const ChunkColumn&) = delete;
    ChunkColumn& operator=(const ChunkColumn&) = delete;
    
    // 重载operator new/delete以使用对齐分配
    void* operator new(size_t size);
    void operator delete(void* ptr) noexcept;
    
    // ========================================================================
    // 坐标信息
    // ========================================================================
    
    int getChunkX() const { return chunkX_; }
    int getChunkZ() const { return chunkZ_; }
    
    // ========================================================================
    // Section 访问
    // ========================================================================
    
    /**
     * 获取 Section (O(1) 访问)
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return Section 指针，不存在返回 nullptr
     */
    Section* getSection(int sectionY) const;
    
    /**
     * 设置 Section
     * @param sectionY Section Y 坐标
     * @param section Section 指针 (nullptr 表示删除)
     */
    void setSection(int sectionY, Section* section);
    
    /**
     * [优化] 通过句柄设置 Section (避免 ptrToHandle 转换)
     * @param sectionY Section Y 坐标
     * @param section Section 指针
     * @param handle 对应的 32 位句柄
     * 
     * 使用 Section::createWithHandle() 创建时可直接调用此方法
     */
    void setSectionByHandle(int sectionY, Section* section, uint32_t handle);
    
    /**
     * 移除 Section
     * @param sectionY Section Y 坐标
     */
    void removeSection(int sectionY);
    
    /**
     * 检查 Section 是否存在
     * @param sectionY Section Y 坐标
     * @return true = 存在，false = 不存在
     */
    bool hasSection(int sectionY) const;
    
    // ========================================================================
    // 非空状态管理
    // ========================================================================
    
    /**
     * 更新 Section 非空状态
     * 当 Section 内容变化时调用，更新 nonEmptyMask 和缓存
     * 
     * @param sectionY Section Y 坐标
     * @param isNonEmpty 是否包含非空气方块
     */
    void updateNonEmptyStatus(int sectionY, bool isNonEmpty);
    
    /**
     * 检查 Section 是否有非空气方块 (O(1) 查询)
     * @param sectionY Section Y 坐标
     * @return true = 有方块，false = 全空气
     */
    bool isSectionNonEmpty(int sectionY) const;
    
    // ========================================================================
    // 高度图系统 (Heightmap System) - 完全重写版
    // ========================================================================
    
    /**
     * 获取最高非空 Section Y (SIMD 加速)
     * 使用缓存机制，第一次调用后 O(1) 返回
     * 
     * @return 最高非空 Section Y，全空返回 MIN_SECTION_Y - 1
     */
    int getHighestNonEmptySectionY();
    
    /**
     * 获取最低非空 Section Y
     * @return 最低非空 Section Y，全空返回 MAX_SECTION_Y + 1
     */
    int getLowestNonEmptySectionY();
    
    /**
     * 获取指定列的高度 (O(1) 缓存读取)
     * @param localX 局部 X 坐标 [0-15]
     * @param localZ 局部 Z 坐标 [0-15]
     * @param type 高度图类型 (默认WORLD_SURFACE)
     * @return 第一个不透明方块上方的 Y 坐标 (世界坐标)
     */
    int16_t getHeight(int localX, int localZ, HeightmapType type = HeightmapType::WORLD_SURFACE) const {
        const int16_t* heightmap = getHeightmapArray(type);
        return heightmap[(localZ << 4) | localX];
    }
    
    /**
     * 获取指定类型的高度图数组指针 (固定内存布局)
     */
    inline const int16_t* getHeightmapArray(HeightmapType type) const {
        return &heightmapData_[static_cast<int>(type) * 256];
    }
    
    /**
     * 获取指定类型的高度图数组指针 (可修改，固定内存布局)
     */
    inline int16_t* getHeightmapArray(HeightmapType type) {
        return &heightmapData_[static_cast<int>(type) * 256];
    }
    
    /**
     * 获取高度图数据起始指针 (用于IO序列化)
     */
    inline const int16_t* getHeightmapDataPtr() const {
        return heightmapData_;
    }
    
    inline int16_t* getHeightmapDataPtr() {
        return heightmapData_;
    }
    
    /**
     * 高度图数据总大小 (字节)
     */
    static constexpr size_t HEIGHTMAP_DATA_SIZE = static_cast<int>(HeightmapType::COUNT) * 256 * sizeof(int16_t);  // 2048 bytes
    
    /**
     * 增量更新高度图 (跳跃式扫描算法)
     * 当 setBlock 发生时调用
     * 
     * @param localX 局部 X 坐标 [0-15]
     * @param localZ 局部 Z 坐标 [0-15]
     * @param worldY 方块世界 Y 坐标
     * @param blockId 方块ID (0=空气)
     */
    void updateHeight(int localX, int localZ, int worldY, uint16_t blockId);
    
    /**
     * 重新计算整个高度图 (用于初始化)
     * 遍历所有列，使用跳跃式扫描找到每列的最高不透明方块
     */
    void recalculateHeightmap();
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    /**
     * 获取加载的 Section 数量
     */
    int getSectionCount() const { return sectionCount_; }
    
    /**
     * 获取非空 Section 数量
     */
    int getNonEmptySectionCount() const;
    
    /**
     * 标记高度缓存为脏
     * 当有 Section 被移除时需要调用
     */
    void invalidateHeightCache();
    
private:
    // ========================================================================
    // 数据成员 (~540 字节固定开销)
    // ========================================================================
    
    // 1. 存在性 Bitmask (256 字节)
    //    每 bit 表示对应 Section 是否存在
    uint64_t existsMask_[BITMASK_LONGS];
    
    // 2. 非空 Bitmask (256 字节)
    //    每 bit 表示对应 Section 是否有非空气方块
    uint64_t nonEmptyMask_[BITMASK_LONGS];
    
    // 3. 两级分页数组 (128 字节)
    //    L1: pages_[4] - 指向 Page 的指针
    //    L2: uint32_t[64] - Section 句柄数组 (使用 SectionPool 句柄)
    //    
    //    使用 32位句柄替代 64位指针，节省一半内存
    //    句柄通过 SectionPool::handleToSection() 转换为指针
    uint32_t* pages_[DIRECTORY_SIZE];
    
    // 4. 坐标
    int chunkX_;
    int chunkZ_;
    
    // 5. 统计与缓存
    int16_t sectionCount_;           // 当前加载的 Section 数量
    int16_t cachedTopY_;             // 缓存的最高非空 Section Y
    int16_t cachedBottomY_;          // 缓存的最低非空 Section Y
    uint16_t flags_;                 // 标志位
    
    // 6. 高度图数组 (4种类型) - 固定内存布局
    //    内存: 256 * 2 * 4 = 2048 bytes (每种512字节)
    //    格式: int16_t 直接存储 Y 坐标 (不使用位压缩，追求访问速度)
    //    存储格式: 第一个不透明方块 **上方** 的 Y 坐标
    //    范围: -16384 到 16383 (int16_t 足够)
    //
    //    索引: heightmapData_[type * 256 + (localZ * 16 + localX)]
    //    - type 0: WORLD_SURFACE  (任何非空气方块)
    //    - type 1: MOTION_BLOCKING (实心方块+流体)
    //    - type 2: OCEAN_FLOOR     (仅实心方块)
    //    - type 3: MOTION_BLOCKING_NO_LEAVES (阻挡移动且非树叶)
    alignas(64) int16_t heightmapData_[static_cast<int>(HeightmapType::COUNT) * 256];  // 2048 bytes, 固定布局
    
    // 标志位定义
    static constexpr uint16_t FLAG_TOP_DIRTY = 0x01;     // 顶部缓存脏
    static constexpr uint16_t FLAG_BOTTOM_DIRTY = 0x02;  // 底部缓存脏
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 将 Section Y 转换为数组索引 [0, 2047]
     */
    static inline uint32_t toIndex(int sectionY) {
        return static_cast<uint32_t>(sectionY + Y_OFFSET);
    }
    
    /**
     * 检查索引是否有效
     */
    static inline bool isValidIndex(uint32_t idx) {
        return idx < SECTION_COUNT;
    }
    
    /**
     * 设置 bit
     */
    static inline void setBit(uint64_t* mask, uint32_t idx) {
        mask[idx >> 6] |= (1ULL << (idx & 63));
    }
    
    /**
     * 清除 bit
     */
    static inline void clearBit(uint64_t* mask, uint32_t idx) {
        mask[idx >> 6] &= ~(1ULL << (idx & 63));
    }
    
    /**
     * 检查 bit
     */
    static inline bool testBit(const uint64_t* mask, uint32_t idx) {
        return (mask[idx >> 6] & (1ULL << (idx & 63))) != 0;
    }
    
    /**
     * 查找 Bitmask 中最高的 1 位 (使用 SIMD 指令)
     * @param mask Bitmask 数组
     * @return 最高位索引，全 0 返回 -1
     */
    static int findHighestBit(const uint64_t* mask);
    
    /**
     * 查找 Bitmask 中最低的 1 位
     * @param mask Bitmask 数组
     * @return 最低位索引，全 0 返回 -1
     */
    static int findLowestBit(const uint64_t* mask);
    
    /**
     * 统计 Bitmask 中的 1 位数量
     * @param mask Bitmask 数组
     * @return 1 的数量
     */
    static int countBits(const uint64_t* mask);
    
    /**
     * 判断方块是否满足高度图类型的不透明条件
     * @param blockId 方块ID
     * @param type 高度图类型
     * @return true=不透明（记入高度图），false=透明（忽略）
     */
    static bool isOpaqueForHeightmap(uint16_t blockId, HeightmapType type);
};

} // namespace crust

#endif // CRUST_CHUNK_COLUMN_H
