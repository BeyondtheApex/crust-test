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
// Section 管理 - 双层架构
// ============================================================================

/**
 * 获取 Section 对象指针（轻量句柄，32 字节）
 * 快速路径：先读 LODHeader，按需读取 data_
 */
CRUST_API void* crust_getSection(int worldId, int sx, int sy, int sz);

/**
 * 获取 SectionData 指针（完整数据，12KB）
 * 慢速路径：自动 inflate，返回完整结构
 */
CRUST_API void* crust_getSectionData(int worldId, int sx, int sy, int sz);

/** [旧 API 兼容] 等同于 crust_getSectionData */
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
// 增强统计 API
// ============================================================================

/**
 * 统计信息结构（供 FFM 直接访问）
 * 布局与 C++ CrustStats 结构一致
 */
#pragma pack(push, 8)
typedef struct {
    // Section 计数
    int64_t sectionsTotal;          // 当前 Section 句柄总数
    int64_t sectionsEmpty;          // EMPTY 状态数量
    int64_t sectionsUniform;        // UNIFORM 状态数量
    int64_t sectionsLodOnly;        // LOD_ONLY 状态数量
    int64_t sectionsInflated;       // INFLATED 状态数量
    
    // SectionData 计数
    int64_t sectionDataAllocated;   // 当前分配的 SectionData 数量
    int64_t sectionDataCumulative;  // 累计分配次数
    int64_t sectionDataReleased;    // 累计释放次数
    
    // 操作统计
    int64_t totalInflates;          // inflate() 调用次数
    int64_t totalDeflates;          // deflate() 调用次数
    int64_t cowTriggers;            // CoW 触发次数
    
    // 内存统计（字节）
    int64_t memoryHandles;          // Section 句柄占用
    int64_t memorySectionData;      // SectionData 占用
    int64_t memoryTotal;            // 总内存占用
    
    // World 统计
    int32_t worldCount;             // 当前 World 数量
    int32_t padding;                // 对齐填充
} CrustStatsFFM;
#pragma pack(pop)

/**
 * 获取完整统计信息快照
 * @param outStats 输出统计结构指针
 */
CRUST_API void crust_getStats(CrustStatsFFM* outStats);

/**
 * 获取各状态的 Section 数量
 * @param state 状态 (0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED)
 * @return 该状态的 Section 数量
 */
CRUST_API int64_t crust_getSectionsByState(int state);

/**
 * 获取当前 SectionData 分配数量
 */
CRUST_API int64_t crust_getSectionDataCount();

/**
 * 获取 inflate 次数
 */
CRUST_API int64_t crust_getInflateCount();

/**
 * 获取 deflate 次数
 */
CRUST_API int64_t crust_getDeflateCount();

/**
 * 获取 CoW 触发次数
 */
CRUST_API int64_t crust_getCowCount();

/**
 * 重置所有统计信息
 */
CRUST_API void crust_resetStats();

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

// ============================================================================
// 方块属性注册 (BlockStateRegistry)
// ============================================================================

/**
 * 初始化方块状态注册表
 * @param maxStateId 最大方块状态 ID（通常约 26000+）
 */
CRUST_API void crust_initBlockStateRegistry(int maxStateId);

/**
 * 设置方块状态属性标志
 * @param stateId 方块状态 ID
 * @param flags 属性位掩码:
 *              0x01 = IsEmpty (空气)
 *              0x02 = IsRandomlyTicking (需要随机刻)
 *              0x04 = HasFluid (包含流体)
 *              0x08 = IsTransparent (透明)
 */
CRUST_API void crust_setBlockFlags(uint16_t stateId, uint8_t flags);

/**
 * 批量设置方块状态属性（性能优化）
 * @param stateIds 方块状态 ID 数组
 * @param flags 对应的属性标志数组
 * @param count 数组长度
 */
CRUST_API void crust_setBlockFlagsBulk(uint16_t* stateIds, uint8_t* flags, int count);

// ============================================================================
// Section 计数器增量更新 (性能优化)
// ============================================================================

/**
 * 增量更新 Section 计数器
 * 当方块从 oldId 变为 newId 时，根据属性变化更新计数器
 * 比完整的 setBlock 更轻量，适合 Java 侧已经写入内存后调用
 * 
 * @param handle Section 句柄
 * @param oldId 旧方块状态 ID
 * @param newId 新方块状态 ID
 */
CRUST_API void crust_updateCountersIncremental(int handle, uint16_t oldId, uint16_t newId);

// ============================================================================
// SectionData 分配 (对齐内存)
// ============================================================================

/**
 * 分配一个 64 字节对齐的 SectionData
 * @return 指向 SectionData 的指针，失败返回 nullptr
 */
CRUST_API void* crust_allocSection();

/**
 * 释放 SectionData
 * @param section SectionData 指针
 */
CRUST_API void crust_freeSection(void* section);

/**
 * 分配并初始化为空 Section
 * @return 指向 SectionData 的指针
 */
CRUST_API void* crust_allocSectionEmpty();

/**
 * 获取 SectionData 中的方块数据指针
 * @param section SectionData 指针
 * @return 指向 blocks[4096] 数组的指针
 */
CRUST_API uint16_t* crust_getSectionBlocks(void* section);

/**
 * 获取 SectionData 中的方块光照指针
 * @param section SectionData 指针
 * @return 指向 block_light[2048] 数组的指针
 */
CRUST_API uint8_t* crust_getSectionBlockLight(void* section);

/**
 * 获取 SectionData 中的天空光照指针
 * @param section SectionData 指针
 * @return 指向 sky_light[2048] 数组的指针
 */
CRUST_API uint8_t* crust_getSectionSkyLight(void* section);

/**
 * 获取 SectionData 头部偏移量常量
 */
CRUST_API int crust_getSectionHeaderSize();
CRUST_API int crust_getSectionBlockDataOffset();
CRUST_API int crust_getSectionBlockLightOffset();
CRUST_API int crust_getSectionSkyLightOffset();
CRUST_API int crust_getSectionTotalSize();

// ============================================================================
// GlobalComplexDataStore 操作
// ============================================================================

/**
 * 分配一个复杂数据条目
 * @param type 数据类型 (1=BlockEntity, 2=EntityList, 3=PendingTicks)
 * @return 条目 ID，失败返回 0xFFFFFFFF
 */
CRUST_API uint32_t crust_allocComplexData(uint8_t type);

/**
 * 释放复杂数据条目
 * @param id 条目 ID
 */
CRUST_API void crust_freeComplexData(uint32_t id);

/**
 * 设置 Section 的 complex_id
 * @param section SectionData 指针
 * @param complexId 复杂数据 ID
 */
CRUST_API void crust_setSectionComplexId(void* section, uint32_t complexId);

/**
 * 获取 Section 的 complex_id
 * @param section SectionData 指针
 * @return 复杂数据 ID，无效返回 0xFFFFFFFF
 */
CRUST_API uint32_t crust_getSectionComplexId(void* section);

// ============================================================================
// 乐观并发控制
// ============================================================================

/**
 * 开始写入 Section（版本号变为奇数）
 * @param section SectionData 指针
 */
CRUST_API void crust_sectionBeginWrite(void* section);

/**
 * 结束写入 Section（版本号变为偶数）
 * @param section SectionData 指针
 */
CRUST_API void crust_sectionEndWrite(void* section);

/**
 * 获取 Section 版本号
 * @param section SectionData 指针
 * @return 版本号（奇数=正在写入，偶数=稳定）
 */
CRUST_API uint32_t crust_getSectionVersion(void* section);

/**
 * 获取版本号偏移量（供 Java FFM 直接访问）
 */
CRUST_API int crust_getSectionVersionOffset();

// ============================================================================
// Biome 访问
// ============================================================================

/**
 * 设置 Section 的主导 biome
 * @param section SectionData 指针
 * @param biomeId biome ID
 */
CRUST_API void crust_setSectionDominantBiome(void* section, uint16_t biomeId);

/**
 * 获取 Section 的主导 biome
 * @param section SectionData 指针
 * @return biome ID
 */
CRUST_API uint16_t crust_getSectionDominantBiome(void* section);

/**
 * 设置 Section 的 biome 调色板大小
 * @param section SectionData 指针
 * @param size 调色板大小（1=单一biome，可直接读dominant）
 */
CRUST_API void crust_setSectionBiomePaletteSize(void* section, uint16_t size);

/**
 * 获取 Biome 偏移量（供 Java FFM 直接访问）
 */
CRUST_API int crust_getSectionDominantBiomeOffset();

#ifdef __cplusplus
}
#endif

#endif // CRUST_API_H
