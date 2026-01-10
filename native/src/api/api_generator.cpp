/**
 * 生成器 API 实现
 */

#include "crust_api.h"
#include "generator/ChunkGenerator.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "sync/DirtyTracker.h"

using namespace crust;

// 全局生成器管理器
static GeneratorManager g_generatorManager;

extern "C" {

int crust_setFlatGenerator(int worldId, uint16_t* layerBlockIds, 
                           int* layerHeights, int layerCount, int baseY) {
    if (!layerBlockIds || !layerHeights || layerCount <= 0) {
        return 0;
    }
    
    try {
        std::vector<LayerConfig> layers;
        layers.reserve(layerCount);
        
        for (int i = 0; i < layerCount; ++i) {
            layers.push_back({layerBlockIds[i], layerHeights[i]});
        }
        
        auto generator = GeneratorFactory::createFromLayers(layers, baseY);
        g_generatorManager.setGenerator(worldId, std::move(generator));
        
        return 1;
    } catch (...) {
        return 0;
    }
}

int crust_generateSection(int worldId, int chunkX, int chunkZ, 
                          int sectionY, int64_t seed) {
    ChunkGenerator* generator = g_generatorManager.getGenerator(worldId);
    if (!generator) {
        return -1;
    }
    
    World* world = static_cast<World*>(crust_getWorld(worldId));
    if (!world) {
        return -1;
    }
    
    // 获取或创建 Section
    int sectionX = chunkX;  // Section 坐标和区块坐标相同
    int sectionZ = chunkZ;
    Section* section = world->getOrCreateSection(sectionX, sectionY, sectionZ);
    if (!section) {
        return -1;
    }
    
    GenerationContext ctx(world, chunkX, chunkZ, sectionY, seed);
    GenerationResult result = generator->generateSection(ctx, section);
    
    if (result.success) {
        // 标记 Chunk 需要保存 (使用 per-world DirtyTracker)
        auto& context = world->getContext();
        context.getDirtyTracker().markDirty(
            DirtyType::UNSAVED, sectionX, sectionY, sectionZ
        );
        return result.blocksGenerated;
    }
    
    return -1;
}

int crust_generateChunk(int worldId, int chunkX, int chunkZ, 
                        int64_t seed, int minSectionY, int maxSectionY) {
    ChunkGenerator* generator = g_generatorManager.getGenerator(worldId);
    if (!generator) {
        return -1;
    }
    
    World* world = static_cast<World*>(crust_getWorld(worldId));
    if (!world) {
        return -1;
    }
    
    // 调用生成器的 generateChunk 方法
    // 这会生成所有 Section 并在最后调用 finalizeHeightmaps()
    GenerationContext ctx(world, chunkX, chunkZ, 0, seed);  // sectionY 由 generateChunk 内部处理
    GenerationResult result = generator->generateChunk(ctx, minSectionY, maxSectionY);
    
    if (result.success) {
        // 注意：每个 Section 的脏标记已在 ChunkGenerator::generateChunk 内部处理
        return result.blocksGenerated;
    }
    
    return -1;
}

void crust_removeGenerator(int worldId) {
    g_generatorManager.removeGenerator(worldId);
}

} // extern "C"
