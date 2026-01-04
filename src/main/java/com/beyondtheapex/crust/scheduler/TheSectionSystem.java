package com.beyondtheapex.crust.scheduler;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustChunk;
import com.beyondtheapex.crust.native_bridge.CrustMemory;
import com.ishland.flowsched.scheduler.ExceptionHandlingAction;
import com.ishland.flowsched.scheduler.ItemHolder;
import com.ishland.flowsched.scheduler.ItemStatus;
import com.ishland.flowsched.scheduler.KeyStatusPair;
import com.ishland.flowsched.scheduler.StatusAdvancingScheduler;
import io.reactivex.rxjava3.core.Scheduler;
import io.reactivex.rxjava3.schedulers.Schedulers;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;

import java.lang.foreign.MemorySegment;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;

/**
 * Section 调度系统
 * 
 * 基于 FlowSched 的 StatusAdvancingScheduler，实现 Section 粒度的 3D 调度。
 * 
 * 设计原则：
 * 1. Key 是 SectionPos（坐标），稳定且可序列化
 * 2. 调度器不存储 Section 指针，指针由 LevelChunkSection Mixin 管理
 * 3. 依赖检查使用 Column 的 sectionStatus_[256] 缓存（极速路径）
 * 4. 任务执行时才从 LevelChunkSection 获取指针
 */
@SuppressWarnings("preview")
public class TheSectionSystem extends StatusAdvancingScheduler<SectionPos, SectionState, SectionGenContext, SectionHolder>
        implements IColumnProvider {

    private static final Executor BACKGROUND_EXECUTOR = Executors.newWorkStealingPool();
    private static final Scheduler BACKGROUND_SCHEDULER = Schedulers.from(BACKGROUND_EXECUTOR);
    
    private final ServerLevel level;
    private final int worldId;
    
    public TheSectionSystem(ServerLevel level) {
        super();
        this.level = level;
        this.worldId = CrustWorldManager.getWorldId(level);
        
        Crust.LOGGER.info("[Crust] TheSectionSystem created for world {} (id={})", 
            level.dimension().location(), worldId);
    }
    
    // ========================================================================
    // StatusAdvancingScheduler 抽象方法实现
    // ========================================================================
    
    @Override
    protected Executor getBackgroundExecutor() {
        return BACKGROUND_EXECUTOR;
    }
    
    @Override
    protected Scheduler getSchedulerBackedByBackgroundExecutor() {
        return BACKGROUND_SCHEDULER;
    }
    
    @Override
    protected ItemStatus<SectionPos, SectionState, SectionGenContext> getUnloadedStatus() {
        return SectionGenerationStatus.EMPTY;
    }
    
    @Override
    protected SectionGenContext makeContext(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> nextStatus,
            KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] dependencies,
            boolean isUpgrade) {
        
        return new SectionGenContext(holder, level, worldId, dependencies, this);
    }
    
    @Override
    protected ExceptionHandlingAction handleTransactionException(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> nextStatus,
            boolean isUpgrade, Throwable throwable) {
        
        SectionPos pos = holder.getKey();
        if (isUpgrade) {
            Crust.LOGGER.error("[Crust] Error upgrading Section({},{},{}) to {}", 
                pos.x(), pos.y(), pos.z(), nextStatus, throwable);
        } else {
            Crust.LOGGER.error("[Crust] Error downgrading Section({},{},{}) from {}", 
                pos.x(), pos.y(), pos.z(), nextStatus, throwable);
        }
        
        return ExceptionHandlingAction.MARK_BROKEN;
    }
    
    @Override
    protected void onItemCreation(ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder) {
        super.onItemCreation(holder);
        
        SectionPos pos = holder.getKey();
        
        // 初始化 SectionHolder
        holder.getUserData().set(new SectionHolder(this, holder, pos));
        
        // 从 Column 缓存读取当前状态（极速路径）
        MemorySegment columnPtr = getColumnPointer(pos.x(), pos.z());
        int currentStatus = 0;
        if (columnPtr != null) {
            currentStatus = SectionStatusCache.getStatus(columnPtr, pos.y());
        }
        
        SectionGenerationStatus status = SectionGenerationStatus.fromOrdinal(currentStatus);
        
        // 初始化状态（不存储 Section 指针）
        holder.getItem().set(new SectionState(null, null, status));
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Section({},{},{}) holder created with status {}", 
                pos.x(), pos.y(), pos.z(), status);
        }
    }
    
    @Override
    protected void onItemRemoval(ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder) {
        super.onItemRemoval(holder);
        
        SectionPos pos = holder.getKey();
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Section({},{},{}) holder removed", 
                pos.x(), pos.y(), pos.z());
        }
    }
    
    @Override
    protected void onItemUpgrade(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> statusReached) {
        super.onItemUpgrade(holder, statusReached);
        
        // 状态更新由 SectionTaskExecutor 完成，这里只记录日志
        SectionPos pos = holder.getKey();
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Section({},{},{}) upgraded to {}", 
                pos.x(), pos.y(), pos.z(), statusReached);
        }
    }
    
    @Override
    protected void onItemDowngrade(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> statusReached) {
        super.onItemDowngrade(holder, statusReached);
        
        SectionPos pos = holder.getKey();
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Section({},{},{}) downgraded to {}", 
                pos.x(), pos.y(), pos.z(), statusReached);
        }
    }
    
    // ========================================================================
    // IColumnProvider 实现（极速依赖检查）
    // ========================================================================
    
    @Override
    public MemorySegment getColumnPointer(int chunkX, int chunkZ) {
        return CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
    }
    
    @Override
    public boolean isColumnLoaded(int chunkX, int chunkZ) {
        return getColumnPointer(chunkX, chunkZ) != null;
    }
    
    // ========================================================================
    // 公开 API
    // ========================================================================
    
    /**
     * 获取世界 ID
     */
    public int getWorldId() {
        return worldId;
    }
    
    /**
     * 获取服务器世界
     */
    public ServerLevel getLevel() {
        return level;
    }
    
    /**
     * 初始化 Section 的 Holder
     * 
     * 在 Chunk 加载/创建完成后调用，为每个 Section 创建调度 Holder。
     * 这是将 Minecraft Chunk 生命周期与调度器连接的关键点。
     * 
     * @param pos Section 位置
     */
    public void initHolder(SectionPos pos) {
        // FlowSched 会在首次访问时创建 Holder
        // 这里只是触发创建
        addTicket(pos, TicketTypes.LOAD, pos, SectionGenerationStatus.EMPTY, NO_OP);
    }
    
    /**
     * 初始化整个 Chunk 的所有 Section Holder
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @param minY 最小 Section Y
     * @param maxY 最大 Section Y
     */
    public void initChunkHolders(int chunkX, int chunkZ, int minY, int maxY) {
        for (int y = minY; y <= maxY; y++) {
            initHolder(SectionPos.of(chunkX, y, chunkZ));
        }
    }
    
    /**
     * 请求将 Section 推进到目标状态
     * 
     * @param pos Section 位置
     * @param targetStatus 目标状态
     */
    public void requestAdvance(SectionPos pos, SectionGenerationStatus targetStatus) {
        addTicket(pos, TicketTypes.GENERATION, pos, targetStatus, NO_OP);
    }
    
    /**
     * 批量请求整个 Chunk 的 Section 推进
     * 
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @param minY 最小 Section Y
     * @param maxY 最大 Section Y
     * @param targetStatus 目标状态
     */
    public void requestChunkAdvance(int chunkX, int chunkZ, int minY, int maxY, 
                                     SectionGenerationStatus targetStatus) {
        for (int y = minY; y <= maxY; y++) {
            SectionPos pos = SectionPos.of(chunkX, y, chunkZ);
            requestAdvance(pos, targetStatus);
        }
    }
    
    /**
     * 获取 LevelChunkSection（用于任务执行时获取指针）
     * 
     * @param pos Section 位置
     * @return LevelChunkSection，未加载返回 null
     */
    public LevelChunkSection getSection(SectionPos pos) {
        ChunkAccess chunk = level.getChunk(pos.x(), pos.z());
        if (chunk == null) return null;
        
        int sectionIndex = chunk.getSectionIndexFromSectionY(pos.y());
        LevelChunkSection[] sections = chunk.getSections();
        
        if (sectionIndex < 0 || sectionIndex >= sections.length) {
            return null;
        }
        
        return sections[sectionIndex];
    }
    
    /**
     * 关闭调度系统
     */
    public void shutdown() {
        Crust.LOGGER.info("[Crust] TheSectionSystem shutting down for world {}", 
            level.dimension().location());
        // 清理资源
    }
}
