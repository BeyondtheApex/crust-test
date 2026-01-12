package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.core.ChunkSectionBinder;
import com.beyondtheapex.crust.core.GlobalDirtyFlag;
import com.beyondtheapex.crust.native_bridge.CrustSection;
import net.minecraft.core.Registry;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ImposterProtoChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.levelgen.blending.BlendingData;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * ChunkAccess Mixin - 服务端 Section 绑定 + 全局脏标志
 * 
 * <p>在 ChunkAccess 构造时，为每个 Section 绑定 C++ 核心。
 * 业务逻辑委托给 ChunkSectionBinder（批量绑定）。</p>
 * 
 * <h2>生命周期</h2>
 * <ul>
 *   <li>ProtoChunk 构造时绑定 Section（首次绑定）</li>
 *   <li>LevelChunk 构造时复用 ProtoChunk 的 Section（已绑定，检查跳过）</li>
 *   <li>ImposterProtoChunk 跳过（只是包装器）</li>
 * </ul>
 * 
 * <h2>Unsaved 标志简化</h2>
 * <p>不再同步每个 Chunk 的 unsaved 标志到 C++。
 * 改为使用全局 {@link GlobalDirtyFlag}：
 * <ul>
 *   <li>setUnsaved(true) → GlobalDirtyFlag.markDirty()</li>
 *   <li>保存时调用 C++ 的 crust_saveDirtySections()</li>
 *   <li>C++ 端自己维护精确的脏 Section 列表</li>
 * </ul>
 * </p>
 */
@Mixin(ChunkAccess.class)
public abstract class ChunkAccessMixin {
    
    @Shadow @Final protected ChunkPos chunkPos;
    @Shadow @Final protected LevelChunkSection[] sections;
    @Shadow @Final protected LevelHeightAccessor levelHeightAccessor;
    @Shadow protected boolean unsaved;
    
    /**
     * 在构造函数末尾绑定所有 Section
     * 
     * <p>使用新的批量绑定 API：一次 C++ 调用获取所有 Section 指针。
     * 如果 Section 已经绑定（例如从 ProtoChunk 复用），则跳过。</p>
     */
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(ChunkPos chunkPos, UpgradeData upgradeData, 
                       LevelHeightAccessor levelHeightAccessor, 
                       Registry<Biome> biomeRegistry, long inhabitedTime, 
                       LevelChunkSection[] sections, BlendingData blendingData,
                       CallbackInfo ci) {
        
        // 跳过 ImposterProtoChunk - 它只是包装器，sections 不是实际使用的
        if ((Object) this instanceof ImposterProtoChunk) {
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ChunkAccessMixin.onInit: 跳过 ImposterProtoChunk at [{},{}]", 
                    chunkPos.x, chunkPos.z);
            }
            return;
        }
        
        // 检查第一个 Section 是否已经绑定（复用自 ProtoChunk）
        boolean sectionsAlreadyBound = false;
        if (this.sections.length > 0 && this.sections[0] != null) {
            if (this.sections[0] instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                sectionsAlreadyBound = true;
                if (Crust.DEBUG) {
                    Object self = this;
                    Crust.LOGGER.debug("[Crust] ChunkAccessMixin.onInit: {} at [{},{}] - sections already bound, skipping section binding", 
                        self.getClass().getSimpleName(), chunkPos.x, chunkPos.z);
                }
            }
        }
        
        // 绑定 Section（如果还没绑定）
        if (!sectionsAlreadyBound) {
            ChunkSectionBinder.bindSectionsOnConstruct(
                this.sections, 
                chunkPos, 
                levelHeightAccessor, 
                biomeRegistry
            );
        }
        
        // 注意：LevelChunk 的绑定在 LevelChunkMixin.setLoaded(true) 中处理
        // 不在这里绑定 ICrustChunk，因为父类构造函数返回时 mixin 字段可能未正确初始化
    }
    
    // ========================================================================
    // Unsaved 标志简化
    // ========================================================================
    
    /**
     * 拦截 setUnsaved(true)，设置全局脏标志
     * 
     * <p>不再同步到 C++ 的每个 Chunk/Section。
     * 只设置全局标志，让保存系统知道有数据需要保存。
     * C++ 端自己追踪具体哪些 Section 是脏的。</p>
     */
    @Inject(method = "setUnsaved", at = @At("HEAD"))
    private void ba_crust$onSetUnsaved(boolean unsaved, CallbackInfo ci) {
        if (unsaved) {
            // 任何 Chunk 标记为脏 → 设置全局标志
            GlobalDirtyFlag.markDirty();
        }
        // setUnsaved(false) 不需要处理，保存系统会在保存完成后清除全局标志
    }
    
    /**
     * 拦截 isUnsaved()，同时检查 C++ 侧是否有脏数据
     * 
     * <p>如果 Java 的 unsaved 为 false，但 C++ 有该 Chunk 的 Section 
     * 标记了 FLAG_UNSAVED，则返回 true，确保 ChunkMap.save() 能触发保存。</p>
     */
    @Inject(method = "isUnsaved", at = @At("HEAD"), cancellable = true)
    private void ba_crust$onIsUnsaved(CallbackInfoReturnable<Boolean> cir) {
        // 跳过 ImposterProtoChunk
        if ((Object) this instanceof ImposterProtoChunk) {
            return;
        }
        
        // 如果 Java 已经是 true，不需要额外检查
        if (this.unsaved) {
            return;
        }
        
        // 检查 C++ 侧是否有未保存数据
        int worldId = ChunkSectionBinder.getWorldIdFromHeightAccessor(this.levelHeightAccessor);
        if (worldId >= 0 && CrustSection.chunkHasUnsavedSections(worldId, this.chunkPos.x, this.chunkPos.z)) {
            cir.setReturnValue(true);
        }
    }
}
