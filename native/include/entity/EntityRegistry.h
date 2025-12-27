/**
 * EntityRegistry - 全局实体注册表
 * 
 * 设计目标:
 * 1. Java Entity ↔ C++ EntityCore 的生命周期绑定
 * 2. 32-bit 句柄访问，稳定跨 Section 移动
 * 3. 池化分配，避免内存碎片
 * 4. Java 安全句柄 API
 * 
 * 使用方式:
 *   // Java 创建实体时
 *   uint32_t handle = EntityRegistry::getInstance().allocate(uuidHigh, uuidLow);
 *   
 *   // 访问实体数据
 *   EntityCore* core = EntityRegistry::getInstance().get(handle);
 *   core->pos_x = 100.0f;
 *   
 *   // Java 销毁实体时
 *   EntityRegistry::getInstance().release(handle);
 */

#ifndef CRUST_ENTITY_REGISTRY_H
#define CRUST_ENTITY_REGISTRY_H

#include <cstdint>
#include <atomic>
#include <new>
#include "memory/FixedObjectPool.h"

namespace crust {

// ============================================================================
// EntityCore - 实体核心数据 (64B = 1 缓存行)
// ============================================================================

/** 无效 BlobStore 引用 */
constexpr uint32_t ENTITY_NULL_BLOB = 0xFFFFFFFF;
/** 无效容器页引用 */
constexpr uint32_t ENTITY_NULL_CONTAINER = 0xFFFFFFFF;

/**
 * 实体核心数据结构
 * 
 * 设计原则:
 * - 只保留必要的物理属性 (位置、速度、碰撞箱)
 * - 其他属性通过 nbt_blob_ref 指向 BlobStore 存储的序列化数据
 * - 容器物品通过 container_page_id 指向 ContainerPage
 * - 未确定的属性暂用 reserved 占位
 * 
 * 64 字节对齐确保单缓存行访问
 */
#pragma pack(push, 1)
struct alignas(64) EntityCore {
    // ======== 标识 (16 字节) ========
    uint64_t uuid_high;         // [0-7]   UUID 高 64 位
    uint64_t uuid_low;          // [8-15]  UUID 低 64 位
    
    // ======== NBT/容器引用 (8 字节) ========
    uint32_t nbt_blob_ref;      // [16-19] BlobStore ID (其他属性)
    uint32_t container_page_id; // [20-23] ContainerPage ID (物品栏)
    
    // ======== 位置 (12 字节) ========
    float pos_x;                // [24-27] 世界 X 坐标
    float pos_y;                // [28-31] 世界 Y 坐标
    float pos_z;                // [32-35] 世界 Z 坐标
    
    // ======== 运动 (12 字节) ========
    float motion_x;             // [36-39] X 速度
    float motion_y;             // [40-43] Y 速度
    float motion_z;             // [44-47] Z 速度
    
    // ======== 碰撞箱 (4 字节) ========
    uint8_t bb_width;           // [48]    宽度 (×0.05m, 0-12.75m)
    uint8_t bb_height;          // [49]    高度 (×0.05m, 0-12.75m)
    uint16_t type_id;           // [50-51] EntityType 注册 ID
    
    // ======== 保留 (12 字节) - 后续扩展 ========
    uint32_t reserved1;         // [52-55] 保留
    uint32_t reserved2;         // [56-59] 保留
    uint32_t reserved3;         // [60-63] 保留
    
    // ======== 构造函数 ========
    
    EntityCore()
        : uuid_high(0), uuid_low(0)
        , nbt_blob_ref(ENTITY_NULL_BLOB), container_page_id(ENTITY_NULL_CONTAINER)
        , pos_x(0), pos_y(0), pos_z(0)
        , motion_x(0), motion_y(0), motion_z(0)
        , bb_width(0), bb_height(0), type_id(0)
        , reserved1(0), reserved2(0), reserved3(0) {}
    
    EntityCore(uint64_t uuidH, uint64_t uuidL, uint16_t tid = 0)
        : uuid_high(uuidH), uuid_low(uuidL)
        , nbt_blob_ref(ENTITY_NULL_BLOB), container_page_id(ENTITY_NULL_CONTAINER)
        , pos_x(0), pos_y(0), pos_z(0)
        , motion_x(0), motion_y(0), motion_z(0)
        , bb_width(0), bb_height(0), type_id(tid)
        , reserved1(0), reserved2(0), reserved3(0) {}
    
    // ======== NBT/容器操作 ========
    
    bool hasNbtBlob() const { return nbt_blob_ref != ENTITY_NULL_BLOB; }
    bool hasContainer() const { return container_page_id != ENTITY_NULL_CONTAINER; }
    void clearNbtBlob() { nbt_blob_ref = ENTITY_NULL_BLOB; }
    void clearContainer() { container_page_id = ENTITY_NULL_CONTAINER; }
    
    // ======== 碰撞箱操作 ========
    
    float getBBWidth() const { return bb_width * 0.05f; }
    float getBBHeight() const { return bb_height * 0.05f; }
    
    void setBBSize(float width, float height) {
        bb_width = static_cast<uint8_t>(width / 0.05f);
        bb_height = static_cast<uint8_t>(height / 0.05f);
    }
    
    // ======== AABB 计算 ========
    
    void getAABB(float& minX, float& minY, float& minZ,
                 float& maxX, float& maxY, float& maxZ) const {
        float halfW = getBBWidth() * 0.5f;
        float h = getBBHeight();
        minX = pos_x - halfW;
        minY = pos_y;
        minZ = pos_z - halfW;
        maxX = pos_x + halfW;
        maxY = pos_y + h;
        maxZ = pos_z + halfW;
    }
    
    // ======== 状态查询 ========
    
    bool isEmpty() const { return uuid_high == 0 && uuid_low == 0; }
    bool isValid() const { return uuid_high != 0 || uuid_low != 0; }
    
    void clear() {
        uuid_high = 0; uuid_low = 0;
        nbt_blob_ref = ENTITY_NULL_BLOB;
        container_page_id = ENTITY_NULL_CONTAINER;
        pos_x = 0; pos_y = 0; pos_z = 0;
        motion_x = 0; motion_y = 0; motion_z = 0;
        bb_width = 0; bb_height = 0; type_id = 0;
        reserved1 = 0; reserved2 = 0; reserved3 = 0;
    }
};
#pragma pack(pop)

static_assert(sizeof(EntityCore) == 64, "EntityCore must be 64 bytes (1 cache line)");

// ============================================================================
// EntityRegistry - 全局实体池
// ============================================================================

/**
 * 实体池类型定义
 * 
 * 模板参数:
 * - T = EntityCore (64B)
 * - SlotSize = 64 bytes
 * - ArenaSize = 4MB (可容纳 65536 个实体)
 * - TLSCacheSize = 64
 * - AutoConstruct = false (手动初始化)
 */
using EntityPoolImpl = FixedObjectPool<EntityCore, 64, 4 * 1024 * 1024, 64, false>;

/**
 * 全局实体注册表
 * 
 * 功能:
 * - 分配/释放实体，返回 32-bit 句柄
 * - 句柄稳定，实体跨 Section 移动不变
 * - Java 安全句柄 API
 */
class EntityRegistry {
public:
    static constexpr uint32_t INVALID_HANDLE = EntityPoolImpl::INVALID_HANDLE;
    
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static EntityRegistry& getInstance() {
        static EntityRegistry instance;
        return instance;
    }
    
    // 禁止拷贝
    EntityRegistry(const EntityRegistry&) = delete;
    EntityRegistry& operator=(const EntityRegistry&) = delete;
    
    // ========================================================================
    // 分配/释放
    // ========================================================================
    
    /**
     * 分配实体，返回句柄
     * 
     * @param uuidHigh UUID 高 64 位
     * @param uuidLow UUID 低 64 位
     * @return 32-bit 句柄，失败返回 INVALID_HANDLE
     */
    uint32_t allocate(uint64_t uuidHigh, uint64_t uuidLow) {
        auto [core, handle] = pool_.allocateWithHandle();
        if (!core || handle == INVALID_HANDLE) {
            return INVALID_HANDLE;
        }
        
        // 使用 placement new 初始化
        new (core) EntityCore(uuidHigh, uuidLow);
        
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
        return handle;
    }
    
    /**
     * 分配实体（带类型）
     */
    uint32_t allocate(uint64_t uuidHigh, uint64_t uuidLow, uint16_t typeId) {
        auto [core, handle] = pool_.allocateWithHandle();
        if (!core || handle == INVALID_HANDLE) {
            return INVALID_HANDLE;
        }
        
        // 使用 placement new 初始化
        new (core) EntityCore(uuidHigh, uuidLow, typeId);
        
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
        return handle;
    }
    
    /**
     * 释放实体
     */
    void release(uint32_t handle) {
        if (handle == INVALID_HANDLE) return;
        
        EntityCore* core = get(handle);
        if (core) {
            core->clear();
        }
        pool_.deallocateHandle(handle);
        allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
    }
    
    // ========================================================================
    // 访问
    // ========================================================================
    
    /**
     * 通过句柄获取实体 (可写)
     */
    EntityCore* get(uint32_t handle) {
        if (handle == INVALID_HANDLE) return nullptr;
        return pool_.handleToTyped(handle);
    }
    
    /**
     * 通过句柄获取实体 (只读)
     */
    const EntityCore* get(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return nullptr;
        return pool_.handleToTyped(handle);
    }
    
    // ========================================================================
    // Java 安全句柄 API
    // ========================================================================
    
    /**
     * 验证句柄是否有效 (句柄能解码到有效指针)
     */
    bool isValidHandle(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return false;
        return pool_.handleToPtr(handle) != nullptr;
    }
    
    /**
     * 安全访问实体 (带验证)
     */
    EntityCore* safeGet(uint32_t handle) {
        if (!isValidHandle(handle)) return nullptr;
        return get(handle);
    }
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    size_t getAllocatedCount() const { 
        return allocatedCount_.load(std::memory_order_relaxed); 
    }
    
    size_t getPoolCapacity() const { return pool_.getStats().totalCapacity; }
    
private:
    EntityRegistry() : allocatedCount_(0) {}
    ~EntityRegistry() = default;
    
    EntityPoolImpl pool_;
    std::atomic<size_t> allocatedCount_;
};

} // namespace crust

#endif // CRUST_ENTITY_REGISTRY_H
