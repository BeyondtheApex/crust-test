package com.beyondtheapex.crust.mc.scheduler;

import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.WorldGenRegion;
import net.minecraft.util.StaticCache2D;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ChunkGenerator;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.chunk.status.ChunkStep;
import net.minecraft.world.level.chunk.status.WorldGenContext;
import net.minecraft.world.level.levelgen.GenerationStep;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.blending.Blender;
import net.minecraft.world.level.levelgen.structure.templatesystem.StructureTemplateManager;

import java.util.concurrent.CompletableFuture;

/**
 * 原版生成器桥接
 * 
 * 封装原版 ChunkGenerator 的调用，适配 Section 粒度调度。
 * 
 * 设计说明：
 * 1. 某些生成阶段（NOISE, SURFACE）可以按 Section 粒度执行
 * 2. 某些阶段（STRUCTURE_STARTS, FEATURES）必须在整个 Chunk 上执行
 * 3. 这个类负责处理这些差异
 */
@SuppressWarnings("preview")
public class VanillaGeneratorBridge {
    
    private final ServerLevel level;
    private final ChunkGenerator generator;
    private final StructureTemplateManager structureManager;
    private final RandomState randomState;
    
    public VanillaGeneratorBridge(ServerLevel level) {
        this.level = level;
        this.generator = level.getChunkSource().getGenerator();
        this.structureManager = level.getServer().getStructureManager();
        this.randomState = level.getChunkSource().randomState();
    }
    
    // ========================================================================
    // 结构相关（Chunk 粒度）
    // ========================================================================
    
    /**
     * 生成结构起始点
     * 
     * 注意：这是 Chunk 级别的操作，不是 Section 级别
     * 只在 Section Y 匹配某个特定值时执行（如 Y=0）
     */
    public void createStructures(ChunkAccess chunk) {
        if (level.getServer().getWorldData().worldGenOptions().generateStructures()) {
            generator.createStructures(
                level.registryAccess(),
                level.getChunkSource().getGeneratorState(),
                level.structureManager(),
                chunk,
                structureManager,
                level.dimension()  // MC 1.21.11: Added ResourceKey<Level> parameter
            );
        }
        level.onStructureStartsAvailable(chunk);
    }
    
    /**
     * 建立结构引用
     */
    public void createReferences(ChunkAccess chunk, WorldGenRegion region) {
        generator.createReferences(
            region,
            level.structureManager().forWorldGenRegion(region),
            chunk
        );
    }
    
    // ========================================================================
    // 生物群系（Section 粒度）
    // ========================================================================
    
    /**
     * 生成生物群系
     * 
     * 这个可以按 Section 执行，但原版 API 仍是 Chunk 粒度。
     * 我们在 Section 级别调用，但实际上是填充整个 Chunk 的群系。
     */
    public CompletableFuture<ChunkAccess> createBiomes(ChunkAccess chunk, WorldGenRegion region) {
        return generator.createBiomes(
            randomState,
            Blender.of(region),
            level.structureManager().forWorldGenRegion(region),
            chunk
        );
    }
    
    // ========================================================================
    // 噪声地形（理论上可以 Section 粒度，但原版 API 是 Chunk）
    // ========================================================================
    
    /**
     * 噪声填充
     * 
     * 原版 API 是 Chunk 级别，但内部按 Cell 处理。
     * 未来可以改造为 Section 粒度。
     */
    public CompletableFuture<ChunkAccess> fillFromNoise(ChunkAccess chunk, WorldGenRegion region) {
        return generator.fillFromNoise(
            Blender.of(region),
            randomState,
            level.structureManager().forWorldGenRegion(region),
            chunk
        );
    }
    
    // ========================================================================
    // 表面装饰（可以 Section 粒度）
    // ========================================================================
    
    /**
     * 表面生成
     */
    public void buildSurface(ChunkAccess chunk, WorldGenRegion region) {
        generator.buildSurface(
            region,
            level.structureManager().forWorldGenRegion(region),
            randomState,
            chunk
        );
    }
    
    // ========================================================================
    // 洞穴雕刻（需要邻居，Chunk 粒度）
    // ========================================================================
    
    /**
     * 雕刻器 (空气)
     */
    public void applyCarvers(ChunkAccess chunk, WorldGenRegion region) {
        if (chunk instanceof ProtoChunk protoChunk) {
            Blender.addAroundOldChunksCarvingMaskFilter(region, protoChunk);
        }
        
        generator.applyCarvers(
            region,
            level.getSeed(),
            randomState,
            level.getBiomeManager(),
            level.structureManager().forWorldGenRegion(region),
            chunk
            // MC 1.21.11: Removed GenerationStep.Carving parameter
        );
    }
    
    // ========================================================================
    // 地物生成（跨 Chunk，最复杂）
    // ========================================================================
    
    /**
     * 地物装饰
     * 
     * 这是最复杂的阶段，地物可能跨越多个 Chunk。
     * 原版使用 Heightmap.primeHeightmaps() 准备高度图。
     */
    public void applyBiomeDecoration(ChunkAccess chunk, WorldGenRegion region) {
        // 原版在这里调用 primeHeightmaps
        // Heightmap.primeHeightmaps(chunk, ...)
        
        generator.applyBiomeDecoration(
            region,
            chunk,
            level.structureManager().forWorldGenRegion(region)
        );
        
        Blender.generateBorderTicks(region, chunk);
    }
    
    // ========================================================================
    // 生物生成
    // ========================================================================
    
    /**
     * 生成原始生物
     */
    public void spawnOriginalMobs(WorldGenRegion region) {
        generator.spawnOriginalMobs(region);
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    public ServerLevel getLevel() {
        return level;
    }
    
    public ChunkGenerator getGenerator() {
        return generator;
    }
    
    public RandomState getRandomState() {
        return randomState;
    }
}
