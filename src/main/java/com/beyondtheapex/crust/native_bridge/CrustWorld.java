package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 世界管理 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustWorld {
    
    // Cached variadic invokers
    private static final CrustNative.crust_destroyAllWorlds DESTROY_ALL_WORLDS_INVOKER = 
        CrustNative.crust_destroyAllWorlds.makeInvoker();
    private static final CrustNative.crust_getWorldCount WORLD_COUNT_INVOKER = 
        CrustNative.crust_getWorldCount.makeInvoker();
    
    // ========================================================================
    // VE Queue API
    // ========================================================================
    
    /**
     * 获取 VE 队列共享内存地址
     * @param worldId 世界 ID
     * @return 队列地址，失败返回 0
     */
    public static long getVEQueueAddress(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getVEQueueAddress(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] getVEQueueAddress failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取 VE 队列共享内存大小
     * @param worldId 世界 ID
     * @return 队列大小（字节），失败返回 0
     */
    public static long getVEQueueSize(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getVEQueueSize(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] getVEQueueSize failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 启动 VE 后台处理线程
     * @param worldId 世界 ID
     * @return 是否成功
     */
    public static boolean startVEProcessing(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_startVEProcessing(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] startVEProcessing failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 停止 VE 后台处理线程
     * @param worldId 世界 ID
     * @return 是否成功
     */
    public static boolean stopVEProcessing(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_stopVEProcessing(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] stopVEProcessing failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // Section Queue API
    // ========================================================================
    
    /**
     * 获取 Section 队列共享内存地址
     * @param worldId 世界 ID
     * @return 队列地址，失败返回 0
     */
    public static long getSectionQueueAddress(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionQueueAddress(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] getSectionQueueAddress failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取 Section 队列共享内存大小
     * @param worldId 世界 ID
     * @return 队列大小（字节），失败返回 0
     */
    public static long getSectionQueueSize(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionQueueSize(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] getSectionQueueSize failed: {}", e.getMessage());
            return 0;
        }
    }
    
    // ========================================================================
    // DensityIR 初始化 API
    // ========================================================================
    
    /**
     * 初始化 GPU 密度函数 IR
     * 
     * 在世界注册时调用，传入 finalDensity 的序列化 IR 数据。
     * IR 数据将被解析并编译为 GPU Shader，常驻显存。
     * 
     * @param worldId 世界 ID
     * @param irData 序列化的 DensityIR 二进制数据
     * @return 是否成功
     */
    public static boolean initDensityIR(int worldId, byte[] irData) {
        if (NativeLoader.isNotInitialized()) return false;
        if (irData == null || irData.length == 0) {
            Crust.LOGGER.error("[CrustWorld] initDensityIR: invalid IR data");
            return false;
        }
        
        try (Arena arena = Arena.ofConfined()) {
            // 分配本地内存并复制数据
            MemorySegment nativeData = arena.allocate(irData.length);
            nativeData.copyFrom(MemorySegment.ofArray(irData));
            
            int result = CrustNative.crust_initDensityIR(worldId, nativeData, irData.length);
            if (result != 0) {
                Crust.LOGGER.info("[CrustWorld] DensityIR initialized for world {} ({} bytes)", 
                    worldId, irData.length);
            }
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] initDensityIR failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查 GPU 密度函数 IR 是否已初始化
     * @param worldId 世界 ID
     * @return 是否已初始化
     */
    public static boolean isDensityIRInitialized(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_isDensityIRInitialized(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] isDensityIRInitialized failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * VE IR 类型枚举 - 与 C++ 端 CrustVEIRType 对应
     * 
     * 8 个 2D 噪声用于 Cache2DGrid:
     * - TEMPERATURE(0) ~ OFFSET(7)
     * 
     * 3 个其他 IR:
     * - INITIAL_DENSITY(8), LAVA_NOISE(9), FLOODEDNESS(10)
     */
    public enum VEIRType {
        // 2D 噪声 (0-7, 与 Cache2DGrid::NoiseIndex 对应)
        TEMPERATURE(0),
        HUMIDITY(1),           // = vegetation
        CONTINENTALNESS(2),
        EROSION(3),
        RIDGES(4),
        SHIFT_X(5),
        SHIFT_Z(6),
        OFFSET(7),             // = depth 的 2D 部分
        // 其他 IR (8+)
        INITIAL_DENSITY(8),
        LAVA_NOISE(9),
        FLOODEDNESS(10);
        
        public final int value;
        VEIRType(int value) { this.value = value; }
        
        public static final int COUNT = 11;
        public static final int COUNT_2D = 8;
    }
    
    /**
     * 初始化 VE 阶段专用 DensityFunction IR
     * 
     * @param worldId 世界 ID
     * @param irType IR 类型
     * @param irData 序列化的 DensityIR 二进制数据
     * @return 是否成功
     */
    public static boolean initVEDensityIR(int worldId, VEIRType irType, byte[] irData) {
        if (NativeLoader.isNotInitialized()) return false;
        if (irData == null || irData.length == 0) {
            Crust.LOGGER.error("[CrustWorld] initVEDensityIR: invalid IR data for type {}", irType);
            return false;
        }
        
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment nativeData = arena.allocate(irData.length);
            nativeData.copyFrom(MemorySegment.ofArray(irData));
            
            int result = CrustNative.crust_initVEDensityIR(worldId, irType.value, nativeData, irData.length);
            if (result != 0) {
                Crust.LOGGER.info("[CrustWorld] VE IR [{}] initialized for world {} ({} bytes)", 
                    irType, worldId, irData.length);
            }
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] initVEDensityIR failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查所有 VE IR 是否已初始化
     * @param worldId 世界 ID
     * @return 是否所有已初始化
     */
    public static boolean isVEDensityIRInitialized(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_isVEDensityIRInitialized(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[CrustWorld] isVEDensityIRInitialized failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 世界生命周期管理
    // ========================================================================
    
    public static long createWorld(int worldId, boolean isClient) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            MemorySegment ptr = CrustNative.crust_createWorld(worldId, isClient ? 1 : 0);
            return ptr.address();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] createWorld failed: {}", e.getMessage());
            return 0;
        }
    }

    public static void destroyWorld(int worldId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_destroyWorld(worldId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] destroyWorld failed: {}", e.getMessage());
        }
    }

    public static void destroyAllWorlds() {
        if (NativeLoader.isNotInitialized()) return;
        try {
            DESTROY_ALL_WORLDS_INVOKER.apply();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] destroyAllWorlds failed: {}", e.getMessage());
        }
    }

    public static int getWorldCount() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return WORLD_COUNT_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }
}
