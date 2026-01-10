/**
 * Crust API - Structure 数据 API (Column-based)
 * 
 * 提供 Structure（结构）数据的存储和查询接口
 * 所有 API 通过 ChunkColumn 指针访问
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionStructureData.h"
#include "memory/UnifiedComplexDataStore.h"
#include "Logger.h"
#include <cstring>

using namespace crust;

// ============================================================================
// 辅助函数
// ============================================================================

// 通过 Column 指针获取 World 的 ComplexDataStore
static UnifiedComplexDataStore* getComplexDataStore(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    return &world->getContext().getComplexDataStore();
}

// 通过 Column 指针获取 Section 的 Structure 数据（只读）
static SectionStructureData* getStructureData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getStructureData(*complexStore);
}

// 通过 Column 指针获取或创建 Section 的 Structure 数据
static SectionStructureData* getOrCreateStructureData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getOrCreateStructureData(*complexStore);
}

// ============================================================================
// Section 级别 Structure 操作
// ============================================================================

extern "C" {

int crust_setStructureStart(void* columnPtr, int sectionY,
                            uint16_t structureTypeId,
                            int32_t startChunkX, int32_t startChunkZ,
                            int32_t references,
                            const void* childrenNbt, int childrenNbtSize) {
    SectionStructureData* data = getOrCreateStructureData(columnPtr, sectionY);
    if (!data) {
        LOG_WARN("Structure", "setStructureStart: Failed to get structure data for sectionY=%d", sectionY);
        return 0;
    }
    
    bool success = data->setStructureStart(structureTypeId, startChunkX, startChunkZ,
                                           references,
                                           static_cast<const uint8_t*>(childrenNbt),
                                           static_cast<uint32_t>(childrenNbtSize));
    return success ? 1 : 0;
}

int crust_getStructureStart(void* columnPtr, int sectionY,
                            uint16_t structureTypeId,
                            int32_t* outStartChunkX, int32_t* outStartChunkZ,
                            int32_t* outReferences,
                            const void** outChildrenNbt, int* outChildrenNbtSize) {
    SectionStructureData* data = getStructureData(columnPtr, sectionY);
    if (!data) return 0;
    
    StructureStartEntry entry;
    bool found = data->getStructureStart(structureTypeId, &entry);
    if (!found) return 0;
    
    if (outStartChunkX) *outStartChunkX = entry.start_chunk_x;
    if (outStartChunkZ) *outStartChunkZ = entry.start_chunk_z;
    if (outReferences) *outReferences = entry.references;
    
    // 获取 Children NBT 数据
    if (outChildrenNbt || outChildrenNbtSize) {
        uint32_t nbtSize = 0;
        const void* nbtData = data->getStructureStartChildrenNbt(structureTypeId, &nbtSize);
        if (outChildrenNbt) *outChildrenNbt = nbtData;
        if (outChildrenNbtSize) *outChildrenNbtSize = static_cast<int>(nbtSize);
    }
    
    return 1;
}

int crust_removeStructureStart(void* columnPtr, int sectionY,
                               uint16_t structureTypeId) {
    SectionStructureData* data = getStructureData(columnPtr, sectionY);
    if (!data) return 0;
    return data->removeStructureStart(structureTypeId) ? 1 : 0;
}

int crust_getStructureStartCount(void* columnPtr, int sectionY) {
    SectionStructureData* data = getStructureData(columnPtr, sectionY);
    if (!data) return 0;
    return static_cast<int>(data->getStructureStartCount());
}

int crust_addStructureReference(void* columnPtr, int sectionY,
                                uint16_t structureTypeId, int64_t chunkPos) {
    SectionStructureData* data = getOrCreateStructureData(columnPtr, sectionY);
    if (!data) return 0;
    return data->addStructureReference(structureTypeId, chunkPos) ? 1 : 0;
}

int crust_setStructureReferences(void* columnPtr, int sectionY,
                                 uint16_t structureTypeId,
                                 const int64_t* chunkPositions, int count) {
    SectionStructureData* data = getOrCreateStructureData(columnPtr, sectionY);
    if (!data) return 0;
    return data->setStructureReferences(structureTypeId, chunkPositions,
                                        static_cast<uint32_t>(count)) ? 1 : 0;
}

int crust_getStructureReferences(void* columnPtr, int sectionY,
                                 uint16_t structureTypeId,
                                 int64_t* outPositions, int maxCount,
                                 int* outActualCount) {
    SectionStructureData* data = getStructureData(columnPtr, sectionY);
    if (!data) {
        if (outActualCount) *outActualCount = 0;
        return 0;
    }
    
    int actualCount = data->getStructureReferences(structureTypeId, outPositions, maxCount);
    if (outActualCount) *outActualCount = actualCount;
    return (actualCount > 0) ? 1 : 0;
}

int crust_removeStructureReferences(void* columnPtr, int sectionY,
                                    uint16_t structureTypeId) {
    SectionStructureData* data = getStructureData(columnPtr, sectionY);
    if (!data) return 0;
    return data->removeStructureReferences(structureTypeId) ? 1 : 0;
}

void crust_clearStructureData(void* columnPtr, int sectionY) {
    if (!columnPtr) return;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return;
    
    // 清除统一复杂数据中的 Structure 部分
    UnifiedComplexData* complex = section->getComplexData(*complexStore);
    if (complex) {
        complex->clearStructureData();
    }
}

int crust_hasStructureData(void* columnPtr, int sectionY) {
    if (!columnPtr) return 0;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return 0;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return 0;
    
    UnifiedComplexData* complex = section->getComplexData(*complexStore);
    return (complex && complex->hasStructureData()) ? 1 : 0;
}

} // extern "C"
