package com.beyondtheapex.crust;

import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.server.level.ServerLevel;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.level.LevelEvent;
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
    
    @SubscribeEvent
    public static void onWorldLoad(LevelEvent.Load event) {
        if (!CrustNative.isInitialized()) {
            return;
        }
        
        if (event.getLevel() instanceof ServerLevel serverLevel) {
            // 注册世界
            int worldId = CrustWorldManager.registerWorld(serverLevel);
            if (worldId >= 0) {
                LOGGER.info("[Crust] World {} registered as worldId={}",
                    serverLevel.dimension().location(), worldId);
                
                // 生成器初始化在 FlatLevelSourceMixin.onFillFromNoise() 中进行
                // 这里不再预填充测试数据
            }
        }
    }
    
    @SubscribeEvent
    public static void onWorldUnload(LevelEvent.Unload event) {
        if (event.getLevel() instanceof ServerLevel serverLevel) {
            int worldId = CrustWorldManager.getWorldId(serverLevel);
            
            // 移除生成器
            if (worldId >= 0) {
                CrustNative.removeGenerator(worldId);
            }
            
            CrustWorldManager.unregisterWorld(serverLevel);
            LOGGER.info("[Crust] World {} unregistered (was worldId={})",
                serverLevel.dimension().location(), worldId);
        }
    }
}
