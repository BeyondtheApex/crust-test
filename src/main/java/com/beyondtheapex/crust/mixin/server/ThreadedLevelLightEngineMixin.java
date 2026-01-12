package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.native_bridge.CrustLightEngineBridge;
import com.beyondtheapex.crust.native_bridge.CrustLight;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ThreadedLevelLightEngine;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LightChunkGetter;
import net.minecraft.world.level.lighting.LevelLightEngine;
import org.jetbrains.annotations.Nullable;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Overwrite;
import org.spongepowered.asm.mixin.Unique;

import java.util.concurrent.CompletableFuture;

/**
 * ThreadedLevelLightEngine Mixin - 服务端光照引擎
 * 
 * 这是服务端专用类，不需要客户端回退逻辑。
 */
@Mixin(ThreadedLevelLightEngine.class)
public abstract class ThreadedLevelLightEngineMixin extends LevelLightEngine {
    
    @Unique
    private static final byte[] EMPTY_LIGHT_DATA = new byte[2048];
    
    public ThreadedLevelLightEngineMixin(LightChunkGetter lightChunkGetter, boolean blockLight, boolean skyLight) {
        super(lightChunkGetter, blockLight, skyLight);
    }
    
    /** @author Crust @reason 所有光照工作在 lightChunk 阶段完成 */
    @Overwrite
    public CompletableFuture<ChunkAccess> initializeLight(ChunkAccess chunk, boolean lightEnabled) {
        return CompletableFuture.completedFuture(chunk);
    }
    
    /** @author Crust @reason 完整光照计算流程 */
    @Overwrite
    public CompletableFuture<ChunkAccess> lightChunk(ChunkAccess chunk, boolean lit) {
        ChunkPos chunkPos = chunk.getPos();
        
        if (this instanceof CrustLightEngineBridge bridge) {
            int worldId = bridge.crust$getWorldId();
            if (worldId >= 0) {
                if (!lit) {
                    chunk.setLightCorrect(false);
                    CrustLight.lightChunk(worldId, chunkPos.x, chunkPos.z);
                    chunk.setLightCorrect(true);
                } else {
                    CrustLight.checkChunkEdges(worldId, chunkPos.x, chunkPos.z);
                }
            }
        }
        return CompletableFuture.completedFuture(chunk);
    }
    
    /** @author Crust @reason 避免操作原版光照任务队列 */
    @Overwrite
    public void updateChunkStatus(ChunkPos pos) {
        // Crust 不使用原版状态追踪
    }
    
    /** @author Crust @reason 光照数据写入 C++ 内存 */
    @Overwrite
    public void queueSectionData(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibbles) {
        if (!(this instanceof CrustLightEngineBridge bridge)) return;
        int worldId = bridge.crust$getWorldId();
        if (worldId < 0) return;
        
        if (nibbles != null && !nibbles.isEmpty()) {
            byte[] data = nibbles.getData();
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
    }
    
    /** @author Crust @reason 避免操作原版数据保留机制 */
    @Overwrite
    public void retainData(ChunkPos pos, boolean retainData) {
        // Crust 不使用原版数据保留机制
    }
}
