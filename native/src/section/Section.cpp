/**
 * Section 实现
 */

#include "section/Section.h"
#include <algorithm>

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

Section::Section()
    : nonEmptyBlockCount_(0)    // 偏移 0x00
    , tickingBlockCount_(0)     // 偏移 0x02
    , tickingFluidCount_(0)     // 偏移 0x04
    , padding_(0)               // 偏移 0x06
    , blocks_(nullptr)
    , blockLight_(nullptr)
    , skyLight_(nullptr)
    , biomes_(nullptr)
    , transparency_(Transparency::FULL_AIR)
    , heightMin_(-1)
    , heightMax_(-1)
    , dirty_(false)
    , needsLightUpdate_(false)
    , refCount_(1)
    , contentHash_(0)
{
    // 分配方块数据
    blocks_ = new uint16_t[SECTION_VOLUME];
    std::memset(blocks_, 0, SECTION_VOLUME * sizeof(uint16_t));
    
    // 分配生物群系数据
    biomes_ = new uint16_t[BIOME_VOLUME];
    std::memset(biomes_, 0, BIOME_VOLUME * sizeof(uint16_t));
}

Section::~Section() {
    delete[] blocks_;
    delete[] blockLight_;
    delete[] skyLight_;
    delete[] biomes_;
}

Section::Section(Section&& other) noexcept
    : nonEmptyBlockCount_(other.nonEmptyBlockCount_)
    , tickingBlockCount_(other.tickingBlockCount_)
    , tickingFluidCount_(other.tickingFluidCount_)
    , padding_(other.padding_)
    , blocks_(other.blocks_)
    , blockLight_(other.blockLight_)
    , skyLight_(other.skyLight_)
    , biomes_(other.biomes_)
    , transparency_(other.transparency_)
    , heightMin_(other.heightMin_)
    , heightMax_(other.heightMax_)
    , dirty_(other.dirty_)
    , needsLightUpdate_(other.needsLightUpdate_)
    , refCount_(other.refCount_.load())
    , contentHash_(other.contentHash_)
{
    other.blocks_ = nullptr;
    other.blockLight_ = nullptr;
    other.skyLight_ = nullptr;
    other.biomes_ = nullptr;
}

Section& Section::operator=(Section&& other) noexcept {
    if (this != &other) {
        delete[] blocks_;
        delete[] blockLight_;
        delete[] skyLight_;
        delete[] biomes_;
        
        nonEmptyBlockCount_ = other.nonEmptyBlockCount_;
        tickingBlockCount_ = other.tickingBlockCount_;
        tickingFluidCount_ = other.tickingFluidCount_;
        padding_ = other.padding_;
        blocks_ = other.blocks_;
        blockLight_ = other.blockLight_;
        skyLight_ = other.skyLight_;
        biomes_ = other.biomes_;
        transparency_ = other.transparency_;
        heightMin_ = other.heightMin_;
        heightMax_ = other.heightMax_;
        dirty_ = other.dirty_;
        needsLightUpdate_ = other.needsLightUpdate_;
        refCount_.store(other.refCount_.load());
        contentHash_ = other.contentHash_;
        
        other.blocks_ = nullptr;
        other.blockLight_ = nullptr;
        other.skyLight_ = nullptr;
        other.biomes_ = nullptr;
    }
    return *this;
}

// ============================================================================
// 方块访问
// ============================================================================

uint16_t Section::getBlock(int x, int y, int z) const {
    if (x < 0 || x >= SECTION_SIZE || 
        y < 0 || y >= SECTION_SIZE || 
        z < 0 || z >= SECTION_SIZE) {
        return AIR_BLOCK_ID;
    }
    return blocks_[blockIndex(x, y, z)];
}

void Section::setBlock(int x, int y, int z, uint16_t blockId) {
    if (x < 0 || x >= SECTION_SIZE || 
        y < 0 || y >= SECTION_SIZE || 
        z < 0 || z >= SECTION_SIZE) {
        return;
    }
    
    int idx = blockIndex(x, y, z);
    uint16_t oldId = blocks_[idx];
    
    if (oldId != blockId) {
        blocks_[idx] = blockId;
        dirty_ = true;
        needsLightUpdate_ = true;
        
        // 【关键】自动更新计数器
        updateCounters(oldId, blockId);
    }
}

void Section::updateCounters(uint16_t oldId, uint16_t newId) {
    auto& registry = BlockStateRegistry::instance();
    
    // 【性能优化】Branchless 算法
    // 一次性获取属性，减少内存跳跃
    BlockFlags oldProps = registry.getProperties(oldId);
    BlockFlags newProps = registry.getProperties(newId);
    
    // 消除分支：利用布尔值的整数特性 (true=1, false=0)
    // delta = (new有) - (old有) = +1/-1/0
    
    // 1. 非空方块计数
    bool oldEmpty = registry.isEmpty(oldProps);
    bool newEmpty = registry.isEmpty(newProps);
    nonEmptyBlockCount_ += (!newEmpty) - (!oldEmpty);
    
    // 2. 随机刻计数
    bool oldTicking = registry.isRandomlyTicking(oldProps);
    bool newTicking = registry.isRandomlyTicking(newProps);
    tickingBlockCount_ += newTicking - oldTicking;
    
    // 3. 流体计数
    bool oldFluid = registry.hasFluid(oldProps);
    bool newFluid = registry.hasFluid(newProps);
    tickingFluidCount_ += newFluid - oldFluid;
}

void Section::fill(uint16_t blockId) {
    auto& registry = BlockStateRegistry::instance();
    
    // 重置计数器
    nonEmptyBlockCount_ = 0;
    tickingBlockCount_ = 0;
    tickingFluidCount_ = 0;
    
    // 填充并更新计数器
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        blocks_[i] = blockId;
    }
    
    // 快速计算计数器
    if (!registry.isEmpty(blockId)) {
        nonEmptyBlockCount_ = SECTION_VOLUME;
    }
    if (registry.isRandomlyTicking(blockId)) {
        tickingBlockCount_ = SECTION_VOLUME;
    }
    if (registry.hasFluid(blockId)) {
        tickingFluidCount_ = SECTION_VOLUME;
    }
    
    dirty_ = true;
    needsLightUpdate_ = true;
    
    // 快速更新透明度
    if (blockId == AIR_BLOCK_ID) {
        transparency_ = Transparency::FULL_AIR;
        heightMin_ = -1;
        heightMax_ = -1;
    } else {
        transparency_ = Transparency::FULL_SOLID;
        heightMin_ = 0;
        heightMax_ = 15;
    }
}

// ============================================================================
// 光照访问
// ============================================================================

uint8_t Section::getLightNibble(const uint8_t* data, int index) {
    if (!data) return 0;
    int byteIndex = index >> 1;
    if (index & 1) {
        return (data[byteIndex] >> 4) & 0x0F;
    } else {
        return data[byteIndex] & 0x0F;
    }
}

void Section::setLightNibble(uint8_t* data, int index, uint8_t value) {
    if (!data) return;
    int byteIndex = index >> 1;
    if (index & 1) {
        data[byteIndex] = (data[byteIndex] & 0x0F) | ((value & 0x0F) << 4);
    } else {
        data[byteIndex] = (data[byteIndex] & 0xF0) | (value & 0x0F);
    }
}

uint8_t Section::getBlockLight(int x, int y, int z) const {
    if (!blockLight_) return 0;
    return getLightNibble(blockLight_, blockIndex(x, y, z));
}

void Section::setBlockLight(int x, int y, int z, uint8_t level) {
    if (!blockLight_) allocateLightData();
    setLightNibble(blockLight_, blockIndex(x, y, z), level);
}

uint8_t Section::getSkyLight(int x, int y, int z) const {
    if (!skyLight_) return 15; // 默认最大天空光
    return getLightNibble(skyLight_, blockIndex(x, y, z));
}

void Section::setSkyLight(int x, int y, int z, uint8_t level) {
    if (!skyLight_) allocateLightData();
    setLightNibble(skyLight_, blockIndex(x, y, z), level);
}

void Section::allocateLightData() {
    if (!blockLight_) {
        blockLight_ = new uint8_t[SECTION_VOLUME / 2];
        std::memset(blockLight_, 0, SECTION_VOLUME / 2);
    }
    if (!skyLight_) {
        skyLight_ = new uint8_t[SECTION_VOLUME / 2];
        std::memset(skyLight_, 0xFF, SECTION_VOLUME / 2); // 默认最大天空光
    }
}

void Section::freeLightData() {
    delete[] blockLight_;
    delete[] skyLight_;
    blockLight_ = nullptr;
    skyLight_ = nullptr;
}

// ============================================================================
// 生物群系
// ============================================================================

uint16_t Section::getBiome(int x, int y, int z) const {
    if (x < 0 || x >= BIOME_SIZE || 
        y < 0 || y >= BIOME_SIZE || 
        z < 0 || z >= BIOME_SIZE) {
        return 0;
    }
    return biomes_[(y << 4) | (z << 2) | x];
}

void Section::setBiome(int x, int y, int z, uint16_t biomeId) {
    if (x < 0 || x >= BIOME_SIZE || 
        y < 0 || y >= BIOME_SIZE || 
        z < 0 || z >= BIOME_SIZE) {
        return;
    }
    biomes_[(y << 4) | (z << 2) | x] = biomeId;
    dirty_ = true;
}

// ============================================================================
// 元数据更新
// ============================================================================

void Section::updateTransparency() {
    bool hasAir = false;
    bool hasSolid = false;
    
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        if (blocks_[i] == AIR_BLOCK_ID) {
            hasAir = true;
        } else {
            hasSolid = true;
        }
        
        if (hasAir && hasSolid) {
            transparency_ = Transparency::PARTIAL;
            return;
        }
    }
    
    if (hasSolid) {
        transparency_ = Transparency::FULL_SOLID;
    } else {
        transparency_ = Transparency::FULL_AIR;
    }
}

void Section::updateHeightInfo() {
    heightMin_ = -1;
    heightMax_ = -1;
    
    for (int y = 0; y < SECTION_SIZE; ++y) {
        for (int z = 0; z < SECTION_SIZE; ++z) {
            for (int x = 0; x < SECTION_SIZE; ++x) {
                if (blocks_[blockIndex(x, y, z)] != AIR_BLOCK_ID) {
                    if (heightMin_ < 0) heightMin_ = y;
                    heightMax_ = y;
                }
            }
        }
    }
}

// ============================================================================
// 引用计数
// ============================================================================

void Section::release() {
    if (refCount_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete this;
    }
}

// ============================================================================
// 内容哈希
// ============================================================================

uint64_t Section::computeHash() const {
    // 使用 FNV-1a 哈希算法
    uint64_t hash = 14695981039346656037ULL;
    
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        hash ^= blocks_[i];
        hash *= 1099511628211ULL;
    }
    
    return hash;
}

// ============================================================================
// 工具方法
// ============================================================================

Section* Section::clone() const {
    Section* copy = new Section();
    
    // 复制方块数据
    std::memcpy(copy->blocks_, blocks_, SECTION_VOLUME * sizeof(uint16_t));
    
    // 复制光照数据（如果存在）
    if (blockLight_) {
        copy->allocateLightData();
        std::memcpy(copy->blockLight_, blockLight_, SECTION_VOLUME / 2);
        std::memcpy(copy->skyLight_, skyLight_, SECTION_VOLUME / 2);
    }
    
    // 复制生物群系
    std::memcpy(copy->biomes_, biomes_, BIOME_VOLUME * sizeof(uint16_t));
    
    // 复制元数据
    copy->transparency_ = transparency_;
    copy->heightMin_ = heightMin_;
    copy->heightMax_ = heightMax_;
    copy->contentHash_ = contentHash_;
    
    return copy;
}

} // namespace crust
