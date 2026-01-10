/**
 * DirtyTracker.cpp - Per-World 脏状态追踪器实现
 */

#include "sync/DirtyTracker.h"

namespace crust {

// ============================================================================
// 初始化
// ============================================================================

bool DirtyTracker::initialize(void* sharedMemory) {
    if (!sharedMemory) return false;
    
    bool result = sharedTracker_.initialize(sharedMemory);
    if (result) {
        initialized_ = true;
    }
    return result;
}

bool DirtyTracker::attach(void* sharedMemory, bool readOnly) {
    if (!sharedMemory) return false;
    
    bool result = sharedTracker_.attach(sharedMemory, readOnly);
    if (result) {
        initialized_ = true;
    }
    return result;
}

void DirtyTracker::detach() {
    sharedTracker_.detach();
    initialized_ = false;
}

// ============================================================================
// 标记操作
// ============================================================================

bool DirtyTracker::markDirty(DirtyType type, int sx, int sy, int sz) {
    if (!initialized_) return false;
    return sharedTracker_.markDirty(
        static_cast<sync::SharedDirtyType>(type), sx, sy, sz
    );
}

bool DirtyTracker::markClean(DirtyType type, int sx, int sy, int sz) {
    if (!initialized_) return false;
    // 先检查是否脏，再清除
    bool wasDirty = sharedTracker_.isDirty(
        static_cast<sync::SharedDirtyType>(type), sx, sy, sz
    );
    if (wasDirty) {
        sharedTracker_.markClean(
            static_cast<sync::SharedDirtyType>(type), sx, sy, sz
        );
    }
    return wasDirty;
}

bool DirtyTracker::isDirty(DirtyType type, int sx, int sy, int sz) const {
    if (!initialized_) return false;
    return sharedTracker_.isDirty(
        static_cast<sync::SharedDirtyType>(type), sx, sy, sz
    );
}

uint32_t DirtyTracker::getDirtyCount(DirtyType type) const {
    if (!initialized_) return 0;
    return sharedTracker_.getDirtyCount(static_cast<sync::SharedDirtyType>(type));
}

void DirtyTracker::clearAll(DirtyType type) {
    if (!initialized_) return;
    sharedTracker_.clearType(static_cast<sync::SharedDirtyType>(type));
}

// ============================================================================
// 批量操作
// ============================================================================

int DirtyTracker::markDirtyBulk(DirtyType type, const int64_t* positions, int count) {
    if (!initialized_) return 0;
    return sharedTracker_.markDirtyBulk(
        static_cast<sync::SharedDirtyType>(type), positions, count
    );
}

int DirtyTracker::consumeDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) {
    if (!initialized_ || !outPositions || maxCount <= 0) return 0;
    
    int count = 0;
    
    // 使用 forEachDirty 遍历并收集坐标
    sharedTracker_.forEachDirty(
        static_cast<sync::SharedDirtyType>(type),
        [&](int sx, int sy, int sz) -> bool {
            if (count >= maxCount) return false;  // 停止迭代
            outPositions[count++] = packSectionPos(sx, sy, sz);
            return true;  // 继续迭代
        }
    );
    
    // 清除已消费的脏标记
    if (count > 0) {
        // 逐个清除已收集的坐标
        for (int i = 0; i < count; ++i) {
            int sx, sy, sz;
            unpackSectionPos(outPositions[i], sx, sy, sz);
            sharedTracker_.markClean(
                static_cast<sync::SharedDirtyType>(type), sx, sy, sz
            );
        }
    }
    
    return count;
}

} // namespace crust
