/**
 * SharedMemoryMarkProvider.cpp - 共享内存标记提供者实现
 */

#include <crust/gui/map/SharedMemoryMarkProvider.h>

namespace crust {
namespace gui {

SharedMemoryMarkProvider::SharedMemoryMarkProvider() {
    initMarkTypes();
}

void SharedMemoryMarkProvider::initMarkTypes() {
    using sync::SharedDirtyType;
    
    // 映射 SharedDirtyType 到 UI 显示定义
    // MarkTypeDefinition(id, name, symbol, color, enabled)
    markTypes_ = {
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::UNSAVED),
            "Unsaved", "U",
            ImVec4(1.0f, 0.4f, 0.4f, 1.0f), true  // 红色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::LIGHT_AFFECTED),
            "Light Affected", "L",
            ImVec4(1.0f, 1.0f, 0.4f, 1.0f), true  // 黄色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::MESH_DIRTY),
            "Mesh Dirty", "M",
            ImVec4(0.4f, 0.8f, 1.0f, 1.0f), true  // 蓝色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::NEEDS_REBUILD),
            "Needs Rebuild", "R",
            ImVec4(1.0f, 0.6f, 0.2f, 1.0f), true  // 橙色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::PENDING_GENERATION),
            "Pending Gen", "G",
            ImVec4(0.8f, 0.4f, 1.0f, 1.0f), true  // 紫色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::GENERATING),
            "Generating", "g",
            ImVec4(0.4f, 1.0f, 0.8f, 1.0f), true  // 青色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::USER_MARK_1),
            "User Mark 1", "1",
            ImVec4(0.9f, 0.9f, 0.9f, 1.0f), false  // 白色
        ),
        MarkTypeDefinition(
            static_cast<int>(SharedDirtyType::USER_MARK_2),
            "User Mark 2", "2",
            ImVec4(0.6f, 0.6f, 0.6f, 1.0f), false  // 灰色
        )
    };
}

void SharedMemoryMarkProvider::setTracker(sync::SharedDirtyTracker* tracker) {
    tracker_ = tracker;
}

bool SharedMemoryMarkProvider::isAvailable() const {
    return tracker_ != nullptr && tracker_->isInitialized();
}

uint64_t SharedMemoryMarkProvider::getSectionMarks(int sectionX, 
                                                    int sectionY, 
                                                    int sectionZ) const {
    if (!isAvailable()) return 0;
    
    uint64_t result = 0;
    
    // 检查每种标记类型
    for (const auto& type : markTypes_) {
        auto dirtyType = static_cast<sync::SharedDirtyType>(type.id);
        if (tracker_->isDirty(dirtyType, sectionX, sectionY, sectionZ)) {
            result |= (1ULL << type.id);
        }
    }
    
    return result;
}

const std::vector<MarkTypeDefinition>& SharedMemoryMarkProvider::getMarkTypes() const {
    return markTypes_;
}

} // namespace gui
} // namespace crust
