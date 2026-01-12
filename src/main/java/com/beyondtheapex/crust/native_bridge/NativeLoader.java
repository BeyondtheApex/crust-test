package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;
import net.neoforged.fml.loading.FMLPaths;
import java.nio.file.Path;

/**
 * Crust Native Bridge - 原生库加载与初始化
 * 
 * 此类管理原生库的加载状态，使用 generated/CrustNative (jextract 生成) 作为底层绑定。
 * jextract 生成的绑定通过 System.loadLibrary 自动加载库。
 */
@SuppressWarnings("preview")
public class NativeLoader {
    
    private static final String LIB_NAME = "crust_native";
    private static volatile boolean initialized = false;
    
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
     * 
     * 使用 System.load() 显式加载库，然后触发 CrustNative 类初始化。
     */
    public static boolean initialize(Path libraryPath) {
        if (initialized) {
            Crust.LOGGER.warn("[Crust] Native library already initialized");
            return true;
        }
        
        try {
            Crust.LOGGER.info("[Crust] Loading native library: {}", libraryPath);
            
            // 使用 System.load() 显式加载库（使用绝对路径）
            System.load(libraryPath.toAbsolutePath().toString());
            
            // 触发 CrustNative 类加载以初始化 FFM 绑定
            // 此时库已加载，CrustNative 的静态块不会再次加载
            int sectionSize = CrustNative.CRUST_SECTION_SIZE();
            
            initialized = true;
            
            // 设置日志回调
            CrustLogging.setupNativeLogging();
            
            // 获取版本信息
            String versionStr = CrustStats.getVersionString();
            Crust.LOGGER.info("[Crust] Native library v{} loaded successfully!", versionStr);
            Crust.LOGGER.info("[Crust] {}", FFMCompat.getStatus());
            
            return true;
            
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Failed to load native library: {}", e.getMessage(), e);
            return false;
        }
    }

    /**
     * 检查原生库是否已初始化
     */
    public static boolean isInitialized() {
        return initialized;
    }
    
    /**
     * 检查原生库是否未初始化（用于快速失败检查）
     */
    public static boolean isNotInitialized() {
        return !initialized;
    }

    /**
     * 关闭并释放资源
     */
    public static void shutdown() {
        if (initialized) {
            CrustWorld.destroyAllWorlds();
            initialized = false;
            Crust.LOGGER.info("[Crust] Native library unloaded");
        }
    }
}

