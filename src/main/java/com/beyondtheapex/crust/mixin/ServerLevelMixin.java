package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.server.level.ServerLevel;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * ServerLevel Mixin - 早期世界注册
 * 
 * 在 ServerLevel 构造函数末尾立即注册世界，
 * 确保在任何区块生成之前 C++ 核心已就绪
 */
@Mixin(ServerLevel.class)
public abstract class ServerLevelMixin {
    
    @Unique
    private static final Logger LOGGER = LoggerFactory.getLogger("Crust/ServerLevelMixin");
    
    /**
     * 在 ServerLevel 构造完成后立即注册到 CrustWorldManager
     * 
     * 这必须在 LevelEvent.Load 之前发生，因为：
     * - setInitialSpawn() 会在 Load 事件前触发
     * - 区块生成 (ProtoChunk) 需要 worldId 才能绑定到 C++ 核心
     */
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(CallbackInfo ci) {
        if (!CrustNative.isInitialized()) {
            return;
        }
        
        ServerLevel self = (ServerLevel)(Object)this;
        int worldId = CrustWorldManager.registerWorld(self);
        
        if (worldId >= 0) {
            LOGGER.info("[Crust] ServerLevel {} registered early as worldId={}", 
                self.dimension().location(), worldId);
        }
    }
}
