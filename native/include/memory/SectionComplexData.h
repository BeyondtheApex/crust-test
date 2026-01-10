/**
 * SectionComplexData - Section 级别的方块实体句柄存储
 * 
 * 设计目标:
 * 1. 句柄存储 - 只存储 BlockEntityRegistry 的 32-bit 句柄
 * 2. 实际数据在 BlockEntityRegistry 池中
 * 3. Java-C++ 生命周期绑定
 * 
 * 原版对应:
 * - LevelChunk.blockEntities (Map<BlockPos, BlockEntity>)
 * - 按 Section 拆分存储
 */

#ifndef CRUST_SECTION_COMPLEX_DATA_H
#define CRUST_SECTION_COMPLEX_DATA_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <algorithm>
#include <unordered_map>
#include "Allocator.h"
#include "entity/BlockEntityRegistry.h"

namespace crust {

// 前向声明
class BlobStore;
class ContainerPagePool;

// ============================================================================
// 常量定义
// ============================================================================

/** 无效句柄 */
constexpr uint32_t INVALID_BLOCK_ENTITY_HANDLE = 0xFFFFFFFF;

// ============================================================================
// SectionComplexData - Section 的方块实体句柄容器
// ============================================================================

/**
 * Section 方块实体句柄管理器
 * 
 * 特性:
 * - 只存储句柄列表
 * - 实际数据在 BlockEntityRegistry 池中
 * - 线程安全 (SpinLock)
 */
class SectionComplexData {
public:
    SectionComplexData() : flags_(0) {}
    
    /**
     * 析构函数 - 注意：不自动释放资源
     * 
     * 调用者应在销毁前显式调用 clearAndRelease(blobStore, containerPool)
     * 释放 BlobStore 和 ContainerPagePool 中的资源。
     */
    ~SectionComplexData() = default;
    
    // 禁止拷贝
    SectionComplexData(const SectionComplexData&) = delete;
    SectionComplexData& operator=(const SectionComplexData&) = delete;
    
    // 允许移动
    SectionComplexData(SectionComplexData&& other) noexcept {
        std::lock_guard<SpinLock> lock(other.mutex_);
        handles_ = std::move(other.handles_);
        flags_ = other.flags_;
        other.flags_ = 0;
    }
    
    SectionComplexData& operator=(SectionComplexData&& other) noexcept {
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
     * 添加方块实体句柄
     * 
     * @param handle BlockEntityRegistry 的句柄
     * @return true=成功, false=已存在
     */
    bool addHandle(uint32_t handle) {
        if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        auto it = std::find(handles_.begin(), handles_.end(), handle);
        if (it != handles_.end()) {
            return false;
        }
        
        handles_.push_back(handle);
        return true;
    }
    
    /**
     * 移除方块实体句柄
     */
    bool removeHandle(uint32_t handle) {
        if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        auto it = std::find(handles_.begin(), handles_.end(), handle);
        if (it == handles_.end()) {
            return false;
        }
        
        *it = handles_.back();
        handles_.pop_back();
        return true;
    }
    
    /**
     * 检查句柄是否存在
     */
    bool hasHandle(uint32_t handle) const {
        if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
        
        std::lock_guard<SpinLock> lock(mutex_);
        return std::find(handles_.begin(), handles_.end(), handle) != handles_.end();
    }
    
    /**
     * 通过位置查找句柄
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t findByPosition(int32_t x, int32_t y, int32_t z, BlockEntityRegistry& registry) const {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            const BlockEntityCore* core = registry.get(handle);
            if (core && core->world_x == x && core->world_y == y && core->world_z == z) {
                return handle;
            }
        }
        return INVALID_BLOCK_ENTITY_HANDLE;
    }
    
    /**
     * 通过本地坐标查找句柄 (Section 内 0-15)
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t findByLocalPosition(uint8_t localX, uint8_t localY, uint8_t localZ, BlockEntityRegistry& registry) const {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            const BlockEntityCore* core = registry.get(handle);
            if (core && 
                core->getLocalX() == localX && 
                core->getLocalY() == localY && 
                core->getLocalZ() == localZ) {
                return handle;
            }
        }
        return INVALID_BLOCK_ENTITY_HANDLE;
    }
    
    // ========================================================================
    // 遍历
    // ========================================================================
    
    size_t getCount() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_.size();
    }
    
    bool isEmpty() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_.empty();
    }
    
    /**
     * 遍历所有方块实体 (回调方式)
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param callback 回调函数 (handle, BlockEntityCore*) → bool (返回 false 停止遍历)
     */
    template<typename Func>
    void forEach(BlockEntityRegistry& registry, Func&& callback) {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            BlockEntityCore* core = registry.get(handle);
            if (core) {
                if (!callback(handle, core)) {
                    break;
                }
            }
        }
    }
    
    /**
     * 遍历所有方块实体 (只读)
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    template<typename Func>
    void forEach(BlockEntityRegistry& registry, Func&& callback) const {
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            const BlockEntityCore* core = registry.get(handle);
            if (core) {
                if (!callback(handle, core)) {
                    break;
                }
            }
        }
    }
    
    std::vector<uint32_t> getHandles() const {
        std::lock_guard<SpinLock> lock(mutex_);
        return handles_;
    }
    
    // ========================================================================
    // Scratchpad API (用于 Java 零拷贝写入)
    // ========================================================================
    
    /**
     * 分配暂存区供 Java 直接写入 (使用 thread-local 存储)
     */
    static void* allocateScratchpad(uint32_t size);
    
    /**
     * 获取当前线程暂存区指针
     */
    static void* getScratchpadPtr();
    
    /**
     * 获取当前线程暂存区已用大小
     */
    static uint32_t getScratchpadUsed();
    
    /**
     * 提交暂存区数据为 BlockEntity
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于存储 NBT 数据
     */
    bool commitScratchpad(int localX, int localY, int localZ, uint32_t actualSize,
                          BlockEntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 放弃暂存区
     */
    static void discardScratchpad();
    
    // ========================================================================
    // BlockEntity 操作 (通过坐标查找)
    // ========================================================================
    
    /**
     * 设置方块实体 NBT 数据
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于存储 NBT 数据
     * @return 成功返回 handle，失败返回 INVALID_BLOCK_ENTITY_HANDLE
     */
    uint32_t setBlockEntity(int localX, int localY, int localZ, 
                            const void* nbtData, uint32_t nbtSize,
                            BlockEntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 获取方块实体 NBT 数据
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于读取 NBT 数据
     */
    const void* getBlockEntity(int localX, int localY, int localZ, 
                               uint32_t* outSize, BlockEntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 移除方块实体
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 释放 NBT 数据
     * @param containerPool 释放容器页
     */
    bool removeBlockEntity(int localX, int localY, int localZ,
                          BlockEntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool);
    
    /**
     * 检查方块实体是否存在
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    bool hasBlockEntity(int localX, int localY, int localZ, BlockEntityRegistry& registry) const {
        return findByLocalPosition(localX, localY, localZ, registry) != INVALID_BLOCK_ENTITY_HANDLE;
    }
    
    /**
     * 拷贝方块实体 NBT 数据到 buffer
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于读取 NBT 数据
     */
    bool copyBlockEntityNbt(int localX, int localY, int localZ,
                            uint8_t* outBuffer, uint32_t maxSize, 
                            uint32_t* outActualSize, BlockEntityRegistry& registry, BlobStore& blobStore) const;
    
    // ========================================================================
    // BlockEntity 操作 (通过 handle，O(1))
    // ========================================================================
    
    /**
     * 通过 handle 更新方块实体 NBT
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于存储 NBT 数据
     */
    bool updateBlockEntityByHandle(uint32_t handle, const void* nbtData, uint32_t nbtSize,
                                   BlockEntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 通过 handle 获取方块实体 NBT
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于读取 NBT 数据
     */
    const void* getBlockEntityNbtByHandle(uint32_t handle, uint32_t* outSize,
                                          BlockEntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 通过 handle 移除方块实体
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 释放 NBT 数据
     * @param containerPool 释放容器页
     */
    bool removeBlockEntityByHandle(uint32_t handle, BlockEntityRegistry& registry,
                                   BlobStore& blobStore, ContainerPagePool& containerPool);
    
    /**
     * 通过 handle 获取容器页 ID
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    uint32_t getBlockEntityContainerByHandle(uint32_t handle, BlockEntityRegistry& registry) const;
    
    /**
     * 通过 handle 设置容器页 ID
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    bool setBlockEntityContainerByHandle(uint32_t handle, uint32_t pageId, BlockEntityRegistry& registry);
    
    // ========================================================================
    // 清理
    // ========================================================================
    
    void clear() {
        std::lock_guard<SpinLock> lock(mutex_);
        handles_.clear();
    }
    
    /**
     * 清空并释放所有方块实体（包括 NBT blob 和容器）
     * 
     * 这是完整的清理方法，会：
     * 1. 释放每个方块实体的 NBT blob (BlobStore::release)
     * 2. 释放每个方块实体的容器页 (ContainerStorage::freePage)
     * 3. 释放池中的 BlockEntityCore 对象
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 释放 NBT 数据
     * @param containerPool 释放容器页
     * 
     * 注意：应在区块卸载、保存完成后调用
     */
    void clearAndRelease(BlockEntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool);
    
    // ========================================================================
    // 序列化 (完整数据: BlockEntityCore + NBT blob)
    // ========================================================================
    
    /**
     * 获取序列化大小
     * 
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于获取 NBT 大小
     * 
     * 格式:
     * [count:4]
     * 对于每个方块实体:
     *   [BlockEntityCore:32]  - 完整的核心数据
     *   [nbt_size:4]          - NBT blob 大小 (0 表示无 NBT)
     *   [nbt_data:nbt_size]   - NBT 数据 (如果有)
     */
    size_t getSerializedSize(BlockEntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 序列化到 buffer
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于读取 NBT 数据
     */
    size_t serialize(void* buffer, size_t bufferSize, BlockEntityRegistry& registry, BlobStore& blobStore) const;
    
    /**
     * 从 buffer 反序列化
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     * @param blobStore 用于存储 NBT 数据
     * 注意：会分配新的池对象和 BlobStore 条目
     */
    bool deserialize(const void* buffer, size_t bufferSize, BlockEntityRegistry& registry, BlobStore& blobStore);
    
    /**
     * 重映射容器 ID (反序列化后调用)
     * @param registry BlockEntityRegistry 引用（从 WorldContext 获取）
     */
    void remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping, BlockEntityRegistry& registry) {
        if (idMapping.empty()) return;
        
        std::lock_guard<SpinLock> lock(mutex_);
        
        for (uint32_t handle : handles_) {
            BlockEntityCore* core = registry.get(handle);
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
        return sizeof(SectionComplexData) + handles_.capacity() * sizeof(uint32_t);
    }

private:
    std::vector<uint32_t> handles_;
    uint8_t flags_;
    mutable SpinLock mutex_;
};

} // namespace crust

#endif // CRUST_SECTION_COMPLEX_DATA_H
