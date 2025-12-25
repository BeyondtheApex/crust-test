/**
 * DirtyTracker 实现
 */

#include "sync/DirtyTracker.h"
#include <algorithm>

namespace crust {

void DirtyTracker::markDirty(int sx, int sy, int sz) {
    markDirty(packSectionPos(sx, sy, sz));
}

void DirtyTracker::markDirty(int64_t sectionPos) {
    std::lock_guard<std::mutex> lock(mutex_);
    dirtySections_.insert(sectionPos);
}

void DirtyTracker::markClean(int sx, int sy, int sz) {
    markClean(packSectionPos(sx, sy, sz));
}

void DirtyTracker::markClean(int64_t sectionPos) {
    std::lock_guard<std::mutex> lock(mutex_);
    dirtySections_.erase(sectionPos);
}

void DirtyTracker::markCleanBulk(const int64_t* positions, int count) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int i = 0; i < count; ++i) {
        dirtySections_.erase(positions[i]);
    }
}

bool DirtyTracker::isDirty(int sx, int sy, int sz) const {
    int64_t pos = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(mutex_);
    return dirtySections_.find(pos) != dirtySections_.end();
}

std::vector<int64_t> DirtyTracker::getDirtySections() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<int64_t>(dirtySections_.begin(), dirtySections_.end());
}

int DirtyTracker::consumeDirtySections(int64_t* outPositions, int maxCount) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    int count = 0;
    auto it = dirtySections_.begin();
    
    while (it != dirtySections_.end() && count < maxCount) {
        // 转换为 Minecraft 格式以便 Java 正确解析
        outPositions[count++] = convertToMinecraftFormat(*it);
        it = dirtySections_.erase(it);
    }
    
    return count;
}

size_t DirtyTracker::getDirtyCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dirtySections_.size();
}

void DirtyTracker::clearAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    dirtySections_.clear();
}

} // namespace crust
