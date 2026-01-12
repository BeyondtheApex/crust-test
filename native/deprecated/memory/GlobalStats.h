/**
 * GlobalStats - 全局统计信息
 * 
 * 跟踪Section分配/释放,内存使用等
 */

#ifndef CRUST_GLOBAL_STATS_H
#define CRUST_GLOBAL_STATS_H

#include "crust_core.h"
#include "memory/SectionData.h"
#include <atomic>
#include <mutex>

namespace crust {

/**
 * 统计信息快照结构（用于一次性获取所有统计）
 */
struct CrustStats {
    // Section 计数
    int64_t sectionsTotal;          // 当前 Section 句柄总数
    int64_t sectionsEmpty;          // EMPTY 状态数量
    int64_t sectionsUniform;        // UNIFORM 状态数量
    int64_t sectionsLodOnly;        // LOD_ONLY 状态数量
    int64_t sectionsInflated;       // INFLATED 状态数量
    
    // SectionData 计数
    int64_t sectionDataAllocated;   // 当前分配的 SectionData 数量
    int64_t sectionDataCumulative;  // 累计分配次数
    int64_t sectionDataReleased;    // 累计释放次数
    
    // 操作统计
    int64_t totalInflates;          // inflate() 调用次数
    int64_t totalDeflates;          // deflate() 调用次数
    int64_t cowTriggers;            // CoW 触发次数
    
    // 内存统计（字节）
    int64_t memoryHandles;          // Section 句柄占用 (sectionsTotal * 32)
    int64_t memorySectionData;      // SectionData 占用 (sectionDataAllocated * 12480)
    int64_t memoryTotal;            // 总内存占用
    
    // World 统计
    int32_t worldCount;             // 当前 World 数量
};

/**
 * 全局统计信息管理器
 */
class GlobalStats {
public:
    static GlobalStats& getInstance();
    
    // 禁止拷贝
    GlobalStats(const GlobalStats&) = delete;
    GlobalStats& operator=(const GlobalStats&) = delete;
    
    // ========================================================================
    // Section 统计
    // ========================================================================
    
    /**
     * Section 分配计数
     */
    void onSectionAllocated();
    
    /**
     * Section 释放计数
     */
    void onSectionReleased();
    
    /**
     * 获取当前已分配的 Section 数量
     */
    int64_t getTotalSectionsAllocated() const;
    
    /**
     * 获取累计分配的 Section 数量
     */
    int64_t getCumulativeSectionsAllocated() const;
    
    /**
     * 获取累计释放的 Section 数量
     */
    int64_t getCumulativeSectionsReleased() const;
    
    // ========================================================================
    // SectionData 统计
    // ========================================================================
    
    /**
     * SectionData 分配计数
     */
    void onSectionDataAllocated();
    
    /**
     * SectionData 释放计数
     */
    void onSectionDataReleased();
    
    /**
     * 获取当前已分配的 SectionData 数量
     */
    int64_t getCurrentSectionDataCount() const;
    
    // ========================================================================
    // inflate/deflate 统计
    // ========================================================================
    
    /**
     * Section inflate 计数
     */
    void onSectionInflated();
    
    /**
     * Section deflate 计数
     */
    void onSectionDeflated();
    
    /**
     * CoW 触发计数（写入时自动 inflate）
     */
    void onCowTriggered();
    
    /**
     * 获取 inflate 次数
     */
    int64_t getTotalInflates() const;
    
    /**
     * 获取 deflate 次数
     */
    int64_t getTotalDeflates() const;
    
    /**
     * 获取 CoW 触发次数
     */
    int64_t getTotalCowTriggers() const;
    
    // ========================================================================
    // 状态统计
    // ========================================================================
    
    /**
     * 状态变更通知
     */
    void onStateChange(SectionState oldState, SectionState newState);
    
    /**
     * 新建 Section 时初始化状态计数
     */
    void onSectionCreated(SectionState initialState);
    
    /**
     * Section 销毁时减少状态计数
     */
    void onSectionDestroyed(SectionState finalState);
    
    /**
     * 获取各状态的 Section 数量
     */
    int64_t getSectionsByState(SectionState state) const;
    
    // ========================================================================
    // 快照获取
    // ========================================================================
    
    /**
     * 获取统计信息快照（一次性获取所有统计）
     * 避免多次原子读取的开销
     */
    CrustStats getSnapshot() const;
    
    // ========================================================================
    // 重置
    // ========================================================================
    
    /**
     * 重置所有统计信息
     */
    void reset();
    
private:
    GlobalStats();
    ~GlobalStats() = default;
    
    // Section 分配统计
    std::atomic<int64_t> currentSections_;     // 当前存活的 Section 数量
    std::atomic<int64_t> cumulativeAllocated_; // 累计分配次数
    std::atomic<int64_t> cumulativeReleased_;  // 累计释放次数
    
    // SectionData 分配统计
    std::atomic<int64_t> currentSectionData_;  // 当前存活的 SectionData 数量
    std::atomic<int64_t> sectionDataCumulative_; // 累计分配次数
    std::atomic<int64_t> sectionDataReleased_;   // 累计释放次数
    
    // inflate/deflate 统计
    std::atomic<int64_t> totalInflates_;
    std::atomic<int64_t> totalDeflates_;
    std::atomic<int64_t> totalCowTriggers_;
    
    // 各状态的 Section 计数
    std::atomic<int64_t> stateEmpty_;
    std::atomic<int64_t> stateUniform_;
    std::atomic<int64_t> stateLodOnly_;
    std::atomic<int64_t> stateInflated_;
};

} // namespace crust

#endif // CRUST_GLOBAL_STATS_H
