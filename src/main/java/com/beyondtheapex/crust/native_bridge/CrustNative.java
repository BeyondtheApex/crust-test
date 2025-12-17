package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import net.neoforged.fml.loading.FMLPaths;

import java.lang.foreign.*;
import java.lang.invoke.MethodHandle;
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
    private static MethodHandle h_getWorld;
    private static MethodHandle h_getWorldCount;
    
    // ========================================================================
    // 函数句柄 - 方块操作
    // ========================================================================
    private static MethodHandle h_getBlock;
    private static MethodHandle h_setBlock;
    private static MethodHandle h_getBlocksBulk;
    private static MethodHandle h_setBlocksBulk;
    
    // ========================================================================
    // 函数句柄 - Section 管理
    // ========================================================================
    private static MethodHandle h_getSectionPtr;
    private static MethodHandle h_loadSection;
    private static MethodHandle h_unloadSection;
    private static MethodHandle h_hasSection;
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
    // 函数句柄 - 高度图与同步
    // ========================================================================
    private static MethodHandle h_getHeight;
    private static MethodHandle h_getDirtySections;
    private static MethodHandle h_markSectionClean;
    private static MethodHandle h_markSectionDirty;
    
    // ========================================================================
    // 函数句柄 - 内存与版本
    // ========================================================================
    private static MethodHandle h_getMemoryUsage;
    private static MethodHandle h_getTotalSectionsAllocated;
    private static MethodHandle h_getSectionsFree;
    private static MethodHandle h_getVersion;
    private static MethodHandle h_getVersionString;
    
    // ========================================================================
    // 函数句柄 - 生成器
    // ========================================================================
    private static MethodHandle h_setFlatGenerator;
    private static MethodHandle h_generateSection;
    private static MethodHandle h_generateChunk;
    private static MethodHandle h_removeGenerator;
    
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
        h_getWorld = bind("crust_getWorld", 
            FunctionDescriptor.of(ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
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
        
        // Section 管理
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
        
        // 高度图与同步
        h_getHeight = bind("crust_getHeight",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_getDirtySections = bind("crust_getDirtySections",
            FunctionDescriptor.of(ValueLayout.JAVA_INT,
                ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        h_markSectionClean = bind("crust_markSectionClean",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        h_markSectionDirty = bind("crust_markSectionDirty",
            FunctionDescriptor.ofVoid(
                ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
        
        // 内存与版本
        h_getMemoryUsage = bind("crust_getMemoryUsage",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getTotalSectionsAllocated = bind("crust_getTotalSectionsAllocated",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getSectionsFree = bind("crust_getSectionsFree",
            FunctionDescriptor.of(ValueLayout.JAVA_LONG));
        h_getVersion = bind("crust_getVersion",
            FunctionDescriptor.of(ValueLayout.JAVA_INT));
        h_getVersionString = bind("crust_getVersionString",
            FunctionDescriptor.of(ValueLayout.ADDRESS));
        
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
        
        Crust.LOGGER.info("[Crust] All {} native functions bound", 25);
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
    
    // ========================================================================
    // 公开 API - Section 管理
    // ========================================================================
    
    /**
     * 获取 Section 数据指针（用于零 JNI 开销的直接内存访问）
     * 
     * 返回的指针指向 C++ Section 的 blocks_ 数组 (4096 个 uint16_t)。
     * 可配合 CrustMemory 工具类实现零开销的方块读写。
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return 数据指针地址，失败返回 0
     */
    public static long getSectionDataPtr(int worldId, int sx, int sy, int sz) {
        if (!initialized) return 0L;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionPtr.invokeExact(worldId, sx, sy, sz);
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
     * 获取 Section 对象指针
     * Java 可以通过固定偏移量直接读取计数器（零开销）
     * 
     * @return MemorySegment 指向 Section 对象，NULL 表示 Section 不存在
     */
    public static MemorySegment getSectionObject(int worldId, int sx, int sy, int sz) {
        if (!initialized) return null;
        try {
            MemorySegment ptr = (MemorySegment) h_getSectionObject.invokeExact(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            // 【关键】重新解释内存段，指定可访问大小
            // 只需要访问前 8 字节（3 个 uint16_t 计数器 + 1 个 padding）
            return ptr.reinterpret(8);
        } catch (Throwable e) {
            return null;
        }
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
    // 公开 API - 高度图
    // ========================================================================
    
    public static int getHeight(int worldId, int x, int z) {
        if (!initialized) return 0;
        try {
            return (int) h_getHeight.invokeExact(worldId, x, z, 0);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // 公开 API - 内存统计
    // ========================================================================
    
    public static long getMemoryUsage() {
        if (!initialized) return 0;
        try {
            return (long) h_getMemoryUsage.invokeExact();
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
}
