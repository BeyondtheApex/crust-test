package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustBlocks;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.core.Holder;
import net.minecraft.core.registries.Registries;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.*;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.ticks.LevelChunkTicks;

/**
 * ChunkSerializerCore - 区块序列化的核心业务逻辑
 */
public class ChunkSerializerCore {
    
    /**
     * 从 C++ 核心创建区块
     * @return ProtoChunk，或 null 表示走原版
     */
    public static ProtoChunk createChunkFromCore(ServerLevel level, ChunkPos pos) {
        if (!NativeLoader.isInitialized()) return null;
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) return null;
        
        int chunkX = pos.x;
        int chunkZ = pos.z;
        
        int sectionsCount = level.getSectionsCount();
        LevelChunkSection[] sections = new LevelChunkSection[sectionsCount];
        int minSectionY = level.getMinSection();
        
        var biomeRegistry = level.registryAccess().registryOrThrow(Registries.BIOME);
        Holder<Biome> defaultBiome = biomeRegistry.getHolderOrThrow(Biomes.PLAINS);
        
        for (int i = 0; i < sectionsCount; i++) {
            int sectionY = minSectionY + i;
            
            PalettedContainer<BlockState> states = new PalettedContainer<>(
                Block.BLOCK_STATE_REGISTRY,
                Blocks.AIR.defaultBlockState(),
                PalettedContainer.Strategy.SECTION_STATES
            );
            
            PalettedContainer<Holder<Biome>> biomes = new PalettedContainer<>(
                biomeRegistry.asHolderIdMap(),
                defaultBiome,
                PalettedContainer.Strategy.SECTION_BIOMES
            );
            
            fillSectionFromCore(states, worldId, chunkX, sectionY, chunkZ);
            sections[i] = new LevelChunkSection(states, biomes);
        }
        
        LevelChunk levelChunk = new LevelChunk(
            level.getLevel(), pos, UpgradeData.EMPTY,
            new LevelChunkTicks<Block>(), new LevelChunkTicks<Fluid>(),
            0L, sections, null, null
        );
        
        return new ImposterProtoChunk(levelChunk, false);
    }
    
    private static void fillSectionFromCore(PalettedContainer<BlockState> states, 
            int worldId, int chunkX, int sectionY, int chunkZ) {
        for (int x = 0; x < 16; x++) {
            for (int y = 0; y < 16; y++) {
                for (int z = 0; z < 16; z++) {
                    int worldX = chunkX * 16 + x;
                    int worldY = sectionY * 16 + y;
                    int worldZ = chunkZ * 16 + z;
                    
                    int blockStateId = CrustBlocks.getBlock(worldId, worldX, worldY, worldZ);
                    
                    if (blockStateId != 0) {
                        BlockState state = Block.stateById(blockStateId);
                        states.set(x, y, z, state);
                    }
                }
            }
        }
    }
}
