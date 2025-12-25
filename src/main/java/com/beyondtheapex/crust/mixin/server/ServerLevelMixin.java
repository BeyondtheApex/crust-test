package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.server.level.ServerLevel;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * ServerLevel Mixin - 服务端世界注册
 * 
 * 在 ServerLevel 构造完成后立即注册到 CrustWorldManager。
 */
@Mixin(ServerLevel.class)
public abstract class ServerLevelMixin {
    
    @Unique
    private static final Logger LOGGER = LoggerFactory.getLogger("Crust/ServerLevelMixin");
    
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(CallbackInfo ci) {
        if (!NativeLoader.isInitialized()) return;
        
        ServerLevel self = (ServerLevel)(Object)this;
        int worldId = CrustWorldManager.registerWorld(self);
        
        if (worldId >= 0) {
            LOGGER.info("[Crust] ServerLevel {} registered as worldId={}", 
                self.dimension().location(), worldId);
        }
    }
}
