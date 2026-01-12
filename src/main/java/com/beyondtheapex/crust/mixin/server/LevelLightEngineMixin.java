package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.LightCore;
import com.beyondtheapex.crust.native_bridge.CrustLightEngineBridge;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LightChunkGetter;
import net.minecraft.world.level.lighting.LayerLightEventListener;
import net.minecraft.world.level.lighting.LevelLightEngine;
import net.minecraft.world.level.lighting.LightEngine;
import net.minecraft.world.level.lighting.LightEventListener;
import org.jetbrains.annotations.Nullable;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Overwrite;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * LevelLightEngine Mixin - 服务端光照拦截
 * 
 * 业务逻辑委托给 LightCore，客户端回退到原版光照引擎。
 */
@Mixin(LevelLightEngine.class)
public abstract class LevelLightEngineMixin implements LightEventListener, CrustLightEngineBridge {
    
    @Shadow private LightEngine<?, ?> blockEngine;
    @Shadow private LightEngine<?, ?> skyEngine;
    
    @Unique private final LightCore ba_crust$core = new LightCore();
    
    @Inject(method = "<init>", at = @At("TAIL"))
    private void onConstruct(LightChunkGetter chunkProvider, boolean hasBlockLight, boolean hasSkyLight, CallbackInfo ci) {
        ba_crust$core.setChunkSource(chunkProvider);
    }
    
    @Override
    public void crust$setWorldId(int worldId) {
        ba_crust$core.setWorldId(worldId);
    }
    
    @Override
    public int crust$getWorldId() {
        return ba_crust$core.getWorldId();
    }
    
    // ========================================================================
    // @Overwrite 方法 - 服务端使用 Core，客户端使用原版引擎
    // ========================================================================
    
    /** @author Crust @reason 重定向到 C++ 光照引擎 */
    @Overwrite
    public void checkBlock(BlockPos pos) {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null) blockEngine.checkBlock(pos);
            if (skyEngine != null) skyEngine.checkBlock(pos);
            return;
        }
        ba_crust$core.checkBlock(pos);
    }
    
    /** @author Crust @reason 重定向到 C++ 光照引擎 */
    @Overwrite
    public int runLightUpdates() {
        if (!ba_crust$core.isBound()) {
            int updates = 0;
            if (blockEngine != null) updates += blockEngine.runLightUpdates();
            if (skyEngine != null) updates += skyEngine.runLightUpdates();
            return updates;
        }
        return ba_crust$core.runLightUpdates();
    }
    
    /** @author Crust @reason 重定向到 C++ 光照引擎 */
    @Overwrite
    public boolean hasLightWork() {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null && blockEngine.hasLightWork()) return true;
            return skyEngine != null && skyEngine.hasLightWork();
        }
        return ba_crust$core.hasLightWork();
    }
    
    /** @author Crust @reason 重定向到 C++ 光照引擎 */
    @Overwrite
    public void updateSectionStatus(SectionPos pos, boolean isEmpty) {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null) blockEngine.updateSectionStatus(pos, isEmpty);
            if (skyEngine != null) skyEngine.updateSectionStatus(pos, isEmpty);
            return;
        }
        ba_crust$core.updateSectionStatus(pos, isEmpty);
    }
    
    /** @author Crust @reason 返回 Crust 光照读取器 */
    @Overwrite
    public LayerLightEventListener getLayerListener(LightLayer lightType) {
        if (!ba_crust$core.isBound()) {
            if (lightType == LightLayer.BLOCK) {
                return blockEngine != null ? blockEngine : LayerLightEventListener.DummyLightLayerEventListener.INSTANCE;
            } else {
                return skyEngine != null ? skyEngine : LayerLightEventListener.DummyLightLayerEventListener.INSTANCE;
            }
        }
        return ba_crust$core.getLayerListener(lightType);
    }
    
    /** @author Crust @reason 从 C++ 获取光照 */
    @Overwrite
    public int getRawBrightness(BlockPos pos, int ambientDarkness) {
        if (!ba_crust$core.isBound()) {
            int blockLight = getLayerListener(LightLayer.BLOCK).getLightValue(pos);
            int skyLight = getLayerListener(LightLayer.SKY).getLightValue(pos) - ambientDarkness;
            return Math.max(blockLight, Math.max(0, skyLight));
        }
        return ba_crust$core.getRawBrightness(pos, ambientDarkness);
    }
    
    /** @author Crust @reason Crust 管理所有光照数据 */
    @Overwrite
    public boolean lightOnInSection(SectionPos sectionPos) {
        if (!ba_crust$core.isBound()) {
            boolean hasBlock = blockEngine != null && blockEngine.getDebugSectionType(sectionPos.asLong()) != null;
            boolean hasSky = skyEngine != null && skyEngine.getDebugSectionType(sectionPos.asLong()) != null;
            return hasBlock || hasSky;
        }
        return ba_crust$core.lightOnInSection(sectionPos);
    }
    
    /** @author Crust @reason 光照数据写入 C++ 内存 */
    @Overwrite
    public void queueSectionData(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibble) {
        if (!ba_crust$core.isBound()) {
            LightEngine<?, ?> engine = lightType == LightLayer.BLOCK ? blockEngine : skyEngine;
            if (engine != null) engine.queueSectionData(pos.asLong(), nibble);
            return;
        }
        ba_crust$core.queueSectionData(lightType, pos, nibble);
    }
    
    /** @author Crust @reason 避免操作原版数据 */
    @Overwrite
    public void retainData(ChunkPos pos, boolean retain) {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null) blockEngine.retainData(pos, retain);
            if (skyEngine != null) skyEngine.retainData(pos, retain);
            return;
        }
        ba_crust$core.retainData(pos, retain);
    }
    
    /** @author Crust @reason 区块启用光照 */
    @Overwrite
    public void setLightEnabled(ChunkPos pos, boolean lightEnabled) {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null) blockEngine.setLightEnabled(pos, lightEnabled);
            if (skyEngine != null) skyEngine.setLightEnabled(pos, lightEnabled);
            return;
        }
        ba_crust$core.setLightEnabled(pos, lightEnabled);
    }
    
    /** @author Crust @reason 初始化区块光照 */
    @Overwrite
    public void propagateLightSources(ChunkPos pos) {
        if (!ba_crust$core.isBound()) {
            if (blockEngine != null) blockEngine.propagateLightSources(pos);
            if (skyEngine != null) skyEngine.propagateLightSources(pos);
            return;
        }
        ba_crust$core.propagateLightSources(pos);
    }
}
