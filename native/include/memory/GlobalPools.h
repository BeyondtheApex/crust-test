/**
 * GlobalPools - 全局共享内存池
 * 
 * 管理共享的只读数据,减少内存占用:
 * 1. 全空气 Section - 高空大量使用
 * 2. 全石头 Section - 地底大量使用
 * 3. Uniform Section 缓存 - 单一方块类型
 * 
 * SVDAG 指针别名技术的基础设施
 */

#ifndef CRUST_GLOBAL_POOLS_H
#define CRUST_GLOBAL_POOLS_H

#include "crust_core.h"
#include <unordered_map>
#include <cstdint>
#include <mutex>

namespace crust {

/**
 * 全局共享池管理器
 * 
 * 线程安全的单例模式
 */
class GlobalPools {
public:
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static GlobalPools& getInstance() {
        static GlobalPools instance;
        return instance;
    }
    
    // 禁止拷贝和赋值
    GlobalPools(const GlobalPools&) = delete;
    GlobalPools& operator=(const GlobalPools&) = delete;
    
    // ========================================================================
    // 共享数据访问
    // ========================================================================
    
    /**
     * 获取全空气 Section 数据
     * @return 指向 4096 个 0 (空气) 的只读数组
     */
    const uint16_t* getEmptyAir() const { return empty_air_; }
    
    /**
     * 获取全石头 Section 数据
     * @param stoneId 石头方块 ID (默认 1)
     * @return 指向 4096 个石头的只读数组
     */
    const uint16_t* getSolidStone(uint16_t stoneId = 1) const { 
        // TODO: 支持不同石头 ID
        return solid_stone_; 
    }
    
    /**
     * 获取或创建单一方块类型的共享数据
     * @param blockId 方块 ID
     * @return 指向 4096 个该方块的数组 (如果首次调用会创建)
     */
    const uint16_t* getUniformBlock(uint16_t blockId);
    
    // ========================================================================
    // 初始化与清理
    // ========================================================================
    
    /**
     * 初始化全局池 (在游戏启动时调用)
     */
    void initialize();
    
    /**
     * 清理全局池 (在游戏关闭时调用)
     */
    void cleanup();
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    /**
     * 获取 uniform cache 大小
     */
    size_t getUniformCacheSize() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return uniform_cache_.size();
    }
    
    /**
     * 清理未使用的 uniform 缓存
     */
    void pruneUnusedCache();
    
private:
    GlobalPools() 
        : empty_air_(nullptr)
        , solid_stone_(nullptr)
        , initialized_(false)
    {}
    
    ~GlobalPools() {
        cleanup();
    }
    
    // ========================================================================
    // 内部数据
    // ========================================================================
    
    /** 空气 Section (4096 × 2 bytes = 8KB) */
    uint16_t* empty_air_;
    
    /** 石头 Section (4096 × 2 bytes = 8KB) */
    uint16_t* solid_stone_;
    
    /** Uniform 方块缓存 (blockId -> 数据指针) */
    std::unordered_map<uint16_t, uint16_t*> uniform_cache_;
    
    /** 线程安全锁 */
    mutable std::mutex mutex_;
    
    /** 初始化标志 */
    bool initialized_;
    
    // ========================================================================
    // 内部辅助方法
    // ========================================================================
    
    /**
     * 分配一个单一方块类型的数组
     */
    uint16_t* allocateUniform(uint16_t blockId);
};

} // namespace crust

#endif // CRUST_GLOBAL_POOLS_H
