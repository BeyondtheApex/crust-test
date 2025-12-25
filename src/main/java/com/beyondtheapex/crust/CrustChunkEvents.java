package com.beyondtheapex.crust;

import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.CrustSection;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.level.ChunkEvent;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Crust 区块事件处理器
 * 
 * 处理区块加载/卸载事件，管理 Section 的生命周期
 * 
 * 核心职责：
 * 1. 区块卸载时释放 C++ Section 内存
 * 2. 防止悬垂指针导致的崩溃
 * 3. 区块加载时绑定 Section 到 C++ 核心
 */
@EventBusSubscriber(modid = Crust.MODID)
public class CrustChunkEvents {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustChunkEvents.class);
    
    /**
     * 区块卸载事件
     * 
     * 当区块被卸载时：
     * 1. 遍历所有 Section
     * 2. 标记 Section 为已释放（防止继续访问）
     * 3. 通知 C++ 端释放/回收内存
     */
    @SubscribeEvent
    public static void onChunkUnload(ChunkEvent.Unload event) {
        if (!(event.getChunk() instanceof LevelChunk levelChunk)) {
            return;
        }
        
        if (!(levelChunk.getLevel() instanceof ServerLevel serverLevel)) {
            return;
        }
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) {
            return;
        }
        
        // 获取区块坐标
        int chunkX = levelChunk.getPos().x;
        int chunkZ = levelChunk.getPos().z;
        int minSectionY = levelChunk.getMinSection();
        
        LevelChunkSection[] sections = levelChunk.getSections();
        
        for (int i = 0; i < sections.length; i++) {
            LevelChunkSection section = sections[i];
            if (section == null) {
                continue;
            }
            
            // 通过 ICrustSection 接口取消绑定
            if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                int sectionY = minSectionY + i;
                
                // 通知 C++ 卸载 Section
                CrustSection.unloadSection(worldId, chunkX, sectionY, chunkZ);
                
                // 标记为已释放（防止继续访问）
                crustSection.ba_crust$release();
            }
        }
        
        // if (Crust.DEBUG) {
        //     LOGGER.debug("[Crust] Chunk [{}, {}] unloaded, {} sections released",
        //         chunkX, chunkZ, sections.length);
        // }
    }
    
    /**
     * 区块加载事件
     * 
     * 当区块加载完成时确保 Section 绑定正确
     * 
     * 注意：主要的绑定逻辑在 ChunkAccessMixin 中处理
     * 这里作为补充，确保已加载区块的 Section 正确绑定
     */
    @SubscribeEvent
    public static void onChunkLoad(ChunkEvent.Load event) {
        if (!(event.getChunk() instanceof LevelChunk levelChunk)) {
            return;
        }
        
        if (!(levelChunk.getLevel() instanceof ServerLevel serverLevel)) {
            return;
        }
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) {
            return;
        }
        
        // 确保所有 Section 都已绑定
        int chunkX = levelChunk.getPos().x;
        int chunkZ = levelChunk.getPos().z;
        int minSectionY = levelChunk.getMinSection();
        
        LevelChunkSection[] sections = levelChunk.getSections();
        int boundCount = 0;
        
        for (int i = 0; i < sections.length; i++) {
            LevelChunkSection section = sections[i];
            if (section == null) {
                continue;
            }
            
            if (section instanceof ICrustSection crustSection) {
                if (!crustSection.ba_crust$isBound()) {
                    int sectionY = minSectionY + i;
                    
                    // 确保 C++ 侧有对应的 Section
                    CrustSection.loadSection(worldId, chunkX, sectionY, chunkZ);
                    
                    // 绑定 Java Section 到 C++ Section
                    crustSection.ba_crust$bind(worldId, chunkX, sectionY, chunkZ);
                    boundCount++;
                }
            }
        }
        
        if (Crust.DEBUG && boundCount > 0) {
            LOGGER.debug("[Crust] Chunk [{}, {}] loaded, {} sections bound",
                chunkX, chunkZ, boundCount);
        }
    }
}
