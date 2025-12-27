/**
 * BlockEntityRegistry - 全局方块实体注册表
 * 
 * 设计目标:
 * 1. Java BlockEntity ↔ C++ BlockEntityCore 的生命周期绑定
 * 2. 32-bit 句柄访问
 * 3. 池化分配，避免内存碎片
 * 4. Java 安全句柄 API
 * 
 * 使用方式:
 *   // Java 创建方块实体时
 *   uint32_t handle = BlockEntityRegistry::getInstance().allocate(worldId, x, y, z, typeId);
 *   
 *   // 访问数据
 *   BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
 *   
 *   // Java 销毁方块实体时
 *   BlockEntityRegistry::getInstance().release(handle);
 */

#ifndef CRUST_BLOCK_ENTITY_REGISTRY_H
#define CRUST_BLOCK_ENTITY_REGISTRY_H

#include <cstdint>
#include <atomic>
#include "memory/FixedObjectPool.h"

namespace crust {

// ============================================================================
// BlockEntityCore - 方块实体核心数据 (32B)
// ============================================================================

/** 无效 BlobStore 引用 */
constexpr uint32_t BLOCK_ENTITY_NULL_BLOB = 0xFFFFFFFF;
/** 无效容器页引用 */
constexpr uint32_t BLOCK_ENTITY_NULL_CONTAINER = 0xFFFFFFFF;

/**
 * 方块实体核心数据结构
 * 
 * 设计原则:
 * - 常用属性内联存储 (位置、类型、tick状态)
 * - 其他属性通过 nbt_blob_ref 指向 BlobStore 存储的序列化数据
 * - 容器物品通过 container_page_id 指向 ContainerPage
 * 
 * 32 字节 = 半缓存行
 */
#pragma pack(push, 1)
struct alignas(32) BlockEntityCore {
    // ======== 位置 (12 字节) ========
    int32_t world_x;            // [0-3]   世界 X 坐标
    int32_t world_y;            // [4-7]   世界 Y 坐标
    int32_t world_z;            // [8-11]  世界 Z 坐标
    
    // ======== NBT/容器引用 (8 字节) ========
    uint32_t nbt_blob_ref;      // [12-15] BlobStore ID (无法解析的属性)
    uint32_t container_page_id; // [16-19] ContainerPagePool 页 ID
    
    // ======== 类型和状态 (8 字节) ========
    uint16_t type_id;           // [20-21] BlockEntityType 注册 ID
    uint16_t block_state;       // [22-23] 对应的方块状态 ID
    uint8_t flags;              // [24]    标志位
    uint8_t tick_priority;      // [25]    tick 优先级
    int16_t tick_delay;         // [26-27] 下次 tick 延迟 (tick)
    
    // ======== 世界引用 (4 字节) ========
    uint16_t world_id;          // [28-29] 所属世界 ID
    uint16_t reserved;          // [30-31] 保留
    
    // ======== 构造函数 ========
    
    BlockEntityCore()
        : world_x(0), world_y(0), world_z(0)
        , nbt_blob_ref(BLOCK_ENTITY_NULL_BLOB), container_page_id(BLOCK_ENTITY_NULL_CONTAINER)
        , type_id(0), block_state(0), flags(0), tick_priority(0), tick_delay(0)
        , world_id(0), reserved(0) {}
    
    BlockEntityCore(int32_t x, int32_t y, int32_t z, uint16_t wid, uint16_t tid)
        : world_x(x), world_y(y), world_z(z)
        , nbt_blob_ref(BLOCK_ENTITY_NULL_BLOB), container_page_id(BLOCK_ENTITY_NULL_CONTAINER)
        , type_id(tid), block_state(0), flags(0), tick_priority(0), tick_delay(0)
        , world_id(wid), reserved(0) {}
    
    // ======== NBT/容器操作 ========
    
    bool hasNbtBlob() const { return nbt_blob_ref != BLOCK_ENTITY_NULL_BLOB; }
    bool hasContainer() const { return container_page_id != BLOCK_ENTITY_NULL_CONTAINER; }
    void clearNbtBlob() { nbt_blob_ref = BLOCK_ENTITY_NULL_BLOB; }
    void clearContainer() { container_page_id = BLOCK_ENTITY_NULL_CONTAINER; }
    
    // ======== 状态查询 ========
    
    bool isEmpty() const { return type_id == 0; }
    bool isValid() const { return type_id != 0; }
    bool needsTick() const { return (flags & 0x01) != 0; }
    
    void clear() {
        world_x = 0; world_y = 0; world_z = 0;
        nbt_blob_ref = BLOCK_ENTITY_NULL_BLOB;
        container_page_id = BLOCK_ENTITY_NULL_CONTAINER;
        type_id = 0; block_state = 0; flags = 0; tick_priority = 0; tick_delay = 0;
        world_id = 0; reserved = 0;
    }
    
    // ======== Section 坐标计算 ========
    
    int32_t getSectionX() const { return world_x >> 4; }
    int32_t getSectionY() const { return world_y >> 4; }
    int32_t getSectionZ() const { return world_z >> 4; }
    
    uint8_t getLocalX() const { return world_x & 0xF; }
    uint8_t getLocalY() const { return world_y & 0xF; }
    uint8_t getLocalZ() const { return world_z & 0xF; }
};
#pragma pack(pop)

static_assert(sizeof(BlockEntityCore) == 32, "BlockEntityCore must be 32 bytes");

// ============================================================================
// BlockEntityFlags
// ============================================================================

namespace BlockEntityFlags {
    constexpr uint8_t NONE = 0x00;
    constexpr uint8_t NEEDS_TICK = 0x01;      // 需要 tick
    constexpr uint8_t DIRTY = 0x02;           // 需要保存
    constexpr uint8_t PENDING_REMOVE = 0x04;  // 待删除
    constexpr uint8_t HAS_CUSTOM_NAME = 0x08; // 有自定义名称
}

// ============================================================================
// BlockEntityRegistry - 全局方块实体池
// ============================================================================

/**
 * 方块实体池类型定义
 * 
 * 模板参数:
 * - T = BlockEntityCore (32B)
 * - SlotSize = 32 bytes
 * - ArenaSize = 2MB (可容纳 65536 个方块实体)
 * - TLSCacheSize = 64
 * - AutoConstruct = false
 */
using BlockEntityPoolImpl = FixedObjectPool<BlockEntityCore, 32, 2 * 1024 * 1024, 64, false>;

/**
 * 全局方块实体注册表
 */
class BlockEntityRegistry {
public:
    static constexpr uint32_t INVALID_HANDLE = BlockEntityPoolImpl::INVALID_HANDLE;
    
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static BlockEntityRegistry& getInstance() {
        static BlockEntityRegistry instance;
        return instance;
    }
    
    // 禁止拷贝
    BlockEntityRegistry(const BlockEntityRegistry&) = delete;
    BlockEntityRegistry& operator=(const BlockEntityRegistry&) = delete;
    
    // ========================================================================
    // 分配/释放
    // ========================================================================
    
    /**
     * 分配方块实体
     */
    uint32_t allocate(int32_t x, int32_t y, int32_t z, uint16_t worldId, uint16_t typeId) {
        auto [core, handle] = pool_.allocateWithHandle();
        if (!core || handle == INVALID_HANDLE) {
            return INVALID_HANDLE;
        }
        
        // 使用 placement new 初始化
        new (core) BlockEntityCore(x, y, z, worldId, typeId);
        total_count_.fetch_add(1, std::memory_order_relaxed);
        
        return handle;
    }
    
    /**
     * 释放方块实体
     */
    void release(uint32_t handle) {
        if (handle == INVALID_HANDLE) return;
        
        BlockEntityCore* core = get(handle);
        if (core) {
            core->clear();
            total_count_.fetch_sub(1, std::memory_order_relaxed);
        }
        pool_.deallocateHandle(handle);
    }
    
    // ========================================================================
    // 访问
    // ========================================================================
    
    /**
     * 获取方块实体核心数据 (无边界检查)
     */
    BlockEntityCore* get(uint32_t handle) {
        if (handle == INVALID_HANDLE) return nullptr;
        return pool_.handleToTyped(handle);
    }
    
    const BlockEntityCore* get(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return nullptr;
        return pool_.handleToTyped(handle);
    }
    
    /**
     * 安全获取 (带边界检查)
     */
    BlockEntityCore* safeGet(uint32_t handle) {
        if (!isValidHandle(handle)) {
            return nullptr;
        }
        return get(handle);
    }
    
    /**
     * 检查句柄是否有效 (句柄能解码到有效指针)
     */
    bool isValidHandle(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return false;
        return pool_.handleToPtr(handle) != nullptr;
    }
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    size_t getTotalCount() const {
        return total_count_.load(std::memory_order_relaxed);
    }
    
    size_t getPoolCapacity() const { return pool_.getStats().totalCapacity; }
    
    const BlockEntityPoolImpl& getPool() const { return pool_; }
    
private:
    BlockEntityRegistry() = default;
    ~BlockEntityRegistry() = default;
    
    BlockEntityPoolImpl pool_;
    std::atomic<size_t> total_count_{0};
};

} // namespace crust

#endif // CRUST_BLOCK_ENTITY_REGISTRY_H
