/**
 * Crust API - Structure 数据 API
 * 
 * 提供 Structure（结构）数据的存储和查询接口
 * 使用统一的 UnifiedComplexData 系统
 */

#include "crust_api.h"
#include "world/World.h"
#include "section/Section.h"
#include "memory/SectionStructureData.h"
#include "Logger.h"
#include <cstring>

using namespace crust;

// 获取 Section 的 Structure 数据，如果不存在则创建
static SectionStructureData* getOrCreateStructureData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getOrCreateStructureData();
}

// 获取 Section 的 Structure 数据（只读，不创建）
static SectionStructureData* getStructureData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getStructureData();
}

// ============================================================================
// Section 级别 Structure 操作
// ============================================================================

extern "C" {

int crust_setStructureStart(int worldId, int sx, int sy, int sz,
                            uint16_t structureTypeId,
                            int32_t startChunkX, int32_t startChunkZ,
                            int32_t references,
                            const void* childrenNbt, int childrenNbtSize) {
    SectionStructureData* data = getOrCreateStructureData(worldId, sx, sy, sz);
    if (!data) {
        LOG_WARN("Structure", "setStructureStart: Failed to get structure data for (%d,%d,%d)", sx, sy, sz);
        return 0;
    }
    
    bool success = data->setStructureStart(structureTypeId, startChunkX, startChunkZ,
                                           references,
                                           static_cast<const uint8_t*>(childrenNbt),
                                           static_cast<uint32_t>(childrenNbtSize));
    return success ? 1 : 0;
}

int crust_getStructureStart(int worldId, int sx, int sy, int sz,
                            uint16_t structureTypeId,
                            int32_t* outStartChunkX, int32_t* outStartChunkZ,
                            int32_t* outReferences,
                            const void** outChildrenNbt, int* outChildrenNbtSize) {
    SectionStructureData* data = getStructureData(worldId, sx, sy, sz);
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

int crust_removeStructureStart(int worldId, int sx, int sy, int sz,
                               uint16_t structureTypeId) {
    SectionStructureData* data = getStructureData(worldId, sx, sy, sz);
    if (!data) return 0;
    return data->removeStructureStart(structureTypeId) ? 1 : 0;
}

int crust_getStructureStartCount(int worldId, int sx, int sy, int sz) {
    SectionStructureData* data = getStructureData(worldId, sx, sy, sz);
    if (!data) return 0;
    return static_cast<int>(data->getStructureStartCount());
}

int crust_addStructureReference(int worldId, int sx, int sy, int sz,
                                uint16_t structureTypeId, int64_t chunkPos) {
    SectionStructureData* data = getOrCreateStructureData(worldId, sx, sy, sz);
    if (!data) return 0;
    return data->addStructureReference(structureTypeId, chunkPos) ? 1 : 0;
}

int crust_setStructureReferences(int worldId, int sx, int sy, int sz,
                                 uint16_t structureTypeId,
                                 const int64_t* chunkPositions, int count) {
    SectionStructureData* data = getOrCreateStructureData(worldId, sx, sy, sz);
    if (!data) return 0;
    return data->setStructureReferences(structureTypeId, chunkPositions,
                                        static_cast<uint32_t>(count)) ? 1 : 0;
}

int crust_getStructureReferences(int worldId, int sx, int sy, int sz,
                                 uint16_t structureTypeId,
                                 int64_t* outPositions, int maxCount,
                                 int* outActualCount) {
    SectionStructureData* data = getStructureData(worldId, sx, sy, sz);
    if (!data) {
        if (outActualCount) *outActualCount = 0;
        return 0;
    }
    
    int actualCount = data->getStructureReferences(structureTypeId, outPositions, maxCount);
    if (outActualCount) *outActualCount = actualCount;
    return (actualCount > 0) ? 1 : 0;
}

int crust_removeStructureReferences(int worldId, int sx, int sy, int sz,
                                    uint16_t structureTypeId) {
    SectionStructureData* data = getStructureData(worldId, sx, sy, sz);
    if (!data) return 0;
    return data->removeStructureReferences(structureTypeId) ? 1 : 0;
}

void crust_clearStructureData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return;
    
    // 清除统一复杂数据中的 Structure 部分
    UnifiedComplexData* complex = section->getComplexData();
    if (complex) {
        complex->clearStructureData();
    }
}

int crust_hasStructureData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return 0;
    
    UnifiedComplexData* complex = section->getComplexData();
    return (complex && complex->hasStructureData()) ? 1 : 0;
}

} // extern "C"
