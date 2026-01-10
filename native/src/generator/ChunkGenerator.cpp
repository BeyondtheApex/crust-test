/**
 * ChunkGenerator 实现
 */

#include "generator/ChunkGenerator.h"
#include "section/Section.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "sync/DirtyTracker.h"
#include <algorithm>
#include <cstring>  // for memset

namespace crust {

// ============================================================================
// ChunkGenerator 基类
// ============================================================================

GenerationResult ChunkGenerator::generateChunk(const GenerationContext& ctx, 
                                               int minSectionY, int maxSectionY) {
    int totalBlocks = 0;
    
    for (int sy = minSectionY; sy <= maxSectionY; ++sy) {
        // 获取或创建 Section (这也会创建 ChunkColumn)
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
        
        // 【修复】更新 nonEmptyMask_
        // 如果生成了方块，标记该 Section 为非空和需要保存
        if (result.blocksGenerated > 0) {
            // 在 Section 创建后获取 Column，确保 Column 已存在
            ChunkColumn* column = ctx.world->getColumn(ctx.chunkX, ctx.chunkZ);
            if (column) {
                column->updateNonEmptyStatus(sy, true);
            }
            // 标记 Chunk 需要保存 (使用 per-world DirtyTracker)
            auto& context = ctx.world->getContext();
            context.getDirtyTracker().markDirty(
                DirtyType::UNSAVED, ctx.chunkX, sy, ctx.chunkZ
            );
        }
    }
    
    // 方块生成完成后，计算高度图
    finalizeHeightmaps(ctx);
    
    return GenerationResult::Success(totalBlocks);
}

void ChunkGenerator::finalizeHeightmaps(const GenerationContext& ctx) {
    // 默认实现：使用 ChunkColumn 的扫描方法
    ChunkColumn* column = ctx.world->getColumn(ctx.chunkX, ctx.chunkZ);
    if (column) {
        column->recalculateHeightmap();
    }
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
    auto& pool = ctx.world->getContext().getSectionDataPool();
    for (int localY = 0; localY < SECTION_SIZE; ++localY) {
        int worldY = sectionMinY + localY;
        int layerY = worldY - settings_.baseY;  // 相对于层起始的位置
        
        uint16_t blockId = settings_.getBlockAt(layerY);
        
        if (blockId != 0) {  // 不是空气
            for (int localX = 0; localX < SECTION_SIZE; ++localX) {
                for (int localZ = 0; localZ < SECTION_SIZE; ++localZ) {
                    section->setBlock(pool, localX, localY, localZ, blockId);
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

void FlatChunkGenerator::finalizeHeightmaps(const GenerationContext& ctx) {
    // 超平坦世界优化：所有列的高度相同，直接设置无需扫描
    
    ChunkColumn* column = ctx.world->getColumn(ctx.chunkX, ctx.chunkZ);
    if (!column) {
        return;
    }
    
    // 计算平坦世界的最高实心方块 Y + 1
    int topY = settings_.baseY + settings_.getTotalHeight();
    int16_t heightValue = static_cast<int16_t>(topY);
    
    // 获取各类型高度图数组并直接填充
    for (int typeIdx = 0; typeIdx < static_cast<int>(HeightmapType::COUNT); ++typeIdx) {
        int16_t* heightmap = column->getHeightmapArray(static_cast<HeightmapType>(typeIdx));
        if (heightmap) {
            // 使用循环填充（比 memset 更安全，因为是 int16_t）
            for (int i = 0; i < 256; ++i) {
                heightmap[i] = heightValue;
            }
        }
    }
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
