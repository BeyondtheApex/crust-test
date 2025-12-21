package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.native_bridge.CrustLightEngineBridge;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientCommonPacketListenerImpl;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.client.multiplayer.CommonListenerCookie;
import net.minecraft.core.SectionPos;
import net.minecraft.network.Connection;
import net.minecraft.network.TickablePacketListener;
import net.minecraft.network.protocol.game.ClientGamePacketListener;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.lighting.LevelLightEngine;
import org.jetbrains.annotations.Nullable;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

/**
 * ClientPacketListenerMixin - 客户端数据包处理器 Mixin
 * 
 * 将 queueSectionData 调用重定向到我们的 clientUpdateLight 方法。
 * 
 * 这确保了客户端接收到的光照数据通过专门的路径写入 C++ 内存，
 * 而不是通过可能与服务器计算冲突的 queueSectionData。
 */
@Mixin(value = ClientPacketListener.class, priority = 1001)
public abstract class ClientPacketListenerMixin extends ClientCommonPacketListenerImpl 
        implements ClientGamePacketListener, TickablePacketListener {

    protected ClientPacketListenerMixin(Minecraft minecraft, Connection connection, CommonListenerCookie commonListenerCookie) {
        super(minecraft, connection, commonListenerCookie);
    }

    @Shadow
    private ClientLevel level;

    /**
     * 重定向 readSectionList 中的 queueSectionData 调用到我们的 clientUpdateLight
     * 
     * 这是关键的拦截点 - 当客户端接收到光照数据包时，
     * Minecraft 会调用 readSectionList -> queueSectionData。
     * 我们重定向这个调用到 clientUpdateLight，确保数据正确写入 C++ 内存。
     * 
     */
    @Redirect(
            method = "readSectionList",
            at = @At(
                    target = "Lnet/minecraft/world/level/lighting/LevelLightEngine;queueSectionData(Lnet/minecraft/world/level/LightLayer;Lnet/minecraft/core/SectionPos;Lnet/minecraft/world/level/chunk/DataLayer;)V",
                    value = "INVOKE",
                    ordinal = 0
            )
    )
    private void redirectQueueSectionData(final LevelLightEngine lightEngine, final LightLayer lightType, 
                                          final SectionPos pos, final @Nullable DataLayer nibble) {
        // 重定向到我们的 clientUpdateLight 方法
        ((CrustLightEngineBridge) this.level.getChunkSource().getLightEngine()).crust$clientUpdateLight(lightType, pos, nibble);
    }
}
