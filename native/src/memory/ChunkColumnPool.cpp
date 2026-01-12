/**
 * ChunkColumnPool.cpp - ChunkColumn 对象池实现
 */

#include "memory/ChunkColumnPool.h"
#include "memory/SharedMemoryArena.h"

namespace crust {

// ============================================================================
// 构造函数 (Per-World 实例模式)
// ============================================================================

ChunkColumnPool::ChunkColumnPool(memory::SharedMemoryArena* sharedMemory, size_t arenaSize)
    : sharedMemory_(sharedMemory)
    , arenaSize_(arenaSize)
{
    // 设置 Per-World 共享内存
    pool_.setSharedMemory(sharedMemory_, memory::SharedPoolId::CHUNK_COLUMN_POOL);
}

ChunkColumnPool::~ChunkColumnPool() {
    pool_.cleanup();
}

} // namespace crust
