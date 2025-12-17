/**
 * Crust API - FFM 导出接口声明
 * 
 * 这些是给 Java 通过 FFM 调用的 C 接口
 */

#ifndef CRUST_API_H
#define CRUST_API_H

#include "crust_core.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 世界管理
// ============================================================================

CRUST_API void* crust_createWorld(int worldId, int isClient);
CRUST_API void crust_destroyWorld(int worldId);
CRUST_API void crust_destroyAllWorlds();
CRUST_API void* crust_getWorld(int worldId);
CRUST_API int crust_getWorldCount();

// ============================================================================
// 方块操作
// ============================================================================

CRUST_API uint16_t crust_getBlock(int worldId, int x, int y, int z);
CRUST_API void crust_setBlock(int worldId, int x, int y, int z, uint16_t blockId);
CRUST_API void crust_getBlocksBulk(int worldId, int64_t* positions, int count, uint16_t* outBlocks);
CRUST_API void crust_setBlocksBulk(int worldId, int64_t* positions, uint16_t* blockIds, int count);

// ============================================================================
// Section 管理
// ============================================================================

CRUST_API void* crust_getSectionPtr(int worldId, int sx, int sy, int sz);
CRUST_API void crust_loadSection(int worldId, int sx, int sy, int sz);
CRUST_API void crust_unloadSection(int worldId, int sx, int sy, int sz);
CRUST_API int crust_hasSection(int worldId, int sx, int sy, int sz);
CRUST_API int crust_getSectionCount(int worldId);
CRUST_API void crust_fillSection(int worldId, int sx, int sy, int sz, uint16_t blockId);

// Section 计数器访问（FFM 直接内存访问优化）
CRUST_API void* crust_getSectionObject(int worldId, int sx, int sy, int sz);
CRUST_API uint16_t crust_getSectionNonEmptyCount(int worldId, int sx, int sy, int sz);
CRUST_API uint16_t crust_getSectionTickingCount(int worldId, int sx, int sy, int sz);
CRUST_API uint16_t crust_getSectionFluidCount(int worldId, int sx, int sy, int sz);

// ============================================================================
// Section Handle 管理 (安全指针替代)
// ============================================================================

/**
 * 获取 Section 的句柄
 * @param worldId 世界 ID
 * @param sx Section X 坐标
 * @param sy Section Y 坐标
 * @param sz Section Z 坐标
 * @return Section 句柄，失败返回 -1
 */
CRUST_API int crust_getSectionHandle(int worldId, int sx, int sy, int sz);

/**
 * 检查句柄是否有效
 * @param handle Section 句柄
 * @return 1 = 有效，0 = 无效
 */
CRUST_API int crust_isHandleValid(int handle);

/**
 * 通过句柄读取方块
 * @param handle Section 句柄
 * @param x 局部 X (0-15)
 * @param y 局部 Y (0-15)
 * @param z 局部 Z (0-15)
 * @return BlockState ID
 */
CRUST_API uint16_t crust_getBlockByHandle(int handle, int x, int y, int z);

/**
 * 通过句柄写入方块
 * @param handle Section 句柄
 * @param x 局部 X (0-15)
 * @param y 局部 Y (0-15)
 * @param z 局部 Z (0-15)
 * @param blockId BlockState ID
 */
CRUST_API void crust_setBlockByHandle(int handle, int x, int y, int z, uint16_t blockId);

/**
 * 释放句柄
 * @param handle Section 句柄
 */
CRUST_API void crust_releaseHandle(int handle);

// ============================================================================
// Section 数据打包 (用于 Java PalettedContainer 同步)
// ============================================================================

/**
 * 打包后的 Section 数据结构
 * 用于一次性同步到 Java 的 PalettedContainer
 */
typedef struct {
    uint16_t* paletteIds;      // 调色盘中的 BlockState ID 数组
    int paletteSize;           // 调色盘大小 (唯一方块数)
    int bitsPerEntry;          // 每个条目的位数
    int64_t* packedData;       // 压缩后的方块数据 (long 数组)
    int packedDataLength;      // packedData 数组长度
} CrustPackedSection;

/**
 * 打包 Section 数据
 * @param handle Section 句柄
 * @param outPacked 输出的打包数据
 * @return 1 = 成功，0 = 失败
 */
CRUST_API int crust_packSection(int handle, CrustPackedSection* outPacked);

/**
 * 释放打包数据
 * @param packed 打包数据指针
 */
CRUST_API void crust_freePackedSection(CrustPackedSection* packed);

/**
 * 批量读取 Section 原始数据
 * @param handle Section 句柄
 * @param outData 输出缓冲区 (4096 个 uint16_t)
 * @return 1 = 成功，0 = 失败
 */
CRUST_API int crust_getRawSectionData(int handle, uint16_t* outData);

// ============================================================================
// 高度图
// ============================================================================

CRUST_API int crust_getHeight(int worldId, int x, int z, int type);

// ============================================================================
// 同步 (服务端)
// ============================================================================

CRUST_API int crust_getDirtySections(int worldId, int64_t* outPositions, int maxCount);
CRUST_API void crust_markSectionClean(int worldId, int sx, int sy, int sz);
CRUST_API void crust_markSectionDirty(int worldId, int sx, int sy, int sz);

// ============================================================================
// 内存统计
// ============================================================================

CRUST_API int64_t crust_getMemoryUsage(int worldId);
CRUST_API int64_t crust_getTotalSectionsAllocated();
CRUST_API int64_t crust_getSectionsFree();

// ============================================================================
// 版本信息
// ============================================================================

CRUST_API int crust_getVersion();
CRUST_API const char* crust_getVersionString();

// ============================================================================
// 生成器管理
// ============================================================================

/**
 * 为世界设置超平坦生成器
 * @param worldId 世界 ID
 * @param layerBlockIds 每层的方块 ID 数组（从下到上）
 * @param layerHeights 每层的厚度数组
 * @param layerCount 层数
 * @param baseY 生成起始 Y 坐标
 * @return 成功返回 1，失败返回 0
 */
CRUST_API int crust_setFlatGenerator(int worldId, uint16_t* layerBlockIds, 
                                     int* layerHeights, int layerCount, int baseY);

/**
 * 生成 Section
 * @param worldId 世界 ID
 * @param chunkX 区块 X 坐标
 * @param chunkZ 区块 Z 坐标
 * @param sectionY Section Y 索引
 * @param seed 世界种子
 * @return 生成的方块数量，失败返回 -1
 */
CRUST_API int crust_generateSection(int worldId, int chunkX, int chunkZ, 
                                    int sectionY, int64_t seed);

/**
 * 生成整个区块的所有 Section
 * @param worldId 世界 ID
 * @param chunkX 区块 X 坐标
 * @param chunkZ 区块 Z 坐标
 * @param seed 世界种子
 * @param minSectionY 最小 Section Y
 * @param maxSectionY 最大 Section Y
 * @return 生成的方块数量，失败返回 -1
 */
CRUST_API int crust_generateChunk(int worldId, int chunkX, int chunkZ, 
                                  int64_t seed, int minSectionY, int maxSectionY);

/**
 * 移除世界的生成器
 */
CRUST_API void crust_removeGenerator(int worldId);

#ifdef __cplusplus
}
#endif

#endif // CRUST_API_H
