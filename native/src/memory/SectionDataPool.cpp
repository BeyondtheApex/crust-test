/**
 * SectionDataPool.cpp - SectionData 对象池实现
 */

#include "memory/SectionDataPool.h"
#include "memory/SharedMemoryArena.h"

namespace crust {

// ============================================================================
// 构造函数 (Per-World 实例模式)
// ============================================================================

SectionDataPool::SectionDataPool(memory::SharedMemoryArena* sharedMemory, size_t arenaSize)
    : sharedMemory_(sharedMemory)
    , arenaSize_(arenaSize)
{
    // 设置 Per-World 共享内存
    pool_.setSharedMemory(sharedMemory_, memory::SharedPoolId::SECTION_DATA_POOL);
}

SectionDataPool::~SectionDataPool() {
    pool_.cleanup();
}

} // namespace crust
