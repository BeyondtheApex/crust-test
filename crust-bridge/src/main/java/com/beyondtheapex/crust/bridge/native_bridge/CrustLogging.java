package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/**
 * Crust Native Bridge - 日志 API
 * 
 * 提供 C++ 核心日志到 Java 日志系统的转发功能。
 */
@SuppressWarnings("preview")
public class CrustLogging {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustLogging.class);

    
    // 用于保持 upcall stub 存活，防止被 GC
    private static MemorySegment logCallbackStub = null;
    private static Arena callbackArena = null;
    
    // Cached variadic invoker for getLogLevel
    private static final CrustNative.crust_getLogLevel LOG_LEVEL_INVOKER = 
        CrustNative.crust_getLogLevel.makeInvoker();
    
    /**
     * 设置 C++ 核心日志回调
     * 将 C++ 日志转发到 Mod 的 LOGGER
     */
    public static void setupNativeLogging() {
        if (NativeLoader.isNotInitialized()) {
            LOGGER.warn("[Crust] Cannot setup logging: library not initialized");
            return;
        }
        
        try {
            // 使用 jextract 生成的 CrustLogCallback 来创建 upcall
            callbackArena = Arena.ofShared();
            
            // 使用生成的 CrustLogCallback 类创建 upcall stub
            logCallbackStub = CrustNative.CrustLogCallback.allocate(
                CrustLogging::nativeLogCallback,
                callbackArena
            );
            
            CrustNative.crust_setLogCallback(logCallbackStub);
            
            // 设置默认日志级别为 INFO (1)
            CrustNative.crust_setLogLevel(1);
            
            LOGGER.info("[Crust] Native logging callback installed");
            
        } catch (Throwable e) {
            LOGGER.error("[Crust] Failed to setup native logging: {}", e.getMessage(), e);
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
                case 0 -> LOGGER.debug(logMsg);
                case 1 -> LOGGER.info(logMsg);
                case 2 -> LOGGER.warn(logMsg);
                case 3 -> LOGGER.error(logMsg);
                default -> LOGGER.info(logMsg);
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
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setLogLevel(level);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setNativeLogLevel failed: {}", e.getMessage());
        }
    }

    /**
     * 获取当前 C++ 核心日志级别
     * @return 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
     */
    public static int getNativeLogLevel() {
        if (NativeLoader.isNotInitialized()) return 1;
        try {
            return LOG_LEVEL_INVOKER.apply();
        } catch (Throwable e) {
            LOGGER.error("[Crust] getNativeLogLevel failed: {}", e.getMessage());
            return 1;
        }
    }
}
