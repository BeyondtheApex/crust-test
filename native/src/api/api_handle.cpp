/**
 * Crust API 实现 - Section Handle 管理
 * 
 * 提供安全的 Section 访问机制，避免 Java 端持有裸指针导致的悬垂指针问题。
 * 使用 SlotMap 风格的句柄管理，支持快速查找和安全释放。
 */

#include "crust_api.h"
#include "world/World.h"
#include "memory/Allocator.h"
#include <vector>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <cstring>

using namespace crust;

// ============================================================================
// Handle 管理器
// ============================================================================

namespace {

struct HandleEntry {
    Section* section = nullptr;
    int worldId = -1;
    int sx = 0, sy = 0, sz = 0;
    uint32_t generation = 0;  // 用于检测过期句柄
    bool valid = false;
};

class HandleManager {
public:
    static HandleManager& getInstance() {
        static HandleManager instance;
        return instance;
    }
    
    int allocate(Section* section, int worldId, int sx, int sy, int sz) {
        std::lock_guard<std::mutex> lock(mutex_);
        
        int slot;
        if (!freeSlots_.empty()) {
            slot = freeSlots_.back();
            freeSlots_.pop_back();
        } else {
            slot = static_cast<int>(entries_.size());
            entries_.emplace_back();
        }
        
        HandleEntry& entry = entries_[slot];
        entry.section = section;
        entry.worldId = worldId;
        entry.sx = sx;
        entry.sy = sy;
        entry.sz = sz;
        entry.generation++;
        entry.valid = true;
        
        // 编码句柄: [generation(16bit)][slot(16bit)]
        return (entry.generation << 16) | slot;
    }
    
    void release(int handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        
        int slot = handle & 0xFFFF;
        uint32_t gen = (handle >> 16) & 0xFFFF;
        
        if (slot >= 0 && slot < static_cast<int>(entries_.size())) {
            HandleEntry& entry = entries_[slot];
            if (entry.valid && entry.generation == gen) {
                entry.valid = false;
                entry.section = nullptr;
                freeSlots_.push_back(slot);
            }
        }
    }
    
    Section* get(int handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        
        int slot = handle & 0xFFFF;
        uint32_t gen = (handle >> 16) & 0xFFFF;
        
        if (slot >= 0 && slot < static_cast<int>(entries_.size())) {
            HandleEntry& entry = entries_[slot];
            if (entry.valid && entry.generation == gen) {
                return entry.section;
            }
        }
        return nullptr;
    }
    
    bool isValid(int handle) {
        return get(handle) != nullptr;
    }
    
    // 当世界卸载时，释放该世界的所有句柄
    void releaseByWorld(int worldId) {
        std::lock_guard<std::mutex> lock(mutex_);
        
        for (size_t i = 0; i < entries_.size(); i++) {
            HandleEntry& entry = entries_[i];
            if (entry.valid && entry.worldId == worldId) {
                entry.valid = false;
                entry.section = nullptr;
                freeSlots_.push_back(static_cast<int>(i));
            }
        }
    }
    
private:
    HandleManager() = default;
    std::vector<HandleEntry> entries_;
    std::vector<int> freeSlots_;
    std::mutex mutex_;
};

} // anonymous namespace

// ============================================================================
// Section Handle API 实现
// ============================================================================

CRUST_API int crust_getSectionHandle(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return -1;
    
    // 确保 Section 存在
    if (!world->hasSection(sx, sy, sz)) {
        world->loadSection(sx, sy, sz);
    }
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return -1;
    
    return HandleManager::getInstance().allocate(section, worldId, sx, sy, sz);
}

CRUST_API int crust_isHandleValid(int handle) {
    return HandleManager::getInstance().isValid(handle) ? 1 : 0;
}

CRUST_API uint16_t crust_getBlockByHandle(int handle, int x, int y, int z) {
    Section* section = HandleManager::getInstance().get(handle);
    if (!section) return 0;  // AIR
    return section->getBlock(x, y, z);
}

CRUST_API void crust_setBlockByHandle(int handle, int x, int y, int z, uint16_t blockId) {
    Section* section = HandleManager::getInstance().get(handle);
    if (!section) return;
    section->setBlock(x, y, z, blockId);
}

CRUST_API void crust_releaseHandle(int handle) {
    HandleManager::getInstance().release(handle);
}

// ============================================================================
// Section 数据打包
// ============================================================================

CRUST_API int crust_packSection(int handle, CrustPackedSection* outPacked) {
    if (!outPacked) return 0;
    
    Section* section = HandleManager::getInstance().get(handle);
    if (!section) return 0;
    
    // 收集所有唯一的方块 ID，构建调色盘
    std::unordered_map<uint16_t, int> blockToPaletteIndex;
    std::vector<uint16_t> palette;
    
    uint16_t rawData[4096];
    for (int i = 0; i < 4096; i++) {
        int y = i >> 8;
        int z = (i >> 4) & 0xF;
        int x = i & 0xF;
        rawData[i] = section->getBlock(x, y, z);
        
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
        delete[] outPacked->paletteIds;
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
    
    Section* section = HandleManager::getInstance().get(handle);
    if (!section) return 0;
    
    // 批量复制原始数据
    const uint16_t* srcData = section->getBlockDataPtr();
    if (srcData) {
        std::memcpy(outData, srcData, 4096 * sizeof(uint16_t));
    } else {
        // Section 没有原始数据指针，逐个读取
        for (int i = 0; i < 4096; i++) {
            int y = i >> 8;
            int z = (i >> 4) & 0xF;
            int x = i & 0xF;
            outData[i] = section->getBlock(x, y, z);
        }
    }
    
    return 1;
}

// ============================================================================
// Section 计数器增量更新
// ============================================================================

CRUST_API void crust_updateCountersIncremental(int handle, uint16_t oldId, uint16_t newId) {
    Section* section = HandleManager::getInstance().get(handle);
    if (!section) return;
    
    // 直接调用 Section 的 updateCounters 方法
    section->updateCounters(oldId, newId);
}
