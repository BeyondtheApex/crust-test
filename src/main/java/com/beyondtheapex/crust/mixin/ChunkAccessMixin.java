package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.core.Registry;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.levelgen.blending.BlendingData;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * ChunkAccess Mixin - Section 位置绑定
 * 
 * 在 Section 数组创建/初始化时，为每个 Section 注入位置信息，
 * 使其能够正确访问 C++ 核心数据。
 */
@Mixin(ChunkAccess.class)
public abstract class ChunkAccessMixin {
    
    @Shadow @Final protected ChunkPos chunkPos;
    @Shadow @Final protected LevelChunkSection[] sections;
    @Shadow @Final protected LevelHeightAccessor levelHeightAccessor;
    
    /**
     * 在构造函数末尾绑定所有 Section 的位置信息
     */
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(ChunkPos chunkPos, UpgradeData upgradeData, 
                       LevelHeightAccessor levelHeightAccessor, 
                       Registry<Biome> biomeRegistry, long inhabitedTime, 
                       LevelChunkSection[] sections, BlendingData blendingData,
                       CallbackInfo ci) {
        if (!CrustNative.isInitialized()) {
            return;
        }
        
        // 获取世界 ID（在构造时可能还没有 Level 引用，使用活动世界）
        int worldId = CrustWorldManager.getActiveServerWorldId();
        if (worldId < 0) {
            return;
        }
        
        // 为每个 Section 绑定位置信息
        int minSectionY = levelHeightAccessor.getMinSection();
        for (int i = 0; i < this.sections.length; i++) {
            LevelChunkSection section = this.sections[i];
            if (section != null) {
                int sectionY = minSectionY + i;
                bindSection(section, worldId, chunkPos.x, sectionY, chunkPos.z);
            }
        }
    }
    
    /**
     * 绑定单个 Section 到 C++ 核心
     */
    private static void bindSection(LevelChunkSection section, int worldId, 
                                    int sectionX, int sectionY, int sectionZ) {
        // 通过 Mixin 接口调用注入的方法
        if (section instanceof ICrustSection crustSection) {
            crustSection.ba_crust$bind(worldId, sectionX, sectionY, sectionZ);
        }
    }
}
