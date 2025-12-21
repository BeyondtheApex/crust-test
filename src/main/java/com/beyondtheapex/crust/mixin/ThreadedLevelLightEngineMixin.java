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
 * ThreadedLevelLightEngine 继承自 LevelLightEngine，
 * 用于服务端异步光照计算。
 * 
 * 我们覆写关键方法让区块加载流程能继续，
 * 同时禁用原版的异步光照任务队列。
 */
@Mixin(ThreadedLevelLightEngine.class)
public abstract class ThreadedLevelLightEngineMixin extends LevelLightEngine {
    
    public ThreadedLevelLightEngineMixin(LightChunkGetter lightChunkGetter, boolean blockLight, boolean skyLight) {
        super(lightChunkGetter, blockLight, skyLight);
    }
    
    /**
     * @reason 初始化区块光照 - 使用 Crust C++ 实现
     * @author Crust
     * 
     * 执行顺序：
     * 1. 扫描所有光源方块（熔岩、发光方块等）加入 BFS 队列
     * 2. 使用高度图 + bitmask 快速初始化天空光（仅表面以上）
     */
    @Overwrite
    public CompletableFuture<ChunkAccess> initializeLight(ChunkAccess chunk, boolean lightEnabled) {
        ChunkPos chunkPos = chunk.getPos();
        
        // 获取 worldId（通过父类的 Bridge 接口）
        if (this instanceof CrustLightEngineBridge bridge) {
            int worldId = bridge.crust$getWorldId();
            if (worldId >= 0) {
                // 调用新的统一初始化 API：扫描光源 + 初始化天空光
                CrustNative.initializeChunkLight(worldId, chunkPos.x, chunkPos.z);
            }
        }
        
        return CompletableFuture.completedFuture(chunk);
    }
    
    /**
     * @reason 传播区块光照 - 使用 Crust C++ 实现
     * @author Crust
     * 
     * 执行顺序：
     * 1. 运行所有待处理的光照 BFS 传播
     * 2. 检查区块边界与邻居的光照一致性
     * 3. 再次传播处理边界差异（洞穴入口光照）
     */
    @Overwrite
    public CompletableFuture<ChunkAccess> lightChunk(ChunkAccess chunk, boolean isLighted) {
        ChunkPos chunkPos = chunk.getPos();
        
        // 标记光照已正确
        chunk.setLightCorrect(true);
        
        // 只在非已点亮区块时传播光照
        if (!isLighted) {
            if (this instanceof CrustLightEngineBridge bridge) {
                int worldId = bridge.crust$getWorldId();
                if (worldId >= 0) {
                    // 调用新的传播 API：BFS传播 + 边界检查 + 再次传播
                    CrustNative.propagateChunkLight(worldId, chunkPos.x, chunkPos.z);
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
