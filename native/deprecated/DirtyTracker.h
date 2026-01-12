/**
 * DirtyTracker - 脏区块追踪
 * 
 * 追踪需要同步到客户端的 Section 变化
 */

#ifndef CRUST_DIRTY_TRACKER_H
#define CRUST_DIRTY_TRACKER_H

#include "crust_core.h"
#include <unordered_set>
#include <vector>
#include <mutex>

namespace crust {

/**
 * 脏区块追踪器
 */
class DirtyTracker {
public:
    DirtyTracker() = default;
    ~DirtyTracker() = default;
    
    // ========================================================================
    // 标记操作
    // ========================================================================
    
    /**
     * 标记 Section 为脏
     */
    void markDirty(int sx, int sy, int sz);
    
    /**
     * 标记 Section 为脏（使用打包坐标）
     */
    void markDirty(int64_t sectionPos);
    
    /**
     * 标记 Section 为干净
     */
    void markClean(int sx, int sy, int sz);
    
    /**
     * 标记 Section 为干净（使用打包坐标）
     */
    void markClean(int64_t sectionPos);
    
    /**
     * 批量标记为干净
     */
    void markCleanBulk(const int64_t* positions, int count);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 检查是否为脏
     */
    bool isDirty(int sx, int sy, int sz) const;
    
    /**
     * 获取所有脏 Section
     * @return 脏 Section 位置列表
     */
    std::vector<int64_t> getDirtySections() const;
    
    /**
     * 获取并清空脏 Section 列表
     * @param outPositions 输出数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int consumeDirtySections(int64_t* outPositions, int maxCount);
    
    /**
     * 获取脏 Section 数量
     */
    size_t getDirtyCount() const;
    
    /**
     * 清空所有脏标记
     */
    void clearAll();
    
private:
    std::unordered_set<int64_t> dirtySections_;
    mutable std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_DIRTY_TRACKER_H
