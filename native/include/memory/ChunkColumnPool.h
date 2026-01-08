/**
 * ChunkColumnPool - ChunkColumn 对象池分配器
 * 
 * 基于 FixedObjectPool 模板的类型别名，提供：
 * - 16 分片锁减少竞争
 * - 32位句柄节省内存
 * - TLS Cache 实现 95%+ 无锁分配
 * - Java 安全句柄 API
 * - 跨进程共享内存支持 (所有数据使用偏移量/句柄，无指针)
 * 
 * ChunkColumn 内存布局 (编译时计算):
 * ┌─────────────────────────────────────────────────────────────┐
 * │ existsMask_[4]       :   32 bytes (4 × uint64_t)            │
 * │ nonEmptyMask_[4]     :   32 bytes (4 × uint64_t)            │
 * │ sectionHandles_[256] : 1024 bytes (256 × uint32_t 句柄)     │
 * │ chunkX_, chunkZ_     :    8 bytes (2 × int)                 │
 * │ sectionCount_        :    2 bytes (int16_t)                 │
 * │ cachedTopY_          :    2 bytes (int16_t)                 │
 * │ cachedBottomY_       :    2 bytes (int16_t)                 │
 * │ flags_               :    2 bytes (uint16_t)                │
 * │ [padding]            :   48 bytes (对齐到 64B, heightmap)   │
 * ├─────────────────────────────────────────────────────────────┤
 * │ heightmapData_[1024] : 2048 bytes (4类型 × 256 × int16_t)   │
 * │                        alignas(64), 64B 对齐                │
 * ├─────────────────────────────────────────────────────────────┤
 * │ surfaceSectionY_     :  256 bytes                           │
 * │ needsGenerationMask_ :   32 bytes                           │
 * │ completedMask_       :   32 bytes                           │
 * │ phaseAComputed_      :    1 byte + padding                  │
 * ├─────────────────────────────────────────────────────────────┤
 * │ sectionStatus_[256]  :  256 bytes (调度器状态缓存)          │
 * └─────────────────────────────────────────────────────────────┘
 * 总大小: 3840 bytes (64B 对齐)
 * 
 * 使用示例:
 *   // 分配
 *   auto [column, handle] = ChunkColumnPool::getInstance().allocateWithHandle();
 *   new (column) ChunkColumn(cx, cz);
 *   
 *   // 通过句柄访问
 *   ChunkColumn* ptr = ChunkColumnPool::getInstance().handleToTyped(handle);
 *   
 *   // 释放
 *   column->~ChunkColumn();
 *   ChunkColumnPool::getInstance().deallocateHandle(handle);
 */

#ifndef CRUST_CHUNK_COLUMN_POOL_H
#define CRUST_CHUNK_COLUMN_POOL_H

#include "memory/FixedObjectPool.h"

namespace crust {

// 前向声明
class ChunkColumn;

// ============================================================================
// ChunkColumn 大小计算 (编译时常量)
// ============================================================================

/**
 * ChunkColumn 编译时大小计算
 * 
 * 注意: 这些值必须与 ChunkColumn.h 中的定义一致
 * 使用 static_assert 在编译时验证
 */
namespace ChunkColumnLayout {
    // 常量定义 (对应 ChunkColumn.h)
    constexpr size_t BITMASK_LONGS = 4;           // SECTION_COUNT / 64
    constexpr size_t SECTION_COUNT = 256;         // 总 Section 数
    constexpr size_t HEIGHTMAP_TYPE_COUNT = 4;    // HeightmapType::COUNT
    
    // 成员大小
    constexpr size_t EXIST_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);      // 32
    constexpr size_t NONEMPTY_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);   // 32
    constexpr size_t SECTION_HANDLES_SIZE = SECTION_COUNT * sizeof(uint32_t); // 1024 (内联数组替代指针)
    constexpr size_t COORDS_SIZE = 2 * sizeof(int);                           // 8
    constexpr size_t STATS_SIZE = 3 * sizeof(int16_t) + sizeof(uint16_t);     // 8
    constexpr size_t HEIGHTMAP_SIZE = HEIGHTMAP_TYPE_COUNT * 256 * sizeof(int16_t);  // 2048
    
    // Phase A 生成元数据 (Section 粒度地形生成系统)
    constexpr size_t SURFACE_SECTION_Y_SIZE = 16 * 16 * sizeof(int8_t);       // 256
    constexpr size_t NEEDS_GENERATION_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);  // 32
    constexpr size_t COMPLETED_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);  // 32
    constexpr size_t PHASE_A_FLAG_SIZE = sizeof(bool);                         // 1 (+ padding)
    constexpr size_t PHASE_A_TOTAL_SIZE = SURFACE_SECTION_Y_SIZE + NEEDS_GENERATION_MASK_SIZE +
                                          COMPLETED_MASK_SIZE + 8;  // 256 + 32 + 32 + 8(padding) = 328
    
    // Section 状态缓存 (调度器专用)
    constexpr size_t SECTION_STATUS_SIZE = 256 * sizeof(uint8_t);             // 256
    
    // 对齐边界
    constexpr size_t ALIGNMENT = 64;
    
    // 头部大小 (对齐前): bitmasks + sectionHandles + coords + stats
    constexpr size_t HEADER_SIZE_RAW = EXIST_MASK_SIZE + NONEMPTY_MASK_SIZE + 
                                        SECTION_HANDLES_SIZE + COORDS_SIZE + STATS_SIZE;  // 32 + 32 + 1024 + 8 + 8 = 1104
    
    // 头部对齐到 64B (heightmapData_ 需要 alignas(64))
    constexpr size_t HEADER_SIZE_ALIGNED = ((HEADER_SIZE_RAW + ALIGNMENT - 1) / ALIGNMENT) * ALIGNMENT;  // 1152
    
    // 总大小 (包含 Phase A 元数据 + Section 状态缓存)
    constexpr size_t TOTAL_SIZE = HEADER_SIZE_ALIGNED + HEIGHTMAP_SIZE + PHASE_A_TOTAL_SIZE + SECTION_STATUS_SIZE;  // 1152 + 2048 + 328 + 256 = 3784
    
    // 最终槽大小 (64B 对齐)
    constexpr size_t SLOT_SIZE = ((TOTAL_SIZE + ALIGNMENT - 1) / ALIGNMENT) * ALIGNMENT;  // 3840
}

// ============================================================================
// ChunkColumnPool 类型定义
// ============================================================================

/**
 * ChunkColumn 对象池
 * 
 * 模板参数:
 * - T = ChunkColumn (前向声明)
 * - SlotSize = 2176 bytes (编译时计算)
 * - ArenaSize = 8MB (~3750 slots per arena)
 * - TLSCacheSize = 64 (每线程缓存 64 个句柄)
 * - AutoConstruct = false (ChunkColumn 有自定义构造函数)
 * - EnableGeneration = true (启用 generation 验证，用于检测 slot 是否过期)
 */
using ChunkColumnPoolImpl = FixedObjectPool<
    ChunkColumn,
    ChunkColumnLayout::SLOT_SIZE,     // 2176 bytes per slot
    8 * 1024 * 1024,                  // 8MB arena
    64,                                // TLS cache size
    false,                             // 不自动构造
    true                               // 启用 generation 验证
>;

/**
 * ChunkColumnPool 单例包装
 * 
 * 保持与原有 API 兼容:
 * - ChunkColumnPool::getInstance().allocate()
 * - ChunkColumnPool::getInstance().deallocate(ptr)
 * - ChunkColumnPool::getInstance().initialize()
 * - ChunkColumnPool::getInstance().cleanup()
 */
class ChunkColumnPool {
public:
    // 获取单例 (返回底层池的引用)
    static ChunkColumnPoolImpl& getInstance() {
        static ChunkColumnPoolImpl instance;
        return instance;
    }
    
    // 禁止实例化
    ChunkColumnPool() = delete;
    ~ChunkColumnPool() = delete;
    ChunkColumnPool(const ChunkColumnPool&) = delete;
    ChunkColumnPool& operator=(const ChunkColumnPool&) = delete;
};

} // namespace crust

#endif // CRUST_CHUNK_COLUMN_POOL_H
