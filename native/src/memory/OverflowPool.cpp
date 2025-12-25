/**
 * OverflowPool.cpp - 溢出存储分配池实现
 */

#include "memory/OverflowPool.h"
#include "memory/SectionTickData.h"
#include "memory/SectionEntityData.h"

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

// ============================================================================
// EntityIndex Overflow 辅助函数
// ============================================================================

OverflowVector<EntityIndex>* allocateEntityOverflow(size_t capacity) {
    return OverflowPool<EntityIndex>::instance().allocate(capacity);
}

void releaseEntityOverflow(OverflowVector<EntityIndex>* vec) {
    OverflowPool<EntityIndex>::instance().release(vec);
}

} // namespace crust
