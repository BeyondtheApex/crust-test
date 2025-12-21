package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.native_bridge.CrustLightEngineBridge;
import com.beyondtheapex.crust.native_bridge.CrustLightReader;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LightChunkGetter;
import net.minecraft.world.level.lighting.LayerLightEventListener;
import net.minecraft.world.level.lighting.LevelLightEngine;
import net.minecraft.world.level.lighting.LightEventListener;
import org.jetbrains.annotations.Nullable;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Overwrite;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * LevelLightEngineMixin - 光照引擎重定向
 * 
 * 核心功能:
 * 1. 销毁原版光照引擎（blockEngine/skyEngine = null）
 * 2. 拦截 checkBlock() 等更新 API → 转发到 C++ 核心
 * 3. 拦截 getLayerListener() → 返回 CrustLightReader 零拷贝读取
 * 4. runLightUpdates() → 调用 C++ 光照传播
 * 5. queueSectionData() 为空 - 客户端数据由 clientUpdateLight 处理
 */
@Mixin(LevelLightEngine.class)
public abstract class LevelLightEngineMixin implements LightEventListener, CrustLightEngineBridge {
    
    // 注意：原版的 blockEngine 和 skyEngine 是 final 字段，无法修改
    // 我们通过 @Overwrite 所有使用它们的方法来完全绕过原版光照引擎
    
    @Unique private int ba_crust$worldId = -1;
    @Unique private CrustLightReader ba_crust$blockLightReader;
    @Unique private CrustLightReader ba_crust$skyLightReader;
    @Unique private boolean ba_crust$initialized = false;
    @Unique private LightChunkGetter ba_crust$chunkSource;
    
    // 脏 Section 缓冲区（避免每帧分配）
    @Unique private static final int MAX_DIRTY_SECTIONS = 256;
    @Unique private final long[] ba_crust$dirtySectionsBuffer = new long[MAX_DIRTY_SECTIONS];
    
    // 空光照数据（用于清除 section 光照，全零）
    @Unique private static final byte[] ba_crust$EMPTY_LIGHT_DATA = new byte[2048];
    
    /**
     * 构造函数注入 - 保存 chunkSource 引用
     */
    @Inject(method = "<init>", at = @At("TAIL"))
    private void onConstruct(LightChunkGetter chunkProvider, boolean hasBlockLight, boolean hasSkyLight, CallbackInfo ci) {
        this.ba_crust$chunkSource = chunkProvider;
    }
    
    @Unique
    private void ba_crust$ensureInit() {
        if (ba_crust$initialized) return;
        
        // 注意：blockEngine 和 skyEngine 是 final 字段，不能在这里修改
        // 但由于我们 @Overwrite 了所有使用它们的方法，原版引擎不会被调用
        // 原版引擎会继续存在但不会被使用（会浪费一些内存，但功能正确）
        
        ba_crust$initialized = true;
    }
    
    /**
     * 设置世界ID（由 CrustWorldManager 调用）
     * 实现 CrustLightEngineBridge 接口
     */
    @Override
    public void crust$setWorldId(int worldId) {
        this.ba_crust$worldId = worldId;
        this.ba_crust$blockLightReader = new CrustLightReader(worldId, LightLayer.BLOCK);
        this.ba_crust$skyLightReader = new CrustLightReader(worldId, LightLayer.SKY);
        ba_crust$ensureInit();
        Crust.LOGGER.info("[Crust] LightEngine bound to world {}", worldId);
    }
    
    /**
     * 获取当前绑定的世界ID
     * 实现 CrustLightEngineBridge 接口
     */
    @Override
    public int crust$getWorldId() {
        return this.ba_crust$worldId;
    }
    
    /**
     * 客户端接收光照数据（来自服务器的数据包）
     * 实现 CrustLightEngineBridge 接口
     * 
     * 此方法由 ClientPacketListenerMixin 调用，用于处理客户端接收到的光照数据。
     */
    @Override
    public void crust$clientUpdateLight(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibble) {
        if (ba_crust$worldId < 0) return;
        
        // 将服务器发来的光照数据写入 C++ 内存
        if (nibble != null && !nibble.isEmpty()) {
            // 有实际数据，写入
            byte[] data = nibble.getData();
            if (lightType == LightLayer.BLOCK) {
                CrustNative.setSectionBlockLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), data);
            } else {
                CrustNative.setSectionSkyLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), data);
            }
        } else {
            // nibble 为 null 或 isEmpty()，表示该 section 光照应该清零
            // 这对于火把等光源被破坏后的情况至关重要
            if (lightType == LightLayer.BLOCK) {
                CrustNative.setSectionBlockLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), ba_crust$EMPTY_LIGHT_DATA);
            } else {
                CrustNative.setSectionSkyLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), ba_crust$EMPTY_LIGHT_DATA);
            }
        }
        
        // 通知渲染层该 Section 需要刷新
        if (ba_crust$chunkSource != null) {
            ba_crust$chunkSource.onLightUpdate(lightType, pos);
        }
    }
    
    /**
     * @reason 方块变化已由 C++ World::setBlock() 自动处理
     *         此处拦截非方块变化的光照更新（如 Section 状态变化）
     * @author Crust
     */
    @Overwrite
    public void checkBlock(BlockPos pos) {
        if (ba_crust$worldId < 0) return;
        
        // 方块变化已由 C++ setBlock 内部处理
        // 这里只处理外部直接调用的情况（如 NeoForge 光源 API）
        CrustNative.checkBlockLight(ba_crust$worldId, pos.getX(), pos.getY(), pos.getZ(), 
                                    (short)0, (short)0);  // 0,0 = 重新检查模式
    }
    
    /**
     * @reason 替换为 C++ 光照传播，并通知客户端脏 Section
     * @author Crust
     */
    @Overwrite
    public int runLightUpdates() {
        if (ba_crust$worldId < 0) return 0;
        
        // 判断是服务器还是客户端
        boolean isClient = ba_crust$chunkSource instanceof net.minecraft.client.multiplayer.ClientChunkCache;
        
        int updates = CrustNative.runLightUpdates(ba_crust$worldId, 1000000);

        if (ba_crust$chunkSource != null) {
            try {
                // 使用专用的光照更新影响 Section API（类似原版 sectionsAffectedByLightUpdates）
                int dirtyCount = CrustNative.getLightAffectedSections(ba_crust$worldId, ba_crust$dirtySectionsBuffer);
                
                // 只在服务器端输出关键日志（减少噪音）
                if (dirtyCount > 0 && !isClient) {
                    Crust.LOGGER.info("[Crust Server] runLightUpdates: worldId={}, updates={}, dirtyCount={}", 
                        ba_crust$worldId, updates, dirtyCount);
                }
                
                for (int i = 0; i < dirtyCount; i++) {
                    long packed = ba_crust$dirtySectionsBuffer[i];
                    // 解包 Section 坐标 (与 SectionPos.asLong 格式一致)
                    int sx = SectionPos.x(packed);
                    int sy = SectionPos.y(packed);
                    int sz = SectionPos.z(packed);
                    
                    // 通知两种光照层都已更新
                    ba_crust$chunkSource.onLightUpdate(LightLayer.BLOCK, SectionPos.of(sx, sy, sz));
                    ba_crust$chunkSource.onLightUpdate(LightLayer.SKY, SectionPos.of(sx, sy, sz));
                }
            } catch (Throwable e) {
                Crust.LOGGER.error("[Crust] Error in runLightUpdates dirty section notification: {}", e.getMessage(), e);
            }
        }

        return updates;
    }
    
    /**
     * @reason 检查是否有待处理的光照更新
     * @author Crust
     */
    @Overwrite
    public boolean hasLightWork() {
        if (ba_crust$worldId < 0) return false;
        
        return CrustNative.hasLightWork(ba_crust$worldId);
    }
    
    /**
     * @reason Section 状态变化时重新检查光照
     * @author Crust
     */
    @Overwrite
    public void updateSectionStatus(SectionPos pos, boolean isEmpty) {
        if (ba_crust$worldId < 0) return;
        
        // Section 从空变非空或反之，可能需要更新光照
        CrustNative.updateSectionStatus(ba_crust$worldId, pos.x(), pos.y(), pos.z(), isEmpty);
    }
    
    /**
     * @reason 返回 Crust 零拷贝光照读取器
     * @author Crust
     */
    @Overwrite
    public LayerLightEventListener getLayerListener(LightLayer lightType) {
        if (ba_crust$worldId < 0) {
            // 未初始化时返回空实现
            return LayerLightEventListener.DummyLightLayerEventListener.INSTANCE;
        }
        
        return lightType == LightLayer.BLOCK ? ba_crust$blockLightReader : ba_crust$skyLightReader;
    }
    
    /**
     * @reason 直接从 C++ 获取合并光照
     * @author Crust
     */
    @Overwrite
    public int getRawBrightness(BlockPos pos, int ambientDarkness) {
        if (ba_crust$worldId < 0) return 0;
        
        int blockLight = CrustNative.getBlockLight(ba_crust$worldId, pos.getX(), pos.getY(), pos.getZ());
        int skyLight = CrustNative.getSkyLight(ba_crust$worldId, pos.getX(), pos.getY(), pos.getZ());
        
        // 应用环境暗度到天空光
        int adjustedSkyLight = Math.max(0, skyLight - ambientDarkness);
        
        return Math.max(blockLight, adjustedSkyLight);
    }
    
    /**
     * @reason 判断 Section 是否有光照数据（用于渲染判断）
     * @author Crust
     */
    @Overwrite
    public boolean lightOnInSection(SectionPos sectionPos) {
        // 如果 Crust 已初始化，始终返回 true（C++ 核心管理光照数据）
        // 这对于渲染非常重要！
        return ba_crust$worldId >= 0;
    }
    
    /**
     * @reason 避免与原版光照状态冲突 - 客户端数据由 clientUpdateLight 专门处理
     * @author Crust
     * 
     * ClientPacketListenerMixin 会拦截并重定向到 clientUpdateLight
     * 
     * 注意：区块卸载时的 queueLightRemoval 可能直接调用此方法，
     * 这种情况下也要正确处理光照清除。
     */
    @Overwrite
    public void queueSectionData(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibble) {
        // 如果是客户端且有世界ID，也处理这个调用（兼容 queueLightRemoval 路径）
        if (ba_crust$worldId >= 0) {
            if (nibble != null && !nibble.isEmpty()) {
                byte[] data = nibble.getData();
                if (lightType == LightLayer.BLOCK) {
                    CrustNative.setSectionBlockLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), data);
                } else {
                    CrustNative.setSectionSkyLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), data);
                }
            } else {
                // 清除光照数据
                if (lightType == LightLayer.BLOCK) {
                    CrustNative.setSectionBlockLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), ba_crust$EMPTY_LIGHT_DATA);
                } else {
                    CrustNative.setSectionSkyLight(ba_crust$worldId, pos.x(), pos.y(), pos.z(), ba_crust$EMPTY_LIGHT_DATA);
                }
            }
            // 通知渲染层刷新
            if (ba_crust$chunkSource != null) {
                ba_crust$chunkSource.onLightUpdate(lightType, pos);
            }
        }
    }
    
    /**
     * @reason 避免操作原版光照数据
     * @author Crust
     */
    @Overwrite
    public void retainData(ChunkPos pos, boolean retain) {
        // 不使用原版的数据保留机制
    }
    
    /**
     * @reason 区块启用光照
     * @author Crust
     */
    @Overwrite
    public void setLightEnabled(ChunkPos pos, boolean lightEnabled) {
        if (ba_crust$worldId < 0) return;
        
        if (lightEnabled) {
            // 区块加载后检查边界光照一致性
            CrustNative.checkChunkEdges(ba_crust$worldId, pos.x, pos.z);
        }
    }
    
    /**
     * @reason 初始化区块光照
     * @author Crust
     */
    @Overwrite
    public void propagateLightSources(ChunkPos pos) {
        if (ba_crust$worldId < 0) return;
        
        // 初始化天空光
        CrustNative.initializeSkyLight(ba_crust$worldId, pos.x, pos.z);
    }
}
