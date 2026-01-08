/**
 * SharedMemoryMarkProvider.h - 从共享内存读取 Section 标记
 * 
 * 实现 ISectionMarkProvider 接口，从 SharedDirtyTracker 读取脏标记数据
 */

#pragma once

#include "ISectionMarkProvider.h"
#include <sync/SharedDirtyTracker.h>
#include <memory>

namespace crust {
namespace gui {

/**
 * 共享内存标记提供者
 * 
 * 从 SharedDirtyTracker 读取 Section 脏标记数据
 */
class SharedMemoryMarkProvider : public ISectionMarkProvider {
public:
    SharedMemoryMarkProvider();
    ~SharedMemoryMarkProvider() override = default;
    
    /**
     * 设置 SharedDirtyTracker 实例
     * @param tracker 脏标记追踪器（通常来自共享内存）
     */
    void setTracker(sync::SharedDirtyTracker* tracker);
    
    /**
     * 获取追踪器实例
     */
    sync::SharedDirtyTracker* getTracker() const { return tracker_; }
    
    // ISectionMarkProvider 接口实现
    bool isAvailable() const override;
    uint64_t getSectionMarks(int sectionX, int sectionY, int sectionZ) const override;
    const std::vector<MarkTypeDefinition>& getMarkTypes() const override;
    
private:
    sync::SharedDirtyTracker* tracker_ = nullptr;
    std::vector<MarkTypeDefinition> markTypes_;
    
    void initMarkTypes();
};

} // namespace gui
} // namespace crust
