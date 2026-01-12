package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 版本与内存 API
 * 
 * 提供原生库的版本信息和内存使用查询。
 * 注意：详细统计功能已移除。
 */
@SuppressWarnings("preview")
public class CrustStats {
    
    // Cached variadic invokers
    private static final CrustNative.crust_getVersion VERSION_INVOKER = 
        CrustNative.crust_getVersion.makeInvoker();
    private static final CrustNative.crust_getVersionString VERSION_STRING_INVOKER = 
        CrustNative.crust_getVersionString.makeInvoker();

    public static long getMemoryUsage(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getMemoryUsage(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }

    public static int getVersion() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return VERSION_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    public static String getVersionString() {
        if (NativeLoader.isNotInitialized()) return "unknown";
        try {
            MemorySegment ptr = VERSION_STRING_INVOKER.apply();
            return FFMCompat.getString(FFMCompat.reinterpret(ptr, 256), 0);
        } catch (Throwable e) {
            return "unknown";
        }
    }
}
