package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 世界管理 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustWorld {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustWorld.class);

    
    // Cached variadic invokers
    private static final CrustNative.crust_destroyAllWorlds DESTROY_ALL_WORLDS_INVOKER = 
        CrustNative.crust_destroyAllWorlds.makeInvoker();
    private static final CrustNative.crust_getWorldCount WORLD_COUNT_INVOKER = 
        CrustNative.crust_getWorldCount.makeInvoker();
    
    // ========================================================================
    // DensityIR 统一 API
    // ========================================================================

    /**
     * IR 类型枚举 - 与 C++ 端 CrustIRType 对应
     *
     * 2D 噪声 (0-6):
     * - TEMPERATURE(0) ~ SHIFT_Z(6)
     *
     * 表面高度 (7):
     * - PRELIMINARY_SURFACE_LEVEL(7)
     *
     * Aquifer 核心 (8-9):
     * - LAVA_NOISE(8), FLOODEDNESS(9)
     *
     * Aquifer 扩展 (10-11):
     * - BARRIER_NOISE(10), FLUID_SPREAD(11)
     *
     * OreVein (12-14):
     * - VEIN_TOGGLE(12), VEIN_RIDGED(13), VEIN_GAP(14)
     *
     * 主密度函数 (15):
     * - FINAL_DENSITY(15)
     *
     * 3D Climate (16):
     * - DEPTH(16)
     */
    public enum IRType {
        TEMPERATURE(0),
        HUMIDITY(1),
        CONTINENTALNESS(2),
        EROSION(3),
        RIDGES(4),
        SHIFT_X(5),
        SHIFT_Z(6),
        PRELIMINARY_SURFACE_LEVEL(7),
        LAVA_NOISE(8),
        FLOODEDNESS(9),
        BARRIER_NOISE(10),
        FLUID_SPREAD(11),
        VEIN_TOGGLE(12),
        VEIN_RIDGED(13),
        VEIN_GAP(14),
        FINAL_DENSITY(15),
        DEPTH(16);

        public final int value;
        IRType(int value) { this.value = value; }

        public static final int COUNT = 17;
        public static final int COUNT_2D = 7;
        public static final int COUNT_CORE = 10; // 0-9, isAllCoreIRInitialized 检查范围
    }

    /**
     * 初始化指定类型的 DensityFunction IR
     *
     * @param worldId 世界 ID
     * @param irType IR 类型
     * @param irData 序列化的 DensityIR 二进制数据
     * @return 是否成功
     */
    public static boolean initIR(int worldId, IRType irType, byte[] irData) {
        if (NativeLoader.isNotInitialized()) return false;
        if (irData == null || irData.length == 0) {
            LOGGER.error("[CrustWorld] initIR: invalid IR data for type {}", irType);
            return false;
        }

        try (Arena arena = Arena.ofConfined()) {
            MemorySegment nativeData = arena.allocate(irData.length);
            nativeData.copyFrom(MemorySegment.ofArray(irData));

            int result = CrustNative.crust_initIR(worldId, irType.value, nativeData, irData.length);
            if (result != 0) {
                LOGGER.info("[CrustWorld] IR [{}] initialized for world {} ({} bytes)",
                    irType, worldId, irData.length);
            }
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[CrustWorld] initIR failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 检查指定 IR 是否已初始化
     */
    public static boolean isIRInitialized(int worldId, IRType irType) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_isIRInitialized(worldId, irType.value) != 0;
        } catch (Throwable e) {
            LOGGER.error("[CrustWorld] isIRInitialized failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 检查所有核心 IR (0-9) 是否已初始化
     */
    public static boolean isAllCoreIRInitialized(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_isAllCoreIRInitialized(worldId) != 0;
        } catch (Throwable e) {
            LOGGER.error("[CrustWorld] isAllCoreIRInitialized failed: {}", e.getMessage());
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
            LOGGER.error("[Crust] createWorld failed: {}", e.getMessage());
            return 0;
        }
    }

    public static void destroyWorld(int worldId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_destroyWorld(worldId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] destroyWorld failed: {}", e.getMessage());
        }
    }

    public static void destroyAllWorlds() {
        if (NativeLoader.isNotInitialized()) return;
        try {
            DESTROY_ALL_WORLDS_INVOKER.apply();
        } catch (Throwable e) {
            LOGGER.error("[Crust] destroyAllWorlds failed: {}", e.getMessage());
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
