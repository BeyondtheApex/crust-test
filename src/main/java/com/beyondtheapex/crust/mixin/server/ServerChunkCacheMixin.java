package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.core.GlobalDirtyFlag;
import com.beyondtheapex.crust.native_bridge.CrustRegionManager;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.server.level.ServerChunkCache;
import net.minecraft.server.level.ServerLevel;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * ServerChunkCache Mixin - 保存点拦截
 * 
 * <p>在世界保存时调用 Crust 的批量保存逻辑。
 * 这是正确的保存点，而不是每个 chunk 的 save()。</p>
 * 
 * <h2>设计理念</h2>
 * <ul>
 *   <li>Java 侧维护全局脏标志 (GlobalDirtyFlag)</li>
 *   <li>保存时调用 C++ 的 crust_saveDirtySections()</li>
 *   <li>C++ 自己知道哪些 Section 是脏的，批量写入 LMDB</li>
 *   <li>不需要跟踪每个 Chunk 是否绑定</li>
 * </ul>
 */
@Mixin(ServerChunkCache.class)
public abstract class ServerChunkCacheMixin {
    
    @Shadow @Final ServerLevel level;
    
    /**
     * 在 save() 开始时，先调用 Crust 的保存逻辑
     * 
     * <p>不管原版的保存流程如何，我们先把 C++ 侧的脏数据写入 LMDB。
     * 原版的 ChunkSerializer 会被 IOWorkerMixin 禁用，所以不会重复写。</p>
     */
    @Inject(method = "save", at = @At("HEAD"))
    private void ba_crust$onSave(boolean flush, CallbackInfo ci) {
        if (!NativeLoader.isInitialized()) {
            return;
        }
        
        // 检查全局脏标志
        if (!GlobalDirtyFlag.isDirty()) {
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ServerChunkCache.save(): 全局脏标志为 false，跳过");
            }
            return;
        }
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) {
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ServerChunkCache.save(): 无效 worldId，跳过");
            }
            return;
        }
        
        CrustRegionManager manager = CrustWorldManager.getRegionManager(level);
        if (manager == null) {
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ServerChunkCache.save(): 无 RegionManager，跳过");
            }
            return;
        }
        
        // 调用 C++ 保存所有脏 Section
        int savedCount = manager.saveDirtySections(worldId);
        
        if (savedCount > 0 || Crust.DEBUG) {
            Crust.LOGGER.info("[Crust] ServerChunkCache.save(): 保存了 {} 个脏 Section (worldId={})", 
                savedCount, worldId);
        }
        
        // 清除全局脏标志
        // 注意：如果保存期间有新的修改，ChunkAccess.setUnsaved(true) 会重新设置标志
        GlobalDirtyFlag.clear();
    }
}
