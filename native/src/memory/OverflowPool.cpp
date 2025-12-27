/**
 * OverflowPool.cpp - 溢出存储分配池实现
 */

#include "memory/OverflowPool.h"
#include "memory/SectionTickData.h"

namespace crust {

// ============================================================================
// TickEntry Overflow 辅助函数
// ============================================================================

OverflowVector<TickEntry>* allocateTickOverflow(size_t capacity) {
    return OverflowPool<TickEntry>::instance().allocate(capacity);
}

void releaseTickOverflow(OverflowVector<TickEntry>* vec) {
    OverflowPool<TickEntry>::instance().release(vec);
}

// EntityIndex Overflow 已弃用 - 实体现在使用 EntityRegistry 池

} // namespace crust
