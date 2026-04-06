package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.foreign.*;
import java.lang.invoke.MethodHandle;

/**
 * Crust Native Bridge - GPU 系统 API
 * 
 * 手动 FFM 绑定，用于 GPU 初始化/关闭/查询。
 * 这些函数在 crust_api.h 中声明但尚未生成 jextract 绑定。
 */
@SuppressWarnings("preview")
public class CrustGpu {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustGpu.class);

    private static final Linker LINKER = Linker.nativeLinker();
    private static final SymbolLookup LOOKUP = SymbolLookup.loaderLookup();

    // MethodHandle 缓存
    private static final MethodHandle MH_GPU_INITIALIZE;
    private static final MethodHandle MH_GPU_SHUTDOWN;
    private static final MethodHandle MH_GPU_IS_AVAILABLE;

    static {
        MH_GPU_INITIALIZE = lookupFunction("crust_gpu_initialize",
                FunctionDescriptor.of(ValueLayout.JAVA_INT));
        MH_GPU_SHUTDOWN = lookupFunction("crust_gpu_shutdown",
                FunctionDescriptor.ofVoid());
        MH_GPU_IS_AVAILABLE = lookupFunction("crust_gpu_is_available",
                FunctionDescriptor.of(ValueLayout.JAVA_INT));
    }

    private static MethodHandle lookupFunction(String name, FunctionDescriptor desc) {
        var symbol = LOOKUP.find(name);
        if (symbol.isEmpty()) {
            LOGGER.warn("[CrustGpu] Native symbol not found: {}", name);
            return null;
        }
        return LINKER.downcallHandle(symbol.get(), desc);
    }

    /**
     * 初始化 GPU 系统 (VulkanCore → ResourceSystem → PipelineSystem → ComputeEngine)
     * @return true=成功, false=失败
     */
    public static boolean initialize() {
        if (MH_GPU_INITIALIZE == null) {
            LOGGER.error("[CrustGpu] GPU initialize function not available");
            return false;
        }
        try {
            int result = (int) MH_GPU_INITIALIZE.invokeExact();
            if (result == 0) {
                LOGGER.info("[CrustGpu] GPU system initialized successfully");
                return true;
            } else {
                LOGGER.error("[CrustGpu] GPU initialization failed with code {}", result);
                return false;
            }
        } catch (Throwable e) {
            LOGGER.error("[CrustGpu] GPU initialization threw exception: {}", e.getMessage(), e);
            return false;
        }
    }

    /**
     * 关闭 GPU 系统
     */
    public static void shutdown() {
        if (MH_GPU_SHUTDOWN == null) return;
        try {
            MH_GPU_SHUTDOWN.invokeExact();
            LOGGER.info("[CrustGpu] GPU system shut down");
        } catch (Throwable e) {
            LOGGER.error("[CrustGpu] GPU shutdown threw exception: {}", e.getMessage(), e);
        }
    }

    /**
     * 检查 GPU 是否可用
     * @return true=可用
     */
    public static boolean isAvailable() {
        if (MH_GPU_IS_AVAILABLE == null) return false;
        try {
            return (int) MH_GPU_IS_AVAILABLE.invokeExact() != 0;
        } catch (Throwable e) {
            LOGGER.error("[CrustGpu] GPU availability check failed: {}", e.getMessage(), e);
            return false;
        }
    }
}
