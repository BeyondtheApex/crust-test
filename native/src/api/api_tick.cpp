/**
 * Tick API 实现
 * 
 * 使用统一的 UnifiedComplexData 系统
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionTickData.h"
#include <algorithm>

using namespace crust;

// 获取 Section 的 Tick 数据，如果不存在则创建
static SectionTickData* getOrCreateTickData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getOrCreateTickData();
}

// 获取 Section 的 Tick 数据（只读，不创建）
static SectionTickData* getTickData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getTickData();
}

// ============================================================================
// C API 实现
// ============================================================================

extern "C" {

CRUST_API uint32_t crust_getOrCreateTickData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return INVALID_COMPLEX_ID;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return INVALID_COMPLEX_ID;
    
    section->getOrCreateTickData();
    return section->getUnifiedComplexId();
}

CRUST_API int crust_getTickCount(int worldId, int sx, int sy, int sz, int tickType) {
    auto* data = getTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    if (tickType < 0) {
        return data->getTotalCount();
    }
    return data->getCount(static_cast<TickType>(tickType));
}

CRUST_API int crust_addTick(int worldId, int sx, int sy, int sz,
                            int localX, int localY, int localZ,
                            uint16_t targetId, int32_t delay, int64_t gameTime,
                            int64_t subTickOrder, int8_t priority, int tickType) {
    auto* data = getOrCreateTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->addTick(localX, localY, localZ, targetId, delay, gameTime,
                         subTickOrder,
                         static_cast<TickPriority>(priority),
                         static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_removeTick(int worldId, int sx, int sy, int sz,
                               int localX, int localY, int localZ, int tickType) {
    auto* data = getTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeTick(localX, localY, localZ,
                            static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_removeTickExact(int worldId, int sx, int sy, int sz,
                                     int localX, int localY, int localZ,
                                     uint16_t targetId, int tickType) {
    auto* data = getTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeTickExact(localX, localY, localZ, targetId,
                                  static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_hasScheduledTick(int worldId, int sx, int sy, int sz,
                                      int localX, int localY, int localZ,
                                      uint16_t targetId, int tickType) {
    auto* data = getTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->hasScheduledTick(localX, localY, localZ, targetId,
                                   static_cast<TickType>(tickType)) ? 1 : 0;
}

CRUST_API int crust_enumerateTicks(int worldId, int sx, int sy, int sz,
                                    int tickType, CrustTickInfo* outEntries, int maxCount) {
    auto* data = getTickData(worldId, sx, sy, sz);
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

CRUST_API int crust_getExpiredTicks(int worldId, int sx, int sy, int sz,
                                     int64_t gameTime, int tickType,
                                     CrustTickInfo* outEntries, int maxCount) {
    auto* data = getTickData(worldId, sx, sy, sz);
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

CRUST_API int crust_removeExpiredTicks(int worldId, int sx, int sy, int sz,
                                        int64_t gameTime, int tickType) {
    auto* data = getTickData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeExpiredTicks(gameTime, static_cast<TickType>(tickType));
}

CRUST_API void crust_clearTicks(int worldId, int sx, int sy, int sz, int tickType) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return;
    
    // 清除统一复杂数据中的 Tick 部分
    UnifiedComplexData* complex = section->getComplexData();
    if (complex) {
        complex->clearTickData();
    }
}

// ============================================================================
// Chunk 级别聚合 API
// ============================================================================

CRUST_API int crust_getChunkTickCount(int worldId, int cx, int cz, int tickType) {
    int total = 0;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section) {
            SectionTickData* data = section->getTickData();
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

CRUST_API int crust_enumerateChunkTicks(int worldId, int cx, int cz,
                                         int tickType, CrustTickInfo* outEntries, int maxCount) {
    if (!outEntries || maxCount <= 0) return 0;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    int total = 0;
    TickType type = static_cast<TickType>(tickType);
    TickType* typePtr = (tickType < 0) ? nullptr : &type;
    
    std::vector<TickEntry> entries(256);  // 临时缓冲
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y && total < maxCount; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        
        SectionTickData* data = section->getTickData();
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