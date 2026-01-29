package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.CrustChunk;
import com.beyondtheapex.crust.native_bridge.CrustRegionManager;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.core.Holder;
import net.minecraft.core.IdMap;
import net.minecraft.core.Registry;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.LevelChunkSection;

import java.lang.foreign.MemorySegment;

/**
 * ChunkSectionBinder - Chunk 与 Section 的生命周期绑定
 * 
 * 核心职责：
 * 1. 在 LevelChunk 构造时批量获取 Section 指针
 * 2. 将指针绑定到每个 LevelChunkSection
 * 3. 在 LevelChunk 卸载时保存并释放
 * 
 * 设计原则：
 * - 批量操作，减少 JNI 调用
 * - 生命周期与 vanilla LevelChunk 完全对齐
 * - Section 不知道自己的坐标，由 Chunk 管理
 */
public class ChunkSectionBinder {
    
    /**
     * 在 LevelChunk 构造时绑定所有 Section
     * 
     * 调用时机：LevelChunk 构造函数末尾
     * 
     * @param sections LevelChunkSection 数组
     * @param chunkPos Chunk 位置
     * @param levelHeightAccessor 高度访问器（用于获取 worldId 和 minSectionY）
     * @param biomeRegistry Biome 注册表
     */
    public static void bindSectionsOnConstruct(
            LevelChunkSection[] sections,
            ChunkPos chunkPos,
            LevelHeightAccessor levelHeightAccessor,
            Registry<Biome> biomeRegistry) {
        
        if (!NativeLoader.isInitialized()) return;
        
        int worldId = getWorldIdFromHeightAccessor(levelHeightAccessor);
        if (worldId < 0) return;
        
        int minSectionY = levelHeightAccessor.getMinSectionY();
        int sectionCount = sections.length;
        
        // 使用 bindChunk 同时获取 Column 和所有 Section 指针
        CrustChunk.ChunkBindingResult bindingResult = CrustChunk.bindChunk(
            worldId, chunkPos.x, chunkPos.z, minSectionY, sectionCount);
        
        if (bindingResult == null || bindingResult.sections() == null) {
            Crust.LOGGER.warn("[Crust] Failed to bind chunk [{},{}]", 
                chunkPos.x, chunkPos.z);
            return;
        }
        
        MemorySegment columnPtr = bindingResult.column();
        MemorySegment[] sectionPtrs = bindingResult.sections();
        
        // 获取 biome ID 映射
        IdMap<Holder<Biome>> biomeHolderIdMap = biomeRegistry.asHolderIdMap();
        
        // 绑定每个 Section
        for (int i = 0; i < sectionCount; i++) {
            LevelChunkSection section = sections[i];
            if (section == null) continue;
            
            MemorySegment sectionPtr = sectionPtrs[i];
            if (sectionPtr == null) continue;
            
            if (section instanceof ICrustSection crustSection) {
                // 使用带坐标的 Direct 绑定方式（包含 Column 指针）
                int sectionY = minSectionY + i;
                crustSection.ba_crust$bindDirectWithCoords(
                    columnPtr, sectionPtr, worldId, chunkPos.x, sectionY, chunkPos.z);
                crustSection.ba_crust$setBiomeIdMap(biomeHolderIdMap);
                // 同步计数器到 Java
                crustSection.ba_crust$syncCountersFromCore();
            }
        }
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Bound {} sections for chunk [{},{}] worldId={}, column=0x{}", 
                sectionCount, chunkPos.x, chunkPos.z, worldId, 
                columnPtr != null ? Long.toHexString(columnPtr.address()) : "null");
        }
    }
    
    /**
     * 在 LevelChunk 卸载时保存并释放
     * 
     * 调用时机：ChunkMap 卸载 LevelChunk 时
     * 
     * @param level ServerLevel
     * @param chunkPos Chunk 位置
     */
    public static void saveAndUnloadOnDispose(Level level, ChunkPos chunkPos) {
        if (!NativeLoader.isInitialized()) return;
        if (!(level instanceof ServerLevel serverLevel)) return;
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) return;
        
        CrustRegionManager manager = CrustWorldManager.getRegionManager(level);
        int managerId = (manager != null) ? manager.getManagerId() : -1;
        
        if (managerId >= 0) {
            // 保存并卸载
            CrustChunk.saveAndUnloadChunk(managerId, worldId, chunkPos.x, chunkPos.z);
        } else {
            // 没有 RegionManager，只卸载不保存
            CrustChunk.unloadChunk(worldId, chunkPos.x, chunkPos.z);
        }
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Unloaded chunk [{},{}] worldId={}",
                chunkPos.x, chunkPos.z, worldId);
        }
    }
    
    /**
     * 从 LevelHeightAccessor 获取世界 ID
     */
    public static int getWorldIdFromHeightAccessor(LevelHeightAccessor accessor) {
        if (accessor instanceof Level level) {
            // 跳过客户端世界
            if (!(level instanceof ServerLevel)) {
                return -1;
            }
            return CrustWorldManager.getWorldId(level);
        }
        
        // 回退：ThreadLocal 上下文
        return CrustWorldManager.getCurrentThreadWorldId();
    }
}
