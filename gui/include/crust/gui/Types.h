/**
 * Types.h - GUI 公共类型定义
 *
 * 插件和后端共用的数据结构
 */

#ifndef CRUST_GUI_TYPES_H
#define CRUST_GUI_TYPES_H

#include <cstdint>

namespace crust {
namespace gui {

// ============================================================================
// 基础信息结构
// ============================================================================

/**
 * 世界统计信息
 */
struct WorldStats {
    uint32_t loadedChunks;
    uint32_t loadedSections;
    uint64_t usedMemory;
    uint64_t totalPoolMemory;
    uint32_t worldId;
    bool isConnected;
};

/**
 * 内存池统计
 */
struct PoolStats {
    const char* name;
    uint64_t allocatedBytes;
    uint64_t usedBytes;
    uint32_t allocatedSlots;
    uint32_t usedSlots;
    uint32_t slotSize;
};

/**
 * Chunk 基本信息
 */
struct ChunkInfo {
    int32_t cx;
    int32_t cz;
    uint32_t handle;          // ChunkColumn 句柄
    uint32_t sectionMask;     // 哪些 section 有数据
    bool isLoaded;
};

/**
 * Section 基本信息
 */
struct SectionInfo {
    int32_t sx;
    int32_t sy;
    int32_t sz;
    uint32_t handle;          // Section 句柄
    uint32_t blockCount;      // 非空气方块数量
    uint32_t paletteSize;     // 调色板大小
    bool isLoaded;
};

// ============================================================================
// 常量定义
// ============================================================================

/** 无效句柄 */
constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_TYPES_H
