package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.server.level.WorldGenRegion;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LevelAccessor;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.levelgen.blending.Blender;
import net.minecraft.world.level.levelgen.FlatLevelSource;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.flat.FlatLayerInfo;
import net.minecraft.world.level.levelgen.flat.FlatLevelGeneratorSettings;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.util.List;
import java.util.concurrent.CompletableFuture;

/**
 * Mixin 拦截超平坦世界生成
 * 
 * 读取 Minecraft 的超平坦配置，将其传递给 C++ 核心进行生成
 */
@Mixin(FlatLevelSource.class)
public abstract class FlatLevelSourceMixin {
    
    @Shadow @Final private FlatLevelGeneratorSettings settings;
    
    @Unique
    private static boolean ba_crust$generatorInitialized = false;
    
    @Unique
    private static int ba_crust$lastWorldId = -1;
    
    /**
     * 缓存的反射 Field 对象（避免重复查找）
     * 
     * StructureManager.level 是私有字段，需要反射访问
     */
    @Unique
    private static java.lang.reflect.Field ba_crust$structureManagerLevelField = null;
    
    @Unique
    private static boolean ba_crust$fieldInitialized = false;
    
    /**
     * 拦截 fillFromNoise，使用 C++ 核心生成地形
     * 
     * 流程：
     * 1. C++ 核心生成数据到共享内存
     * 2. 更新 Section 计数器（nonEmptyBlockCount 等）
     * 3. 不需要数据同步 - C++ 内存是唯一数据源
     * 4. Java 装饰阶段通过 LevelChunkSectionMixin 直接读写 C++ 内存
     */
    @Inject(method = "fillFromNoise", at = @At("HEAD"), cancellable = true)
    private void onFillFromNoise(Blender blender, RandomState randomState, 
                                  StructureManager structureManager, ChunkAccess chunk,
                                  CallbackInfoReturnable<CompletableFuture<ChunkAccess>> cir) {
        
        if (!CrustNative.isInitialized()) {
            return; // C++ 核心未初始化，使用原版逻辑
        }
        
        // 从 StructureManager 获取正确的世界 ID
        int worldId = ba_crust$getWorldIdFromStructureManager(structureManager);
        if (worldId < 0) {
            return; // 此世界未被 Crust 管理
        }
        
        // 确保生成器已初始化
        if (!ba_crust$generatorInitialized || ba_crust$lastWorldId != worldId) {
            ba_crust$initializeGenerator(worldId);
        }
        
        // 调用 C++ 核心生成区块
        int chunkX = chunk.getPos().x;
        int chunkZ = chunk.getPos().z;
        int minSection = chunk.getMinSection();
        int maxSection = chunk.getMaxSection() - 1;
        
        long seed = 0; // TODO: 获取实际种子
        
        int blocksGenerated = CrustNative.generateChunk(worldId, chunkX, chunkZ, seed, minSection, maxSection);
        
        if (blocksGenerated >= 0) {
            // 【关键修复】更新 Section 计数器，让 hasOnlyAir() 返回正确值
            ba_crust$updateSectionCounters(chunk, worldId, chunkX, chunkZ, minSection, maxSection);
            
            // 更新高度图（装饰生成需要）
            ba_crust$updateHeightmaps(chunk);
            
            Crust.LOGGER.debug("[Crust] Generated chunk ({}, {}) with {} blocks", 
                chunkX, chunkZ, blocksGenerated);
            
            cir.setReturnValue(CompletableFuture.completedFuture(chunk));
        }
        // 如果生成失败，使用原版逻辑
    }
    
    /**
     * 从 StructureManager 获取正确的世界 ID
     * 
     * StructureManager 的 level 字段可能是:
     * - ServerLevel: 直接获取 worldId
     * - WorldGenRegion: 通过 getLevel() 获取 ServerLevel
     * 
     * 使用缓存的反射 Field 访问私有字段（性能优化）
     */
    @Unique
    private int ba_crust$getWorldIdFromStructureManager(StructureManager structureManager) {
        try {
            // 懒初始化反射 Field（只执行一次）
            if (!ba_crust$fieldInitialized) {
                ba_crust$fieldInitialized = true;
                try {
                    ba_crust$structureManagerLevelField = StructureManager.class.getDeclaredField("level");
                    ba_crust$structureManagerLevelField.setAccessible(true);
                } catch (Exception e) {
                    Crust.LOGGER.warn("[Crust] Failed to cache StructureManager.level field: {}", e.getMessage());
                }
            }
            
            // 使用缓存的 Field 获取值
            if (ba_crust$structureManagerLevelField != null) {
                LevelAccessor levelAccessor = (LevelAccessor) ba_crust$structureManagerLevelField.get(structureManager);
                
                // 直接是 Level
                if (levelAccessor instanceof Level level) {
                    return CrustWorldManager.getWorldId(level);
                }
                
                // WorldGenRegion: 通过 getLevel() 获取 ServerLevel
                if (levelAccessor instanceof WorldGenRegion region) {
                    return CrustWorldManager.getWorldId(region.getLevel());
                }
            }
        } catch (Exception e) {
            Crust.LOGGER.warn("[Crust] Failed to get level from StructureManager: {}", e.getMessage());
        }
        
        // 回退：使用 ThreadLocal 上下文
        return CrustWorldManager.getCurrentThreadWorldId();
    }
    
    /**
     * 初始化 C++ 生成器，使用 Minecraft 的超平坦配置
     */
    @Unique
    private void ba_crust$initializeGenerator(int worldId) {
        List<FlatLayerInfo> layers = settings.getLayersInfo();
        
        if (layers.isEmpty()) {
            Crust.LOGGER.warn("[Crust] No layers in flat world settings");
            return;
        }
        
        // 将 Minecraft 层配置转换为数组
        int[] blockIds = new int[layers.size()];
        int[] heights = new int[layers.size()];
        
        for (int i = 0; i < layers.size(); i++) {
            FlatLayerInfo layer = layers.get(i);
            // 使用 Block.getId 获取完整的 BlockState ID（包含所有属性）
            int blockStateId = Block.getId(layer.getBlockState());
            
            blockIds[i] = blockStateId;
            heights[i] = layer.getHeight();
        }
        
        // 基础 Y 坐标（原版超平坦从 minBuildHeight 开始）
        int baseY = -64; // 默认主世界
        
        boolean success = CrustNative.setFlatGenerator(worldId, blockIds, heights, baseY);
        
        if (success) {
            ba_crust$generatorInitialized = true;
            ba_crust$lastWorldId = worldId;
            Crust.LOGGER.info("[Crust] Flat generator initialized with {} layers for world {}", 
                layers.size(), worldId);
        } else {
            Crust.LOGGER.error("[Crust] Failed to initialize flat generator");
        }
    }
    
    /**
     * 更新 Section 计数器
     * 
     * 【关键】必须正确更新 nonEmptyBlockCount、tickingBlockCount、tickingFluidCount
     * 否则 hasOnlyAir() 会返回错误结果，导致装饰阶段跳过这些 Section
     * 
     * 注意：这里通过反射直接修改 LevelChunkSection 的私有字段
     */
    /**
     * 【性能优化】使用 FFM 直接读取 C++ Section 计数器
     * 
     * 旧实现：反射 + 遍历 4096 个方块统计
     * 新实现：FFM 单次内存读取（6 字节）
     * 
     * 性能提升：
     * - 消除 4096 次 getBlock() 调用
     * - 消除 4096 次状态查询
     * - 减少 CPU 缓存未命中
     */
    @Unique
    private void ba_crust$updateSectionCounters(ChunkAccess chunk, int worldId, 
                                                 int chunkX, int chunkZ,
                                                 int minSection, int maxSection) {
        try {
            for (int sectionY = minSection; sectionY <= maxSection; sectionY++) {
                var section = chunk.getSection(sectionY - minSection);
                
                // 调用 FFM 同步方法
                if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                    crustSection.ba_crust$syncCountersFromCore();
                }
            }
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Failed to update section counters", e);
        }
    }
    
    /**
     * 更新高度图
     * 装饰生成需要正确的高度图来放置树木等特征
     */
    @Unique
    private void ba_crust$updateHeightmaps(ChunkAccess chunk) {
        var heightmap = chunk.getOrCreateHeightmapUnprimed(net.minecraft.world.level.levelgen.Heightmap.Types.OCEAN_FLOOR_WG);
        var heightmap1 = chunk.getOrCreateHeightmapUnprimed(net.minecraft.world.level.levelgen.Heightmap.Types.WORLD_SURFACE_WG);
        
        // 遍历所有 XZ 位置，从 C++ 读取数据更新高度图
        for (int x = 0; x < 16; x++) {
            for (int z = 0; z < 16; z++) {
                // 从上往下找第一个非空气方块
                for (int y = chunk.getMaxBuildHeight() - 1; y >= chunk.getMinBuildHeight(); y--) {
                    BlockState state = chunk.getBlockState(new net.minecraft.core.BlockPos(x, y, z));
                    if (!state.isAir()) {
                        heightmap.update(x, y, z, state);
                        heightmap1.update(x, y, z, state);
                        break;
                    }
                }
            }
        }
    }
}
