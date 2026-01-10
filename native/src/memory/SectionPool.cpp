/**
 * SectionPool.cpp - Section 对象池实现
 */

#include "memory/SectionPool.h"
#include "memory/SharedMemoryArena.h"

namespace crust {

// ============================================================================
// 构造函数 (Per-World 实例模式)
// ============================================================================

SectionPool::SectionPool(memory::SharedMemoryArena* sharedMemory, size_t arenaSize)
    : sharedMemory_(sharedMemory)
    , arenaSize_(arenaSize)
{
    // 设置 Per-World 共享内存
    pool_.setSharedMemory(sharedMemory_, memory::SharedPoolId::SECTION_POOL);
}

SectionPool::~SectionPool() {
    pool_.cleanup();
}

} // namespace crust
