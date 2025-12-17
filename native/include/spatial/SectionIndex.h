/**
 * SectionIndex - 稀疏空间索引
 * 
 * 使用哈希表索引 Section，支持无限高度。
 * 坐标打包为 64 位整数作为键。
 */

#ifndef CRUST_SECTION_INDEX_H
#define CRUST_SECTION_INDEX_H

#include "crust_core.h"
#include "section/Section.h"
#include "memory/MemoryPool.h"
#include <unordered_map>
#include <mutex>
#include <functional>
#include <vector>

namespace crust {

/**
 * Section 空间索引
 */
class SectionIndex {
public:
    SectionIndex();
    explicit SectionIndex(SectionPool* pool);
    ~SectionIndex();
    
    // 禁止拷贝
    SectionIndex(const SectionIndex&) = delete;
    SectionIndex& operator=(const SectionIndex&) = delete;
    
    // ========================================================================
    // 基本操作
    // ========================================================================
    
    /**
     * 获取指定位置的 Section
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return Section 指针，不存在返回 nullptr
     */
    Section* get(int sx, int sy, int sz) const;
    
    /**
     * 获取或创建 Section
     * @return 现有或新创建的 Section
     */
    Section* getOrCreate(int sx, int sy, int sz);
    
    /**
     * 设置 Section
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param section 要设置的 Section (会增加引用计数)
     */
    void set(int sx, int sy, int sz, Section* section);
    
    /**
     * 移除 Section
     * @return 被移除的 Section (已减少引用计数)
     */
    Section* remove(int sx, int sy, int sz);
    
    /**
     * 检查是否存在
     */
    bool contains(int sx, int sy, int sz) const;
    
    // ========================================================================
    // 方块操作（便捷接口）
    // ========================================================================
    
    /**
     * 获取方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @return BlockState ID
     */
    uint16_t getBlock(int x, int y, int z) const;
    
    /**
     * 设置方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @param blockId BlockState ID
     */
    void setBlock(int x, int y, int z, uint16_t blockId);
    
    // ========================================================================
    // 遍历
    // ========================================================================
    
    /**
     * 遍历所有 Section
     * @param callback 回调函数 (sectionPos, section)
     */
    void forEach(const std::function<void(int64_t, Section*)>& callback) const;
    
    /**
     * 遍历指定范围内的 Section
     */
    void forEachInRange(int minSx, int minSy, int minSz,
                        int maxSx, int maxSy, int maxSz,
                        const std::function<void(int, int, int, Section*)>& callback) const;
    
    /**
     * 获取所有 Section 位置
     */
    std::vector<int64_t> getAllPositions() const;
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    /**
     * 获取 Section 数量
     */
    size_t size() const;
    
    /**
     * 检查是否为空
     */
    bool empty() const;
    
    /**
     * 清空所有 Section
     */
    void clear();
    
    // ========================================================================
    // 静态工具方法
    // ========================================================================
    
    /**
     * 世界坐标转 Section 坐标
     */
    static void worldToSection(int x, int y, int z, int& sx, int& sy, int& sz);
    
    /**
     * 世界坐标转局部坐标
     */
    static void worldToLocal(int x, int y, int z, int& lx, int& ly, int& lz);
    
private:
    // Section 存储: packedPos -> Section*
    std::unordered_map<int64_t, Section*> sections_;
    
    // 内存池
    SectionPool* pool_;
    bool ownsPool_;
    
    // 线程安全
    mutable std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_SECTION_INDEX_H
