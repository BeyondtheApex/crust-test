package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.bridge.native_bridge.CrustLightEngineBridge;
import com.beyondtheapex.crust.bridge.native_bridge.CrustRegionManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustWorld;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.mc.scheduler.SectionTaskExecutor;
import com.beyondtheapex.crust.mc.scheduler.TheSectionSystem;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.lighting.LevelLightEngine;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.nio.file.Path;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Crust 世界管理器
 * 
 * 管理 Minecraft Level 与 C++ 核心 worldId 的映射
 * 
 * 核心功能：
 * 1. Level 注册/注销
 * 2. worldId 查询
 * 3. 线程局部世界上下文（用于世界生成）
 * 4. RegionManager 管理 (V4 LMDB 存档)
 */
public class CrustWorldManager {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustWorldManager.class);
    
    // Level -> worldId 映射
    private static final Map<Level, Integer> levelToWorldId = new ConcurrentHashMap<>();
    
    // worldId -> Level 反向映射（快速查询）
    private static final Map<Integer, Level> worldIdToLevel = new ConcurrentHashMap<>();
    
    // worldId -> RegionManager 映射 (V4 存档)
    private static final Map<Integer, CrustRegionManager> worldRegionManagers = new ConcurrentHashMap<>();
    
    // worldId -> TheSectionSystem 映射
    private static final Map<Integer, TheSectionSystem> worldSectionSystems = new ConcurrentHashMap<>();
    
    // worldId 生成器
    private static final AtomicInteger nextWorldId = new AtomicInteger(0);
    
    // ========================================================================
    // 线程局部世界上下文
    // ========================================================================
    
    /**
     * 当前线程正在处理的世界
     * 
     * 用于世界生成阶段，当无法直接获取 Level 引用时，
     * 可以通过此 ThreadLocal 获取当前正在生成的世界。
     * 
     * 使用方式：
     * 1. ServerLevelMixin 在处理区块时设置
     * 2. ChunkAccessMixin/FlatLevelSourceMixin 读取
     * 3. 处理完成后清除
     */
    private static final ThreadLocal<Level> currentThreadLevel = new ThreadLocal<>();
    
    /**
     * 设置当前线程的世界上下文
     */
    public static void setCurrentThreadLevel(Level level) {
        currentThreadLevel.set(level);
    }
    
    /**
     * 获取当前线程的世界上下文
     */
    public static Level getCurrentThreadLevel() {
        return currentThreadLevel.get();
    }
    
    /**
     * 清除当前线程的世界上下文
     */
    public static void clearCurrentThreadLevel() {
        currentThreadLevel.remove();
    }
    
    /**
     * 获取当前线程的世界 ID
     * 
     * 这是获取世界 ID 的推荐方式！
     * 
     * @return 当前线程世界的 worldId，如果没有设置返回 -1
     */
    public static int getCurrentThreadWorldId() {
        Level level = currentThreadLevel.get();
        if (level != null) {
            return getWorldId(level);
        }
        return -1;
    }
    
    // ========================================================================
    // 世界注册/查询
    // ========================================================================
    
    /**
     * 检查是否启用（只要有注册的世界就是启用状态）
     */
    public static boolean isEnabled() {
        return NativeLoader.isInitialized() && !levelToWorldId.isEmpty();
    }
    
    /**
     * 注册一个世界
     * 在世界加载时调用
     */
    public static int registerWorld(Level level) {
        if (!NativeLoader.isInitialized()) {
            LOGGER.warn("[Crust] Cannot register world: native not initialized");
            return -1;
        }
        
        // 检查是否已注册
        Integer existingId = levelToWorldId.get(level);
        if (existingId != null) {
            return existingId;
        }
        
        // 分配新的 worldId
        int worldId = nextWorldId.getAndIncrement();
        boolean isClient = !(level instanceof ServerLevel);
        
        // 在 C++ 核心创建世界
        long ptr = CrustWorld.createWorld(worldId, isClient);
        if (ptr == 0) {
            LOGGER.error("[Crust] Failed to create native world for {}", level);
            return -1;
        }
        
        levelToWorldId.put(level, worldId);
        worldIdToLevel.put(worldId, level);
        
        // 绑定光照引擎到 worldId
        bindLightEngine(level, worldId);
        
        // 创建 RegionManager (仅服务端)
        if (level instanceof ServerLevel serverLevel) {
            createRegionManager(serverLevel, worldId);
            createSectionSystem(serverLevel, worldId);
        }
        
        LOGGER.info("[Crust] Registered world: {} -> worldId={} (client={})", 
            level.dimension().identifier(), worldId, isClient);
        
        return worldId;
    }
    
    /**
     * 为服务端世界创建 TheSectionSystem (调度系统)
     */
    private static void createSectionSystem(ServerLevel level, int worldId) {
        try {
            TheSectionSystem system = new TheSectionSystem(level);
            worldSectionSystems.put(worldId, system);
            LOGGER.info("[Crust] Created TheSectionSystem for world {}", worldId);
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to create TheSectionSystem for world {}: {}",
                worldId, e.getMessage(), e);
        }
    }
    
    /**
     * 为服务端世界创建 RegionManager
     */
    private static void createRegionManager(ServerLevel level, int worldId) {
        try {
            // 获取存档路径 - region 目录
            Path worldPath = level.getServer().getWorldPath(
                net.minecraft.world.level.storage.LevelResource.ROOT);
            Path dimensionPath = level.dimension() == Level.OVERWORLD 
                ? worldPath 
                : worldPath.resolve(level.dimension().identifier().getNamespace())
                          .resolve(level.dimension().identifier().getPath());
            Path regionPath = dimensionPath.resolve("crust");
            
            // 确保目录存在
            java.nio.file.Files.createDirectories(regionPath);
            
            // 获取 Y 范围 (section 坐标)
            int minSectionY = level.getMinSectionY();
            int maxSectionY = level.getMaxSectionY();  // getMaxSectionY 返回 inclusive
            
            CrustRegionManager manager = new CrustRegionManager(
                regionPath.toString(), 
                minSectionY, 
                maxSectionY
            );
            worldRegionManagers.put(worldId, manager);
            
            // 绑定 World 到 RegionManager，实现按需加载
            manager.bindWorld(worldId);
            
            LOGGER.info("[Crust] Created RegionManager for world {} at {}, sections [{}, {}]",
                worldId, regionPath, minSectionY, maxSectionY);
                
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to create RegionManager for world {}: {}", 
                worldId, e.getMessage(), e);
        }
    }
    
    /**
     * 绑定光照引擎到指定的 worldId
     * 
     * 注意：只对服务端世界绑定，客户端使用原版光照引擎
     */
    private static void bindLightEngine(Level level, int worldId) {
        // 【关键】跳过客户端世界 - 客户端使用原版光照引擎接收服务端传来的光照数据
        if (!(level instanceof ServerLevel)) {
            return;
        }
        
        try {
            LevelLightEngine lightEngine = level.getLightEngine();
            if (lightEngine instanceof CrustLightEngineBridge bridge) {
                bridge.crust$setWorldId(worldId);
            } else {
                LOGGER.warn("[Crust] LightEngine is not a CrustLightEngineBridge: {}", 
                    lightEngine.getClass().getName());
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to bind LightEngine for world {}: {}", worldId, e.getMessage());
        }
    }
    
    /**
     * 注销一个世界
     * 在世界卸载时调用
     */
    public static void unregisterWorld(Level level) {
        Integer worldId = levelToWorldId.remove(level);
        if (worldId != null) {
            worldIdToLevel.remove(worldId);
            
            // 关闭 RegionManager
            CrustRegionManager manager = worldRegionManagers.remove(worldId);
            if (manager != null) {
                try {
                    manager.close();
                    LOGGER.info("[Crust] Closed RegionManager for world {}", worldId);
                } catch (Exception e) {
                    LOGGER.error("[Crust] Failed to close RegionManager: {}", e.getMessage());
                }
            }
            
            // 关闭 TheSectionSystem
            TheSectionSystem system = worldSectionSystems.remove(worldId);
            if (system != null) {
                try {
                    system.shutdown();
                    LOGGER.info("[Crust] Shutdown TheSectionSystem for world {}", worldId);
                } catch (Exception e) {
                    LOGGER.error("[Crust] Failed to shutdown TheSectionSystem: {}", e.getMessage());
                }
            }
            
            // 清理 SectionTaskExecutor 缓存
            if (level instanceof ServerLevel serverLevel) {
                SectionTaskExecutor.cleanupWorld(serverLevel);
            }
            
            CrustWorld.destroyWorld(worldId);
            LOGGER.info("[Crust] Unregistered world: {} (worldId={})", 
                level.dimension().identifier(), worldId);
        }
    }
    
    /**
     * 获取世界的 worldId
     * @return worldId，如果未注册返回 -1
     */
    public static int getWorldId(Level level) {
        if (!NativeLoader.isInitialized() || level == null) {
            return -1;
        }
        Integer worldId = levelToWorldId.get(level);
        return worldId != null ? worldId : -1;
    }
    
    /**
     * 根据 worldId 获取 Level
     * @return Level，如果不存在返回 null
     */
    public static Level getLevelById(int worldId) {
        return worldIdToLevel.get(worldId);
    }
    
    /**
     * 获取世界的 RegionManager
     * @return RegionManager，如果不存在返回 null
     */
    public static CrustRegionManager getRegionManager(Level level) {
        Integer worldId = levelToWorldId.get(level);
        if (worldId == null) return null;
        return worldRegionManagers.get(worldId);
    }
    
    /**
     * 根据 worldId 获取 RegionManager
     * @return RegionManager，如果不存在返回 null
     */
    public static CrustRegionManager getRegionManagerById(int worldId) {
        return worldRegionManagers.get(worldId);
    }
    
    /**
     * 获取世界的 TheSectionSystem
     * @return TheSectionSystem，如果不存在返回 null
     */
    public static TheSectionSystem getSectionSystem(Level level) {
        Integer worldId = levelToWorldId.get(level);
        if (worldId == null) return null;
        return worldSectionSystems.get(worldId);
    }
    
    /**
     * 根据 worldId 获取 TheSectionSystem
     */
    public static TheSectionSystem getSectionSystemById(int worldId) {
        return worldSectionSystems.get(worldId);
    }
    
    /**
     * 获取已注册的世界数量
     */
    public static int getRegisteredWorldCount() {
        return levelToWorldId.size();
    }
    
    /**
     * 清理所有世界
     */
    public static void cleanup() {
        // 关闭所有 RegionManager
        for (CrustRegionManager manager : worldRegionManagers.values()) {
            try {
                manager.close();
            } catch (Exception e) {
                LOGGER.error("[Crust] Failed to close RegionManager during cleanup: {}", e.getMessage());
            }
        }
        worldRegionManagers.clear();
        
        // 关闭所有 TheSectionSystem
        for (TheSectionSystem system : worldSectionSystems.values()) {
            try {
                system.shutdown();
            } catch (Exception e) {
                LOGGER.error("[Crust] Failed to shutdown TheSectionSystem during cleanup: {}", e.getMessage());
            }
        }
        worldSectionSystems.clear();
        
        levelToWorldId.clear();
        worldIdToLevel.clear();
        currentThreadLevel.remove();
        
        // 停止 ServiceScheduler (全局单例)
        try {
            CrustNative.crust_schedulerStop.makeInvoker().apply();
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to stop scheduler during cleanup: {}", e.getMessage());
        }
        
        CrustWorld.destroyAllWorlds();
        nextWorldId.set(0);
        LOGGER.info("[Crust] World manager cleanup complete");
    }
}
