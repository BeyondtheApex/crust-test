/**
 * SectionEntityData - Section 级别的实体句柄存储
 * 
 * 设计目标:
 * 1. 句柄存储 - 只存储 EntityRegistry 的 32-bit 句柄
 * 2. 实际数据在 EntityRegistry 池中
 * 3. 实体跨 Section 移动只需移动句柄
 * 4. Java-C++ 生命周期绑定
 * 
 * 原版对应:
 * - EntitySection<T> 按 SectionPos (16x16x16) 存储
 * - PersistentEntitySectionManager 管理持久化
 * 
 * 内存布局:
 * - std::vector<uint32_t> entity_handles_
 * - 实际 EntityCore 数据在 EntityRegistry 池中
 */

#ifndef CRUST_SECTION_ENTITY_DATA_H
#define CRUST_SECTION_ENTITY_DATA_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <algorithm>
#include <unordered_map>
#include "Allocator.h"
#include "entity/EntityRegistry.h"

namespace crust {

// 前向声明
class BlobStore;
class ContainerPagePool;

// ============================================================================
// 常量定义
// ============================================================================

/** 无效句柄 */
constexpr uint32_t INVALID_ENTITY_HANDLE = 0xFFFFFFFF;

// ============================================================================
// SectionEntityData - Section 的实体句柄容器
// ============================================================================

/**
 * Section 实体句柄管理器
 * 
 * 特性:
 * - 只存储句柄列表
 * - 实际数据在 EntityRegistry 池中
 * - 实体跨 Section 移动只需移动句柄
 * - 线程安全 (SpinLock)
 */
class SectionEntityData {
public:
    SectionEntityData() : flags_(0) {}
    
    ~SectionEntityData() {
        // 注意：资源释放由调用者负责
        // 调用者应在销毁前调用 clearAndRelease(blobStore, containerPool)
        // 析构函数不能访问 per-world 的 BlobStore/ContainerPagePool
    }
    
    // 禁止拷贝
    SectionEntityData(const SectionEntityData&) = delete;
    SectionEntityData& operator=(const SectionEntityData&) = delete;
    
    // 允许移动
    SectionEntityData(SectionEntityData&& other) noexcept {
        std::lock_guard<SpinLock> lock(other.mutex_);
        handles_ = std::move(other.handles_);
        flags_ = other.flags_;
        other.flags_ = 0;
    }
    
    SectionEntityData& operator=(SectionEntityData&& other) noexcept {
        if (this != &other) {
            std::lock_guard<SpinLock> lock1(mutex_);
            std::lock_guard<SpinLock> lock2(other.mutex_);
            handles_ = std::move(other.handles_);
            flags_ = other.flags_;
            other.flags_ = 0;
        }
        return *this;
    }
    
    // ========================================================================
    // 句柄操作
    // ========================================================================
    
    /**
     * 添加实体句柄
     * 
     * @param handle EntityRegistry 的句柄
     * @return true=成功, false=已存在
     */
    bool addHandle(uint32_t handle) {
        if (handle == INVALID_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        // 检查是否已存在
        auto it = std::find(handles_.begin(), handles_.end(), handle);
        if (it != handles_.end()) {
            return false;  // 已存在
        }
        
        handles_.push_back(handle);
        return true;
    }
    
    /**
     * 移除实体句柄
     * 
     * @param handle EntityRegistry 的句柄
     * @return true=成功, false=不存在
     */
    bool removeHandle(uint32_t handle) {
        if (handle == INVALID_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        auto it = std::find(handles_.begin(), handles_.end(), handle);
        if (it == handles_.end()) {
            return false;  // 不存在
        }
        
        // 用最后一个元素替换，然后 pop_back (O(1) 删除)
        *it = handles_.back();
        handles_.pop_back();
        return true;
    }
    
    /**
     * 检查句柄是否存在
     */
    bool hasHandle(uint32_t handle) const {
        if (handle == INVALID_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        return std::find(handles_.begin(), handles_.end(), handle) != handles_.end();
    }
    
    /**
     * 通过 UUID 查找句柄
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t findByUUID(uint64_t uuidHigh, uint64_t uuidLow, EntityRegistry& registry) const {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            const EntityCore* core = registry.get(handle);
            if (core && core->uuid_high == uuidHigh && core->uuid_low == uuidLow) {
                return handle;
            }
        }
        return INVALID_ENTITY_HANDLE;
    }
    
    /**
     * 分离实体 (从本 section 移除但不释放资源)
     * 用于实体跨 section 移动
     * 
     * @param uuidHigh UUID 高64位
     * @param uuidLow UUID 低64位
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @return 分离的句柄，失败返回 INVALID_ENTITY_HANDLE
     */
    uint32_t detachByUUID(uint64_t uuidHigh, uint64_t uuidLow, EntityRegistry& registry) {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (auto it = handles_.begin(); it != handles_.end(); ++it) {
            const EntityCore* core = registry.get(*it);
            if (core && core->uuid_high == uuidHigh && core->uuid_low == uuidLow) {
                uint32_t handle = *it;
                // O(1) 删除：用最后一个元素替换
                *it = handles_.back();
                handles_.pop_back();
                return handle;
            }
        }
        return INVALID_ENTITY_HANDLE;
    }
    
    // ========================================================================
    // 遍历
    // ========================================================================
    
    /**
     * 获取句柄数量
     */
    size_t getCount() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_.size();
    }
    
    /**
     * 是否为空
     */
    bool isEmpty() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_.empty();
    }
    
    /**
     * 遍历所有实体 (回调方式)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param callback 回调函数 (handle, EntityCore*) → bool (返回 false 停止遍历)
     */
    template<typename Func>
    void forEach(EntityRegistry& registry, Func&& callback) {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            EntityCore* core = registry.get(handle);
            if (core) {
                if (!callback(handle, core)) {
                    break;
                }
            }
        }
    }
    
    /**
     * 遍历所有实体 (只读)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    template<typename Func>
    void forEach(EntityRegistry& registry, Func&& callback) const {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            const EntityCore* core = registry.get(handle);
            if (core) {
                if (!callback(handle, core)) {
                    break;
                }
            }
        }
    }
    
    /**
     * 获取所有句柄的副本 (用于外部遍历)
     */
    std::vector<uint32_t> getHandles() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_;
    }
    
    // ========================================================================
    // 高层 Entity API
    // ========================================================================
    
    /**
     * 添加实体
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @return 成功返回 handle，失败返回 INVALID_ENTITY_HANDLE
     */
    uint32_t addEntity(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                       const void* nbtData, uint32_t nbtSize, 
                       EntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 更新实体 NBT (通过 UUID 查找)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    bool updateEntity(uint64_t uuidHigh, uint64_t uuidLow,
                      const void* nbtData, uint32_t nbtSize, 
                      EntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 更新实体 NBT (通过 handle，O(1))
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    bool updateEntityByHandle(uint32_t handle, const void* nbtData, uint32_t nbtSize,
                               EntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 移除实体 (通过 UUID 查找)
     * 
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @param containerPool ContainerPagePool 引用（从 WorldContext 获取）
     */
    bool removeEntity(uint64_t uuidHigh, uint64_t uuidLow,
                      EntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool);
    
    /**
     * 移除实体 (通过 handle，O(1))
     * 注意：此方法会释放实体资源
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @param containerPool ContainerPagePool 引用（从 WorldContext 获取）
     */
    bool removeEntityByHandle(uint32_t handle,
                               EntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool);
    
    /**
     * 检查实体是否存在
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    bool hasEntity(uint64_t uuidHigh, uint64_t uuidLow, EntityRegistry& registry) const {
        return findByUUID(uuidHigh, uuidLow, registry) != INVALID_ENTITY_HANDLE;
    }
    
    /**
     * 获取实体 NBT 数据 (通过 UUID 查找)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    const void* getEntityNbt(uint64_t uuidHigh, uint64_t uuidLow, 
                             uint32_t* outSize, EntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 获取实体 NBT 数据 (通过 handle，O(1))
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    const void* getEntityNbtByHandle(uint32_t handle, uint32_t* outSize, 
                                      EntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 获取实体容器页 ID (通过 UUID 查找)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t getEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, EntityRegistry& registry) const;
    
    /**
     * 获取实体容器页 ID (通过 handle，O(1))
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t getEntityContainerByHandle(uint32_t handle, EntityRegistry& registry) const;
    
    /**
     * 设置实体容器页 ID (通过 UUID 查找)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    bool setEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, uint32_t pageId, EntityRegistry& registry);
    
    /**
     * 设置实体容器页 ID (通过 handle，O(1))
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    bool setEntityContainerByHandle(uint32_t handle, uint32_t pageId, EntityRegistry& registry);
    
    // ========================================================================
    // 清理
    // ========================================================================
    
    /**
     * 清空所有句柄 (不释放实体)
     */
    void clear() {
        std::lock_guard<SpinLock> lock(mutex_);
        handles_.clear();
    }
    
    /**
     * 清空并释放所有实体（包括 NBT blob 和容器）
     * 
     * 这是完整的清理方法，会：
     * 1. 释放每个实体的 NBT blob (BlobStore::release)
     * 2. 释放每个实体的容器页 (ContainerStorage::freePage)
     * 3. 释放池中的 EntityCore 对象
     * 
     * 注意：应在区块卸载、保存完成后调用
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     * @param containerPool ContainerPagePool 引用（从 WorldContext 获取）
     */
    void clearAndRelease(EntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool);
    
    // ========================================================================
    // 序列化 (完整数据: EntityCore + NBT blob)
    // ========================================================================
    
    /**
     * 获取序列化大小
     * 
     * 格式:
     * [count:4]
     * 对于每个实体:
     *   [EntityCore:64]       - 完整的核心数据
     *   [nbt_size:4]          - NBT blob 大小 (0 表示无 NBT)
     *   [nbt_data:nbt_size]   - NBT 数据 (如果有)
     *   [container_size:4]    - 容器数据大小 (0 表示无容器)
     *   [container_data:size] - 容器数据 (如果有)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    size_t getSerializedSize(EntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 序列化到 buffer
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    size_t serialize(void* buffer, size_t bufferSize, EntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 从 buffer 反序列化
     * 注意：会分配新的池对象和 BlobStore 条目
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore BlobStore 引用（从 WorldContext 获取）
     */
    bool deserialize(const void* buffer, size_t bufferSize, EntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 重映射容器 ID (反序列化后调用)
     * 
     * @param registry EntityRegistry 引用（从 WorldContext 获取）
     */
    void remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping, EntityRegistry& registry) {
        if (idMapping.empty()) return;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            EntityCore* core = registry.get(handle);
            if (core && core->hasContainer()) {
                auto it = idMapping.find(core->container_page_id);
                if (it != idMapping.end()) {
                    core->container_page_id = it->second;
                }
            }
        }
    }
    
    // ========================================================================
    // 内存信息
    // ========================================================================
    
    size_t getMemoryUsage() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return sizeof(SectionEntityData) + handles_.capacity() * sizeof(uint32_t);
    }

private:
    // 句柄列表
    std::vector<uint32_t> handles_;
    
    // 标志位
    uint8_t flags_;
    
    // 线程安全
    mutable SpinLock mutex_;
};

} // namespace crust

#endif // CRUST_SECTION_ENTITY_DATA_H
