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
