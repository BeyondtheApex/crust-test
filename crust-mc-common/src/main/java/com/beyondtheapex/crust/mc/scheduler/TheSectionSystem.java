package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import com.beyondtheapex.crust.bridge.native_bridge.CrustWorld;
import com.beyondtheapex.crust.mc.native_bridge.DensityFunctionSerializer;
import com.beyondtheapex.crust.mc.native_bridge.DensityIRExporter;
import com.ishland.flowsched.scheduler.ExceptionHandlingAction;
import com.ishland.flowsched.scheduler.ItemHolder;
import com.ishland.flowsched.scheduler.ItemStatus;
import com.ishland.flowsched.scheduler.KeyStatusPair;
import com.ishland.flowsched.scheduler.StatusAdvancingScheduler;
import io.reactivex.rxjava3.core.Scheduler;
import io.reactivex.rxjava3.schedulers.Schedulers;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.levelgen.DensityFunctions;
import net.minecraft.world.level.chunk.ChunkGenerator;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.levelgen.DensityFunction;
import net.minecraft.world.level.levelgen.NoiseBasedChunkGenerator;
import net.minecraft.world.level.levelgen.NoiseRouter;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.structure.TerrainAdjustment;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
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
 * 
 * Phase 1 GPU 集成：
 * - VETaskSubmitter: 批量提交 Vertical Existence 预计算任务到 GPU
 * - CompletionPoller: 每 tick 轮询 GPU 任务完成状态
 */
@SuppressWarnings("preview")
public class TheSectionSystem extends StatusAdvancingScheduler<SectionPos, SectionState, SectionGenContext, SectionHolder>
        implements IColumnProvider {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(TheSectionSystem.class);


    private static final Executor BACKGROUND_EXECUTOR = Executors.newWorkStealingPool();
    private static final Scheduler BACKGROUND_SCHEDULER = Schedulers.from(BACKGROUND_EXECUTOR);
    
    private final ServerLevel level;
    private final int worldId;
    
    // ========================================================================
    // Phase 1: GPU Section Generator Infrastructure
    // ========================================================================
    
    /** VE 批次提交器 - 管理 Vertical Existence GPU 任务提交 */
    private final VETaskSubmitter veTaskSubmitter;
    
    /** 完成轮询器 - 每 tick 检查 GPU 任务完成状态 (已弃用，保留兼容) */
    private final CompletionPoller completionPoller;
    
    /** GPU 调度独立线程 - 处理 VE 提交和完成检测 */
    private final CrustSchedulerThread schedulerThread;
    
    public TheSectionSystem(ServerLevel level) {
        super();
        this.level = level;
        this.worldId = CrustWorldManager.getWorldId(level);
        
        // 初始化 GPU 组件
        this.veTaskSubmitter = new VETaskSubmitter(worldId);
        this.completionPoller = new CompletionPoller(worldId);
        
        // 初始化独立调度线程
        this.schedulerThread = new CrustSchedulerThread(worldId, veTaskSubmitter);
        
        // 初始化 GPU DensityIR (必须在绑定 VE 队列前完成)
        initGpuDensityIR();
        
        // 初始化 VE 阶段专用 DensityIRs (erosion, depth, lavaNoise, floodedness, initialDensity)
        initVEDensityIRs();
        
        // 绑定 VE 请求队列 (从 Native 获取共享内存地址)
        bindVEQueue();
        
        // 设置关联
        this.completionPoller.setVESubmitter(veTaskSubmitter);
        
        // 注册 VE 完成回调 - 当 VE 完成时触发 Section 分类
        this.completionPoller.setVECompletionCallback(this::onVECompleted);
        
        // 启动调度线程
        this.schedulerThread.start();
        
        LOGGER.info("[Crust] TheSectionSystem created for world {} (id={})", 
            level.dimension().identifier(), worldId);
    }
    
    /**
     * 初始化 GPU DensityIR
     * 
     * 从当前世界的 NoiseRouter 获取 finalDensity，序列化后传输到 Native 端
     * GPU 将编译此 IR 为 Shader 并常驻显存
     */
    private void initGpuDensityIR() {
        try {
            // 检查是否已初始化
            if (CrustWorld.isDensityIRInitialized(worldId)) {
                LOGGER.info("[Crust] DensityIR already initialized for world {}", worldId);
                return;
            }
            
            // 获取 RandomState 和 NoiseRouter
            RandomState randomState = level.getChunkSource().randomState();
            if (randomState == null) {
                LOGGER.warn("[Crust] RandomState not available, skipping IR init");
                return;
            }
            
            NoiseRouter router = randomState.router();
            DensityFunction finalDensity = router.finalDensity();
            
            // 序列化 finalDensity 为 IR 二进制格式
            DensityFunctionSerializer serializer = new DensityFunctionSerializer();
            byte[] irData = serializer.serialize(finalDensity);
            
            if (irData == null || irData.length == 0) {
                LOGGER.error("[Crust] Failed to serialize finalDensity");
                return;
            }
            
            // 传输到 Native 端
            if (CrustWorld.initDensityIR(worldId, irData)) {
                LOGGER.info("[Crust] GPU DensityIR initialized: {} bytes, {} nodes estimated", 
                    irData.length, irData.length / 48);
            } else {
                LOGGER.error("[Crust] Failed to init GPU DensityIR for world {}", worldId);
            }
            
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing GPU DensityIR: {}", e.getMessage(), e);
        }
    }
    
    /**
     * 初始化 VE 阶段所需的 DensityFunction IR
     * 
     * 序列化并传输以下 10 个 DensityFunction 到 Native 端：
     * 
     * 7 个 2D 噪声 (用于 Cache2DGrid):
     * 1. temperature - 温度
     * 2. vegetation (humidity) - 湿度
     * 3. continents (continentalness) - 大陆性
     * 4. erosion - 侵蚀
     * 5. ridges - 山脊
     * 6. shift_x - 偏移 X (从 temperature 的 ShiftedNoise 结构中提取)
     * 7. shift_z - 偏移 Z (从 temperature 的 ShiftedNoise 结构中提取)
     * 
     * 注: shift_x/z 在标准 Minecraft 中输出为 0 (SHIFT 噪声的 amplitudes 为 [0.0])，
     *     但数据包可以修改 worldgen/noise/shift.json 来提供非零偏移。
     * 
     * 3 个其他 IR:
     * 8. preliminarySurfaceLevel - 用于表面高度估算 (3D, 使用 FindTopSurface)
     * 9. lavaNoise - 熔岩噪声
     * 10. fluidLevelFloodednessNoise - 淹没度
     */
    private void initVEDensityIRs() {
        try {
            // 检查是否已初始化
            if (CrustWorld.isVEDensityIRInitialized(worldId)) {
                LOGGER.info("[Crust] VE DensityIRs already initialized for world {}", worldId);
                return;
            }
            
            // 获取 RandomState 和 NoiseRouter
            RandomState randomState = level.getChunkSource().randomState();
            if (randomState == null) {
                LOGGER.warn("[Crust] RandomState not available, skipping VE IR init");
                return;
            }
            
            NoiseRouter router = randomState.router();
            DensityFunctionSerializer serializer = new DensityFunctionSerializer();
            
            // ========== 7 个 2D 噪声 (用于 Cache2DGrid) ==========
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.TEMPERATURE, 
                                  router.temperature(), "temperature");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.HUMIDITY, 
                                  router.vegetation(), "humidity/vegetation");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.CONTINENTALNESS, 
                                  router.continents(), "continentalness");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.EROSION, 
                                  router.erosion(), "erosion");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.RIDGES, 
                                  router.ridges(), "ridges");
            
            // 正确提取 shift_x 和 shift_z (从 temperature 的 ShiftedNoise 结构中获取)
            DensityFunction shiftX = serializer.extractShiftX(router);
            DensityFunction shiftZ = serializer.extractShiftZ(router);
            if (shiftX != null) {
                serializeAndSendVEIR(serializer, CrustWorld.VEIRType.SHIFT_X, shiftX, "shift_x");
            } else {
                LOGGER.warn("[Crust] Could not extract shift_x from NoiseRouter, using zero");
                serializeAndSendVEIR(serializer, CrustWorld.VEIRType.SHIFT_X, 
                                      DensityFunctions.zero(), "shift_x (zero fallback)");
            }
            if (shiftZ != null) {
                serializeAndSendVEIR(serializer, CrustWorld.VEIRType.SHIFT_Z, shiftZ, "shift_z");
            } else {
                LOGGER.warn("[Crust] Could not extract shift_z from NoiseRouter, using zero");
                serializeAndSendVEIR(serializer, CrustWorld.VEIRType.SHIFT_Z, 
                                      DensityFunctions.zero(), "shift_z (zero fallback)");
            }
            
            // ========== 3 个其他 IR ==========
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.INITIAL_DENSITY, 
                                  router.preliminarySurfaceLevel(), "preliminarySurfaceLevel");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.LAVA_NOISE, 
                                  router.lavaNoise(), "lavaNoise");
            serializeAndSendVEIR(serializer, CrustWorld.VEIRType.FLOODEDNESS, 
                                  router.fluidLevelFloodednessNoise(), "floodedness");
            
            if (CrustWorld.isVEDensityIRInitialized(worldId)) {
                LOGGER.info("[Crust] All {} VE DensityIRs initialized for world {}", 
                    CrustWorld.VEIRType.COUNT, worldId);
            } else {
                LOGGER.warn("[Crust] Some VE DensityIRs failed to initialize");
            }
            
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing VE DensityIRs: {}", e.getMessage(), e);
        }
    }
    
    private void serializeAndSendVEIR(DensityFunctionSerializer serializer, 
                                       CrustWorld.VEIRType irType,
                                       DensityFunction function,
                                       String name) {
        try {
            byte[] irData = serializer.serialize(function);
            if (irData == null || irData.length == 0) {
                LOGGER.error("[Crust] Failed to serialize VE IR: {}", name);
                return;
            }
            
            if (CrustWorld.initVEDensityIR(worldId, irType, irData)) {
                LOGGER.debug("[Crust] VE IR [{}] initialized: {} bytes", name, irData.length);
            } else {
                LOGGER.error("[Crust] Failed to init VE IR: {}", name);
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Error serializing VE IR [{}]: {}", name, e.getMessage());
        }
    }
    
    /**
     * 绑定 VE 请求队列到共享内存
     */
    private void bindVEQueue() {
        long queueAddress = CrustWorld.getVEQueueAddress(worldId);
        long queueSize = CrustWorld.getVEQueueSize(worldId);
        
        if (queueAddress != 0 && queueSize > 0) {
            veTaskSubmitter.bindQueue(queueAddress, queueSize);
            LOGGER.info("[Crust] VE Queue bound: address=0x{}, size={}", 
                Long.toHexString(queueAddress), queueSize);
            
            // 启动 Native 后台处理线程
            if (CrustWorld.startVEProcessing(worldId)) {
                LOGGER.info("[Crust] VE Processing started for world {}", worldId);
            } else {
                LOGGER.warn("[Crust] Failed to start VE Processing for world {}", worldId);
            }
        } else {
            LOGGER.warn("[Crust] VE Queue not available for world {}", worldId);
        }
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
            LOGGER.error("[Crust] Error upgrading Section({},{},{}) to {}", 
                pos.x(), pos.y(), pos.z(), nextStatus, throwable);
        } else {
            LOGGER.error("[Crust] Error downgrading Section({},{},{}) from {}", 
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
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] Section({},{},{}) holder created with status {}", 
                pos.x(), pos.y(), pos.z(), status);
        }
    }
    
    @Override
    protected void onItemRemoval(ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder) {
        super.onItemRemoval(holder);
        
        SectionPos pos = holder.getKey();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] Section({},{},{}) holder removed", 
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
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] Section({},{},{}) upgraded to {}", 
                pos.x(), pos.y(), pos.z(), statusReached);
        }
    }
    
    @Override
    protected void onItemDowngrade(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> statusReached) {
        super.onItemDowngrade(holder, statusReached);
        
        SectionPos pos = holder.getKey();
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] Section({},{},{}) downgraded to {}", 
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
    
    // ========================================================================
    // Phase 1: GPU 任务管理
    // ========================================================================
    
    /**
     * 每 tick 调用 - 处理 GPU 任务完成结果
     * 
     * 新架构: VE 提交和完成检测已移至独立调度线程。
     * 此方法只需从调度线程的完成队列中读取结果并处理。
     * 
     * 优点:
     * - 不阻塞主线程
     * - Timeline Semaphore 批量检测更高效
     * - 主线程只做快速队列读取
     */
    public void tickGpuPolling() {
        // 从调度线程的完成队列读取结果
        // 使用新的 Timeline 方式，替代旧的遍历 Column 方式
        if (schedulerThread.isRunning()) {
            int processed = schedulerThread.drainCompletions(result -> {
                // 转换为 CompletionPoller.VECompletionResult 格式 (简化版)
                CompletionPoller.VECompletionResult oldResult = new CompletionPoller.VECompletionResult(
                    result.chunkX(), result.chunkZ(), result.surfaceSectionY()
                );
                onVECompleted(oldResult);
            });
            
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG && processed > 0) {
                LOGGER.debug("[Crust] tickGpuPolling: processed {} VE completions", processed);
            }
        } else {
            // 回退: 使用旧的轮询方式
            veTaskSubmitter.submitAllPending();
            completionPoller.pollVECompletions();
        }
    }
    
    /**
     * 提交 Chunk 到 VE 预计算队列
     * 
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     */
    public void queueChunkForVE(int chunkX, int chunkZ) {
        veTaskSubmitter.queueChunk(chunkX, chunkZ);
    }
    
    /**
     * 使用已有的 Column 指针提交 Chunk 到 VE 队列 (通过调度线程)
     */
    public void queueChunkForVE(int chunkX, int chunkZ, MemorySegment columnPtr) {
        if (schedulerThread.isRunning()) {
            schedulerThread.submitChunk(chunkX, chunkZ, columnPtr);
        } else {
            veTaskSubmitter.queueChunkWithColumn(chunkX, chunkZ, columnPtr);
        }
    }
    
    // ========================================================================
    // Phase 2: VE 完成后的 Section 分类
    // ========================================================================
    
    /** Section 任务分类器 */
    private final SectionTaskClassifier taskClassifier = new SectionTaskClassifier();
    
    /**
     * VE 完成回调 (单个 Chunk)
     * 
     * 当 GPU 完成单个 Chunk 的 VE 预计算后调用。
     * 使用 SectionTaskClassifier 对 Chunk 内所有 Section 进行分类，
     * 并将分类结果写入每个 Section 的 task_type_ 字段。
     * 
     * @param result VE 完成结果
     */
    private void onVECompleted(CompletionPoller.VECompletionResult result) {
        int chunkX = result.chunkX();
        int chunkZ = result.chunkZ();
        int surfaceSectionY = result.surfaceSectionY();
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] VE completed for ({},{}) surfaceY={}", 
                chunkX, chunkZ, surfaceSectionY);
        }
        
        // 获取 ChunkColumn 指针
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (columnPtr == null) {
            LOGGER.warn("[Crust] VE completed but Column not found for ({},{})", chunkX, chunkZ);
            return;
        }
        
        // 使用分类器对所有 Section 分类 (简化版 - 不使用 coarseMask)
        var tasks = taskClassifier.classifySections(
            chunkX, chunkZ, surfaceSectionY,
            sectionY -> hasStructureAtSection(chunkX, sectionY, chunkZ)
        );
        
        // 将分类结果写入每个 Section 的 task_type_ 字段
        int writtenCount = 0;
        for (var task : tasks) {
            if (writeSectionTaskType(columnPtr, task)) {
                writtenCount++;
            }
        }
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[Crust] Wrote taskType to {}/{} sections for chunk ({},{})", 
                writtenCount, tasks.size(), chunkX, chunkZ);
        }
    }
    
    /**
     * 将分类结果写入 Section 的 task_type_ 字段
     * 
     * @param columnPtr ChunkColumn 指针
     * @param task 分类后的任务
     * @return 是否成功写入
     */
    private boolean writeSectionTaskType(MemorySegment columnPtr, SectionTaskClassifier.SectionTask task) {
        try {
            // 通过 Column 获取 Section 指针
            MemorySegment sectionPtr = CrustNative.crust_getColumnSection(columnPtr, task.sectionY());
            if (sectionPtr == null || sectionPtr.address() == 0L) {
                // Section 不存在是正常情况 (如 SKY 区域)
                return false;
            }
            
            // 重新解释为可写内存
            sectionPtr = sectionPtr.reinterpret(CrustMemory.SECTION_HEADER_SIZE);
            
            // 将 TaskType 枚举转换为 byte 值
            byte taskTypeValue = task.getPackedTaskType();
            
            // 写入 task_type_ 字段 (偏移 0x1B)
            sectionPtr.set(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_TASK_TYPE, taskTypeValue);
            
            return true;
        } catch (Throwable e) {
            LOGGER.error("[Crust] Failed to write taskType for section ({},{},{}): {}", 
                task.sectionX(), task.sectionY(), task.sectionZ(), e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查指定 Section 是否有需要 Beardifier 的结构
     * 
     * 检查 StructureManager 中该 Section 区域内是否有：
     * 1. 影响地形的结构 (terrainAdaptation != NONE)
     * 2. 结构 BoundingBox 与该 Section 重叠
     * 
     * @param chunkX Chunk X
     * @param sectionY Section Y
     * @param chunkZ Chunk Z
     * @return 是否有需要 Beardifier 处理的结构
     */
    private boolean hasStructureAtSection(int chunkX, int sectionY, int chunkZ) {
        try {
            // 获取该 Chunk 的 StructureManager
            var structureManager = level.structureManager();
            if (structureManager == null) {
                return false;
            }
            
            // 获取 Chunk (需要已达到 STRUCTURE_REFERENCES 状态)
            var chunk = level.getChunk(chunkX, chunkZ);
            if (chunk == null) {
                return false;
            }
            
            // 计算 Section 的方块坐标边界
            int minBlockY = sectionY * 16;
            int maxBlockY = minBlockY + 15;
            int minBlockX = chunkX * 16;
            int maxBlockX = minBlockX + 15;
            int minBlockZ = chunkZ * 16;
            int maxBlockZ = minBlockZ + 15;
            
            // 检查所有影响地形的结构
            var structureStarts = structureManager.startsForStructure(
                new ChunkPos(chunkX, chunkZ),
                structure -> structure.terrainAdaptation() != TerrainAdjustment.NONE
            );
            
            for (var structureStart : structureStarts) {
                if (!structureStart.isValid()) continue;
                
                // 检查结构的每个 Piece 是否与该 Section 重叠
                for (var piece : structureStart.getPieces()) {
                    var box = piece.getBoundingBox();
                    
                    // 快速 AABB 重叠检测
                    if (box.maxX() < minBlockX || box.minX() > maxBlockX) continue;
                    if (box.maxZ() < minBlockZ || box.minZ() > maxBlockZ) continue;
                    if (box.maxY() < minBlockY || box.minY() > maxBlockY) continue;
                    
                    // 结构 Piece 与 Section 重叠
                    return true;
                }
            }
            
            return false;
        } catch (Throwable e) {
            // 结构检测失败不应阻塞生成
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.warn("[Crust] Structure detection failed for ({},{},{}): {}", 
                    chunkX, sectionY, chunkZ, e.getMessage());
            }
            return false;
        }
    }
    
    /**
     * 获取 VE 任务提交器（用于测试/调试）
     */
    public VETaskSubmitter getVETaskSubmitter() {
        return veTaskSubmitter;
    }
    
    /**
     * 获取完成轮询器（用于测试/调试）
     */
    public CompletionPoller getCompletionPoller() {
        return completionPoller;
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
        LOGGER.info("[Crust] TheSectionSystem shutting down for world {}", 
            level.dimension().identifier());
        
        // 先关闭调度线程
        schedulerThread.shutdown();
        
        // 清理 GPU 资源
        veTaskSubmitter.shutdown();
        completionPoller.shutdown();
        
        LOGGER.info("[Crust] TheSectionSystem shutdown complete");
    }
}
