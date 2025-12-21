/**
 * 生成器 API 实现
 */

#include "crust_api.h"
#include "generator/ChunkGenerator.h"
#include "world/World.h"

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
    
    // 确保 Section 存在
    int sectionX = chunkX;  // Section 坐标和区块坐标相同
    int sectionZ = chunkZ;
    world->loadSection(sectionX, sectionY, sectionZ);
    
    Section* section = world->getSection(sectionX, sectionY, sectionZ);
    if (!section) {
        return -1;
    }
    
    GenerationContext ctx(world, chunkX, chunkZ, sectionY, seed);
    GenerationResult result = generator->generateSection(ctx, section);
    
    if (result.success) {
        world->markSectionDirty(sectionX, sectionY, sectionZ);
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
        // 标记所有生成的 Section 为脏
        for (int sy = minSectionY; sy <= maxSectionY; ++sy) {
            world->markSectionDirty(chunkX, sy, chunkZ);
        }
        return result.blocksGenerated;
    }
    
    return -1;
}

void crust_removeGenerator(int worldId) {
    g_generatorManager.removeGenerator(worldId);
}

} // extern "C"
