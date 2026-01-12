/**
 * DirtyTracker - Per-World 脏状态追踪器
 * 
 * 用于替代 GlobalDirtyTracker，提供 Per-World 隔离的脏状态追踪。
 * 内部使用 SharedDirtyTracker 实现，支持跨进程读取。
 * 
 * 追踪需要处理的 Section 状态：
 * - DirtyType: 使用 int64_t 坐标存储 (统一使用 Section 坐标 sx, sy, sz)
 *   - UNSAVED: 需要保存到磁盘
 *   - LIGHT_AFFECTED: 光照已更新
 *   - MESH_DIRTY: 网格需要重建
 */

#ifndef CRUST_DIRTY_TRACKER_H
#define CRUST_DIRTY_TRACKER_H

#include "sync/SharedDirtyTracker.h"
#include <cstdint>

namespace crust {

/**
 * 脏标记类型 (统一使用 Section 坐标: sx, sy, sz)
 */
enum class DirtyType : uint8_t {
    UNSAVED = 0,              // 需要保存到磁盘
    LIGHT_AFFECTED = 1,       // 光照已更新
    MESH_DIRTY = 2,           // 网格需要重建
    
    COUNT = 8                 // 与 SharedDirtyType 对齐
};

/**
 * Per-World 脏状态追踪器
 * 
 * 每个 World 拥有独立的 DirtyTracker 实例。
 * 内部使用 SharedDirtyTracker 实现，支持共享内存跨进程读取。
 */
class DirtyTracker {
public:
    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    DirtyTracker() = default;
    ~DirtyTracker() = default;
    
    // 禁止拷贝
    DirtyTracker(const DirtyTracker&) = delete;
    DirtyTracker& operator=(const DirtyTracker&) = delete;
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    /**
     * 获取所需的共享内存大小
     */
    static size_t getRequiredSize() {
        return sync::SharedDirtyTracker::getRequiredSize();
    }
    
    /**
     * 初始化追踪器 (主进程调用)
     * @param sharedMemory 共享内存基地址
     * @return 是否成功
     */
    bool initialize(void* sharedMemory);
    
    /**
     * 附加到已存在的共享内存 (GUI/调试进程调用)
     * @param sharedMemory 共享内存基地址
     * @param readOnly 是否只读
     * @return 是否成功
     */
    bool attach(void* sharedMemory, bool readOnly = true);
    
    /**
     * 分离共享内存
     */
    void detach();
    
    /**
     * 检查是否已初始化
     */
    bool isInitialized() const { return initialized_; }
    
    // ========================================================================
    // 坐标打包工具
    // ========================================================================
    
    static int64_t packSectionPos(int sx, int sy, int sz) {
        return sync::SharedDirtyTracker::packSectionPos(sx, sy, sz);
    }
    
    static void unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz) {
        sync::SharedDirtyTracker::unpackSectionPos(packed, sx, sy, sz);
    }
    
    // ========================================================================
    // 标记操作
    // ========================================================================
    
    /**
     * 标记 Section 为脏
     * @return true 如果是新标记 (之前未标记)
     */
    bool markDirty(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 标记 Section 为干净
     * @return true 如果之前是脏的
     */
    bool markClean(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 检查 Section 是否脏
     */
    bool isDirty(DirtyType type, int sx, int sy, int sz) const;
    
    /**
     * 获取指定类型的脏 Section 数量
     */
    uint32_t getDirtyCount(DirtyType type) const;
    
    /**
     * 清除指定类型的所有脏标记
     */
    void clearAll(DirtyType type);
    
    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /**
     * 批量标记为脏
     * @param positions 打包的坐标数组
     * @param count 坐标数量
     * @return 新标记的数量
     */
    int markDirtyBulk(DirtyType type, const int64_t* positions, int count);
    
    /**
     * 消费脏坐标（获取并清除）
     * @param outPositions 输出数组
     * @param maxCount 最大数量
     * @return 实际消费的数量
     */
    int consumeDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount);
    
    /**
     * 迭代脏 Section (用于保存等操作)
     * @param callback 回调函数 (sx, sy, sz) -> bool (返回 false 停止迭代)
     * @return 迭代的 Section 数量
     */
    template<typename Callback>
    size_t forEachDirty(DirtyType type, Callback&& callback) const;
    
    // ========================================================================
    // 内部访问 (用于调试)
    // ========================================================================
    
    sync::SharedDirtyTracker* getSharedTracker() { return &sharedTracker_; }
    const sync::SharedDirtyTracker* getSharedTracker() const { return &sharedTracker_; }

private:
    sync::SharedDirtyTracker sharedTracker_;
    bool initialized_ = false;
};

// ============================================================================
// 模板实现
// ============================================================================

template<typename Callback>
size_t DirtyTracker::forEachDirty(DirtyType type, Callback&& callback) const {
    return sharedTracker_.forEachDirty(
        static_cast<sync::SharedDirtyType>(type),
        std::forward<Callback>(callback)
    );
}

} // namespace crust

#endif // CRUST_DIRTY_TRACKER_H
