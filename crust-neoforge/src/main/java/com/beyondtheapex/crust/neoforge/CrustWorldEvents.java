package com.beyondtheapex.crust.neoforge;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustGenerator;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.Level;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.level.LevelEvent;
import net.neoforged.neoforge.event.server.ServerStoppedEvent;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Crust 世界事件处理器
 * 
 * 处理世界加载/卸载事件，在 C++ 核心中创建/销毁对应的世界
 * 
 * 世界生成由 FlatLevelSourceMixin 等 Mixin 拦截器处理，
 * 此类仅负责世界生命周期管理
 */
@EventBusSubscriber(modid = Crust.MODID)
public class CrustWorldEvents {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustWorldEvents.class);
    
    /** 跟踪是否已启动 IPC 服务 */
    private static volatile boolean ipcServiceStarted = false;
    
    @SubscribeEvent
    public static void onWorldLoad(LevelEvent.Load event) {
        if (!NativeLoader.isInitialized()) {
            return;
        }
        
        if (event.getLevel() instanceof Level level) {
            // 【关键】只注册服务端世界
            // 客户端使用原版逻辑，不需要 C++ 核心
            if (!(level instanceof ServerLevel)) {
                LOGGER.debug("[Crust] Skipping client world registration: {}", 
                    level.dimension().identifier());
                return;
            }
            
            // 注册服务端世界
            int worldId = CrustWorldManager.registerWorld(level);
            if (worldId >= 0) {
                LOGGER.info("[Crust] World {} registered as worldId={}",
                    level.dimension().identifier(), worldId);
                
                // 首次世界加载时启动 IPC 服务线程
                if (!ipcServiceStarted) {
                    startIpcServiceThread(worldId);
                } else {
                    // 更新 IPC 服务的活动世界
                    updateIpcActiveWorld(worldId);
                }
            }
        }
    }
    
    @SubscribeEvent
    public static void onWorldUnload(LevelEvent.Unload event) {
        if (event.getLevel() instanceof Level level) {
            int worldId = CrustWorldManager.getWorldId(level);
            
            // 服务端世界需要移除生成器
            if (level instanceof ServerLevel && worldId >= 0) {
                CrustGenerator.removeGenerator(worldId);
            }
            
            CrustWorldManager.unregisterWorld(level);
            LOGGER.info("[Crust] World {} unregistered (was worldId={})",
                level.dimension().identifier(), worldId);
        }
    }
    
    /**
     * 启动 IPC 服务后台线程
     * IPC 服务运行在独立线程，不阻塞游戏 tick
     */
    private static void startIpcServiceThread(int worldId) {
        try {
            int result = CrustNative.crust_startIpcService(worldId);
            if (result != 0) {
                ipcServiceStarted = true;
                LOGGER.info("[Crust] IPC service thread started for worldId={}", worldId);
            } else {
                LOGGER.warn("[Crust] Failed to start IPC service thread");
            }
        } catch (Throwable e) {
            LOGGER.warn("[Crust] IPC service not available: {}", e.getMessage());
        }
    }
    
    /**
     * 更新 IPC 服务的活动世界
     */
    private static void updateIpcActiveWorld(int worldId) {
        try {
            CrustNative.crust_setIpcActiveWorld(worldId);
            LOGGER.debug("[Crust] IPC active world updated to {}", worldId);
        } catch (Throwable e) {
            // 忽略
        }
    }
    
    /**
     * 停止 IPC 服务（在 mod 卸载时调用）
     */
    public static void stopIpcService() {
        if (ipcServiceStarted) {
            try {
                // crust_stopIpcService 是无参函数，jextract 生成为 variadic invoker
                CrustNative.crust_stopIpcService.makeInvoker().apply();
                ipcServiceStarted = false;
                LOGGER.info("[Crust] IPC service thread stopped");
            } catch (Throwable e) {
                LOGGER.warn("[Crust] Failed to stop IPC service: {}", e.getMessage());
            }
        }
    }
    
    /**
     * 服务器停止事件处理
     * 清理所有 native 资源，注销进程注册表
     */
    @SubscribeEvent
    public static void onServerStopped(ServerStoppedEvent event) {
        LOGGER.info("[Crust] Server stopped, cleaning up native resources...");
        
        // 停止 IPC 服务
        stopIpcService();
        
        // 清理所有 native 资源（包括注销 ProcessRegistry）
        NativeLoader.shutdown();
        
        LOGGER.info("[Crust] Native cleanup complete");
    }
}
