/**
 * Tick API 实现 (Column-based)
 * 
 * 所有 API 通过 ChunkColumn 指针访问
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionTickData.h"
#include "memory/UnifiedComplexDataStore.h"
#include <algorithm>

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

// 通过 Column 指针获取 Section 的 Tick 数据（只读）
static SectionTickData* getTickData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getTickData(*complexStore);
}

// 通过 Column 指针获取或创建 Section 的 Tick 数据
static SectionTickData* getOrCreateTickData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getOrCreateTickData(*complexStore);
}

// ============================================================================
// C API 实现
// ============================================================================

extern "C" {

CRUST_API uint32_t crust_getOrCreateTickData(void* columnPtr, int sectionY) {
    if (!columnPtr) return INVALID_COMPLEX_ID;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return INVALID_COMPLEX_ID;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return INVALID_COMPLEX_ID;
    
    section->getOrCreateTickData(*complexStore);
    return section->getUnifiedComplexId();
}

CRUST_API int crust_getTickCount(void* columnPtr, int sectionY, int tickType) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    if (tickType < 0) {
        return data->getTotalCount();
    }
    return data->getCount(static_cast<TickType>(tickType));
}

CRUST_API int crust_addTick(void* columnPtr, int sectionY,
                            int localX, int localY, int localZ,
                            uint16_t targetId, int32_t delay, int64_t gameTime,
                            int64_t subTickOrder, int8_t priority, int tickType) {
    auto* data = getOrCreateTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    return data->addTick(localX, localY, localZ, targetId, delay, gameTime,
                         subTickOrder,
                         static_cast<TickPriority>(priority),
                         static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_removeTick(void* columnPtr, int sectionY,
                               int localX, int localY, int localZ, int tickType) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    return data->removeTick(localX, localY, localZ,
                            static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_removeTickExact(void* columnPtr, int sectionY,
                                     int localX, int localY, int localZ,
                                     uint16_t targetId, int tickType) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    return data->removeTickExact(localX, localY, localZ, targetId,
                                  static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_hasScheduledTick(void* columnPtr, int sectionY,
                                      int localX, int localY, int localZ,
                                      uint16_t targetId, int tickType) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    return data->hasScheduledTick(localX, localY, localZ, targetId,
                                   static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_enumerateTicks(void* columnPtr, int sectionY,
                                    int tickType, CrustTickInfo* outEntries, int maxCount) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    TickType type = static_cast<TickType>(tickType);
    TickType* typePtr = (tickType < 0) ? nullptr : &type;
    
    std::vector<TickEntry> entries(maxCount);
    int count = data->enumerateTicks(typePtr, entries.data(), maxCount);
    
    for (int i = 0; i < count; ++i) {
        outEntries[i].localX = entries[i].getLocalX();
        outEntries[i].localY = entries[i].getLocalY();
        outEntries[i].localZ = entries[i].getLocalZ();
        outEntries[i].reserved = 0;
        outEntries[i].targetId = entries[i].target_id;
        outEntries[i].priority = entries[i].priority;
        outEntries[i].tickType = entries[i].type_flags & 0x01;
        outEntries[i].triggerTick = entries[i].trigger_tick;
        outEntries[i].subTickOrder = entries[i].sub_tick_order;
    }
    
    return count;
}

CRUST_API int crust_getExpiredTicks(void* columnPtr, int sectionY,
                                     int64_t gameTime, int tickType,
                                     CrustTickInfo* outEntries, int maxCount) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    std::vector<TickEntry> entries(maxCount);
    int count = data->getExpiredTicks(gameTime, 
                                       static_cast<TickType>(tickType),
                                       entries.data(), maxCount);
    
    for (int i = 0; i < count; ++i) {
        outEntries[i].localX = entries[i].getLocalX();
        outEntries[i].localY = entries[i].getLocalY();
        outEntries[i].localZ = entries[i].getLocalZ();
        outEntries[i].reserved = 0;
        outEntries[i].targetId = entries[i].target_id;
        outEntries[i].priority = entries[i].priority;
        outEntries[i].tickType = entries[i].type_flags & 0x01;
        outEntries[i].triggerTick = entries[i].trigger_tick;
        outEntries[i].subTickOrder = entries[i].sub_tick_order;
    }
    
    return count;
}

CRUST_API int crust_removeExpiredTicks(void* columnPtr, int sectionY,
                                        int64_t gameTime, int tickType) {
    auto* data = getTickData(columnPtr, sectionY);
    if (!data) return 0;
    
    return data->removeExpiredTicks(gameTime, static_cast<TickType>(tickType));
}

CRUST_API void crust_clearTicks(void* columnPtr, int sectionY, int tickType) {
    if (!columnPtr) return;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return;
    
    // 清除统一复杂数据中的 Tick 部分
    UnifiedComplexData* complex = section->getComplexData(*complexStore);
    if (complex) {
        complex->clearTickData();
    }
}

// ============================================================================
// Chunk 级别聚合 API (Column-based)
// ============================================================================

CRUST_API int crust_getChunkTickCount(void* columnPtr, int tickType) {
    if (!columnPtr) return 0;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return 0;
    
    int total = 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section) {
            SectionTickData* data = section->getTickData(*complexStore);
            if (data) {
                if (tickType < 0) {
                    total += data->getTotalCount();
                } else {
                    total += data->getCount(static_cast<TickType>(tickType));
                }
            }
        }
    }
    
    return total;
}

CRUST_API int crust_enumerateChunkTicks(void* columnPtr,
                                         int tickType, CrustTickInfo* outEntries, int maxCount) {
    if (!columnPtr || !outEntries || maxCount <= 0) return 0;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return 0;
    
    int total = 0;
    TickType type = static_cast<TickType>(tickType);
    TickType* typePtr = (tickType < 0) ? nullptr : &type;
    
    std::vector<TickEntry> entries(256);  // 临时缓冲
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y && total < maxCount; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        
        SectionTickData* data = section->getTickData(*complexStore);
        if (!data) continue;
        
        int remaining = maxCount - total;
        int count = data->enumerateTicks(typePtr, entries.data(), 
                                          std::min(remaining, 256));
        
        for (int i = 0; i < count && total < maxCount; ++i) {
            outEntries[total].localX = entries[i].getLocalX();
            // 转换为世界 Y 坐标
            outEntries[total].localY = static_cast<int16_t>(sy * 16 + entries[i].getLocalY());
            outEntries[total].localZ = entries[i].getLocalZ();
            outEntries[total].reserved = 0;
            outEntries[total].targetId = entries[i].target_id;
            outEntries[total].priority = entries[i].priority;
            outEntries[total].tickType = entries[i].type_flags & 0x01;
            outEntries[total].triggerTick = entries[i].trigger_tick;
            outEntries[total].subTickOrder = entries[i].sub_tick_order;
            total++;
        }
    }
    
    return total;
}

} // extern "C"