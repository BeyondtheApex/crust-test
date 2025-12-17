package com.beyondtheapex.crust;

import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.Level;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Crust 世界管理器
 * 
 * 管理 Minecraft Level 与 C++ 核心 worldId 的映射
 * 
 * 世界注册后自动启用 C++ 核心接管
 */
public class CrustWorldManager {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustWorldManager.class);
    
    // Level -> worldId 映射
    private static final Map<Level, Integer> levelToWorldId = new ConcurrentHashMap<>();
    
    // worldId 生成器
    private static final AtomicInteger nextWorldId = new AtomicInteger(0);
    
    /**
     * 检查是否启用（只要有注册的世界就是启用状态）
     */
    public static boolean isEnabled() {
        return CrustNative.isInitialized() && !levelToWorldId.isEmpty();
    }
    
    /**
     * 注册一个世界
     * 在世界加载时调用
     */
    public static int registerWorld(Level level) {
        if (!CrustNative.isInitialized()) {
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
        long ptr = CrustNative.createWorld(worldId, isClient);
        if (ptr == 0) {
            LOGGER.error("[Crust] Failed to create native world for {}", level);
            return -1;
        }
        
        levelToWorldId.put(level, worldId);
        LOGGER.info("[Crust] Registered world: {} -> worldId={} (client={})", 
            level.dimension().location(), worldId, isClient);
        
        return worldId;
    }
    
    /**
     * 注销一个世界
     * 在世界卸载时调用
     */
    public static void unregisterWorld(Level level) {
        Integer worldId = levelToWorldId.remove(level);
        if (worldId != null) {
            CrustNative.destroyWorld(worldId);
            LOGGER.info("[Crust] Unregistered world: {} (worldId={})", 
                level.dimension().location(), worldId);
        }
    }
    
    /**
     * 获取世界的 worldId
     * @return worldId，如果未注册返回 -1
     */
    public static int getWorldId(Level level) {
        if (!CrustNative.isInitialized()) {
            return -1;
        }
        Integer worldId = levelToWorldId.get(level);
        return worldId != null ? worldId : -1;
    }
    
    /**
     * 获取当前活动的服务器世界 ID（用于生成器）
     * 返回第一个注册的服务器世界
     */
    public static int getActiveServerWorldId() {
        if (!CrustNative.isInitialized()) {
            return -1;
        }
        
        for (Map.Entry<Level, Integer> entry : levelToWorldId.entrySet()) {
            if (entry.getKey() instanceof ServerLevel) {
                return entry.getValue();
            }
        }
        
        return -1;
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
        levelToWorldId.clear();
        CrustNative.destroyAllWorlds();
        nextWorldId.set(0);
        LOGGER.info("[Crust] World manager cleanup complete");
    }
}
