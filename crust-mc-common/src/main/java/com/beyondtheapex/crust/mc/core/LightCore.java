package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.bridge.native_bridge.*;
import com.beyondtheapex.crust.mc.native_bridge.CrustLightReader;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LightChunkGetter;
import net.minecraft.world.level.lighting.LayerLightEventListener;
import net.minecraft.world.level.lighting.LightEngine;

/**
 * LightCore - 光照引擎的核心业务逻辑
 * 
 * 从 LevelLightEngineMixin 抽取，提供光照操作的纯业务逻辑。
 */
public class LightCore {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(LightCore.class);

    
    private int worldId = -1;
    private CrustLightReader blockLightReader;
    private CrustLightReader skyLightReader;
    private LightChunkGetter chunkSource;
    
    // 脏 Section 缓冲区
    private static final int MAX_DIRTY_SECTIONS = 256;
    private final long[] dirtySectionsBuffer = new long[MAX_DIRTY_SECTIONS];
    
    // 空光照数据
    private static final byte[] EMPTY_LIGHT_DATA = new byte[2048];
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    public void setChunkSource(LightChunkGetter chunkSource) {
        this.chunkSource = chunkSource;
    }
    
    public void setWorldId(int worldId) {
        this.worldId = worldId;
        this.blockLightReader = new CrustLightReader(worldId, LightLayer.BLOCK);
        this.skyLightReader = new CrustLightReader(worldId, LightLayer.SKY);
        LOGGER.info("[Crust] LightCore bound to world {}", worldId);
    }
    
    public int getWorldId() {
        return worldId;
    }
    
    public boolean isBound() {
        return worldId >= 0;
    }
    
    // ========================================================================
    // 光照操作
    // ========================================================================
    
    public void checkBlock(BlockPos pos) {
        if (!isBound()) return;
        CrustLight.checkBlockLight(worldId, pos.getX(), pos.getY(), pos.getZ(), (short)0, (short)0);
    }
    
    public int runLightUpdates() {
        if (!isBound()) return 0;
        
        int updates = CrustLight.runLightUpdates(worldId, 1000000);
        
        if (chunkSource != null) {
            try {
                int dirtyCount = CrustLight.getLightAffectedSections(worldId, dirtySectionsBuffer);
                
                for (int i = 0; i < dirtyCount; i++) {
                    long packed = dirtySectionsBuffer[i];
                    int sx = SectionPos.x(packed);
                    int sy = SectionPos.y(packed);
                    int sz = SectionPos.z(packed);
                    
                    chunkSource.onLightUpdate(LightLayer.BLOCK, SectionPos.of(sx, sy, sz));
                    chunkSource.onLightUpdate(LightLayer.SKY, SectionPos.of(sx, sy, sz));
                }
            } catch (Throwable e) {
                LOGGER.error("[Crust] Error in runLightUpdates: {}", e.getMessage(), e);
            }
        }
        return updates;
    }
    
    public boolean hasLightWork() {
        if (!isBound()) return false;
        return CrustLight.hasLightWork(worldId);
    }
    
    public void updateSectionStatus(SectionPos pos, boolean isEmpty) {
        if (!isBound()) return;
        CrustLight.updateSectionStatus(worldId, pos.x(), pos.y(), pos.z(), isEmpty);
    }
    
    public LayerLightEventListener getLayerListener(LightLayer lightType) {
        if (!isBound()) return LayerLightEventListener.DummyLightLayerEventListener.INSTANCE;
        return lightType == LightLayer.BLOCK ? blockLightReader : skyLightReader;
    }
    
    public int getRawBrightness(BlockPos pos, int ambientDarkness) {
        if (!isBound()) return 0;
        
        int blockLight = CrustLight.getBlockLight(worldId, pos.getX(), pos.getY(), pos.getZ());
        int skyLight = CrustLight.getSkyLight(worldId, pos.getX(), pos.getY(), pos.getZ());
        int adjustedSkyLight = Math.max(0, skyLight - ambientDarkness);
        return Math.max(blockLight, adjustedSkyLight);
    }
    
    public boolean lightOnInSection(SectionPos sectionPos) {
        // Crust 管理所有光照数据
        return isBound();
    }
    
    public void queueSectionData(LightLayer lightType, SectionPos pos, DataLayer nibble) {
        if (!isBound()) return;
        
        if (nibble != null && !nibble.isEmpty()) {
            byte[] data = nibble.getData();
            if (lightType == LightLayer.BLOCK) {
                CrustLight.setSectionBlockLight(worldId, pos.x(), pos.y(), pos.z(), data);
            } else {
                CrustLight.setSectionSkyLight(worldId, pos.x(), pos.y(), pos.z(), data);
            }
        } else {
            if (lightType == LightLayer.BLOCK) {
                CrustLight.setSectionBlockLight(worldId, pos.x(), pos.y(), pos.z(), EMPTY_LIGHT_DATA);
            } else {
                CrustLight.setSectionSkyLight(worldId, pos.x(), pos.y(), pos.z(), EMPTY_LIGHT_DATA);
            }
        }
        
        if (chunkSource != null) {
            chunkSource.onLightUpdate(lightType, pos);
        }
    }
    
    public void retainData(ChunkPos pos, boolean retain) {
        // Crust 不使用原版数据保留机制
    }
    
    public void setLightEnabled(ChunkPos pos, boolean lightEnabled) {
        if (!isBound()) return;
        if (lightEnabled) {
            CrustLight.checkChunkEdges(worldId, pos.x, pos.z);
        }
    }
    
    public void propagateLightSources(ChunkPos pos) {
        if (!isBound()) return;
        CrustLight.initializeSkyLight(worldId, pos.x, pos.z);
    }
}
