package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.core.Holder;
import net.minecraft.core.IdMap;
import net.minecraft.core.Registry;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.WorldGenRegion;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.LevelChunkSection;

/**
 * ChunkAccessCore - 区块访问的核心业务逻辑
 * 
 * 从 ChunkAccessMixin 抽取，提供 Section 绑定逻辑。
 */
public class ChunkAccessCore {
    
    /**
     * 绑定所有 Section 到 C++ 核心
     */
    public static void bindSections(LevelChunkSection[] sections, 
                                     ChunkPos chunkPos,
                                     LevelHeightAccessor levelHeightAccessor,
                                     Registry<Biome> biomeRegistry) {
        if (!NativeLoader.isInitialized()) {
            return;
        }
        
        int worldId = getWorldIdFromHeightAccessor(levelHeightAccessor);
        if (worldId < 0) {
            return;
        }
        
        var biomeHolderIdMap = biomeRegistry.asHolderIdMap();
        int minSectionY = levelHeightAccessor.getMinSection();
        
        for (int i = 0; i < sections.length; i++) {
            LevelChunkSection section = sections[i];
            if (section != null) {
                int sectionY = minSectionY + i;
                bindSection(section, worldId, chunkPos.x, sectionY, chunkPos.z, biomeHolderIdMap);
            }
        }
    }
    
    /**
     * 从 LevelHeightAccessor 获取世界 ID
     * 
     * 客户端世界返回 -1（不绑定 Section）
     */
    public static int getWorldIdFromHeightAccessor(LevelHeightAccessor accessor) {
        if (accessor instanceof Level level) {
            // 跳过客户端世界
            if (!(level instanceof ServerLevel)) {
                return -1;
            }
            return CrustWorldManager.getWorldId(level);
        }
        
        if (accessor instanceof WorldGenRegion region) {
            return CrustWorldManager.getWorldId(region.getLevel());
        }
        
        // 回退：ThreadLocal 上下文
        return CrustWorldManager.getCurrentThreadWorldId();
    }
    
    /**
     * 绑定单个 Section
     */
    private static void bindSection(LevelChunkSection section, int worldId, 
                                    int sectionX, int sectionY, int sectionZ,
                                    IdMap<Holder<Biome>> biomeHolderIdMap) {
        if (section instanceof ICrustSection crustSection) {
            crustSection.ba_crust$bind(worldId, sectionX, sectionY, sectionZ);
            crustSection.ba_crust$setBiomeIdMap(biomeHolderIdMap);
        }
    }
}
