package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import io.reactivex.rxjava3.core.Completable;
import com.ishland.flowsched.scheduler.Cancellable;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.levelgen.blending.Blender;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Section 任务执行器
 * 
 * 设计原则：
 * 1. 每次执行时从 LevelChunkSection Mixin 获取指针（不缓存）
 * 2. 完成后更新 Column 的 sectionStatus_[256] 缓存
 * 3. 调用 VanillaGeneratorBridge 执行原版生成逻辑
 * 
 * Section 粒度适配：
 * - 某些阶段（STRUCTURE_STARTS）只在 Y=0 时执行一次
 * - 某些阶段（NOISE）可以真正按 Section 执行（待实现）
 * - 目前大多数阶段委托给原版 Chunk 级别 API
 */
@SuppressWarnings("preview")
public class SectionTaskExecutor {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(SectionTaskExecutor.class);

    
    // 每个世界维护一个 VanillaGeneratorBridge 缓存
    private static final Map<ServerLevel, VanillaGeneratorBridge> bridges = new ConcurrentHashMap<>();
    
    // 跟踪每个 Chunk 哪些阶段已执行（因为某些阶段是 Chunk 级别的）
    private static final Map<ChunkPos, int[]> chunkStageExecuted = new ConcurrentHashMap<>();
    
    /**
     * 获取或创建 VanillaGeneratorBridge
     */
    private static VanillaGeneratorBridge getBridge(ServerLevel level) {
        return bridges.computeIfAbsent(level, VanillaGeneratorBridge::new);
    }
    
    /**
     * 执行生成任务
     */
    public static Completable execute(SectionGenContext context, 
                                       SectionGenerationStatus targetStatus,
                                       Cancellable cancellable) {
        
        return Completable.fromAction(() -> {
            if (cancellable.isCancelled()) return;
            
            SectionPos pos = context.pos();
            
            switch (targetStatus.ordinal()) {
                case 0 -> executeEmpty(context);
                case 1 -> executeStructureStarts(context);
                case 2 -> executeStructureReferences(context);
                case 3 -> executeBiomes(context);
                case 4 -> executeNoise(context);
                case 5 -> executeSurface(context);
                case 6 -> executeCarvers(context);
                case 7 -> executeFeatures(context);
                case 8 -> executeInitializeLight(context);
                case 9 -> executeLight(context);
                case 10 -> executeSpawn(context);
                case 11 -> executeFull(context);
                default -> {
                    LOGGER.warn("[Crust] Unknown status ordinal: {}", targetStatus.ordinal());
                }
            }
            
            // 更新 Column 的 sectionStatus_[256] 缓存
            updateStatusCache(context, targetStatus.ordinal());
            
            // 更新 Section 对象内的状态字段（如果有指针）
            MemorySegment sectionPtr = context.getSectionPointer();
            if (sectionPtr != null) {
                sectionPtr.set(ValueLayout.JAVA_BYTE, 
                    CrustMemory.SECTION_OFFSET_GENERATION_STATUS, 
                    (byte) targetStatus.ordinal());
            }
            
            // 更新 Java 侧的状态
            SectionState currentState = context.currentState();
            context.updateState(currentState.withStatus(targetStatus));
        });
    }
    
    /**
     * 更新 Column 的 sectionStatus_[256] 缓存
     */
    private static void updateStatusCache(SectionGenContext context, int status) {
        MemorySegment columnPtr = context.getColumnPointer();
        if (columnPtr == null) return;
        
        SectionPos pos = context.pos();
        long offset = CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS() + pos.y() + 128;
        columnPtr.set(ValueLayout.JAVA_BYTE, offset, (byte) status);
    }
    
    // ========================================================================
    // 各阶段执行逻辑
    // ========================================================================
    
    private static void executeEmpty(SectionGenContext context) {
        // EMPTY: 无操作，只是初始化
    }
    
    private static void executeStructureStarts(SectionGenContext context) {
        // STRUCTURE_STARTS: 生成结构起始点
        // 这是 Chunk 级别的操作，只在 Y=0 的 Section 执行一次
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] STRUCTURE_STARTS for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行（避免重复执行 Chunk 级别操作）
        if (pos.y() != 0) {
            return;
        }
        
        ChunkAccess chunk = context.getChunk();
        if (chunk == null) {
            LOGGER.warn("[Crust] No ChunkAccess for STRUCTURE_STARTS at ({},{})", 
                pos.x(), pos.z());
            return;
        }
        
        VanillaGeneratorBridge bridge = getBridge(context.level());
        bridge.createStructures(chunk);
    }
    
    private static void executeStructureReferences(SectionGenContext context) {
        // STRUCTURE_REFERENCES: 建立结构引用
        // 这是 Chunk 级别的操作，只在 Y=0 的 Section 执行一次
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] STRUCTURE_REFERENCES for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行
        if (pos.y() != 0) {
            return;
        }
        
        // TODO: 需要创建 WorldGenRegion
        // VanillaGeneratorBridge bridge = getBridge(context.level());
        // WorldGenRegion region = createWorldGenRegion(context);
        // bridge.createReferences(chunk, region);
    }
    
    private static void executeBiomes(SectionGenContext context) {
        // BIOMES: 生成生物群系
        // 原版是 Chunk 级别，这里只在 Y=0 执行一次
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] BIOMES for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行（Chunk 级别操作）
        if (pos.y() != 0) {
            return;
        }
        
        ChunkAccess chunk = context.getChunk();
        if (chunk == null) {
            LOGGER.warn("[Crust] No ChunkAccess for BIOMES at ({},{})", 
                pos.x(), pos.z());
            return;
        }
        
        VanillaGeneratorBridge bridge = getBridge(context.level());
        // 使用 Blender.empty() 作为临时实现
        bridge.createBiomes(chunk, Blender.empty()).join();
    }
    
    private static void executeNoise(SectionGenContext context) {
        // NOISE: 噪声地形生成
        // 原版是 Chunk 级别，未来可以改造为 Section 级别
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] NOISE for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行（Chunk 级别操作）
        if (pos.y() != 0) {
            return;
        }
        
        ChunkAccess chunk = context.getChunk();
        if (chunk == null) {
            LOGGER.warn("[Crust] No ChunkAccess for NOISE at ({},{})", 
                pos.x(), pos.z());
            return;
        }
        
        VanillaGeneratorBridge bridge = getBridge(context.level());
        bridge.fillFromNoise(chunk, Blender.empty()).join();
    }
    
    private static void executeSurface(SectionGenContext context) {
        // SURFACE: 表面生成（草地、沙子等）
        // 原版是 Chunk 级别，只在 Y=0 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] SURFACE for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行
        if (pos.y() != 0) {
            return;
        }
        
        // TODO: 需要创建 WorldGenRegion
        // VanillaGeneratorBridge bridge = getBridge(context.level());
        // WorldGenRegion region = createWorldGenRegion(context);
        // bridge.buildSurface(chunk, region);
    }
    
    private static void executeCarvers(SectionGenContext context) {
        // CARVERS: 洞穴雕刻
        // 原版是 Chunk 级别，只在 Y=0 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] CARVERS for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行
        if (pos.y() != 0) {
            return;
        }
        
        // TODO: 需要创建 WorldGenRegion
        // VanillaGeneratorBridge bridge = getBridge(context.level());
        // WorldGenRegion region = createWorldGenRegion(context);
        // bridge.applyCarvers(chunk, region);
    }
    
    private static void executeFeatures(SectionGenContext context) {
        // FEATURES: 地物生成（树、矿石等）
        // 原版是 Chunk 级别，只在 Y=0 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] FEATURES for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行
        if (pos.y() != 0) {
            return;
        }
        
        // TODO: 需要创建 WorldGenRegion
        // VanillaGeneratorBridge bridge = getBridge(context.level());
        // WorldGenRegion region = createWorldGenRegion(context);
        // bridge.applyBiomeDecoration(chunk, region);
        // 注意：跨 Section 的特征需要 PendingFeatureMap 机制
    }
    
    private static void executeInitializeLight(SectionGenContext context) {
        // INITIALIZE_LIGHT: 初始化光照
        // 这个可以真正按 Section 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] INITIALIZE_LIGHT for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        MemorySegment sectionPtr = context.getSectionPointer();
        if (sectionPtr == null) return;
        
        // 设置光照初始化标志
        byte currentFlags = sectionPtr.get(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_FLAGS);
        sectionPtr.set(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_FLAGS, 
            (byte) (currentFlags | CrustMemory.FLAG_LIGHT_INITIALIZED));
        
        // TODO: 调用原版 ThreadedLevelLightEngine.initializeLight()
        // 或使用 C++ 光照引擎
    }
    
    private static void executeLight(SectionGenContext context) {
        // LIGHT: 完整光照计算
        // 这个可以真正按 Section 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] LIGHT for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // TODO: 调用 C++ 光照引擎或原版 ThreadedLevelLightEngine
    }
    
    private static void executeSpawn(SectionGenContext context) {
        // SPAWN: 生成原始生物
        // 原版是 Chunk 级别，只在 Y=0 执行
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] SPAWN for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // 只在 Y=0 时执行
        if (pos.y() != 0) {
            return;
        }
        
        // TODO: 需要创建 WorldGenRegion
        // VanillaGeneratorBridge bridge = getBridge(context.level());
        // WorldGenRegion region = createWorldGenRegion(context);
        // bridge.spawnOriginalMobs(region);
    }
    
    private static void executeFull(SectionGenContext context) {
        // FULL: 完成生成
        var pos = context.pos();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] FULL for Section({},{},{})", 
                pos.x(), pos.y(), pos.z());
        }
        
        // Section 级别：无特殊操作
        // Chunk 级别的 FULL 转换在其他地方处理（ProtoChunk → LevelChunk）
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 清理世界的 Bridge 缓存
     * 在世界卸载时调用
     */
    public static void cleanupWorld(ServerLevel level) {
        bridges.remove(level);
    }
}
