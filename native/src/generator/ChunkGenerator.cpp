/**
 * ChunkGenerator 实现
 */

#include "generator/ChunkGenerator.h"
#include "section/Section.h"
#include "world/World.h"
#include <algorithm>

namespace crust {

// ============================================================================
// ChunkGenerator 基类
// ============================================================================

GenerationResult ChunkGenerator::generateChunk(const GenerationContext& ctx, 
                                               int minSectionY, int maxSectionY) {
    int totalBlocks = 0;
    
    for (int sy = minSectionY; sy <= maxSectionY; ++sy) {
        // 获取或创建 Section
        Section* section = ctx.world->getOrCreateSection(ctx.chunkX, sy, ctx.chunkZ);
        if (!section) {
            return GenerationResult::Failure("Failed to create section");
        }
        
        // 生成此 Section
        GenerationContext sectionCtx(ctx.world, ctx.chunkX, ctx.chunkZ, sy, ctx.seed);
        GenerationResult result = generateSection(sectionCtx, section);
        
        if (!result.success) {
            return result;
        }
        
        totalBlocks += result.blocksGenerated;
    }
    
    return GenerationResult::Success(totalBlocks);
}

// ============================================================================
// FlatChunkGenerator
// ============================================================================

FlatChunkGenerator::FlatChunkGenerator(const FlatGeneratorSettings& settings)
    : settings_(settings) {
}

GenerationResult FlatChunkGenerator::generateSection(const GenerationContext& ctx, Section* section) {
    if (!section) {
        return GenerationResult::Failure("Section is null");
    }
    
    int blocksGenerated = 0;
    
    // Section 的世界 Y 范围
    int sectionMinY = ctx.sectionY * SECTION_SIZE;
    int sectionMaxY = sectionMinY + SECTION_SIZE - 1;
    
    // 层的起始 Y（世界坐标）
    int layerStartY = settings_.baseY;
    
    // 遍历 Section 中的每个方块
    for (int localY = 0; localY < SECTION_SIZE; ++localY) {
        int worldY = sectionMinY + localY;
        int layerY = worldY - settings_.baseY;  // 相对于层起始的位置
        
        uint16_t blockId = settings_.getBlockAt(layerY);
        
        if (blockId != 0) {  // 不是空气
            for (int localX = 0; localX < SECTION_SIZE; ++localX) {
                for (int localZ = 0; localZ < SECTION_SIZE; ++localZ) {
                    section->setBlock(localX, localY, localZ, blockId);
                    ++blocksGenerated;
                }
            }
        }
        // 空气层不需要设置，Section 默认就是空气
    }
    
    return GenerationResult::Success(blocksGenerated);
}

void FlatChunkGenerator::getYRange(int& minY, int& maxY) const {
    minY = settings_.baseY;
    maxY = settings_.baseY + settings_.getTotalHeight();
}

// ============================================================================
// GeneratorFactory
// ============================================================================

std::unique_ptr<FlatChunkGenerator> GeneratorFactory::createDefaultFlat(
    uint16_t bedrockId, uint16_t stoneId, uint16_t dirtId, uint16_t grassId) {
    
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(bedrockId, 1)    // 1 层基岩
            .addLayer(stoneId, 3)      // 3 层石头
            .addLayer(dirtId, 1)       // 1 层泥土
            .addLayer(grassId, 1);     // 1 层草方块
    
    return std::make_unique<FlatChunkGenerator>(settings);
}

std::unique_ptr<FlatChunkGenerator> GeneratorFactory::createClassicFlat(
    uint16_t bedrockId, uint16_t dirtId, uint16_t grassId) {
    
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(bedrockId, 1)    // 1 层基岩
            .addLayer(dirtId, 2)       // 2 层泥土
            .addLayer(grassId, 1);     // 1 层草方块
    
    return std::make_unique<FlatChunkGenerator>(settings);
}

std::unique_ptr<FlatChunkGenerator> GeneratorFactory::createFromLayers(
    const std::vector<LayerConfig>& layers, int baseY) {
    
    FlatGeneratorSettings settings;
    settings.baseY = baseY;
    settings.layers = layers;
    
    return std::make_unique<FlatChunkGenerator>(settings);
}

// ============================================================================
// GeneratorManager
// ============================================================================

GeneratorManager::GeneratorManager() = default;
GeneratorManager::~GeneratorManager() = default;

void GeneratorManager::setGenerator(int worldId, std::unique_ptr<ChunkGenerator> generator) {
    std::lock_guard<std::mutex> lock(mutex_);
    generators_[worldId] = std::move(generator);
}

ChunkGenerator* GeneratorManager::getGenerator(int worldId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = generators_.find(worldId);
    if (it != generators_.end()) {
        return it->second.get();
    }
    return nullptr;
}

void GeneratorManager::removeGenerator(int worldId) {
    std::lock_guard<std::mutex> lock(mutex_);
    generators_.erase(worldId);
}

GenerationResult GeneratorManager::generateSection(int worldId, int chunkX, int chunkZ, 
                                                    int sectionY, int64_t seed) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = generators_.find(worldId);
    if (it == generators_.end()) {
        return GenerationResult::Failure("No generator for world");
    }
    
    // 这里需要 World 实例，暂时返回失败
    // 实际使用时应该通过 WorldManager 获取
    return GenerationResult::Failure("Direct section generation not implemented - use World API");
}

GenerationResult GeneratorManager::generateChunk(int worldId, int chunkX, int chunkZ, 
                                                  int64_t seed, int minSectionY, int maxSectionY) {
    // 同上
    return GenerationResult::Failure("Direct chunk generation not implemented - use World API");
}

} // namespace crust
