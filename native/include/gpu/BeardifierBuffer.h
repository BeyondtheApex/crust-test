/**
 * @file BeardifierBuffer.h
 * @brief Beardifier GPU 缓冲区管理
 * 
 * =============================================================================
 * 设计原理
 * =============================================================================
 * 
 * Beardifier 是 Minecraft 结构（村庄、矿井等）对地形密度的调整器。
 * 
 * **数据来源**:
 * - Java 端 Beardifier.forStructuresInChunk() 收集当前 Chunk 及周围 Chunk 的结构
 * - 每个结构有 BoundingBox (3D) 和 TerrainAdjustment 类型
 * 
 * **影响范围**:
 * - Beardifier 影响范围是结构边界 ±12 blocks
 * - 需要精确计算哪些 Sections 受影响
 * 
 * **数据流**:
 * 1. Java 收集结构 -> 写入共享内存
 * 2. Native 读取 -> 上传到 GPU Staging Buffer
 * 3. GPU 着色器 -> 使用 Specialization Constants 编译时选择有无 Beardifier
 * 
 * =============================================================================
 * GPU 缓冲区布局
 * =============================================================================
 * 
 * | Binding | 内容              | 说明 |
 * |---------|-------------------|------|
 * | 3       | BeardifierData    | Rigid + Junction 数据 |
 * 
 * =============================================================================
 */

#ifndef CRUST_BEARDIFIER_BUFFER_H
#define CRUST_BEARDIFIER_BUFFER_H

#include <cstdint>
#include <vector>
#include <memory>
#include <cstring>

// 通过 GpuCommon.h 引入 Vulkan 和 VMA (确保宏正确定义)
#ifdef CRUST_USE_VULKAN
#include "gpu/GpuCommon.h"
#endif

namespace crust {
namespace gpu {

// =============================================================================
// 常量定义
// =============================================================================

/// Beardifier 影响距离 (blocks)
constexpr int32_t BEARDIFIER_RANGE = 12;

/// 单个 Section 最大 Rigid 数量
constexpr uint32_t MAX_RIGIDS_PER_SECTION = 64;

/// 单个 Section 最大 Junction 数量
constexpr uint32_t MAX_JUNCTIONS_PER_SECTION = 128;

/// Beardifier 缓冲区默认大小 (bytes)
constexpr uint32_t BEARDIFIER_BUFFER_DEFAULT_SIZE = 1024 * 1024;  // 1 MB

// =============================================================================
// TerrainAdjustment 类型 (对应 Minecraft TerrainAdjustment enum)
// =============================================================================

enum class TerrainAdjustment : uint8_t {
    NONE = 0,        // 无调整
    BURY = 1,        // 埋入地下（增加密度）
    BEARD_THIN = 2,  // 薄须（减小密度的薄层）
    BEARD_BOX = 3,   // 盒须（减小密度的盒形区域）
    ENCAPSULATE = 4  // 包裹（复杂边界处理）
};

// =============================================================================
// GPU 数据结构 (与 GLSL 对齐)
// =============================================================================

/**
 * @struct GpuBeardifierRigid
 * @brief GPU 中的 Rigid 结构 (32 bytes, 与 GLSL std430 对齐)
 */
struct alignas(16) GpuBeardifierRigid {
    int32_t minX, minY, minZ;       // [0x00] BoundingBox 最小坐标
    int32_t maxX, maxY, maxZ;       // [0x0C] BoundingBox 最大坐标
    int32_t groundLevelDelta;       // [0x18] 地面高度调整
    uint32_t terrainAdjustment;     // [0x1C] TerrainAdjustment 类型
    
    GpuBeardifierRigid()
        : minX(0), minY(0), minZ(0), maxX(0), maxY(0), maxZ(0),
          groundLevelDelta(0), terrainAdjustment(0) {}
};

static_assert(sizeof(GpuBeardifierRigid) == 32, "GpuBeardifierRigid must be 32 bytes");

/**
 * @struct GpuBeardifierJunction
 * @brief GPU 中的 Junction 结构 (16 bytes, 与 GLSL std430 对齐)
 * 
 * Junction 用于 Jigsaw 结构（村庄等）的连接点。
 */
struct alignas(16) GpuBeardifierJunction {
    int32_t sourceX;            // [0x00] 源点 X
    int32_t sourceGroundY;      // [0x04] 源点地面 Y
    int32_t sourceZ;            // [0x08] 源点 Z
    int32_t padding;            // [0x0C] 对齐填充
    
    GpuBeardifierJunction()
        : sourceX(0), sourceGroundY(0), sourceZ(0), padding(0) {}
};

static_assert(sizeof(GpuBeardifierJunction) == 16, "GpuBeardifierJunction must be 16 bytes");

/**
 * @struct GpuBeardifierHeader
 * @brief Beardifier 数据头 (32 bytes)
 * 
 * 简化设计：整个 Chunk 共享一份 Beardifier 数据，不按 Section 分割。
 * GPU 着色器根据当前处理的 Y 坐标自行过滤不相关的 Rigid/Junction。
 */
struct alignas(16) GpuBeardifierHeader {
    uint32_t rigidCount;            // [0x00] Rigid 总数
    uint32_t junctionCount;         // [0x04] Junction 总数
    int32_t chunkX;                 // [0x08] Chunk X 坐标
    int32_t chunkZ;                 // [0x0C] Chunk Z 坐标
    uint32_t rigidOffset;           // [0x10] Rigid 数据偏移 (相对于 buffer 起始)
    uint32_t junctionOffset;        // [0x14] Junction 数据偏移
    uint32_t affectedSectionMask;   // [0x18] 受影响的 Section 位图
    uint32_t reserved;              // [0x1C] 保留
    
    GpuBeardifierHeader()
        : rigidCount(0), junctionCount(0), chunkX(0), chunkZ(0),
          rigidOffset(0), junctionOffset(0), affectedSectionMask(0), reserved(0) {}
};

static_assert(sizeof(GpuBeardifierHeader) == 32, "GpuBeardifierHeader must be 32 bytes");

// =============================================================================
// Beardifier Buffer 管理类 (仅在 Vulkan 启用时可用)
// =============================================================================

#ifdef CRUST_USE_VULKAN

/**
 * @class BeardifierBuffer
 * @brief 管理 Beardifier 数据的 GPU 缓冲区
 * 
 * 设计要点：
 * 1. 使用 Ring Buffer 管理多个 Chunk 的 Beardifier 数据
 * 2. 支持批量上传和异步传输
 * 3. 与 SectionBatchQueue 集成
 */
class BeardifierBuffer {
public:
    BeardifierBuffer();
    ~BeardifierBuffer();
    
    // 禁止复制
    BeardifierBuffer(const BeardifierBuffer&) = delete;
    BeardifierBuffer& operator=(const BeardifierBuffer&) = delete;
    
    /**
     * 初始化 GPU 缓冲区
     * @param device Vulkan 设备
     * @param bufferSize 缓冲区大小 (bytes)
     * @return 是否成功
     */
    bool initialize(VkDevice device, uint32_t bufferSize = BEARDIFIER_BUFFER_DEFAULT_SIZE);
    
    /**
     * 销毁 GPU 资源
     */
    void destroy();
    
    /**
     * 分配空间存储一个 Chunk 的 Beardifier 数据
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @param rigidCount Rigid 数量
     * @param junctionCount Junction 数量
     * @return 数据偏移 (0 表示失败)
     */
    uint32_t allocate(int32_t chunkX, int32_t chunkZ, 
                      uint32_t rigidCount, uint32_t junctionCount);
    
    /**
     * 写入 Rigid 数据
     * @param offset 由 allocate() 返回的偏移
     * @param rigids Rigid 数组
     * @param count Rigid 数量
     */
    void writeRigids(uint32_t offset, const GpuBeardifierRigid* rigids, uint32_t count);
    
    /**
     * 写入 Junction 数据
     * @param offset 由 allocate() 返回的偏移
     * @param junctions Junction 数组
     * @param count Junction 数量
     */
    void writeJunctions(uint32_t offset, const GpuBeardifierJunction* junctions, uint32_t count);
    
    /**
     * 将数据从 Staging Buffer 上传到 GPU
     * @param cmdBuffer 命令缓冲区
     */
    void uploadToGpu(VkCommandBuffer cmdBuffer);
    
    /**
     * 获取 GPU 缓冲区句柄
     */
    VkBuffer getBuffer() const { return m_gpuBuffer; }
    
    /**
     * 获取缓冲区大小
     */
    uint32_t getBufferSize() const { return m_bufferSize; }
    
    /**
     * 重置分配器（新帧开始时调用）
     */
    void reset();
    
    /**
     * 获取当前已分配大小
     */
    uint32_t getAllocatedSize() const { return m_allocatedSize; }

private:
    VkDevice m_device = VK_NULL_HANDLE;
    VkBuffer m_stagingBuffer = VK_NULL_HANDLE;
    VmaAllocation m_stagingMemory = VK_NULL_HANDLE;  // 使用 VMA Allocation
    VkBuffer m_gpuBuffer = VK_NULL_HANDLE;
    VmaAllocation m_gpuMemory = VK_NULL_HANDLE;      // 使用 VMA Allocation
    
    uint8_t* m_mappedData = nullptr;
    uint32_t m_bufferSize = 0;
    uint32_t m_allocatedSize = 0;
    
    bool m_initialized = false;
};

#endif // CRUST_USE_VULKAN

} // namespace gpu
} // namespace crust

#endif // CRUST_BEARDIFIER_BUFFER_H

