package com.beyondtheapex.crust.mc.native_bridge;

import com.beyondtheapex.crust.bridge.native_bridge.CrustLight;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.lighting.LayerLightEventListener;
import org.jetbrains.annotations.Nullable;

import java.lang.foreign.MemorySegment;

/**
 * Crust 光照读取器 - FFM 零拷贝实现
 * 
 * 直接读取 C++ SectionData 内存，无 JNI 调用开销。
 * 实现 LayerLightEventListener 接口供原版系统使用。
 */
@SuppressWarnings("preview")
public class CrustLightReader implements LayerLightEventListener {
    
    private final int worldId;
    @SuppressWarnings("unused")
    private final LightLayer lightLayer;
    private final boolean isBlockLight;
    
    public CrustLightReader(int worldId, LightLayer lightLayer) {
        this.worldId = worldId;
        this.lightLayer = lightLayer;
        this.isBlockLight = (lightLayer == LightLayer.BLOCK);
    }
    
    @Override
    public void checkBlock(BlockPos pos) {
        // 由 LevelLightEngineMixin 处理
    }
    
    @Override
    public boolean hasLightWork() {
        return CrustLight.hasLightWork(worldId);
    }
    
    @Override
    public int runLightUpdates() {
        return CrustLight.runLightUpdates(worldId, 1000000);
    }
    
    @Override
    public void updateSectionStatus(SectionPos pos, boolean isEmpty) {
        CrustLight.updateSectionStatus(worldId, pos.x(), pos.y(), pos.z(), isEmpty);
    }
    
    @Override
    public void setLightEnabled(ChunkPos pos, boolean lightEnabled) {
        if (lightEnabled) {
            CrustLight.checkChunkEdges(worldId, pos.x, pos.z);
        }
    }
    
    @Override
    public void propagateLightSources(ChunkPos pos) {
        CrustLight.initializeSkyLight(worldId, pos.x, pos.z);
    }

    /**
     * 获取指定位置的光照等级 - 零拷贝读取
     */
    @Override
    public int getLightValue(BlockPos pos) {
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        
        // 检查是否为 Uniform Section
        int uniform = CrustLight.isSectionUniform(worldId, sx, sy, sz);
        if (uniform == 1) {
            // Uniform Section - 使用统一光照值
            return isBlockLight 
                ? CrustLight.getUniformBlockLight(worldId, sx, sy, sz)
                : CrustLight.getUniformSkyLight(worldId, sx, sy, sz);
        }
        if (uniform == -1) {
            // Section 不存在
            return isBlockLight ? 0 : 15;  // 方块光默认0，天空光默认15
        }
        
        // 有 SectionData - 零拷贝读取
        MemorySegment lightPtr = isBlockLight
            ? CrustLight.getSectionBlockLightPtr(worldId, sx, sy, sz)
            : CrustLight.getSectionSkyLightPtr(worldId, sx, sy, sz);
        
        if (lightPtr == null) {
            return isBlockLight ? 0 : 15;
        }
        
        // 计算索引
        int localX = pos.getX() & 15;
        int localY = pos.getY() & 15;
        int localZ = pos.getZ() & 15;
        int index = (localY << 8) | (localZ << 4) | localX;
        
        // 读取 nibble
        return CrustMemory.readNibble(lightPtr, index);
    }
    
    /**
     * 获取 Section 的原始光照数据 (用于网络同步)
     */
    @Override
    @Nullable
    public DataLayer getDataLayerData(SectionPos pos) {
        int sx = pos.x();
        int sy = pos.y();
        int sz = pos.z();
        
        // 检查 Uniform
        if (CrustLight.isSectionUniform(worldId, sx, sy, sz) != 0) {
            // Uniform 或不存在 - 返回 null 或空
            return null;
        }
        
        // 获取光照数据指针
        MemorySegment lightPtr = isBlockLight
            ? CrustLight.getSectionBlockLightPtr(worldId, sx, sy, sz)
            : CrustLight.getSectionSkyLightPtr(worldId, sx, sy, sz);
        
        if (lightPtr == null) {
            return null;
        }
        
        // 复制到 DataLayer (用于网络同步)
        byte[] data = new byte[2048];
        MemorySegment.copy(lightPtr, 0, MemorySegment.ofArray(data), 0, 2048);
        return new DataLayer(data);
    }
}

