/**
 * Crust API 实现 - Section Handle 管理
 * 
 * 提供安全的 Section 访问机制，避免 Java 端持有裸指针导致的悬垂指针问题。
 * 使用 SectionPool 的 Java 句柄 API，支持 generation 检查防止悬垂引用。
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "memory/Allocator.h"
#include "memory/SectionPool.h"
#include "sync/DirtyTracker.h"
#include <vector>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <cstring>

using namespace crust;

// ============================================================================
// 辅助函数：从 handle 查找对应的 World 和 SectionPool
// ============================================================================

/**
 * 遍历所有 World 查找 handle 所属的 World
 * @param handle Java handle
 * @return 找到的 World 指针，未找到返回 nullptr
 */
static World* findWorldByHandle(int handle) {
    // 遍历所有已注册的 World
    auto& manager = WorldManager::getInstance();
    
    // 使用 WorldManager 的内部遍历（需要在 WorldManager 中添加或使用现有 API）
    // 暂时使用一个简单的方案：尝试 worldId 0-15
    for (int worldId = 0; worldId < 16; ++worldId) {
        World* world = manager.getWorld(worldId);
        if (world) {
            auto& pool = world->getContext().getSectionPool();
            if (pool.isJavaHandleValid(handle)) {
                return world;
            }
        }
    }
    return nullptr;
}

/**
 * 从 handle 获取 Section 指针，同时返回对应的 World
 * @param handle Java handle
 * @param outWorld 输出参数，返回找到的 World
 * @return Section 指针，未找到返回 nullptr
 */
static Section* getSectionByHandle(int handle, World** outWorld = nullptr) {
    World* world = findWorldByHandle(handle);
    if (!world) {
        if (outWorld) *outWorld = nullptr;
        return nullptr;
    }
    
    if (outWorld) *outWorld = world;
    return world->getContext().getSectionPool().getByJavaHandle(handle);
}

// ============================================================================
// Section Handle API 实现
// ============================================================================

CRUST_API int crust_getSectionHandle(int worldId, int sx, int sy, int sz) {
        World* world = WorldManager::getInstance().getWorld(worldId);
        if (!world) return -1;
        
        // 获取或创建 Section
        Section* section = world->getOrCreateSection(sx, sy, sz);
        if (!section) return -1;
        
        // 使用 per-world SectionPool
        auto& context = world->getContext();
        
        return context.getSectionPool().allocateJavaHandle(section, worldId, sx, sy, sz);
}

CRUST_API int crust_isHandleValid(int handle) {
    // 遍历所有 World 查找 handle
    return findWorldByHandle(handle) != nullptr ? 1 : 0;
}

CRUST_API uint16_t crust_getBlockByHandle(int handle, int x, int y, int z) {
        World* world = nullptr;
        Section* section = getSectionByHandle(handle, &world);
        if (!section || !world) return 0;  // AIR
        auto& pool = world->getContext().getSectionDataPool();
        return section->getBlock(pool, x, y, z);
}

CRUST_API void crust_setBlockByHandle(int handle, int x, int y, int z, uint16_t blockId) {
        World* world = nullptr;
        Section* section = getSectionByHandle(handle, &world);
        if (!section || !world) return;
        
        // 设置方块
        auto& pool = world->getContext().getSectionDataPool();
        section->setBlock(pool, x, y, z, blockId);
        
        // 获取坐标信息用于标记脏
        auto& sectionPool = world->getContext().getSectionPool();
        int worldId, sx, sy, sz;
        if (sectionPool.getJavaHandleInfo(handle, &worldId, &sx, &sy, &sz)) {
            // 使用 per-world DirtyTracker
            world->getContext().getDirtyTracker().markDirty(
                DirtyType::UNSAVED, sx, sy, sz
            );
        }
}

CRUST_API void crust_releaseHandle(int handle) {
    World* world = findWorldByHandle(handle);
    if (world) {
        world->getContext().getSectionPool().releaseJavaHandle(handle);
    }
}

// ============================================================================
// Section 数据打包
// ============================================================================

CRUST_API int crust_packSection(int handle, CrustPackedSection* outPacked) {
    if (!outPacked) return 0;
    
    World* world = nullptr;
    Section* section = getSectionByHandle(handle, &world);
    if (!section || !world) return 0;
    
    auto& pool = world->getContext().getSectionDataPool();
    
    // 收集所有唯一的方块 ID，构建调色盘
    std::unordered_map<uint16_t, int> blockToPaletteIndex;
    std::vector<uint16_t> palette;
    
    uint16_t rawData[4096];
    for (int i = 0; i < 4096; i++) {
        int y = i >> 8;
        int z = (i >> 4) & 0xF;
        int x = i & 0xF;
        rawData[i] = section->getBlock(pool, x, y, z);
        
        if (blockToPaletteIndex.find(rawData[i]) == blockToPaletteIndex.end()) {
            blockToPaletteIndex[rawData[i]] = static_cast<int>(palette.size());
            palette.push_back(rawData[i]);
        }
    }
    
    // 计算需要的位数
    int paletteSize = static_cast<int>(palette.size());
    int bitsPerEntry;
    if (paletteSize <= 1) bitsPerEntry = 0;
    else if (paletteSize <= 2) bitsPerEntry = 1;
    else if (paletteSize <= 4) bitsPerEntry = 2;
    else if (paletteSize <= 8) bitsPerEntry = 3;
    else if (paletteSize <= 16) bitsPerEntry = 4;
    else if (paletteSize <= 32) bitsPerEntry = 5;
    else if (paletteSize <= 64) bitsPerEntry = 6;
    else if (paletteSize <= 128) bitsPerEntry = 7;
    else if (paletteSize <= 256) bitsPerEntry = 8;
    else bitsPerEntry = 15;  // 全局调色盘模式
    
    // 分配调色盘数组
    outPacked->paletteIds = static_cast<uint16_t*>(memory::allocate(paletteSize * sizeof(uint16_t)));
    outPacked->paletteSize = paletteSize;
    outPacked->bitsPerEntry = bitsPerEntry;
    for (int i = 0; i < paletteSize; i++) {
        outPacked->paletteIds[i] = palette[i];
    }
    
    // 打包数据
    if (bitsPerEntry == 0) {
        // 单一方块，不需要数据数组
        outPacked->packedData = nullptr;
        outPacked->packedDataLength = 0;
    } else if (bitsPerEntry <= 8) {
        // 使用调色盘索引
        int entriesPerLong = 64 / bitsPerEntry;
        int numLongs = (4096 + entriesPerLong - 1) / entriesPerLong;
        outPacked->packedData = static_cast<int64_t*>(memory::allocate(numLongs * sizeof(int64_t)));
        outPacked->packedDataLength = numLongs;
        
        std::memset(outPacked->packedData, 0, numLongs * sizeof(int64_t));
        
        for (int i = 0; i < 4096; i++) {
            int paletteIndex = blockToPaletteIndex[rawData[i]];
            int longIndex = i / entriesPerLong;
            int bitOffset = (i % entriesPerLong) * bitsPerEntry;
            outPacked->packedData[longIndex] |= (static_cast<int64_t>(paletteIndex) << bitOffset);
        }
    } else {
        // 全局调色板模式 (直接存储 BlockState ID)
        int entriesPerLong = 64 / bitsPerEntry;
        int numLongs = (4096 + entriesPerLong - 1) / entriesPerLong;
        outPacked->packedData = static_cast<int64_t*>(memory::allocate(numLongs * sizeof(int64_t)));
        outPacked->packedDataLength = numLongs;
        
        std::memset(outPacked->packedData, 0, numLongs * sizeof(int64_t));
        
        for (int i = 0; i < 4096; i++) {
            int longIndex = i / entriesPerLong;
            int bitOffset = (i % entriesPerLong) * bitsPerEntry;
            outPacked->packedData[longIndex] |= (static_cast<int64_t>(rawData[i]) << bitOffset);
        }
        
        // 全局模式不使用调色盘
        memory::deallocate(outPacked->paletteIds);
        outPacked->paletteIds = nullptr;
        outPacked->paletteSize = 0;
    }
    
    return 1;
}

CRUST_API void crust_freePackedSection(CrustPackedSection* packed) {
    if (!packed) return;
    memory::deallocate(packed->paletteIds);
    memory::deallocate(packed->packedData);
    packed->paletteIds = nullptr;
    packed->packedData = nullptr;
    packed->paletteSize = 0;
    packed->packedDataLength = 0;
}

CRUST_API int crust_getRawSectionData(int handle, uint16_t* outData) {
    if (!outData) return 0;
    
    World* world = nullptr;
    Section* section = getSectionByHandle(handle, &world);
    if (!section || !world) return 0;
    
    auto& pool = world->getContext().getSectionDataPool();
    
    // 批量复制原始数据
    const uint16_t* srcData = section->getBlockDataPtr(pool);
    if (srcData) {
        std::memcpy(outData, srcData, 4096 * sizeof(uint16_t));
    } else {
        // Section 没有原始数据指针，逐个读取
        for (int i = 0; i < 4096; i++) {
            int y = i >> 8;
            int z = (i >> 4) & 0xF;
            int x = i & 0xF;
            outData[i] = section->getBlock(pool, x, y, z);
        }
    }
    
    return 1;
}

// ============================================================================
// Section 计数器增量更新
// ============================================================================

CRUST_API void crust_updateCountersIncremental(int handle, uint16_t oldId, uint16_t newId) {
    Section* section = getSectionByHandle(handle);
    if (!section) return;
    
    // 直接调用 Section 的 updateCounters 方法
    section->updateCounters(oldId, newId);
}
