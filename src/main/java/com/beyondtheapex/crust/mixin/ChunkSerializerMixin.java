package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.core.Holder;
import net.minecraft.core.registries.Registries;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ImposterProtoChunk;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainer;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.chunk.storage.ChunkSerializer;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.ticks.LevelChunkTicks;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * Mixin 拦截区块加载
 * 
 * 完全替换区块数据加载流程，从 C++ 核心读取数据而不是存档
 */
@Mixin(ChunkSerializer.class)
public abstract class ChunkSerializerMixin {
    
    /**
     * 拦截区块加载，使用 C++ 核心的数据替换存档数据
     */
    @Inject(method = "read", at = @At("HEAD"), cancellable = true)
    private static void onRead(ServerLevel level, 
                               net.minecraft.world.entity.ai.village.poi.PoiManager poiManager,
                               net.minecraft.world.level.chunk.storage.RegionStorageInfo regionStorageInfo,
                               ChunkPos pos, 
                               CompoundTag tag, 
                               CallbackInfoReturnable<ProtoChunk> cir) {
        
        if (!CrustNative.isInitialized()) {
            return;
        }
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) {
            return;
        }
        
        ProtoChunk chunk = ba_crust$createChunkFromCore(level, pos, worldId);
        cir.setReturnValue(chunk);
    }
    
    /**
     * 从 C++ 核心创建区块
     */
    @Unique
    private static ProtoChunk ba_crust$createChunkFromCore(ServerLevel level, ChunkPos pos, int worldId) {
        int chunkX = pos.x;
        int chunkZ = pos.z;
        
        // 创建 Section 数组
        int sectionsCount = level.getSectionsCount();
        LevelChunkSection[] sections = new LevelChunkSection[sectionsCount];
        int minSectionY = level.getMinSection();
        
        // 获取生物群系注册表
        var biomeRegistry = level.registryAccess().registryOrThrow(Registries.BIOME);
        Holder<Biome> defaultBiome = biomeRegistry.getHolderOrThrow(Biomes.PLAINS);
        
        // 为每个 Section 创建并填充数据
        for (int i = 0; i < sectionsCount; i++) {
            int sectionY = minSectionY + i;
            
            // 创建方块数据容器
            PalettedContainer<BlockState> states = new PalettedContainer<>(
                Block.BLOCK_STATE_REGISTRY,
                Blocks.AIR.defaultBlockState(),
                PalettedContainer.Strategy.SECTION_STATES
            );
            
            // 创建生物群系容器
            PalettedContainer<Holder<Biome>> biomes = new PalettedContainer<>(
                biomeRegistry.asHolderIdMap(),
                defaultBiome,
                PalettedContainer.Strategy.SECTION_BIOMES
            );
            
            // 从 C++ 核心填充方块数据
            boolean hasBlocks = ba_crust$fillSectionFromCore(states, worldId, chunkX, sectionY, chunkZ);
            
            sections[i] = new LevelChunkSection(states, biomes);
        }
        
        // 创建 LevelChunk
        LevelChunk levelChunk = new LevelChunk(
            level.getLevel(),
            pos,
            UpgradeData.EMPTY,
            new LevelChunkTicks<Block>(),
            new LevelChunkTicks<Fluid>(),
            0L,  // inhabitedTime
            sections,
            null,  // postLoad
            null   // blendingData
        );
        
        // 包装成 ProtoChunk 返回
        return new ImposterProtoChunk(levelChunk, false);
    }
    
    /**
     * 从 C++ 核心填充 Section 数据
     */
    @Unique
    private static boolean ba_crust$fillSectionFromCore(PalettedContainer<BlockState> states, 
            int worldId, int chunkX, int sectionY, int chunkZ) {
        boolean hasBlocks = false;
        
        for (int x = 0; x < 16; x++) {
            for (int y = 0; y < 16; y++) {
                for (int z = 0; z < 16; z++) {
                    int worldX = chunkX * 16 + x;
                    int worldY = sectionY * 16 + y;
                    int worldZ = chunkZ * 16 + z;
                    
                    int blockStateId = CrustNative.getBlock(worldId, worldX, worldY, worldZ);
                    
                    if (blockStateId != 0) { // 不是空气
                        // 使用 Block.stateById 正确还原完整的 BlockState（包含所有属性）
                        BlockState state = Block.stateById(blockStateId);
                        states.set(x, y, z, state);
                        hasBlocks = true;
                    }
                }
            }
        }
        
        return hasBlocks;
    }
}
