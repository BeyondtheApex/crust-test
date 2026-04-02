package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 区域 IO API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustRegionIO {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustRegionIO.class);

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
        if (NativeLoader.isNotInitialized()) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return CrustNative.crust_dumpRegion(worldId, minCx, minCz, maxCx, maxCz, pathSeg);
        } catch (Throwable e) {
            LOGGER.error("[Crust] dumpRegion failed: {}", e.getMessage());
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
        if (NativeLoader.isNotInitialized()) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return CrustNative.crust_loadRegion(worldId, pathSeg, offsetX, offsetZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] loadRegion failed: {}", e.getMessage());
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
        if (NativeLoader.isNotInitialized()) return -1;
        try (Arena localArena = Arena.ofConfined()) {
            MemorySegment pathSeg = FFMCompat.allocateString(localArena, path);
            return CrustNative.crust_dumpBlockRegistry(pathSeg);
        } catch (Throwable e) {
            LOGGER.error("[Crust] dumpBlockRegistry failed: {}", e.getMessage());
            return -100;
        }
    }
}
