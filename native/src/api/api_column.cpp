/**
 * Crust API 实现 - ChunkColumn 访问 API
 * 
 * 所有通过 Column 指针访问 Section 数据的 API。
 * 这些 API 取代了旧的需要 worldId 查询的 Section API。
 * 
 * 优势：
 * - Column 持有 World* 引用，可直接访问 Per-World 池
 * - 无需 worldId + 坐标查询 World，减少开销
 * - Java 端只需持有 Column 指针
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "io/SectionDirectCodec.h"
#include <cstring>

using namespace crust;

// ============================================================================
// Section 访问 API
// ============================================================================

/**
 * 通过 Column 获取 Section 指针
 * 
 * @param columnPtr ChunkColumn 指针
 * @param sectionY Section Y 坐标 [-128, 127]
 * @return Section 指针，不存在返回 nullptr
 */
CRUST_API void* crust_getColumnSection(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getSection(sectionY);
}

/**
 * 通过 Column 检查 Section 是否存在
 */
CRUST_API int crust_columnHasSection(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->hasSection(sectionY) ? 1 : 0;
}

/**
 * 通过 Column 获取 Section 数量
 */
CRUST_API int crust_getColumnSectionCountDirect(void* columnPtr) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getSectionCount();
}

// ============================================================================
// Section 计数器 API
// ============================================================================

/**
 * 通过 Column 获取 Section 非空方块计数
 */
CRUST_API uint16_t crust_getColumnSectionNonEmptyCount(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    return section->getNonEmptyCount();
}

/**
 * 通过 Column 获取 Section 随机刻方块计数
 */
CRUST_API uint16_t crust_getColumnSectionTickingCount(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    return section->getTickingCount();
}

/**
 * 通过 Column 获取 Section 流体计数
 */
CRUST_API uint16_t crust_getColumnSectionFluidCount(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    return section->getFluidCount();
}

// ============================================================================
// Section 状态 API
// ============================================================================

/**
 * 通过 Column 检查 Section 是否未保存
 */
CRUST_API int crust_isColumnSectionUnsaved(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    return section->isUnsaved() ? 1 : 0;
}

/**
 * 通过 Column 检查 Section 是否已完成生成
 */
CRUST_API int crust_isColumnSectionCompleted(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->isSectionCompleted(sectionY) ? 1 : 0;
}

/**
 * 通过 Column 标记 Section 生成完成
 */
CRUST_API void crust_markColumnSectionCompleted(void* columnPtr, int sectionY) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    column->markSectionCompleted(sectionY);
}

/**
 * 通过 Column 检查 Section 是否是单一方块填充
 */
CRUST_API int crust_isColumnSectionUniform(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    
    // 检查状态是否为 UNIFORM
    return section->getState() == SectionState::UNIFORM ? 1 : 0;
}

/**
 * 通过 Column 更新 Section 非空状态
 */
CRUST_API void crust_updateColumnSectionStatus(void* columnPtr, int sectionY, int isEmpty) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    column->updateNonEmptyStatus(sectionY, isEmpty == 0);
}

/**
 * 重新扫描 Column 中所有已膨胀 Section 的方块计数器
 */
CRUST_API void crust_rescanColumnCounters(void* columnPtr) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    // 遍历所有可能的 sectionY [-128, 127]
    for (int sy = -128; sy < -128 + 256; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        if (section->isInflated()) {
            section->rescanCounters(pool);
            // 同步 nonEmptyMask
            column->updateNonEmptyStatus(sy, !section->isEmpty());
        }
    }
}

// ============================================================================
// Section 数据访问 API (需要 Pool)
// ============================================================================

/**
 * 通过 Column 获取 Section 数据指针（自动 inflate）
 */
CRUST_API void* crust_inflateColumnSection(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->ensureSectionInflated(sectionY);
}

/**
 * 通过 Column 获取 Section 数据指针（不 inflate）
 */
CRUST_API void* crust_getColumnSectionData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getSectionData(sectionY);
}

/**
 * 通过 Column 获取方块
 */
CRUST_API uint16_t crust_getColumnBlock(void* columnPtr, int sectionY, int x, int y, int z) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getBlock(sectionY, x, y, z);
}

/**
 * 通过 Column 设置方块
 */
CRUST_API int crust_setColumnBlock(void* columnPtr, int sectionY, int x, int y, int z, uint16_t blockId) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->setBlock(sectionY, x, y, z, blockId) ? 1 : 0;
}

/**
 * 通过 Column 填充 Section
 */
CRUST_API int crust_fillColumnSection(void* columnPtr, int sectionY, uint16_t blockId) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->fillSection(sectionY, blockId) ? 1 : 0;
}

// ============================================================================
// Section 光照数据 API
// ============================================================================

/**
 * 通过 Column 获取 Section 方块光照指针
 */
CRUST_API void* crust_getColumnSectionBlockLightPtr(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    // 需要获取 SectionData 才能访问光照
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    SectionData* data = section->ensureInflated(pool);
    if (!data) return nullptr;
    return data->block_light;
}

/**
 * 通过 Column 获取 Section 天空光照指针
 */
CRUST_API void* crust_getColumnSectionSkyLightPtr(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    SectionData* data = section->ensureInflated(pool);
    if (!data) return nullptr;
    return data->sky_light;
}

/**
 * 通过 Column 设置 Section 方块光照数据
 */
CRUST_API int crust_setColumnSectionBlockLight(void* columnPtr, int sectionY, const void* data) {
    if (!columnPtr || !data) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    SectionData* sectionData = section->ensureInflated(pool);
    if (!sectionData) return 0;
    
    std::memcpy(sectionData->block_light, data, sizeof(sectionData->block_light));
    return 1;
}

/**
 * 通过 Column 设置 Section 天空光照数据
 */
CRUST_API int crust_setColumnSectionSkyLight(void* columnPtr, int sectionY, const void* data) {
    if (!columnPtr || !data) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    SectionData* sectionData = section->ensureInflated(pool);
    if (!sectionData) return 0;
    
    std::memcpy(sectionData->sky_light, data, sizeof(sectionData->sky_light));
    return 1;
}

// ============================================================================
// Section 网络编解码 API (已在 api_section.cpp 实现，这里提供重定向)
// ============================================================================

// crust_encodeColumnSection - 已在 api_section.cpp 实现
// crust_decodeColumnSection - 已在 api_section.cpp 实现
// crust_calculateColumnSectionEncodedSize - 已在 api_section.cpp 实现

// ============================================================================
// Phase A 元数据 API
// ============================================================================

/**
 * 通过 Column 设置表面 Section Y
 */
CRUST_API void crust_setColumnSurfaceSectionY(void* columnPtr, int localX, int localZ, int8_t sectionY) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    column->setSurfaceSectionY(localX, localZ, sectionY);
}

/**
 * 通过 Column 获取表面 Section Y
 */
CRUST_API int8_t crust_getColumnSurfaceSectionY(void* columnPtr, int localX, int localZ) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getSurfaceSectionY(localX, localZ);
}

/**
 * 通过 Column 获取表面 Section Y 数组指针
 */
CRUST_API int8_t* crust_getColumnSurfaceSectionYArray(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->getSurfaceSectionYArray();
}

/**
 * 通过 Column 设置 Section 需要生成
 */
CRUST_API void crust_setColumnSectionNeedsGeneration(void* columnPtr, int sectionY, int needsGeneration) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    column->setNeedsGeneration(sectionY, needsGeneration != 0);
}

/**
 * 通过 Column 检查 Section 是否需要生成
 */
CRUST_API int crust_columnSectionNeedsGeneration(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    return column->needsGeneration(sectionY) ? 1 : 0;
}

// ============================================================================
// Section 计数器与状态 API (Column-based)
// ============================================================================

/**
 * 通过 Column 增量更新计数器并同步 nonEmptyMask
 * 
 * 一次调用完成：
 * 1. 更新 Section 的 LODHeader 计数器
 * 2. 同步 ChunkColumn 的 nonEmptyMask_
 */
CRUST_API void crust_updateColumnCountersAndMask(void* columnPtr, int sectionY,
                                                  uint16_t oldId, uint16_t newId) {
    if (!columnPtr) return;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    
    Section* section = column->getSection(sectionY);
    if (!section) return;
    
    uint16_t oldCount = section->getNonEmptyCount();
    section->updateCounters(oldId, newId);
    uint16_t newCount = section->getNonEmptyCount();
    
    bool wasNonEmpty = (oldCount > 0);
    bool isNonEmpty = (newCount > 0);
    
    if (wasNonEmpty != isNonEmpty) {
        column->updateNonEmptyStatus(sectionY, isNonEmpty);
    }
}

/**
 * 通过 Column 获取 Uniform Section 的统一光照值
 * 仅对 Uniform Section 有效
 * 
 * @return 1 = 成功, 0 = 失败 (非 Uniform 或不存在)
 */
CRUST_API int crust_getColumnUniformLight(void* columnPtr, int sectionY,
                                           uint8_t* outBlockLight, uint8_t* outSkyLight) {
    if (!columnPtr) return 0;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    
    auto& pool = column->getWorld()->getContext().getSectionDataPool();
    
    // 只对 Uniform Section 有效 (没有 SectionData)
    if (section->getSectionData(pool) != nullptr) return 0;
    
    const auto& lod = section->getLOD();
    if (outBlockLight) *outBlockLight = lod.getUniformBlockLight();
    if (outSkyLight) *outSkyLight = lod.getUniformSkyLight();
    return 1;
}
