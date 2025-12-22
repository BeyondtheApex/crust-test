package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.native_bridge.CrustLightEngineBridge;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.core.BlockPos;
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

import java.util.concurrent.CompletableFuture;

/**
 * ThreadedLevelLightEngineMixin - 服务端光照引擎重定向
 * 
 * - initializeLight: 什么都不做
 * - lightChunk: 完成所有光照初始化工作
 * 
 * 这确保光照计算从零开始，结果与运行时计算完全一致。
 */
@Mixin(ThreadedLevelLightEngine.class)
public abstract class ThreadedLevelLightEngineMixin extends LevelLightEngine {
    
    public ThreadedLevelLightEngineMixin(LightChunkGetter lightChunkGetter, boolean blockLight, boolean skyLight) {
        super(lightChunkGetter, blockLight, skyLight);
    }
    
    /**
     * @author Crust
     * 
     * 所有光照工作都在 lightChunk 阶段完成
     */
    @Overwrite
    public CompletableFuture<ChunkAccess> initializeLight(ChunkAccess chunk, boolean lightEnabled) {
        // 所有工作都在 lightChunk 阶段完成
        return CompletableFuture.completedFuture(chunk);
    }
    
    /**
     * @author Crust
     * 
     * 流程:
     * 1. 如果区块未点亮 (!lit):
     *    - 清零该区块的所有光照数据
     *    - 扫描并收集所有光源
     *    - 初始化天空光
     *    - 传播光照 (BFS)
     *    - 检查边界一致性
     * 2. 如果区块已点亮 (lit):
     *    - 只检查边界一致性（加载已保存的区块）
     */
    @Overwrite
    public CompletableFuture<ChunkAccess> lightChunk(ChunkAccess chunk, boolean lit) {
        ChunkPos chunkPos = chunk.getPos();
        
        if (this instanceof CrustLightEngineBridge bridge) {
            int worldId = bridge.crust$getWorldId();
            if (worldId >= 0) {
                if (!lit) {
                    // 新生成的区块：完整的光照计算流程
                    chunk.setLightCorrect(false);
                    
                    // 调用新的完整光照 API（ScalableLux方式）
                    // 这会：清零光照 -> 收集光源 -> 初始化天空光 -> 传播 -> 边界检查
                    CrustNative.lightChunk(worldId, chunkPos.x, chunkPos.z);
                    
                    chunk.setLightCorrect(true);
                } else {
                    // 已保存的区块：只检查边界一致性
                    // 光照数据已从存档加载，只需验证边界
                    CrustNative.checkChunkEdges(worldId, chunkPos.x, chunkPos.z);
                }
            }
        }
        
        return CompletableFuture.completedFuture(chunk);
    }
    
    /**
     * @reason 避免操作原版光照任务队列
     * @author Crust
     */
    @Overwrite
    public void updateChunkStatus(ChunkPos pos) {
        // Crust 不使用原版的状态追踪
    }
    
    // 空光照数据（用于清除 section 光照，全零）
    private static final byte[] EMPTY_LIGHT_DATA = new byte[2048];
    
    /**
     * @reason 接收客户端光照数据 - 写入 C++ 内存
     * @author Crust
     * 
     * ThreadedLevelLightEngine 在服务端使用，但客户端也有实例
     * 客户端通过 queueSectionData 接收服务端的光照数据
     * 必须将数据写入 C++ 内存，否则客户端无法正确渲染
     * 
     * ⚠️ 关键：当 nibbles 为 null 或 isEmpty 时，必须清零光照！
     * 这对应光源被破坏后服务端发送的空数据，否则客户端会保留旧光照
     */
    @Overwrite
    public void queueSectionData(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibbles) {
        // 获取 worldId
        if (!(this instanceof CrustLightEngineBridge bridge)) return;
        int worldId = bridge.crust$getWorldId();
        if (worldId < 0) return;
        
        // 客户端接收光照数据，写入 C++ 内存
        if (nibbles != null && !nibbles.isEmpty()) {
            // 有实际数据，写入
            byte[] data = nibbles.getData();
            if (lightType == LightLayer.BLOCK) {
                CrustNative.setSectionBlockLight(worldId, pos.x(), pos.y(), pos.z(), data);
            } else {
                CrustNative.setSectionSkyLight(worldId, pos.x(), pos.y(), pos.z(), data);
            }
        } else {
            // ✅ 修复：nibbles 为 null 或 isEmpty()，清零光照
            // 这对应光源被破坏后的情况，服务端发送空数据表示该 Section 无光照
            if (lightType == LightLayer.BLOCK) {
                CrustNative.setSectionBlockLight(worldId, pos.x(), pos.y(), pos.z(), EMPTY_LIGHT_DATA);
            } else {
                CrustNative.setSectionSkyLight(worldId, pos.x(), pos.y(), pos.z(), EMPTY_LIGHT_DATA);
            }
        }
    }
    
    /**
     * @reason 避免操作原版数据保留机制
     * @author Crust
     */
    @Overwrite
    public void retainData(ChunkPos pos, boolean retainData) {
        // Crust 不使用原版的数据保留机制
    }
}
