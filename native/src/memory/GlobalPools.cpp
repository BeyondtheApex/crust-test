/**
 * GlobalPools 实现
 */

#include "memory/GlobalPools.h"
#include "memory/Allocator.h"
#include "memory/SectionDataPool.h"
#include "memory/ChunkColumnPool.h"
#include "memory/SectionPool.h"
#include "memory/SharedMemoryArena.h"
#include "world/World.h"
#include <cstring>
#include <new>

namespace crust {

void GlobalPools::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (initialized_) {
        return; // 已初始化
    }
    
    // ========================================================================
    // 创建共享内存 Arena (512MB)
    // ========================================================================
    auto& sharedArena = memory::SharedMemoryArena::getInstance();
    if (!sharedArena.isInitialized()) {
        // 创建 512MB 共享内存用于所有池
        if (!sharedArena.create("Local\\crust_world_memory", 512 * 1024 * 1024)) {
            // 如果创建失败，回退到进程内存
            // 日志输出（可选）
        }
    }
    
    // ========================================================================
    // 启用所有池的共享内存模式
    // ========================================================================
    if (sharedArena.isInitialized()) {
        SectionPool::getInstance().setSharedMemoryMode(true);
        SectionDataPool::getInstance().setSharedMemoryMode(true);
        ChunkColumnPool::getInstance().setSharedMemoryMode(
            true, memory::SharedPoolId::CHUNK_COLUMN_POOL);
        
        // 初始化全局 RegionTable (共享内存中的 chunk 页表)
        initializeGlobalRegionTable();
    }
    
    // ========================================================================
    // 初始化对象池
    // ========================================================================
    SectionPool::getInstance().initialize();
    SectionDataPool::getInstance().initialize();
    ChunkColumnPool::getInstance().initialize();
    
    // 分配空气 Section (8KB, 全 0)
    empty_air_ = static_cast<uint16_t*>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!empty_air_) {
        throw std::bad_alloc();
    }
    std::memset(empty_air_, 0, SECTION_VOLUME * sizeof(uint16_t));
    
    // ========================================================================
    // 初始化 IPC 服务（但不启动线程，等待世界加载后启动）
    // ========================================================================
    if (!ipcService_.isInitialized()) {
        ipcService_.initialize("Local\\crust_ipc");
    }
    
    initialized_ = true;
}

void GlobalPools::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (!initialized_) {
        return;
    }
    
    // 关闭 IPC 服务
    ipcService_.shutdown();
    
    // 关闭全局 RegionTable
    shutdownGlobalRegionTable();
    
    // 释放固定池
    if (empty_air_) {
        memory::deallocate(empty_air_);
        empty_air_ = nullptr;
    }
    
    // 释放 uniform 缓存
    for (auto& pair : uniform_cache_) {
        memory::deallocate(pair.second);
    }
    uniform_cache_.clear();
    
    // 清理对象池
    SectionPool::getInstance().cleanup();
    SectionDataPool::getInstance().cleanup();
    ChunkColumnPool::getInstance().cleanup();
    
    // 关闭共享内存
    memory::SharedMemoryArena::getInstance().close();
    
    initialized_ = false;
}

const uint16_t* GlobalPools::getUniformBlock(uint16_t blockId) {
    // 特殊情况: 空气直接返回
    if (blockId == 0) {
        return empty_air_;
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 查找缓存
    auto it = uniform_cache_.find(blockId);
    if (it != uniform_cache_.end()) {
        return it->second;
    }
    
    // 首次访问,创建新的
    uint16_t* data = allocateUniform(blockId);
    uniform_cache_[blockId] = data;
    return data;
}

uint16_t* GlobalPools::allocateUniform(uint16_t blockId) {
    uint16_t* data = static_cast<uint16_t*>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!data) {
        throw std::bad_alloc();
    }
    
    // 填充
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        data[i] = blockId;
    }
    
    return data;
}

void GlobalPools::pruneUnusedCache() {
    // TODO: 实现引用计数,清理未使用的缓存
    // 目前简化版本不实现自动清理
}

// ============================================================================
// IPC 服务控制
// ============================================================================

bool GlobalPools::startIpcService() {
    if (!initialized_ || !ipcService_.isInitialized()) {
        return false;
    }
    return ipcService_.startService();
}

void GlobalPools::stopIpcService() {
    ipcService_.stopService();
}

void GlobalPools::setIpcActiveWorld(World* world) {
    ipcService_.setActiveWorld(world);
}

} // namespace crust
