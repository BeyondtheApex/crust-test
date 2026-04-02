package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.bridge.native_bridge.CrustGenerator;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.server.level.WorldGenRegion;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LevelAccessor;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.levelgen.flat.FlatLayerInfo;
import net.minecraft.world.level.levelgen.flat.FlatLevelGeneratorSettings;

import java.util.List;

/**
 * FlatLevelSourceCore - 超平坦世界生成的核心业务逻辑
 */
public class FlatLevelSourceCore {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(FlatLevelSourceCore.class);

    
    private static boolean generatorInitialized = false;
    private static int lastWorldId = -1;
    private static java.lang.reflect.Field structureManagerLevelField = null;
    private static boolean fieldInitialized = false;
    
    /**
     * 生成区块
     * @return true 如果处理了，false 走原版
     */
    public static boolean generateChunk(FlatLevelGeneratorSettings settings,
                                         StructureManager structureManager, 
                                         ChunkAccess chunk) {
        if (!NativeLoader.isInitialized()) return false;
        
        int worldId = getWorldIdFromStructureManager(structureManager);
        if (worldId < 0) return false;
        
        if (!generatorInitialized || lastWorldId != worldId) {
            initializeGenerator(settings, worldId);
        }
        
        int chunkX = chunk.getPos().x;
        int chunkZ = chunk.getPos().z;
        int minSection = chunk.getMinSectionY();
        int maxSection = chunk.getMaxSectionY();
        
        int blocksGenerated = CrustGenerator.generateChunk(worldId, chunkX, chunkZ, 0, minSection, maxSection);
        
        if (blocksGenerated >= 0) {
            updateSectionCounters(chunk, minSection, maxSection, worldId);
            return true;
        }
        return false;
    }
    
    private static int getWorldIdFromStructureManager(StructureManager structureManager) {
        try {
            if (!fieldInitialized) {
                fieldInitialized = true;
                try {
                    structureManagerLevelField = StructureManager.class.getDeclaredField("level");
                    structureManagerLevelField.setAccessible(true);
                } catch (Exception e) {
                    LOGGER.warn("[Crust] Failed to cache StructureManager.level field: {}", e.getMessage());
                }
            }
            
            if (structureManagerLevelField != null) {
                LevelAccessor levelAccessor = (LevelAccessor) structureManagerLevelField.get(structureManager);
                
                if (levelAccessor instanceof Level level) {
                    return CrustWorldManager.getWorldId(level);
                }
                
                if (levelAccessor instanceof WorldGenRegion region) {
                    return CrustWorldManager.getWorldId(region.getLevel());
                }
            }
        } catch (Exception e) {
            LOGGER.warn("[Crust] Failed to get level from StructureManager: {}", e.getMessage());
        }
        
        return CrustWorldManager.getCurrentThreadWorldId();
    }
    
    private static void initializeGenerator(FlatLevelGeneratorSettings settings, int worldId) {
        List<FlatLayerInfo> layers = settings.getLayersInfo();
        
        if (layers.isEmpty()) {
            LOGGER.warn("[Crust] No layers in flat world settings");
            return;
        }
        
        int[] blockIds = new int[layers.size()];
        int[] heights = new int[layers.size()];
        
        for (int i = 0; i < layers.size(); i++) {
            FlatLayerInfo layer = layers.get(i);
            blockIds[i] = Block.getId(layer.getBlockState());
            heights[i] = layer.getHeight();
        }
        
        int baseY = -64;
        
        boolean success = CrustGenerator.setFlatGenerator(worldId, blockIds, heights, baseY);
        
        if (success) {
            generatorInitialized = true;
            lastWorldId = worldId;
            LOGGER.info("[Crust] Flat generator initialized with {} layers", layers.size());
        }
    }
    
    /**
     * 更新 Section 计数器
     * 
     * C++ 生成完成后，同步计数器到 Java Section。
     * 注意：Section 绑定由 ChunkAccessMixin.onInit() 在 Chunk 构造时完成。
     */
    private static void updateSectionCounters(ChunkAccess chunk, int minSection, int maxSection, int worldId) {
        try {
            for (int sectionY = minSection; sectionY <= maxSection; sectionY++) {
                var section = chunk.getSection(sectionY - minSection);
                
                if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                    // Section 已由 ChunkAccessMixin 绑定，只需同步计数器
                    crustSection.ba_crust$syncCountersFromCore();
                }
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to update section counters", e);
        }
    }
}
