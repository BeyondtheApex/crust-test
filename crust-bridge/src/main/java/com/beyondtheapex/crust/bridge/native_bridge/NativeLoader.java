package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;
import java.nio.file.Path;

/**
 * Crust Native Bridge - 原生库加载与初始化
 * 
 * 此类管理原生库的加载状态，使用 generated/CrustNative (jextract 生成) 作为底层绑定。
 * jextract 生成的绑定通过 System.loadLibrary 自动加载库。
 * 
 * 加载器适配层（NeoForge/Fabric）负责调用 initialize(Path) 传入库路径。
 */
@SuppressWarnings("preview")
public class NativeLoader {
    private static final Logger LOGGER = LoggerFactory.getLogger(NativeLoader.class);

    
    private static final String LIB_NAME = "crust_native";
    private static volatile boolean initialized = false;
    
    /**
     * 获取库文件名（平台相关）
     */
    public static String getLibraryFileName() {
        return System.mapLibraryName(LIB_NAME);
    }

    /**
     * 初始化本地库
     * 
     * 使用 System.load() 显式加载库，然后触发 CrustNative 类初始化。
     */
    public static boolean initialize(Path libraryPath) {
        if (initialized) {
            LOGGER.warn("[Crust] Native library already initialized");
            return true;
        }
        
        try {
            LOGGER.info("[Crust] Loading native library: {}", libraryPath);
            
            // 使用 System.load() 显式加载库（使用绝对路径）
            System.load(libraryPath.toAbsolutePath().toString());
            
            // 触发 CrustNative 类加载以初始化 FFM 绑定
            // 此时库已加载，CrustNative 的静态块不会再次加载
            int sectionSize = CrustNative.CRUST_SECTION_SIZE();
            
            initialized = true;
            
            // 设置日志回调
            CrustLogging.setupNativeLogging();
            
            // 初始化 GPU 系统 (VulkanCore → ResourceSystem → PipelineSystem → ComputeEngine)
            if (CrustGpu.initialize()) {
                LOGGER.info("[Crust] GPU system ready");
            } else {
                LOGGER.warn("[Crust] GPU system not available, GPU-accelerated generation disabled");
            }
            
            // 获取版本信息
            String versionStr = CrustStats.getVersionString();
            LOGGER.info("[Crust] Native library v{} loaded successfully!", versionStr);
            LOGGER.info("[Crust] {}", FFMCompat.getStatus());
            
            return true;
            
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to load native library: {}", e.getMessage(), e);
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
            CrustGpu.shutdown();
            CrustWorld.destroyAllWorlds();
            initialized = false;
            LOGGER.info("[Crust] Native library unloaded");
        }
    }
}

