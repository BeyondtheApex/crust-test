/**
 * MemoryPool - 内存池分配器
 * 
 * 高效管理 Section 对象的分配与回收，支持:
 * - 对象池预分配
 * - COW (Copy-on-Write) 支持
 * - 内容去重 (Deduplication)
 * - 单例共享 (空气块等)
 */

#ifndef CRUST_MEMORY_POOL_H
#define CRUST_MEMORY_POOL_H

#include "crust_core.h"
#include "section/Section.h"
#include <vector>
#include <unordered_map>
#include <mutex>
#include <memory>

namespace crust {

/**
 * Section 内存池
 */
class SectionPool {
public:
    /**
     * 构造函数
     * @param preAllocate 预分配的 Section 数量
     */
    explicit SectionPool(size_t preAllocate = 64);
    ~SectionPool();
    
    // 禁止拷贝
    SectionPool(const SectionPool&) = delete;
    SectionPool& operator=(const SectionPool&) = delete;
    
    // ========================================================================
    // 分配与回收
    // ========================================================================
    
    /**
     * 分配一个新的 Section
     * @return 新 Section，已初始化为空气
     */
    Section* allocate();
    
    /**
     * 回收 Section 到池中
     * @param section 要回收的 Section
     */
    void release(Section* section);
    
    // ========================================================================
    // 单例 Section
    // ========================================================================
    
    /**
     * 获取全空气 Section 单例
     * 注意: 不要修改此 Section!
     */
    Section* getAirSection();
    
    /**
     * 检查是否为单例 Section
     */
    bool isSingleton(const Section* section) const;
    
    // ========================================================================
    // COW 支持
    // ========================================================================
    
    /**
     * 获取可写的 Section 副本
     * 如果 Section 是共享的，会创建副本
     * @param section 原 Section
     * @return 可写的 Section (可能是同一个或新副本)
     */
    Section* getWritable(Section* section);
    
    // ========================================================================
    // 内容去重
    // ========================================================================
    
    /**
     * 尝试去重 Section
     * 如果存在内容相同的 Section，返回已存在的
     * @param section 要去重的 Section
     * @return 去重后的 Section (可能是原 Section 或已存在的)
     */
    Section* deduplicate(Section* section);
    
    /**
     * 从去重表中移除
     */
    void removeFromDedup(Section* section);
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    /**
     * 获取池中空闲 Section 数量
     */
    size_t getFreeCount() const;
    
    /**
     * 获取总分配数量
     */
    size_t getTotalAllocated() const { return totalAllocated_; }
    
    /**
     * 获取去重节省的数量
     */
    size_t getDeduplicatedCount() const { return deduplicatedCount_; }
    
private:
    // 空闲列表
    std::vector<Section*> freeList_;
    
    // 去重表: hash -> Section*
    std::unordered_map<uint64_t, Section*> dedupTable_;
    
    // 单例 Section
    Section* airSection_;
    
    // 统计
    size_t totalAllocated_;
    size_t deduplicatedCount_;
    
    // 线程安全
    mutable std::mutex mutex_;
    
    // 创建新的 Section (内部使用)
    Section* createNew();
};

/**
 * 全局内存管理器
 * 
 * 管理所有世界的内存分配
 */
class MemoryManager {
public:
    static MemoryManager& getInstance();
    
    /**
     * 获取 Section 池
     */
    SectionPool& getSectionPool() { return sectionPool_; }
    
    /**
     * 获取内存使用统计
     */
    struct MemoryStats {
        size_t sectionsAllocated;
        size_t sectionsFree;
        size_t sectionsDeduped;
        size_t estimatedMemoryBytes;
    };
    
    MemoryStats getStats() const;
    
private:
    MemoryManager();
    ~MemoryManager();
    
    SectionPool sectionPool_;
};

} // namespace crust

#endif // CRUST_MEMORY_POOL_H
