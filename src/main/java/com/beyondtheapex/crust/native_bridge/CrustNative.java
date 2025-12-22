package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import net.neoforged.fml.loading.FMLPaths;

import java.lang.foreign.*;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Path;

/**
 * Crust Native Bridge - 核心原生接口
 * 
 * 提供对 C++ Section 数据的访问，用于实现方块数据的原生存储。
 * 使用 Java 21+ FFM API 与 C++ 核心通信。
 */
@SuppressWarnings("preview")
public class CrustNative {
    
    private static final String LIB_NAME = "crust_native";
    private static boolean initialized = false;
    private static Arena arena;
    private static Linker linker;
    private static SymbolLookup lookup;
    
    // ========================================================================
    // 函数句柄 - 世界管理
    // ========================================================================
    private static MethodHandle h_createWorld;
    private static MethodHandle h_destroyWorld;
    private static MethodHandle h_destroyAllWorlds;
    private static MethodHandle h_getWorldCount;
    
    // ========================================================================
    // 函数句柄 - 方块操作
    // ========================================================================
    private static MethodHandle h_getBlock;
    private static MethodHandle h_setBlock;
    private static MethodHandle h_getBlocksBulk;
    private static MethodHandle h_setBlocksBulk;
    
    // ========================================================================
    // 函数句柄 - Section 管理 (双层架构)
    // ========================================================================
    private static MethodHandle h_getSection;      // 快速路径: Section* (32字节)
    private static MethodHandle h_getSectionData;  // 慢速路径: SectionData* (12KB)
    private static MethodHandle h_getSectionPtr;   // [兼容] = getSectionData
    private static MethodHandle h_loadSection;
    private static MethodHandle h_unloadSection;
    private static MethodHandle h_hasSection;
    private static MethodHandle h_hasColumn;       // 检查区块列是否存在
    private static MethodHandle h_getSectionCount;
    private static MethodHandle h_fillSection;
    
    // Section 计数器（FFM 直接内存访问）
    private static MethodHandle h_getSectionObject;
    private static MethodHandle h_getSectionNonEmptyCount;
    private static MethodHandle h_getSectionTickingCount;
    private static MethodHandle h_getSectionFluidCount;
    
    // ========================================================================
    // 函数句柄 - Section Handle (安全指针替代)
    // ========================================================================
    private static MethodHandle h_getSectionHandle;
    private static MethodHandle h_isHandleValid;
    private static MethodHandle h_getBlockByHandle;
    private static MethodHandle h_setBlockByHandle;
    private static MethodHandle h_releaseHandle;
    private static MethodHandle h_getRawSectionData;
    
    // ========================================================================
    // 函数句柄 - 高度图系统
    // ========================================================================
    private static MethodHandle h_getHeight;
    private static MethodHandle h_getHeightmapPtr;
    private static MethodHandle h_getHeightmapDataPtr;
    private static MethodHandle h_updateHeight;
    private static MethodHandle h_recalculateHeightmap;
    private static MethodHandle h_setHeightmapData;
    private static MethodHandle h_getHeightmapData;
    
    // ========================================================================
    // 函数句柄 - 内存与版本
    // ========================================================================
    private static MethodHandle h_getMemoryUsage;
    private static MethodHandle h_getTotalSectionsAllocated;
    private static MethodHandle h_getVersion;
    private static MethodHandle h_getVersionString;
    
    // ========================================================================
    // 函数句柄 - 增强统计 API
    // ========================================================================
    private static MethodHandle h_getStats;
    private static MethodHandle h_getSectionsByState;
    private static MethodHandle h_getSectionDataCount;
    private static MethodHandle h_getInflateCount;
    private static MethodHandle h_getDeflateCount;
    private static MethodHandle h_getCowCount;
    private static MethodHandle h_resetStats;
    
    // ========================================================================
    // 函数句柄 - 生成器
    // ========================================================================
    private static MethodHandle h_setFlatGenerator;
    private static MethodHandle h_generateSection;
    private static MethodHandle h_generateChunk;
    private static MethodHandle h_removeGenerator;
    
    // ========================================================================
    // 函数句柄 - 方块属性注册
    // ========================================================================
    private static MethodHandle h_initBlockStateRegistry;
    private static MethodHandle h_setBlockFlags;
    private static MethodHandle h_setBlockFlagsBulk;
    private static MethodHandle h_setBlockLightProperties;
    private static MethodHandle h_setBlockLightPropertiesBulk;
    private static MethodHandle h_updateCountersIncremental;
    private static MethodHandle h_updateCountersAndMask;
    private static MethodHandle h_syncNonEmptyMask;
    
    // ========================================================================
    // 函数句柄 - SectionData 新布局（乐观并发控制 + Biome 优化）
    // ========================================================================
    private static MethodHandle h_sectionBeginWrite;
    private static MethodHandle h_sectionEndWrite;
    private static MethodHandle h_getSectionVersion;
    private static MethodHandle h_getSectionVersionOffset;
    private static MethodHandle h_setSectionDominantBiome;
    private static MethodHandle h_getSectionDominantBiome;
    private static MethodHandle h_setSectionBiomePaletteSize;
    private static MethodHandle h_getSectionDominantBiomeOffset;
    private static MethodHandle h_getSectionHeaderSize;
    private static MethodHandle h_getSectionBlockDataOffset;
    
    // Biome 访问 API
    private static MethodHandle h_getSectionBiomeDataOffset;
    private static MethodHandle h_getSectionBiome;
    private static MethodHandle h_setSectionBiome;
    private static MethodHandle h_fillSectionBiome;
    private static MethodHandle h_isSectionSingleBiome;
    private static MethodHandle h_getSectionBiomePaletteSize;
    
    // ========================================================================
    // 函数句柄 - BlockEntity 复杂数据存储
    // ========================================================================
    private static MethodHandle h_getOrCreateComplexData;
    private static MethodHandle h_getBlockEntityCount;
    private static MethodHandle h_allocBlockEntityScratchpad;
    private static MethodHandle h_commitBlockEntity;
    private static MethodHandle h_setBlockEntityNbt;
    private static MethodHandle h_getBlockEntityNbt;
    private static MethodHandle h_removeBlockEntity;
    private static MethodHandle h_hasBlockEntity;
    private static MethodHandle h_enumerateBlockEntities;
    private static MethodHandle h_discardBlockEntityScratchpad;
    
    // ========================================================================
    // 函数句柄 - 光照引擎 API
    // ========================================================================
    private static MethodHandle h_checkBlockLight;
    private static MethodHandle h_runLightUpdates;
    private static MethodHandle h_hasLightWork;
    private static MethodHandle h_getLightAffectedSections;
    private static MethodHandle h_getBlockLight;
    private static MethodHandle h_getSkyLight;
    private static MethodHandle h_checkChunkEdges;
    private static MethodHandle h_initializeSkyLight;
    private static MethodHandle h_initializeChunkLight;
    private static MethodHandle h_propagateChunkLight;
    private static MethodHandle h_lightChunk;
    private static MethodHandle h_updateSectionStatus;
    
    // 光照脏 Section 追踪
    private static MethodHandle h_getDirtySections;
    
    // 光照数据零拷贝访问
    private static MethodHandle h_getSectionBlockLightPtr;
    private static MethodHandle h_getSectionSkyLightPtr;
    private static MethodHandle h_setSectionBlockLight;
    private static MethodHandle h_setSectionSkyLight;
    private static MethodHandle h_isSectionUniform;
    private static MethodHandle h_getUniformLight;
    private static MethodHandle h_debugSectionLight;
    
    // ========================================================================
    // 函数句柄 - 日志 API
    // ========================================================================
    private static MethodHandle h_setLogCallback;
    private static MethodHandle h_setLogLevel;
    private static MethodHandle h_getLogLevel;
    private static MethodHandle h_log;
    
    // ========================================================================
    // 函数句柄 - 区域 IO API
    // ========================================================================
    private static MethodHandle h_dumpRegion;
    private static MethodHandle h_loadRegion;
    private static MethodHandle h_dumpBlockRegistry;
    
    /**
     * 自动初始化 - 在 Mod 加载时调用
     */
    public static boolean autoInitialize() {
        if (initialized) return true;
        
        Path gameDir = FMLPaths.GAMEDIR.get();
        Path dllPath = gameDir.resolve("native").resolve(LIB_NAME + ".dll");
        
        if (!dllPath.toFile().exists()) {
            Crust.LOGGER.error("[Crust] Native library not found: {}", dllPath);
            Crust.LOGGER.error("[Crust] Please build native library first");
            return false;
        }
        
        return initialize(dllPath);
    }
    
    /**
     * 初始化本地库
     */
    public static boolean initialize(Path libraryPath) {
        if (initialized) {
            Crust.LOGGER.warn("[Crust] Native library already initialized");
            return true;
        }
        
        try {
            Crust.LOGGER.info("[Crust] Loading native library: {}", libraryPath);
            
            arena = Arena.ofShared();
            linker = Linker.nativeLinker();
            lookup = SymbolLookup.libraryLookup(libraryPath, arena);
            
            bindFunctions();
            
            initialized = true;
            
            // 设置日志回调
            setupNativeLogging();
            
            // 获取版本信息
            String version = getVersionString();
            Crust.LOGGER.info("[Crust] Native library v{} loaded successfully!", version);
            Crust.LOGGER.info("[Crust] {}", FFMCompat.getStatus());
            
            return true;
            
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Failed to load native library: {}", e.getMessage(), e);
            return false;
        }
    }
    
    private static void bindFunctions() {
        // 世界管理
        h_createWorld = bind("crust_createWorld", 
            FunctionDescriptor.of(ValueLayout.ADDRESS, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_destroyWorld = bind("crust_destroyWorld", 
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
        h_destroyAllWorlds = bind("crust_destroyAllWorlds", 
            FunctionDescriptor.ofVoid());
        h_getWorldCount = bind("crust_getWorldCount", 
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        
        // 方块操作
        h_getBlock = bind("crust_getBlock", 
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setBlock = bind("crust_setBlock", 
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT));
        h_getBlocksBulk = bind("crust_getBlocksBulk",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        h_setBlocksBulk = bind("crust_setBlocksBulk",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        
        // Section 管理 (双层架构)
        h_getSection = bind("crust_getSection",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionData = bind("crust_getSectionData",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionPtr = bind("crust_getSectionPtr",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_loadSection = bind("crust_loadSection",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_unloadSection = bind("crust_unloadSection",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_hasSection = bind("crust_hasSection",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_hasColumn = bind("crust_hasColumn",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionCount = bind("crust_getSectionCount",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_fillSection = bind("crust_fillSection",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT));
        
        // Section 计数器（FFM 直接内存访问）
        h_getSectionObject = bind("crust_getSectionObject",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionNonEmptyCount = bind("crust_getSectionNonEmptyCount",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionTickingCount = bind("crust_getSectionTickingCount",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionFluidCount = bind("crust_getSectionFluidCount",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        
        // Section Handle (安全指针替代)
        h_getSectionHandle = bind("crust_getSectionHandle",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_isHandleValid = bind("crust_isHandleValid",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getBlockByHandle = bind("crust_getBlockByHandle",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setBlockByHandle = bind("crust_setBlockByHandle",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT));
        h_releaseHandle = bind("crust_releaseHandle",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
        h_getRawSectionData = bind("crust_getRawSectionData",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        
        // 高度图系统
        h_getHeight = bind("crust_getHeight",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getHeightmapPtr = bind("crust_getHeightmapPtr",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getHeightmapDataPtr = bind("crust_getHeightmapDataPtr",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_updateHeight = bind("crust_updateHeight",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT));
        h_recalculateHeightmap = bind("crust_recalculateHeightmap",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setHeightmapData = bind("crust_setHeightmapData",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        h_getHeightmapData = bind("crust_getHeightmapData",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        
        // 内存与版本
        h_getMemoryUsage = bind("crust_getMemoryUsage",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG, ValueLayout.JAVA_INT));
        h_getTotalSectionsAllocated = bind("crust_getTotalSectionsAllocated",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getVersion = bind("crust_getVersion",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_getVersionString = bind("crust_getVersionString",
            FunctionDescriptor.of(ValueLayout.ADDRESS));
        
        // 增强统计 API
        h_getStats = bind("crust_getStats",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS));
        h_getSectionsByState = bind("crust_getSectionsByState",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG, ValueLayout.JAVA_INT));
        h_getSectionDataCount = bind("crust_getSectionDataCount",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getInflateCount = bind("crust_getInflateCount",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getDeflateCount = bind("crust_getDeflateCount",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getCowCount = bind("crust_getCowCount",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_resetStats = bind("crust_resetStats",
            FunctionDescriptor.ofVoid());
        
        // 生成器
        h_setFlatGenerator = bind("crust_setFlatGenerator",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_generateSection = bind("crust_generateSection",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_LONG));
        h_generateChunk = bind("crust_generateChunk",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_LONG, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_removeGenerator = bind("crust_removeGenerator",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
        
        // 方块属性注册
        h_initBlockStateRegistry = bind("crust_initBlockStateRegistry",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
        h_setBlockFlags = bind("crust_setBlockFlags",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_SHORT, ValueLayout.JAVA_BYTE));
        h_setBlockFlagsBulk = bind("crust_setBlockFlagsBulk",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_setBlockLightProperties = bind("crust_setBlockLightProperties",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_SHORT, ValueLayout.JAVA_BYTE, ValueLayout.JAVA_BYTE));
        h_setBlockLightPropertiesBulk = bind("crust_setBlockLightPropertiesBulk",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_updateCountersIncremental = bind("crust_updateCountersIncremental",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT, ValueLayout.JAVA_SHORT));
        h_updateCountersAndMask = bind("crust_updateCountersAndMask",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                                      ValueLayout.JAVA_SHORT, ValueLayout.JAVA_SHORT));
        h_syncNonEmptyMask = bind("crust_syncNonEmptyMask",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                                      ValueLayout.JAVA_INT));
        
        // SectionData 新布局 API（乐观并发控制 + Biome 优化）
        h_sectionBeginWrite = bind("crust_sectionBeginWrite",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS));
        h_sectionEndWrite = bind("crust_sectionEndWrite",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS));
        h_getSectionVersion = bind("crust_getSectionVersion",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        h_getSectionVersionOffset = bind("crust_getSectionVersionOffset",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_setSectionDominantBiome = bind("crust_setSectionDominantBiome",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.JAVA_SHORT));
        h_getSectionDominantBiome = bind("crust_getSectionDominantBiome",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT, ValueLayout.ADDRESS));
        h_setSectionBiomePaletteSize = bind("crust_setSectionBiomePaletteSize",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.JAVA_SHORT));
        h_getSectionDominantBiomeOffset = bind("crust_getSectionDominantBiomeOffset",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_getSectionHeaderSize = bind("crust_getSectionHeaderSize",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_getSectionBlockDataOffset = bind("crust_getSectionBlockDataOffset",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        
        // Biome 访问 API
        h_getSectionBiomeDataOffset = bind("crust_getSectionBiomeDataOffset",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_getSectionBiome = bind("crust_getSectionBiome",
            FunctionDescriptor.of(ValueLayout.JAVA_SHORT, 
                ValueLayout.ADDRESS, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setSectionBiome = bind("crust_setSectionBiome",
            FunctionDescriptor.ofVoid(
                ValueLayout.ADDRESS, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_SHORT));
        h_fillSectionBiome = bind("crust_fillSectionBiome",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.JAVA_SHORT));
        h_isSectionSingleBiome = bind("crust_isSectionSingleBiome",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        h_getSectionBiomePaletteSize = bind("crust_getSectionBiomePaletteSize",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        
        // BlockEntity 复杂数据存储
        h_getOrCreateComplexData = bind("crust_getOrCreateComplexData",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getBlockEntityCount = bind("crust_getBlockEntityCount",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_allocBlockEntityScratchpad = bind("crust_allocBlockEntityScratchpad",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, 
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_commitBlockEntity = bind("crust_commitBlockEntity",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setBlockEntityNbt = bind("crust_setBlockEntityNbt",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_getBlockEntityNbt = bind("crust_getBlockEntityNbt",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
        h_removeBlockEntity = bind("crust_removeBlockEntity",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_hasBlockEntity = bind("crust_hasBlockEntity",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_enumerateBlockEntities = bind("crust_enumerateBlockEntities",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_discardBlockEntityScratchpad = bind("crust_discardBlockEntityScratchpad",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        
        // 光照引擎 API
        h_checkBlockLight = bind("crust_checkBlockLight",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.JAVA_SHORT, ValueLayout.JAVA_SHORT));
        h_runLightUpdates = bind("crust_runLightUpdates",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_hasLightWork = bind("crust_hasLightWork",
            FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getBlockLight = bind("crust_getBlockLight",
            FunctionDescriptor.of(ValueLayout.JAVA_BYTE,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSkyLight = bind("crust_getSkyLight",
            FunctionDescriptor.of(ValueLayout.JAVA_BYTE,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_checkChunkEdges = bind("crust_checkChunkEdges",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_initializeSkyLight = bind("crust_initializeSkyLight",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_initializeChunkLight = bind("crust_initializeChunkLight",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_propagateChunkLight = bind("crust_propagateChunkLight",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_lightChunk = bind("crust_lightChunk",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_updateSectionStatus = bind("crust_updateSectionStatus",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        
        // 光照脏 Section 追踪
        h_getDirtySections = bind("crust_getDirtySections",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_getLightAffectedSections = bind("crust_getLightAffectedSections",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        
        // 光照数据零拷贝访问
        h_getSectionBlockLightPtr = bind("crust_getSectionBlockLightPtr",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getSectionSkyLightPtr = bind("crust_getSectionSkyLightPtr",
            FunctionDescriptor.of(ValueLayout.ADDRESS,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_setSectionBlockLight = bind("crust_setSectionBlockLight",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS));
        h_setSectionSkyLight = bind("crust_setSectionSkyLight",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS));
        h_isSectionUniform = bind("crust_isSectionUniform",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getUniformLight = bind("crust_getUniformLight",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS, ValueLayout.ADDRESS));
        h_debugSectionLight = bind("crust_debugSectionLight",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        
        // 日志 API
        h_setLogCallback = bind("crust_setLogCallback",
            FunctionDescriptor.ofVoid(ValueLayout.ADDRESS));
        h_setLogLevel = bind("crust_setLogLevel",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT));
        h_getLogLevel = bind("crust_getLogLevel",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_log = bind("crust_log",
            FunctionDescriptor.ofVoid(ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS));
        
        // 区域 IO API
        h_dumpRegion = bind("crust_dumpRegion",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, // worldId
                ValueLayout.JAVA_INT, // minCx
                ValueLayout.JAVA_INT, // minCz
                ValueLayout.JAVA_INT, // maxCx
                ValueLayout.JAVA_INT, // maxCz
                ValueLayout.ADDRESS   // path (C string)
            ));
        h_loadRegion = bind("crust_loadRegion",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, // worldId
                ValueLayout.ADDRESS,  // path (C string)
                ValueLayout.JAVA_INT, // offsetX
                ValueLayout.JAVA_INT  // offsetZ
            ));
        h_dumpBlockRegistry = bind("crust_dumpBlockRegistry",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.ADDRESS   // path (C string)
            ));
        
        Crust.LOGGER.info("[Crust] All {} native functions bound", 68);
    }
    
    private static MethodHandle bind(String name, FunctionDescriptor desc) {
        return linker.downcallHandle(
            lookup.find(name).orElseThrow(() -> 
                new RuntimeException("Native function not found: " + name)),
            desc
        );
    }
    
    // ========================================================================
    // 公开 API - 世界管理
    // ========================================================================
    
    public static long createWorld(int worldId, boolean isClient) {
        if (!initialized) return 0;
        try {
            MemorySegment ptr = (MemorySegment) h_createWorld.invokeExact(worldId, isClient ? 1 : 0);
            return ptr.address();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] createWorld failed: {}", e.getMessage());
            return 0;
        }
    }
    
    public static void destroyWorld(int worldId) {
        if (!initialized) return;
        try {
            h_destroyWorld.invokeExact(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] destroyWorld failed: {}", e.getMessage());
        }
    }
    
    public static void destroyAllWorlds() {
        if (!initialized) return;
        try {
            h_destroyAllWorlds.invokeExact();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] destroyAllWorlds failed: {}", e.getMessage());
        }
    }
    
    public static int getWorldCount() {
        if (!initialized) return 0;
        try {
            return (int) h_getWorldCount.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // 公开 API - 方块操作
    // ========================================================================
    
    public static int getBlock(int worldId, int x, int y, int z) {
        if (!initialized) return 0;
        try {
            return (short) h_getBlock.invokeExact(worldId, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlock failed: {}", e.getMessage());
            return 0;
        }
    }
    
    public static void setBlock(int worldId, int x, int y, int z, int blockId) {
        if (!initialized) return;
        try {
            h_setBlock.invokeExact(worldId, x, y, z, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlock failed: {}", e.getMessage());
        }
    }
    
    /**
     * 批量获取方块（优化多方块查询性能）
     * 
     * @param worldId 世界 ID
     * @param positions 位置数组（每个位置编码为 int64_t）
     * @param outBlocks 输出方块 ID 数组（uint16_t[]）
     */
    public static void getBlocksBulk(int worldId, long[] positions, short[] outBlocks) {
        if (!initialized) return;
        if (positions.length != outBlocks.length) {
            throw new IllegalArgumentException("positions and outBlocks must have same length");
        }
        try (var arena = Arena.ofConfined()) {
            MemorySegment posSegment = arena.allocateArray(ValueLayout.JAVA_LONG, positions.length);
            MemorySegment blockSegment = arena.allocateArray(ValueLayout.JAVA_SHORT, outBlocks.length);
            
            for (int i = 0; i < positions.length; i++) {
                posSegment.setAtIndex(ValueLayout.JAVA_LONG, i, positions[i]);
            }
            
            h_getBlocksBulk.invokeExact(worldId, posSegment, positions.length, blockSegment);
            
            for (int i = 0; i < outBlocks.length; i++) {
                outBlocks[i] = blockSegment.getAtIndex(ValueLayout.JAVA_SHORT, i);
            }
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlocksBulk failed: {}", e.getMessage());
        }
    }
    
    /**
     * 批量设置方块（优化多方块写入性能）
     * 
     * @param worldId 世界 ID
     * @param positions 位置数组（每个位置编码为 int64_t）
     * @param blockIds 方块 ID 数组（uint16_t[]）
     */
    public static void setBlocksBulk(int worldId, long[] positions, short[] blockIds) {
        if (!initialized) return;
        if (positions.length != blockIds.length) {
            throw new IllegalArgumentException("positions and blockIds must have same length");
        }
        try (var arena = Arena.ofConfined()) {
            MemorySegment posSegment = arena.allocateArray(ValueLayout.JAVA_LONG, positions.length);
            MemorySegment blockSegment = arena.allocateArray(ValueLayout.JAVA_SHORT, blockIds.length);
            
            for (int i = 0; i < positions.length; i++) {
                posSegment.setAtIndex(ValueLayout.JAVA_LONG, i, positions[i]);
                blockSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, blockIds[i]);
            }
            
            h_setBlocksBulk.invokeExact(worldId, posSegment, blockSegment, positions.length);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlocksBulk failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - Section 管理
    // ========================================================================
    
    /**
     * 获取 SectionData 指针（用于零 JNI 开销的直接内存访问）
     * 
    // ========================================================================
    // 公开 API - Section 管理（双层架构）
    // ========================================================================
    
    /**
     * 【快速路径】获取 Section 对象指针（轻量句柄，32 字节）
     * 
     * 这是双层架构的快速路径入口：
     * 1. 首先获取 Section* (32 字节)
     * 2. 读取 LODHeader 的 nonEmptyCount (偏移 0x02)，如果为 0 直接返回空气
     * 3. 如果需要具体方块，读取偏移 0x10 的 data_ 指针
     * 
     * Section 内存布局 (32 字节):
     *   [0x00] LODHeader       (12 字节) - 计数器等
     *   [0x0C] SectionState    (1 字节)  - 0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED
     *   [0x0D] flags           (1 字节)
     *   [0x0E] biome_palette_size (2 字节)
     *   [0x10] data_           (8 字节)  - SectionData* (仅 INFLATED 时有效)
     *   [0x18] version         (4 字节)
     *   [0x1C] dominant_biome  (2 字节)
     *   [0x1E] reserved        (2 字节)
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return Section 的 MemorySegment (32 字节)，失败返回 null
     */
    public static MemorySegment getSection(int worldId, int sx, int sy, int sz) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_getSection.invokeExact(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            // Section 对象 32 字节
            return ptr.reinterpret(CrustMemory.SECTION_HANDLE_SIZE);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSection failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 【慢速路径】获取 SectionData 指针（完整数据，12480 字节）
     * 
     * 会自动 inflate Section 到 INFLATED 状态。
     * 
     * SectionData 内存布局:
     * - Header (64 字节): LOD, state, version, biome 等
     * - BlockData (8192 字节): 4096 个 uint16_t
     * - LightData (4096 字节): block_light + sky_light
     * 
     * 可配合 CrustMemory 工具类实现零开销的方块/光照读写。
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return SectionData 的 MemorySegment (12480 字节)，失败返回 null
     */
    public static MemorySegment getSectionData(int worldId, int sx, int sy, int sz) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionData.invokeExact(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            // 完整 SectionData
            return ptr.reinterpret(CrustMemory.SECTION_TOTAL_SIZE);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionData failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 从 Section 句柄中读取 data_ 指针并获取 SectionData
     * 
     * 这是双层架构的典型用法：先 getSection，检查 nonEmptyCount，再按需获取数据
     * 
     * @param section Section 的 MemorySegment (从 getSection 获取)
     * @return SectionData 的 MemorySegment，如果 data_ 为 null 返回 null
     */
    public static MemorySegment getSectionDataFromHandle(MemorySegment section) {
        if (section == null) return null;
        try {
            // 读取偏移 0x10 的 data_ 指针
            long dataPtr = section.get(ValueLayout.JAVA_LONG, CrustMemory.SECTION_OFFSET_DATA_PTR);
            if (dataPtr == 0L) {
                return null;
            }
            return MemorySegment.ofAddress(dataPtr).reinterpret(CrustMemory.SECTION_TOTAL_SIZE);
        } catch (Throwable e) {
            return null;
        }
    }
    
    /**
     * [旧 API 兼容] 获取 SectionData 原始地址
     * @deprecated 使用 {@link #getSection} (快速) 或 {@link #getSectionData} (完整)
     */
    @Deprecated
    public static long getSectionDataPtr(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0L;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionData.invokeExact(worldId, sx, sy, sz);
            return ptr.address();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionDataPtr failed: {}", e.getMessage());
            return 0L;
        }
    }
    
    public static void loadSection(int worldId, int sx, int sy, int sz) {
        if (!initialized) return;
        try {
            h_loadSection.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] loadSection failed: {}", e.getMessage());
        }
    }
    
    public static void unloadSection(int worldId, int sx, int sy, int sz) {
        if (!initialized) return;
        try {
            h_unloadSection.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] unloadSection failed: {}", e.getMessage());
        }
    }
    
    public static boolean hasSection(int worldId, int sx, int sy, int sz) {
        if (!initialized) return false;
        try {
            return (int) h_hasSection.invokeExact(worldId, sx, sy, sz) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 检查 C++ 核心是否有指定区块列的数据
     */
    public static boolean hasColumn(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return false;
        try {
            return (int) h_hasColumn.invokeExact(worldId, chunkX, chunkZ) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    public static int getSectionCount(int worldId) {
        if (!initialized) return 0;
        try {
            return (int) h_getSectionCount.invokeExact(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    public static void fillSection(int worldId, int sx, int sy, int sz, int blockId) {
        if (!initialized) return;
        try {
            h_fillSection.invokeExact(worldId, sx, sy, sz, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] fillSection failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - Section 计数器（FFM 直接内存访问）
    // ========================================================================
    
    /**
     * 获取 Section 用于直接读取计数器（通过 Section.lod_ 字段）
     * 
     * 现在统一使用 getSection()，通过 CrustMemory 的 SECTION_OFFSET_* 常量访问：
     * - SECTION_OFFSET_NON_EMPTY_COUNT (0x02): 非空方块计数
     * - SECTION_OFFSET_TICKING_COUNT (0x04): 随机刻方块计数
     * - SECTION_OFFSET_FLUID_COUNT (0x06): 流体计数
     * - SECTION_OFFSET_VERSION (0x18): 乐观并发版本号
     * - SECTION_OFFSET_DOMINANT_BIOME (0x1C): 主导生物群系
     * 
     * 注意：SectionData 不再持有 LOD 副本，所有计数器通过 Section* 读取
     * 
     * @deprecated 使用 {@link #getSection(int, int, int, int)} 代替
     * @return MemorySegment 指向 Section (32 字节)，NULL 表示 Section 不存在
     */
    @Deprecated
    public static MemorySegment getSectionObject(int worldId, int sx, int sy, int sz) {
        // 现在返回 Section*，因为 LOD 计数器在 Section.lod_ 中
        return getSection(worldId, sx, sy, sz);
    }
    
    /**
     * 获取非空方块计数（兼容接口）
     */
    public static short getSectionNonEmptyCount(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0;
        try {
            return (short) h_getSectionNonEmptyCount.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取随机刻方块计数
     */
    public static short getSectionTickingCount(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0;
        try {
            return (short) h_getSectionTickingCount.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取流体计数
     */
    public static short getSectionFluidCount(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0;
        try {
            return (short) h_getSectionFluidCount.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // 公开 API - SectionData 新布局（乐观并发控制 + Biome 优化）
    // ========================================================================
    
    // ---- SectionData 布局常量（缓存，避免重复调用） ----
    private static int cachedHeaderSize = -1;
    private static int cachedBlockDataOffset = -1;
    private static int cachedVersionOffset = -1;
    private static int cachedDominantBiomeOffset = -1;
    
    /**
     * 获取 SectionHeader 大小（64 字节）
     */
    public static int getSectionHeaderSize() {
        if (cachedHeaderSize < 0) {
            if (!initialized) return 64;  // 默认值
            try {
                cachedHeaderSize = (int) h_getSectionHeaderSize.invokeExact();
            } catch (Throwable e) {
                cachedHeaderSize = 64;
            }
        }
        return cachedHeaderSize;
    }
    
    /**
     * 获取方块数据偏移量（0x40 = 64）
     */
    public static int getSectionBlockDataOffset() {
        if (cachedBlockDataOffset < 0) {
            if (!initialized) return 0x40;  // 默认值
            try {
                cachedBlockDataOffset = (int) h_getSectionBlockDataOffset.invokeExact();
            } catch (Throwable e) {
                cachedBlockDataOffset = 0x40;
            }
        }
        return cachedBlockDataOffset;
    }
    
    /**
     * 获取版本号偏移量（0x24 = 36）
     */
    public static int getSectionVersionOffset() {
        if (cachedVersionOffset < 0) {
            if (!initialized) return 0x24;  // 默认值
            try {
                cachedVersionOffset = (int) h_getSectionVersionOffset.invokeExact();
            } catch (Throwable e) {
                cachedVersionOffset = 0x24;
            }
        }
        return cachedVersionOffset;
    }
    
    /**
     * 获取主导 Biome ID 偏移量（0x28 = 40）
     */
    public static int getSectionDominantBiomeOffset() {
        if (cachedDominantBiomeOffset < 0) {
            if (!initialized) return 0x28;  // 默认值
            try {
                cachedDominantBiomeOffset = (int) h_getSectionDominantBiomeOffset.invokeExact();
            } catch (Throwable e) {
                cachedDominantBiomeOffset = 0x28;
            }
        }
        return cachedDominantBiomeOffset;
    }
    
    /**
     * 开始写入 Section（乐观并发控制）
     * 调用后版本号变为奇数，表示正在写入
     */
    public static void sectionBeginWrite(MemorySegment section) {
        if (!initialized || section == null) return;
        try {
            h_sectionBeginWrite.invokeExact(section);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] sectionBeginWrite failed: {}", e.getMessage());
        }
    }
    
    /**
     * 结束写入 Section（乐观并发控制）
     * 调用后版本号变为偶数，表示数据稳定
     */
    public static void sectionEndWrite(MemorySegment section) {
        if (!initialized || section == null) return;
        try {
            h_sectionEndWrite.invokeExact(section);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] sectionEndWrite failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取 Section 版本号
     * - 奇数：正在写入中（数据可能不一致）
     * - 偶数：数据稳定
     */
    public static int getSectionVersion(MemorySegment section) {
        if (!initialized || section == null) return 0;
        try {
            return (int) h_getSectionVersion.invokeExact(section);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 设置 Section 的主导 Biome ID
     */
    public static void setSectionDominantBiome(MemorySegment section, short biomeId) {
        if (!initialized || section == null) return;
        try {
            h_setSectionDominantBiome.invokeExact(section, biomeId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionDominantBiome failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取 Section 的主导 Biome ID
     */
    public static short getSectionDominantBiome(MemorySegment section) {
        if (!initialized || section == null) return 0;
        try {
            return (short) h_getSectionDominantBiome.invokeExact(section);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 设置 Section 的 Biome 调色板大小
     * - 1: 单一 biome，可直接读 dominant_biome_id
     * - >1: 多 biome，需要通过 complex_id 查找
     */
    public static void setSectionBiomePaletteSize(MemorySegment section, short size) {
        if (!initialized || section == null) return;
        try {
            h_setSectionBiomePaletteSize.invokeExact(section, size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionBiomePaletteSize failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - Biome 访问（4x4x4 网格）
    // ========================================================================
    
    /**
     * 获取 Biome 数据区偏移量
     */
    public static int getSectionBiomeDataOffset() {
        if (!initialized) return 0x3040;  // 默认值
        try {
            return (int) h_getSectionBiomeDataOffset.invokeExact();
        } catch (Throwable e) {
            return 0x3040;
        }
    }
    
    /**
     * 获取 Section 内指定位置的 Biome ID
     * 
     * @param section SectionData MemorySegment
     * @param localX 4x4x4 网格内 X 坐标 (0-3)
     * @param localY 4x4x4 网格内 Y 坐标 (0-3)
     * @param localZ 4x4x4 网格内 Z 坐标 (0-3)
     * @return Biome ID
     */
    public static short getSectionBiome(MemorySegment section, int localX, int localY, int localZ) {
        if (!initialized || section == null) return 0;
        try {
            return (short) h_getSectionBiome.invokeExact(section, localX, localY, localZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionBiome failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 设置 Section 内指定位置的 Biome ID
     * 
     * @param section SectionData MemorySegment
     * @param localX 4x4x4 网格内 X 坐标 (0-3)
     * @param localY 4x4x4 网格内 Y 坐标 (0-3)
     * @param localZ 4x4x4 网格内 Z 坐标 (0-3)
     * @param biomeId Biome ID
     */
    public static void setSectionBiome(MemorySegment section, int localX, int localY, int localZ, short biomeId) {
        if (!initialized || section == null) return;
        try {
            h_setSectionBiome.invokeExact(section, localX, localY, localZ, biomeId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionBiome failed: {}", e.getMessage());
        }
    }
    
    /**
     * 用单一 Biome 填充整个 Section
     * 
     * @param section SectionData MemorySegment
     * @param biomeId Biome ID
     */
    public static void fillSectionBiome(MemorySegment section, short biomeId) {
        if (!initialized || section == null) return;
        try {
            h_fillSectionBiome.invokeExact(section, biomeId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] fillSectionBiome failed: {}", e.getMessage());
        }
    }
    
    /**
     * 检查 Section 是否只有一种 Biome
     * 
     * @param section SectionData MemorySegment
     * @return true = 单一 Biome, false = 多 Biome
     */
    public static boolean isSectionSingleBiome(MemorySegment section) {
        if (!initialized || section == null) return false;
        try {
            return (int) h_isSectionSingleBiome.invokeExact(section) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 获取 Section 的 Biome 调色板大小
     * 
     * @param section SectionData MemorySegment
     * @return 调色板大小 (1-16)
     */
    public static int getSectionBiomePaletteSize(MemorySegment section) {
        if (!initialized || section == null) return 0;
        try {
            return (int) h_getSectionBiomePaletteSize.invokeExact(section);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // 公开 API - Section Handle (安全指针替代)
    // ========================================================================
    
    /**
     * 获取 Section 的安全句柄
     * 
     * 句柄机制比裸指针更安全：
     * - 自动检测过期句柄
     * - 防止悬垂指针崩溃
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return Section 句柄，失败返回 -1
     */
    public static int getSectionHandle(int worldId, int sx, int sy, int sz) {
        if (!initialized) return -1;
        try {
            return (int) h_getSectionHandle.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionHandle failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 检查句柄是否仍然有效
     * @param handle Section 句柄
     * @return 是否有效
     */
    public static boolean isHandleValid(int handle) {
        if (!initialized) return false;
        try {
            return (int) h_isHandleValid.invokeExact(handle) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 通过句柄读取方块
     * @param handle Section 句柄
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int getBlockByHandle(int handle, int x, int y, int z) {
        if (!initialized) return 0;
        try {
            return (short) h_getBlockByHandle.invokeExact(handle, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 通过句柄写入方块
     * @param handle Section 句柄
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    public static void setBlockByHandle(int handle, int x, int y, int z, int blockId) {
        if (!initialized) return;
        try {
            h_setBlockByHandle.invokeExact(handle, x, y, z, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockByHandle failed: {}", e.getMessage());
        }
    }
    
    /**
     * 释放句柄
     * @param handle Section 句柄
     */
    public static void releaseHandle(int handle) {
        if (!initialized) return;
        try {
            h_releaseHandle.invokeExact(handle);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] releaseHandle failed: {}", e.getMessage());
        }
    }
    
    /**
     * 批量读取 Section 原始数据
     * @param handle Section 句柄
     * @param outData 输出缓冲区 (4096 个 short)
     * @return 是否成功
     */
    public static boolean getRawSectionData(int handle, short[] outData) {
        if (!initialized || outData == null || outData.length != 4096) return false;
        
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 4096);
            
            int result = (int) h_getRawSectionData.invokeExact(handle, dataSegment);
            if (result == 0) return false;
            
            // 复制数据到 Java 数组
            for (int i = 0; i < 4096; i++) {
                outData[i] = FFMCompat.getShortAt(dataSegment, i);
            }
            return true;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getRawSectionData failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 公开 API - 高度图系统
    // ========================================================================
    
    /**
     * 高度图类型常量
     */
    public static final int HEIGHTMAP_WORLD_SURFACE = 0;
    public static final int HEIGHTMAP_MOTION_BLOCKING = 1;
    public static final int HEIGHTMAP_OCEAN_FLOOR = 2;
    public static final int HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES = 3;
    
    /**
     * 获取指定位置的高度
     * @param worldId 世界 ID
     * @param x 世界 X 坐标
     * @param z 世界 Z 坐标
     * @param type 高度图类型
     * @return 第一个不透明方块上方的 Y 坐标
     */
    public static int getHeight(int worldId, int x, int z, int type) {
        if (!initialized) return -64;
        try {
            return (int) h_getHeight.invokeExact(worldId, x, z, type);
        } catch (Throwable e) {
            return -64;
        }
    }
    
    public static int getHeight(int worldId, int x, int z) {
        return getHeight(worldId, x, z, HEIGHTMAP_WORLD_SURFACE);
    }
    
    /**
     * 获取区块单个类型高度图的内存指针
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @return 内存地址 (256 × int16_t = 512 字节)，不存在返回 0
     */
    public static long getHeightmapPtr(int worldId, int chunkX, int chunkZ, int type) {
        if (!initialized) return 0;
        try {
            MemorySegment segment = (MemorySegment) h_getHeightmapPtr.invokeExact(worldId, chunkX, chunkZ, type);
            return segment.address();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取区块全部高度图数据的内存指针
     * 
     * 返回指向整个高度图数据区的指针，包含所有 4 种高度图类型。
     * 可用于直接内存访问，避免每次读取都调用 API。
     * 
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @return 内存地址 (1024 × int16_t = 2048 字节)，不存在返回 0
     * 
     * 内存布局 (使用 CrustMemory.HEIGHTMAP_* 常量):
     *   [0x000-0x1FF] WORLD_SURFACE (256 × int16_t)
     *   [0x200-0x3FF] MOTION_BLOCKING (256 × int16_t)
     *   [0x400-0x5FF] OCEAN_FLOOR (256 × int16_t)
     *   [0x600-0x7FF] MOTION_BLOCKING_NO_LEAVES (256 × int16_t)
     * 
     * @see CrustMemory#fromHeightmapAddress(long) 创建可直接访问的 MemorySegment
     */
    public static long getHeightmapDataPtr(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return 0;
        try {
            MemorySegment segment = (MemorySegment) h_getHeightmapDataPtr.invokeExact(worldId, chunkX, chunkZ);
            return segment.address();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 更新单点高度 (setBlock 时由底层自动调用)
     */
    public static void updateHeight(int worldId, int x, int y, int z, short blockId) {
        if (!initialized) return;
        try {
            h_updateHeight.invokeExact(worldId, x, y, z, blockId);
        } catch (Throwable e) {
            // ignore
        }
    }
    
    /**
     * 重新计算区块的所有高度图
     * 生成/装饰完成后调用
     */
    public static void recalculateHeightmap(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_recalculateHeightmap.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] recalculateHeightmap failed: {}", e.getMessage());
        }
    }
    
    /**
     * 设置区块高度图原始数据 (从存档加载)
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @param data 高度值数组 (256 个 short)
     */
    public static void setHeightmapData(int worldId, int chunkX, int chunkZ, int type, short[] data) {
        if (!initialized || data == null || data.length != 256) return;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 256);
            for (int i = 0; i < 256; i++) {
                FFMCompat.setShortAt(dataSegment, i, data[i]);
            }
            h_setHeightmapData.invokeExact(worldId, chunkX, chunkZ, type, dataSegment);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setHeightmapData failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取区块高度图原始数据 (保存存档)
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @param outData 输出数组 (256 个 short)
     * @return 是否成功
     */
    public static boolean getHeightmapData(int worldId, int chunkX, int chunkZ, int type, short[] outData) {
        if (!initialized || outData == null || outData.length != 256) return false;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 256);
            int result = (int) h_getHeightmapData.invokeExact(worldId, chunkX, chunkZ, type, dataSegment);
            if (result == 0) return false;
            
            for (int i = 0; i < 256; i++) {
                outData[i] = FFMCompat.getShortAt(dataSegment, i);
            }
            return true;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getHeightmapData failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 公开 API - 内存统计
    // ========================================================================
    
    public static long getMemoryUsage(int worldId) {
        if (!initialized) return 0;
        try {
            return (long) h_getMemoryUsage.invokeExact(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    public static long getTotalSectionsAllocated() {
        if (!initialized) return 0;
        try {
            return (long) h_getTotalSectionsAllocated.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // 公开 API - 增强统计
    // ========================================================================
    
    /**
     * 统计信息快照
     */
    public static class CrustStats {
        public long sectionsTotal;          // 当前 Section 句柄总数
        public long sectionsEmpty;          // EMPTY 状态数量
        public long sectionsUniform;        // UNIFORM 状态数量
        public long sectionsLodOnly;        // LOD_ONLY 状态数量
        public long sectionsInflated;       // INFLATED 状态数量
        
        public long sectionDataAllocated;   // 当前分配的 SectionData 数量
        public long sectionDataCumulative;  // 累计分配次数
        public long sectionDataReleased;    // 累计释放次数
        
        public long totalInflates;          // inflate() 调用次数
        public long totalDeflates;          // deflate() 调用次数
        public long cowTriggers;            // CoW 触发次数
        
        public long memoryHandles;          // Section 句柄占用 (字节)
        public long memorySectionData;      // SectionData 占用 (字节)
        public long memoryTotal;            // 总内存占用 (字节)
        
        public int worldCount;              // 当前 World 数量
        
        @Override
        public String toString() {
            return String.format(
                "CrustStats{sections=%d (empty=%d, uniform=%d, lod=%d, inflated=%d), " +
                "sectionData=%d, memory=%dKB, inflates=%d, deflates=%d, cow=%d}",
                sectionsTotal, sectionsEmpty, sectionsUniform, sectionsLodOnly, sectionsInflated,
                sectionDataAllocated, memoryTotal / 1024, totalInflates, totalDeflates, cowTriggers
            );
        }
    }
    
    /**
     * 获取完整统计信息快照（一次 FFM 调用获取所有统计）
     */
    public static CrustStats getStats() {
        if (!initialized) return new CrustStats();
        try (Arena arena = Arena.ofConfined()) {
            // 分配 FFM 结构 (16 * long + 2 * int = 136 bytes)
            MemorySegment statsSegment = arena.allocate(136);
            h_getStats.invokeExact(statsSegment);
            
            CrustStats stats = new CrustStats();
            stats.sectionsTotal = statsSegment.get(ValueLayout.JAVA_LONG, 0);
            stats.sectionsEmpty = statsSegment.get(ValueLayout.JAVA_LONG, 8);
            stats.sectionsUniform = statsSegment.get(ValueLayout.JAVA_LONG, 16);
            stats.sectionsLodOnly = statsSegment.get(ValueLayout.JAVA_LONG, 24);
            stats.sectionsInflated = statsSegment.get(ValueLayout.JAVA_LONG, 32);
            
            stats.sectionDataAllocated = statsSegment.get(ValueLayout.JAVA_LONG, 40);
            stats.sectionDataCumulative = statsSegment.get(ValueLayout.JAVA_LONG, 48);
            stats.sectionDataReleased = statsSegment.get(ValueLayout.JAVA_LONG, 56);
            
            stats.totalInflates = statsSegment.get(ValueLayout.JAVA_LONG, 64);
            stats.totalDeflates = statsSegment.get(ValueLayout.JAVA_LONG, 72);
            stats.cowTriggers = statsSegment.get(ValueLayout.JAVA_LONG, 80);
            
            stats.memoryHandles = statsSegment.get(ValueLayout.JAVA_LONG, 88);
            stats.memorySectionData = statsSegment.get(ValueLayout.JAVA_LONG, 96);
            stats.memoryTotal = statsSegment.get(ValueLayout.JAVA_LONG, 104);
            
            stats.worldCount = statsSegment.get(ValueLayout.JAVA_INT, 112);
            
            return stats;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getStats failed: {}", e.getMessage());
            return new CrustStats();
        }
    }
    
    /**
     * 获取各状态的 Section 数量
     * @param state 0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED
     */
    public static long getSectionsByState(int state) {
        if (!initialized) return 0;
        try {
            return (long) h_getSectionsByState.invokeExact(state);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取当前 SectionData 分配数量
     */
    public static long getSectionDataCount() {
        if (!initialized) return 0;
        try {
            return (long) h_getSectionDataCount.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取 inflate 次数
     */
    public static long getInflateCount() {
        if (!initialized) return 0;
        try {
            return (long) h_getInflateCount.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取 deflate 次数
     */
    public static long getDeflateCount() {
        if (!initialized) return 0;
        try {
            return (long) h_getDeflateCount.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 获取 CoW 触发次数
     */
    public static long getCowCount() {
        if (!initialized) return 0;
        try {
            return (long) h_getCowCount.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 重置所有统计信息（用于调试）
     */
    public static void resetStats() {
        if (!initialized) return;
        try {
            h_resetStats.invokeExact();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] resetStats failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - 版本信息
    // ========================================================================
    
    public static int getVersion() {
        if (!initialized) return 0;
        try {
            return (int) h_getVersion.invokeExact();
        } catch (Throwable e) {
            return 0;
        }
    }
    
    public static String getVersionString() {
        if (!initialized) return "unknown";
        try {
            MemorySegment ptr = (MemorySegment) h_getVersionString.invokeExact();
            return FFMCompat.getString(FFMCompat.reinterpret(ptr, 256), 0);
        } catch (Throwable e) {
            return "unknown";
        }
    }
    
    public static boolean isInitialized() {
        return initialized;
    }
    
    // ========================================================================
    // 公开 API - 生成器
    // ========================================================================
    
    /**
     * 设置超平坦生成器
     * @param worldId 世界 ID
     * @param layerBlockIds 每层的方块 ID（从下到上）
     * @param layerHeights 每层的厚度
     * @param baseY 生成起始 Y 坐标
     * @return 是否成功
     */
    public static boolean setFlatGenerator(int worldId, int[] layerBlockIds, int[] layerHeights, int baseY) {
        if (!initialized || layerBlockIds == null || layerHeights == null) return false;
        if (layerBlockIds.length != layerHeights.length || layerBlockIds.length == 0) return false;
        
        try (Arena tempArena = Arena.ofConfined()) {
            int count = layerBlockIds.length;
            
            // 使用兼容层分配内存
            MemorySegment blockIdsSegment = FFMCompat.allocateShortArray(tempArena, count);
            MemorySegment heightsSegment = FFMCompat.allocateIntArray(tempArena, count);
            
            // 使用兼容层复制数据
            for (int i = 0; i < count; i++) {
                FFMCompat.setShortAt(blockIdsSegment, i, (short) layerBlockIds[i]);
                FFMCompat.setIntAt(heightsSegment, i, layerHeights[i]);
            }
            
            int result = (int) h_setFlatGenerator.invokeExact(worldId, blockIdsSegment, heightsSegment, count, baseY);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setFlatGenerator failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 生成 Section
     * @param worldId 世界 ID
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     * @param sectionY Section Y 索引
     * @param seed 世界种子
     * @return 生成的方块数量，失败返回 -1
     */
    public static int generateSection(int worldId, int chunkX, int chunkZ, int sectionY, long seed) {
        if (!initialized) return -1;
        try {
            return (int) h_generateSection.invokeExact(worldId, chunkX, chunkZ, sectionY, seed);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] generateSection failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 生成整个区块
     * @param worldId 世界 ID
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     * @param seed 世界种子
     * @param minSectionY 最小 Section Y
     * @param maxSectionY 最大 Section Y
     * @return 生成的方块数量，失败返回 -1
     */
    public static int generateChunk(int worldId, int chunkX, int chunkZ, long seed, int minSectionY, int maxSectionY) {
        if (!initialized) return -1;
        try {
            return (int) h_generateChunk.invokeExact(worldId, chunkX, chunkZ, seed, minSectionY, maxSectionY);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] generateChunk failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 移除生成器
     */
    public static void removeGenerator(int worldId) {
        if (!initialized) return;
        try {
            h_removeGenerator.invokeExact(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeGenerator failed: {}", e.getMessage());
        }
    }
    
    /**
     * 关闭并释放资源
     */
    public static void shutdown() {
        if (initialized && arena != null) {
            destroyAllWorlds();
            arena.close();
            initialized = false;
            Crust.LOGGER.info("[Crust] Native library unloaded");
        }
    }
    
    // ========================================================================
    // 公开 API - 方块属性注册 (BlockStateRegistry)
    // ========================================================================
    
    /**
     * 方块属性标志位常量
     */
    public static final byte FLAG_NONE = 0x00;
    public static final byte FLAG_IS_EMPTY = 0x01;
    public static final byte FLAG_IS_RANDOMLY_TICKING = 0x02;
    public static final byte FLAG_HAS_FLUID = 0x04;
    public static final byte FLAG_IS_TRANSPARENT = 0x08;
    public static final byte FLAG_IS_LEAF = 0x10;
    public static final byte FLAG_BLOCKS_MOTION = 0x20;
    
    /**
     * 初始化方块状态注册表
     * @param maxStateId 最大方块状态 ID
     */
    public static void initBlockStateRegistry(int maxStateId) {
        if (!initialized) return;
        try {
            h_initBlockStateRegistry.invokeExact(maxStateId);
            Crust.LOGGER.info("[Crust] BlockStateRegistry initialized with maxStateId={}", maxStateId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] initBlockStateRegistry failed: {}", e.getMessage());
        }
    }
    
    /**
     * 设置单个方块状态的属性标志
     * @param stateId 方块状态 ID
     * @param flags 属性标志（使用 FLAG_* 常量组合）
     */
    public static void setBlockFlags(short stateId, byte flags) {
        if (!initialized) return;
        try {
            h_setBlockFlags.invokeExact(stateId, flags);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockFlags failed: {}", e.getMessage());
        }
    }
    
    /**
     * 批量设置方块状态的属性标志
     * @param stateIds 方块状态 ID 数组
     * @param flags 对应的属性标志数组
     */
    public static void setBlockFlagsBulk(short[] stateIds, byte[] flags) {
        if (!initialized) return;
        if (stateIds.length != flags.length) {
            Crust.LOGGER.error("[Crust] setBlockFlagsBulk: array length mismatch");
            return;
        }
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment idsSegment = tempArena.allocateArray(ValueLayout.JAVA_SHORT, stateIds.length);
            MemorySegment flagsSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, flags.length);
            
            for (int i = 0; i < stateIds.length; i++) {
                idsSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, stateIds[i]);
                flagsSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, flags[i]);
            }
            
            h_setBlockFlagsBulk.invokeExact(idsSegment, flagsSegment, stateIds.length);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockFlagsBulk failed: {}", e.getMessage());
        }
    }

    /**
     * 设置单个方块状态的光照属性
     * @param stateId 方块状态 ID
     * @param emission 发光等级 (0-15)
     * @param opacity 不透明度 (0-15)
     */
    public static void setBlockLightProperties(short stateId, byte emission, byte opacity) {
        if (!initialized) return;
        try {
            h_setBlockLightProperties.invokeExact(stateId, emission, opacity);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockLightProperties failed: {}", e.getMessage());
        }
    }

    /**
     * 批量设置方块状态的光照属性
     * @param stateIds 方块状态 ID 数组
     * @param emissions 发光等级数组
     * @param opacities 不透明度数组
     */
    public static void setBlockLightPropertiesBulk(short[] stateIds, byte[] emissions, byte[] opacities) {
        if (!initialized) return;
        if (stateIds.length != emissions.length || stateIds.length != opacities.length) {
            Crust.LOGGER.error("[Crust] setBlockLightPropertiesBulk: array length mismatch");
            return;
        }
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment idsSegment = tempArena.allocateArray(ValueLayout.JAVA_SHORT, stateIds.length);
            MemorySegment emissionsSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, emissions.length);
            MemorySegment opacitiesSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, opacities.length);
            
            for (int i = 0; i < stateIds.length; i++) {
                idsSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, stateIds[i]);
                emissionsSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, emissions[i]);
                opacitiesSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, opacities[i]);
            }
            
            h_setBlockLightPropertiesBulk.invokeExact(idsSegment, emissionsSegment, opacitiesSegment, stateIds.length);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockLightPropertiesBulk failed: {}", e.getMessage());
        }
    }
    
    /**
     * 增量更新 Section 计数器
     * 当方块从 oldId 变为 newId 时调用，更新 LODHeader 中的计数器
     * 
     * @param handle Section 句柄
     * @param oldId 旧方块状态 ID
     * @param newId 新方块状态 ID
     * @deprecated 使用 updateCountersAndMask 来同时更新计数器和 nonEmptyMask
     */
    @Deprecated
    public static void updateCountersIncremental(int handle, short oldId, short newId) {
        if (!initialized) return;
        try {
            h_updateCountersIncremental.invokeExact(handle, oldId, newId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateCountersIncremental failed: {}", e.getMessage());
        }
    }
    
    /**
     * 增量更新计数器并同步 nonEmptyMask
     * 
     * 一次调用完成：
     * 1. 更新 Section 的 LODHeader 计数器
     * 2. 同步 ChunkColumn 的 nonEmptyMask_
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标  
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param oldId 旧方块状态 ID
     * @param newId 新方块状态 ID
     */
    public static void updateCountersAndMask(int worldId, int sx, int sy, int sz, 
                                             short oldId, short newId) {
        if (!initialized) return;
        try {
            h_updateCountersAndMask.invokeExact(worldId, sx, sy, sz, oldId, newId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateCountersAndMask failed: {}", e.getMessage());
        }
    }
    
    /**
     * 同步 Section 的 nonEmptyMask 状态
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param isNonEmpty 是否包含非空气方块
     */
    public static void syncNonEmptyMask(int worldId, int sx, int sy, int sz, boolean isNonEmpty) {
        if (!initialized) return;
        try {
            h_syncNonEmptyMask.invokeExact(worldId, sx, sy, sz, isNonEmpty ? 1 : 0);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] syncNonEmptyMask failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - BlockEntity 复杂数据存储
    // ========================================================================
    
    /**
     * 获取 Section 内的 BlockEntity 数量
     */
    public static int getBlockEntityCount(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0;
        try {
            return (int) h_getBlockEntityCount.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 分配暂存区供直接写入 NBT
     * @return 可写的 MemorySegment，失败返回 null
     */
    public static MemorySegment allocBlockEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_allocBlockEntityScratchpad.invokeExact(worldId, sx, sy, sz, size);
            if (ptr.address() == 0) return null;
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] allocBlockEntityScratchpad failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 提交暂存区为 BlockEntity
     */
    public static boolean commitBlockEntity(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ, int actualSize) {
        if (!initialized) return false;
        try {
            int result = (int) h_commitBlockEntity.invokeExact(worldId, sx, sy, sz, localX, localY, localZ, actualSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] commitBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 直接设置 BlockEntity NBT 数据
     */
    public static boolean setBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ,
                                             MemorySegment nbtData, int nbtSize) {
        if (!initialized) return false;
        try {
            int result = (int) h_setBlockEntityNbt.invokeExact(worldId, sx, sy, sz, 
                localX, localY, localZ, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockEntityNbt failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取 BlockEntity NBT 数据
     * @return NBT 数据的 MemorySegment，不存在返回 null
     */
    public static MemorySegment getBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                                   int localX, int localY, int localZ) {
        if (!initialized) return null;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment sizePtr = tempArena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = (MemorySegment) h_getBlockEntityNbt.invokeExact(
                worldId, sx, sy, sz, localX, localY, localZ, sizePtr);
            if (ptr.address() == 0) return null;
            int size = sizePtr.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockEntityNbt failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 移除 BlockEntity
     */
    public static boolean removeBlockEntity(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ) {
        if (!initialized) return false;
        try {
            int result = (int) h_removeBlockEntity.invokeExact(worldId, sx, sy, sz, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查是否存在 BlockEntity
     */
    public static boolean hasBlockEntity(int worldId, int sx, int sy, int sz,
                                          int localX, int localY, int localZ) {
        if (!initialized) return false;
        try {
            int result = (int) h_hasBlockEntity.invokeExact(worldId, sx, sy, sz, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 放弃暂存区
     */
    public static void discardBlockEntityScratchpad(int worldId, int sx, int sy, int sz) {
        if (!initialized) return;
        try {
            h_discardBlockEntityScratchpad.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] discardBlockEntityScratchpad failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - 光照引擎
    // ========================================================================
    
    /**
     * 检查方块变化并加入光照更新队列
     */
    public static void checkBlockLight(int worldId, int x, int y, int z, 
                                        short oldBlockId, short newBlockId) {
        if (!initialized) return;
        try {
            h_checkBlockLight.invokeExact(worldId, x, y, z, oldBlockId, newBlockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] checkBlockLight failed: {}", e.getMessage());
        }
    }
    
    /**
     * 执行光照更新
     * @param worldId 世界 ID
     * @param maxUpdates 最大更新数量
     * @return 实际更新数量
     */
    public static int runLightUpdates(int worldId, int maxUpdates) {
        if (!initialized) return 0;
        try {
            return (int) h_runLightUpdates.invokeExact(worldId, maxUpdates);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] runLightUpdates failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 检查是否有待处理的光照更新
     */
    public static boolean hasLightWork(int worldId) {
        if (!initialized) return false;
        try {
            return (int) h_hasLightWork.invokeExact(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasLightWork failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取脏 Section 列表（用于通知客户端重新渲染）
     * @param worldId 世界ID
     * @param outPositions 输出数组（每个元素是 packed sectionPos: x|y|z）
     * @return 实际填充的数量
     */
    // 脏 Section 查询的全局缓冲区 (避免频繁分配)
    private static final int MAX_DIRTY_SECTIONS_BUFFER = 512;
    private static MemorySegment dirtySectionsBuffer;
    
    public static int getDirtySections(int worldId, long[] outPositions) {
        if (!initialized || outPositions == null || outPositions.length == 0) return 0;
        
        // 延迟初始化全局缓冲区
        if (dirtySectionsBuffer == null) {
            dirtySectionsBuffer = arena.allocate(
                ValueLayout.JAVA_LONG.byteSize() * MAX_DIRTY_SECTIONS_BUFFER,
                ValueLayout.JAVA_LONG.byteAlignment()
            );
        }
        
        try {
            int maxCount = Math.min(outPositions.length, MAX_DIRTY_SECTIONS_BUFFER);
            int count = (int) h_getDirtySections.invokeExact(worldId, dirtySectionsBuffer, maxCount);
            
            // 安全检查
            if (count > maxCount) {
                Crust.LOGGER.warn("[Crust] getDirtySections returned {} but buffer is {}, clamping", count, maxCount);
                count = maxCount;
            }
            
            // 复制结果到 Java 数组
            for (int i = 0; i < count; i++) {
                outPositions[i] = dirtySectionsBuffer.getAtIndex(ValueLayout.JAVA_LONG, i);
            }
            return count;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getDirtySections failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取光照更新影响的 Section 列表（消耗性）
     * 类似原版的 sectionsAffectedByLightUpdates
     * @param worldId 世界ID
     * @param outPositions 输出数组（每个元素是 Minecraft SectionPos.asLong 格式）
     * @return 实际填充的数量
     */
    private static MemorySegment lightAffectedBuffer;
    
    public static int getLightAffectedSections(int worldId, long[] outPositions) {
        if (!initialized || outPositions == null || outPositions.length == 0) return 0;
        
        // 延迟初始化全局缓冲区
        if (lightAffectedBuffer == null) {
            lightAffectedBuffer = arena.allocate(
                ValueLayout.JAVA_LONG.byteSize() * MAX_DIRTY_SECTIONS_BUFFER,
                ValueLayout.JAVA_LONG.byteAlignment()
            );
        }
        
        try {
            int maxCount = Math.min(outPositions.length, MAX_DIRTY_SECTIONS_BUFFER);
            int count = (int) h_getLightAffectedSections.invokeExact(worldId, lightAffectedBuffer, maxCount);
            
            // 安全检查
            if (count > maxCount) {
                Crust.LOGGER.warn("[Crust] getLightAffectedSections returned {} but buffer is {}, clamping", count, maxCount);
                count = maxCount;
            }
            
            // 复制结果到 Java 数组
            for (int i = 0; i < count; i++) {
                outPositions[i] = lightAffectedBuffer.getAtIndex(ValueLayout.JAVA_LONG, i);
            }
            return count;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getLightAffectedSections failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取方块光照等级
     */
    public static int getBlockLight(int worldId, int x, int y, int z) {
        if (!initialized) return 0;
        try {
            return (byte) h_getBlockLight.invokeExact(worldId, x, y, z) & 0xF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockLight failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取天空光照等级
     */
    public static int getSkyLight(int worldId, int x, int y, int z) {
        if (!initialized) return 15;
        try {
            return (byte) h_getSkyLight.invokeExact(worldId, x, y, z) & 0xF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSkyLight failed: {}", e.getMessage());
            return 15;
        }
    }
    
    /**
     * 检查区块边界光照一致性
     */
    public static void checkChunkEdges(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_checkChunkEdges.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] checkChunkEdges failed: {}", e.getMessage());
        }
    }
    
    /**
     * 初始化区块天空光
     */
    public static void initializeSkyLight(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_initializeSkyLight.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] initializeSkyLight failed: {}", e.getMessage());
        }
    }
    
    /**
     * 完整初始化区块光照（装饰生成后调用）
     * 
     * 执行顺序：
     * 1. 扫描所有光源方块（熔岩、发光方块等）加入 BFS 队列
     * 2. 使用高度图 + bitmask 快速初始化天空光（仅表面以上）
     * 
     * 调用时机：ChunkStatus.INITIALIZE_LIGHT
     */
    public static void initializeChunkLight(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_initializeChunkLight.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] initializeChunkLight failed: {}", e.getMessage());
        }
    }
    
    /**
     * 传播区块光照（初始化之后调用）
     * 
     * 执行顺序：
     * 1. 运行所有待处理的光照 BFS 传播
     * 2. 检查区块边界与邻居的光照一致性
     * 3. 再次传播处理边界差异（洞穴入口光照）
     * 
     * 调用时机：ChunkStatus.LIGHT
     */
    public static void propagateChunkLight(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_propagateChunkLight.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] propagateChunkLight failed: {}", e.getMessage());
        }
    }
    
    /**
     * 完整的区块光照初始化（ScalableLux方式）
     * 
     * 流程：
     * 1. 清零该区块所有 Section 的光照数据
     * 2. 扫描所有光源方块加入 BFS 队列
     * 3. 初始化天空光
     * 4. 传播光照 (BFS)
     * 5. 检查边界一致性并再次传播
     * 
     * 调用时机：ChunkStatus.LIGHT (当区块未点亮时)
     */
    public static void lightChunk(int worldId, int chunkX, int chunkZ) {
        if (!initialized) return;
        try {
            h_lightChunk.invokeExact(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] lightChunk failed: {}", e.getMessage());
        }
    }
    
    /**
     * 更新 Section 状态
     */
    public static void updateSectionStatus(int worldId, int sx, int sy, int sz, boolean isEmpty) {
        if (!initialized) return;
        try {
            h_updateSectionStatus.invokeExact(worldId, sx, sy, sz, isEmpty ? 1 : 0);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateSectionStatus failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 公开 API - 光照数据零拷贝访问
    // ========================================================================
    
    /**
     * 获取 Section 方块光照数据指针
     * @return MemorySegment 指向 uint8_t[2048]，失败返回 null
     */
    public static MemorySegment getSectionBlockLightPtr(int worldId, int sx, int sy, int sz) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionBlockLightPtr.invokeExact(worldId, sx, sy, sz);
            if (ptr.address() == 0L) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionBlockLightPtr failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 获取 Section 天空光照数据指针
     * @return MemorySegment 指向 uint8_t[2048]，失败返回 null
     */
    public static MemorySegment getSectionSkyLightPtr(int worldId, int sx, int sy, int sz) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionSkyLightPtr.invokeExact(worldId, sx, sy, sz);
            if (ptr.address() == 0L) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionSkyLightPtr failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 设置 Section 方块光照数据（用于客户端接收服务端数据）
     */
    public static boolean setSectionBlockLight(int worldId, int sx, int sy, int sz, byte[] data) {
        if (!initialized || data == null || data.length != 2048) return false;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment dataSegment = arena.allocate(2048);
            MemorySegment.copy(MemorySegment.ofArray(data), 0, dataSegment, 0, 2048);
            int result = (int) h_setSectionBlockLight.invokeExact(worldId, sx, sy, sz, dataSegment);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionBlockLight failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置 Section 天空光照数据（用于客户端接收服务端数据）
     */
    public static boolean setSectionSkyLight(int worldId, int sx, int sy, int sz, byte[] data) {
        if (!initialized || data == null || data.length != 2048) return false;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment dataSegment = arena.allocate(2048);
            MemorySegment.copy(MemorySegment.ofArray(data), 0, dataSegment, 0, 2048);
            int result = (int) h_setSectionSkyLight.invokeExact(worldId, sx, sy, sz, dataSegment);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionSkyLight failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查 Section 是否为 Uniform 状态
     * @return 1 = Uniform, 0 = 有 SectionData, -1 = 不存在
     */
    public static int isSectionUniform(int worldId, int sx, int sy, int sz) {
        if (!initialized) return -1;
        try {
            return (int) h_isSectionUniform.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] isSectionUniform failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 获取 Uniform Section 的方块光照值
     */
    public static int getUniformBlockLight(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outBlock = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outSky = arena.allocate(ValueLayout.JAVA_BYTE);
            int result = (int) h_getUniformLight.invokeExact(worldId, sx, sy, sz, outBlock, outSky);
            if (result != 0) {
                return outBlock.get(ValueLayout.JAVA_BYTE, 0) & 0xF;
            }
            return 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getUniformBlockLight failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取 Uniform Section 的天空光照值
     */
    public static int getUniformSkyLight(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 15;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outBlock = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outSky = arena.allocate(ValueLayout.JAVA_BYTE);
            int result = (int) h_getUniformLight.invokeExact(worldId, sx, sy, sz, outBlock, outSky);
            if (result != 0) {
                return outSky.get(ValueLayout.JAVA_BYTE, 0) & 0xF;
            }
            return 15;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getUniformSkyLight failed: {}", e.getMessage());
            return 15;
        }
    }
    
    /**
     * 调试用：输出 Section 光照数据到日志
     */
    public static void debugSectionLight(int worldId, int sx, int sy, int sz) {
        if (!initialized) return;
        try {
            h_debugSectionLight.invokeExact(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] debugSectionLight failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 日志 API
    // ========================================================================
    
    private static MemorySegment logCallbackStub = null;
    
    /**
     * 设置 C++ 核心日志回调
     * 将 C++ 日志转发到 Mod 的 LOGGER
     */
    public static void setupNativeLogging() {
        if (!initialized) {
            Crust.LOGGER.warn("[Crust] Cannot setup logging: library not initialized");
            return;
        }
        
        try {
            // 创建 upcall stub: void callback(int level, const char* category, const char* message)
            FunctionDescriptor callbackDesc = FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT,    // level
                ValueLayout.ADDRESS,     // category
                ValueLayout.ADDRESS      // message
            );
            
            MethodHandle callbackHandle = MethodHandles.lookup().findStatic(
                CrustNative.class,
                "nativeLogCallback",
                MethodType.methodType(void.class, int.class, MemorySegment.class, MemorySegment.class)
            );
            
            logCallbackStub = linker.upcallStub(callbackHandle, callbackDesc, arena);
            
            h_setLogCallback.invokeExact(logCallbackStub);
            
            // 设置默认日志级别为 INFO (1)
            h_setLogLevel.invokeExact(1);
            
            Crust.LOGGER.info("[Crust] Native logging callback installed");
            
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] Failed to setup native logging: {}", e.getMessage(), e);
        }
    }
    
    /**
     * C++ 核心调用的日志回调
     * 级别: 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
     */
    public static void nativeLogCallback(int level, MemorySegment categoryPtr, MemorySegment messagePtr) {
        try {
            String category = categoryPtr.address() != 0 
                ? categoryPtr.reinterpret(Long.MAX_VALUE).getUtf8String(0) 
                : "core";
            String message = messagePtr.address() != 0 
                ? messagePtr.reinterpret(Long.MAX_VALUE).getUtf8String(0) 
                : "";
            
            String logMsg = "[C++:" + category + "] " + message;
            
            switch (level) {
                case 0 -> Crust.LOGGER.debug(logMsg);
                case 1 -> Crust.LOGGER.info(logMsg);
                case 2 -> Crust.LOGGER.warn(logMsg);
                case 3 -> Crust.LOGGER.error(logMsg);
                default -> Crust.LOGGER.info(logMsg);
            }
        } catch (Exception e) {
            // 不要在日志回调中抛出异常
        }
    }
    
    /**
     * 设置 C++ 核心日志级别
     * @param level 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
     */
    public static void setNativeLogLevel(int level) {
        if (!initialized) return;
        try {
            h_setLogLevel.invokeExact(level);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setNativeLogLevel failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取当前 C++ 核心日志级别
     * @return 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
     */
    public static int getNativeLogLevel() {
        if (!initialized) return 1;
        try {
            return (int) h_getLogLevel.invokeExact();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getNativeLogLevel failed: {}", e.getMessage());
            return 1;
        }
    }
    
    // ========================================================================
    // 公开 API - 区域 IO
    // ========================================================================
    
    /**
     * 转储区域到 .crust 文件
     * 
     * @param worldId 世界 ID
     * @param minCx 最小区块 X
     * @param minCz 最小区块 Z
     * @param maxCx 最大区块 X
     * @param maxCz 最大区块 Z
     * @param path 输出文件路径
     * @return 成功导出的区块数，负数表示错误 (-1=世界不存在, -2=文件创建失败, -3=写入失败)
     */
    public static int dumpRegion(int worldId, int minCx, int minCz, int maxCx, int maxCz, String path) {
        if (!initialized) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return (int) h_dumpRegion.invokeExact(worldId, minCx, minCz, maxCx, maxCz, pathSeg);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] dumpRegion failed: {}", e.getMessage());
            return -100;
        }
    }
    
    /**
     * 从 .crust 文件加载区域
     * 
     * @param worldId 世界 ID
     * @param path 输入文件路径
     * @param offsetX 区块 X 偏移（用于重定位）
     * @param offsetZ 区块 Z 偏移（用于重定位）
     * @return 成功加载的区块数，负数表示错误 (-1=世界不存在, -2=文件打开失败, -3=读取失败)
     */
    public static int loadRegion(int worldId, String path, int offsetX, int offsetZ) {
        if (!initialized) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return (int) h_loadRegion.invokeExact(worldId, pathSeg, offsetX, offsetZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] loadRegion failed: {}", e.getMessage());
            return -100;
        }
    }
    
    /**
     * 导出方块注册表到文件
     * 
     * 保存每个方块状态的属性（发光度、不透明度、面遮挡标志），
     * 用于离线测试和分析。
     * 
     * @param path 输出文件路径（建议使用 .crustregistry 扩展名）
     * @return 0=成功, -1=文件创建失败, -2=写入失败
     */
    public static int dumpBlockRegistry(String path) {
        if (!initialized) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return (int) h_dumpBlockRegistry.invokeExact(pathSeg);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] dumpBlockRegistry failed: {}", e.getMessage());
            return -100;
        }
    }
}
