package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.ishland.flowsched.scheduler.ItemHolder;
import com.ishland.flowsched.scheduler.KeyStatusPair;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.chunk.LevelChunkSection;

import java.lang.foreign.MemorySegment;

/**
 * Section 生成上下文
 * 
 * 设计原则：
 * 1. 不缓存 Section 指针 - 每次从 LevelChunkSection Mixin 获取
 * 2. 依赖检查使用 Column 的 sectionStatus_[256] 缓存
 * 3. 提供任务执行所需的上下文
 */
@SuppressWarnings("preview")
public class SectionGenContext {
    
    private final ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder;
    private final ServerLevel level;
    private final int worldId;
    private final KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] dependencies;
    private final TheSectionSystem sectionSystem;
    
    public SectionGenContext(
            ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder,
            ServerLevel level,
            int worldId,
            KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] dependencies,
            TheSectionSystem sectionSystem) {
        this.holder = holder;
        this.level = level;
        this.worldId = worldId;
        this.dependencies = dependencies;
        this.sectionSystem = sectionSystem;
    }
    
    // ========================================================================
    // 基本访问器
    // ========================================================================
    
    public ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder() {
        return holder;
    }
    
    public SectionPos pos() {
        return holder.getKey();
    }
    
    public ServerLevel level() {
        return level;
    }
    
    public int worldId() {
        return worldId;
    }
    
    public TheSectionSystem sectionSystem() {
        return sectionSystem;
    }
    
    public KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] dependencies() {
        return dependencies;
    }
    
    public SectionState currentState() {
        return holder.getItem().get();
    }
    
    // ========================================================================
    // ChunkAccess 获取
    // ========================================================================
    
    /**
     * 获取当前位置的 ChunkAccess
     * 
     * @return ChunkAccess，可能是 ProtoChunk 或 LevelChunk
     */
    public net.minecraft.world.level.chunk.ChunkAccess getChunk() {
        SectionPos pos = pos();
        return level.getChunk(pos.x(), pos.z());
    }
    
    /**
     * 获取邻居的 ChunkAccess
     */
    public net.minecraft.world.level.chunk.ChunkAccess getNeighborChunk(int chunkX, int chunkZ) {
        return level.getChunk(chunkX, chunkZ);
    }
    
    // ========================================================================
    // Section 指针获取（从 LevelChunkSection Mixin）
    // ========================================================================
    
    /**
     * 获取当前 Section 指针
     * 
     * 从 LevelChunkSection 的 Mixin 获取已绑定的指针。
     * 每次调用都是新鲜获取，不缓存，保证生命周期正确。
     * 
     * @return Section 指针，未绑定返回 null
     */
    public MemorySegment getSectionPointer() {
        SectionPos pos = pos();
        LevelChunkSection section = sectionSystem.getSection(pos);
        if (section == null) {
            return null;
        }
        
        if (section instanceof ICrustSection crustSection) {
            return crustSection.ba_crust$getDirectPointer();
        }
        return null;
    }
    
    /**
     * 获取当前 Section 数据指针（自动膨胀）
     * 
     * @return SectionData 指针，失败返回 null
     */
    public MemorySegment getSectionDataPointer() {
        MemorySegment columnPtr = getColumnPointer();
        if (columnPtr == null) return null;
        return CrustChunk.inflateColumnSection(columnPtr, pos().y());
    }
    
    // ========================================================================
    // Column 访问（用于依赖检查和邻居访问）
    // ========================================================================
    
    /**
     * 获取当前 Chunk 的 Column 指针
     */
    public MemorySegment getColumnPointer() {
        SectionPos pos = pos();
        return sectionSystem.getColumnPointer(pos.x(), pos.z());
    }
    
    /**
     * 获取邻居 Chunk 的 Column 指针
     */
    public MemorySegment getNeighborColumnPointer(int chunkX, int chunkZ) {
        return sectionSystem.getColumnPointer(chunkX, chunkZ);
    }
    
    // ========================================================================
    // 邻居 Section 访问
    // ========================================================================
    
    /**
     * 获取邻居 Section 指针
     * 
     * @param neighborPos 邻居 Section 位置
     * @return 指针，未绑定或未加载返回 null
     */
    public MemorySegment getNeighborSectionPointer(SectionPos neighborPos) {
        LevelChunkSection section = sectionSystem.getSection(neighborPos);
        if (section == null) return null;
        
        if (section instanceof ICrustSection crustSection) {
            return crustSection.ba_crust$getDirectPointer();
        }
        return null;
    }
    
    /**
     * 获取邻居 Section 的生成状态（极速路径）
     * 
     * 直接从 Column 的 sectionStatus_[256] 缓存读取。
     * 
     * @param neighborPos 邻居位置
     * @return 生成状态，未加载返回 0
     */
    public int getNeighborStatus(SectionPos neighborPos) {
        MemorySegment columnPtr = getNeighborColumnPointer(neighborPos.x(), neighborPos.z());
        if (columnPtr == null) return 0;
        return SectionStatusCache.getStatus(columnPtr, neighborPos.y());
    }
    
    /**
     * 检查邻居是否达到指定状态
     */
    public boolean neighborHasReached(SectionPos neighborPos, int requiredStatus) {
        return getNeighborStatus(neighborPos) >= requiredStatus;
    }
    
    // ========================================================================
    // 状态更新
    // ========================================================================
    
    /**
     * 更新当前 Section 状态
     */
    public void updateState(SectionState newState) {
        holder.getItem().set(newState);
    }
}
