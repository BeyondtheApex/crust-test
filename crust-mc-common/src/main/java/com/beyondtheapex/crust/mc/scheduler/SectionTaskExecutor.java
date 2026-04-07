package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import io.reactivex.rxjava3.core.Completable;
import io.reactivex.rxjava3.core.Observable;
import io.reactivex.rxjava3.disposables.Disposable;
import io.reactivex.rxjava3.schedulers.Schedulers;
import com.ishland.flowsched.scheduler.Cancellable;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.GenerationChunkHolder;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.server.level.WorldGenRegion;
import net.minecraft.util.StaticCache2D;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.status.ChunkPyramid;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.chunk.status.ChunkStep;
import net.minecraft.world.level.levelgen.Heightmap;
import net.minecraft.world.level.levelgen.blending.Blender;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.EnumSet;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.TimeUnit;

/**
 * Section 任务执行器
 * 
 * 设计原则：
 * 1. 每次执行时从 LevelChunkSection Mixin 获取指针（不缓存）
 * 2. 完成后更新 Column 的 sectionStatus_[256] 缓存
 * 3. 调用 VanillaGeneratorBridge 执行原版生成逻辑
 * 
 * Section 粒度适配：
 * - 某些阶段（STRUCTURE_STARTS）只在 Y=0 时执行一次
 * - 某些阶段（NOISE）可以真正按 Section 执行（待实现）
 * - 目前大多数阶段委托给原版 Chunk 级别 API
 */
@SuppressWarnings("preview")
public class SectionTaskExecutor {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(SectionTaskExecutor.class);

    
    // 每个世界维护一个 VanillaGeneratorBridge 缓存
    private static final Map<ServerLevel, VanillaGeneratorBridge> bridges = new ConcurrentHashMap<>();
    
    /**
     * 获取或创建 VanillaGeneratorBridge
     */
    private static VanillaGeneratorBridge getBridge(ServerLevel level) {
        return bridges.computeIfAbsent(level, VanillaGeneratorBridge::new);
    }
    
    /**
     * 执行生成任务
     */
    public static Completable execute(SectionGenContext context, 
                                       SectionGenerationStatus targetStatus,
                                       Cancellable cancellable) {
        
        // C2ME 风格：如果 chunk 的 status 已经 >= 目标，跳过生成
        ChunkAccess earlyCheck = context.getChunk();
        if (earlyCheck != null) {
            ChunkStatus vanillaTarget = targetStatus.getVanillaStatus();
            if (earlyCheck.getPersistedStatus().isOrAfter(vanillaTarget)) {
                return Completable.complete();
            }
        }
        
        // NOISE 是 GPU 异步 (包含 biomes+noise)
        // SURFACE, CARVERS, FEATURES, SPAWN 需要 Lock Token + WorldGenRegion, 也用异步 retry
        return switch (targetStatus.ordinal()) {
            case 3 -> executeNoiseAsync(context, cancellable);
            case 4 -> executeSurfaceAsync(context, cancellable)
                    .doOnComplete(() -> completeStatus(context, targetStatus));
            case 5 -> executeCarversAsync(context, cancellable)
                    .doOnComplete(() -> completeStatus(context, targetStatus));
            case 6 -> executeFeaturesAsync(context, cancellable)
                    .doOnComplete(() -> completeStatus(context, targetStatus));
            case 8 -> executeLightAsync(context, cancellable);
            case 9 -> executeSpawnAsync(context, cancellable)
                    .doOnComplete(() -> completeStatus(context, targetStatus));
            default -> Completable.fromAction(() -> {
                if (cancellable.isCancelled()) return;
                
                switch (targetStatus.ordinal()) {
                    case 0 -> executeEmpty(context);
                    case 1 -> executeStructureStarts(context);
                    case 2 -> executeStructureReferences(context);
                    case 7 -> executeInitializeLight(context);
                    case 10 -> executeFull(context);
                    default -> LOGGER.warn("[Crust] Unknown status ordinal: {}", targetStatus.ordinal());
                }
                
                // 更新 Column 的 sectionStatus_[256] 缓存
                updateStatusCache(context, targetStatus.ordinal());
                
                // 更新 Section 对象内的状态字段（如果有指针）
                MemorySegment sectionPtr = context.getSectionPointer();
                if (sectionPtr != null) {
                    sectionPtr.set(ValueLayout.JAVA_BYTE, 
                        CrustMemory.SECTION_OFFSET_GENERATION_STATUS, 
                        (byte) targetStatus.ordinal());
                }
                
                // 更新 Java 侧的状态
                SectionState currentState = context.currentState();
                context.updateState(currentState.withStatus(targetStatus));
            });
        };
    }
    
    /**
     * 更新 Column 的 sectionStatus_[256] 缓存 (Chunk 粒度: 更新所有 Y)
     */
    private static void updateStatusCache(SectionGenContext context, int status) {
        MemorySegment columnPtr = context.getColumnPointer();
        if (columnPtr == null) return;
        
        ServerLevel level = context.level();
        int minY = level.getMinSectionY();
        int count = level.getSectionsCount();
        long baseOffset = CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS() + 128;
        for (int i = 0; i < count; i++) {
            columnPtr.set(ValueLayout.JAVA_BYTE, baseOffset + minY + i, (byte) status);
        }
    }

    /**
     * 异步阶段完成后统一的状态更新逻辑。
     * 更新 Column sectionStatus cache + Section 内存字段 + Java SectionState。
     */
    private static void completeStatus(SectionGenContext context, SectionGenerationStatus targetStatus) {
        updateStatusCache(context, targetStatus.ordinal());
        MemorySegment sectionPtr = context.getSectionPointer();
        if (sectionPtr != null) {
            sectionPtr.set(ValueLayout.JAVA_BYTE,
                    CrustMemory.SECTION_OFFSET_GENERATION_STATUS,
                    (byte) targetStatus.ordinal());
        }
        context.updateState(context.currentState().withStatus(targetStatus));
    }
    
    // ========================================================================
    // 各阶段执行逻辑
    // ========================================================================
    
    private static void executeEmpty(SectionGenContext context) {
        // EMPTY: 无操作，只是初始化
    }
    
    private static void executeStructureStarts(SectionGenContext context) {
        // STRUCTURE_STARTS: 生成结构起始点 (Chunk 级别操作)
        var pos = context.pos();
        
        ChunkAccess chunk = context.getChunk();
        if (chunk == null) {
            LOGGER.warn("[Crust] No ChunkAccess for STRUCTURE_STARTS at ({},{})", 
                pos.x(), pos.z());
            return;
        }
        
        VanillaGeneratorBridge bridge = getBridge(context.level());
        bridge.createStructures(chunk);
    }
    
    private static void executeStructureReferences(SectionGenContext context) {
        // STRUCTURE_REFERENCES: 建立结构引用 (Chunk 级别操作)
        var pos = context.pos();

        ChunkAccess chunk = context.getChunk();
        if (chunk == null) {
            LOGGER.warn("[Crust] No ChunkAccess for STRUCTURE_REFERENCES at ({},{})",
                    pos.x(), pos.z());
            return;
        }

        VanillaGeneratorBridge bridge = getBridge(context.level());
        ChunkStep step = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.STRUCTURE_REFERENCES);
        WorldGenRegion region = createWorldGenRegion(context, step);
        bridge.createReferences(chunk, region);
    }
    
    
    // ========================================================================
    // GPU Noise — 异步事件驱动 (包含 biomes + noise)
    // ========================================================================

    /**
     * 异步 GPU Noise 生成。
     *
     * 流程:
     *   1. submitGpuNoise → gpuAcquire + 入队 + 注册 CompletableFuture
     *   2. CompletionReaderThread 排空 CompletionRing → complete Future
     *   3. Future.whenComplete 更新状态 → FlowSched 自动推进下一阶段
     */
    private static Completable executeNoiseAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();

        TheSectionSystem system = context.sectionSystem();
        GpuRingWriter ringWriter = system.getRingWriter();

        if (!ringWriter.isBound()) {
            return executeNoiseFallbackAsync(context, cancellable);
        }

        return Completable.defer(() -> {
            if (cancellable.isCancelled()) {
                return Completable.complete();
            }

            // --- 计算入队参数 ---
            int cx = pos.x(), cz = pos.z();
            MemorySegment colPtr = context.getColumnPointer();
            long columnAddr = (colPtr != null) ? colPtr.address() : 0;
            if (columnAddr == 0) {
                LOGGER.warn("[Crust] Column pointer null for NOISE at ({},{}), falling back to vanilla",
                        cx, cz);
                return executeNoiseFallbackAsync(context, cancellable);
            }

            return Completable.create(emitter -> {

            int sectionMask = computeSectionMask(context);
            int beardifierMask = computeBeardifierMask(context);
            int playerDistance = computePlayerDistance(context);
            int unlockValue = computeUnlockValue(context);

            // --- 提交 GPU 请求, 获取 CompletableFuture ---
            CompletableFuture<Void> gpuFuture = system.submitGpuNoise(
                    cx, cz, columnAddr,
                    sectionMask, beardifierMask, playerDistance, unlockValue);

            // --- GPU 完成时更新状态 ---
            gpuFuture.whenComplete((result, ex) -> {
                if (cancellable.isCancelled()) {
                    emitter.onComplete();
                    return;
                }
                if (ex != null) {
                    emitter.onError(ex);
                    return;
                }
                updateStatusCache(context, SectionGenerationStatus.NOISE.ordinal());
                MemorySegment sectionPtr = context.getSectionPointer();
                if (sectionPtr != null) {
                    sectionPtr.set(ValueLayout.JAVA_BYTE,
                            CrustMemory.SECTION_OFFSET_GENERATION_STATUS,
                            (byte) SectionGenerationStatus.NOISE.ordinal());
                }
                context.updateState(context.currentState()
                        .withStatus(SectionGenerationStatus.NOISE));
                system.onNoiseComplete(cx, cz);
                emitter.onComplete();
            });
        });
        });
    }

    /** 原版同步 Noise 回退 (GPU 不可用时) → 改为异步 Completable */
    private static Completable executeNoiseFallbackAsync(SectionGenContext context, Cancellable cancellable) {
        var pos = context.pos();

        return Completable.defer(() -> {
            if (cancellable.isCancelled()) return Completable.complete();

            ChunkAccess chunk = context.getChunk();
            if (chunk == null) return Completable.complete();

            VanillaGeneratorBridge bridge = getBridge(context.level());

            // BIOMES+NOISE 合并: fallback 需要顺序运行 biomes → noise
            // 使用 BIOMES ChunkStep 创建 WorldGenRegion:
            //   - vanilla 以 BIOMES 状态 dispatch 进来，VanillaChunkCache key 是 BIOMES
            //   - BIOMES region 覆盖 r=8 STRUCTURE_STARTS，足够 Beardifier 使用
            //   - 距离 0 = STRUCTURE_REFERENCES, 距离 1-8 = STRUCTURE_STARTS
            ChunkStep biomesStep = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.BIOMES);
            WorldGenRegion region = createWorldGenRegion(context, biomesStep);

            // 先 biomes 再 noise (均使用同一个 region)
            return Completable.fromCompletionStage(
                    bridge.createBiomes(chunk, region)
            ).andThen(Completable.fromCompletionStage(
                    bridge.fillFromNoise(chunk, region)
            ));
        });
    }

    // --- 入队参数计算 ---

    /** 计算 sectionMask: 需要 GPU 噪声填充的 section 位掩码 */
    private static int computeSectionMask(SectionGenContext context) {
        // 默认所有 section 都需要噪声 (24 sections for -64~320)
        // TODO: 可以通过检查每个 section 是否已有数据来优化
        return 0x00FFFFFF; // 低 24 位
    }

    /** 计算 beardifierMask: 受结构影响的 section 位掩码 */
    private static int computeBeardifierMask(SectionGenContext context) {
        // TODO: 从 StructureStart 数据计算哪些 section 受影响
        // 暂时返回 0 (无 beardifier)
        return 0;
    }

    /** 计算玩家距离 (曼哈顿, 以 chunk 为单位) */
    private static int computePlayerDistance(SectionGenContext context) {
        SectionPos pos = context.pos();
        ServerLevel level = context.level();
        int minDist = Integer.MAX_VALUE;
        for (ServerPlayer player : level.players()) {
            int dx = Math.abs(player.chunkPosition().x - pos.x());
            int dz = Math.abs(player.chunkPosition().z - pos.z());
            minDist = Math.min(minDist, dx + dz);
        }
        return Math.min(minDist, 0xFFFF); // uint16 范围
    }

    /** 计算解锁价值: 有多少 r=1 邻居在等待本 chunk 的 NOISE 完成 */
    private static int computeUnlockValue(SectionGenContext context) {
        SectionPos pos = context.pos();
        int waiting = 0;
        for (int dx = -1; dx <= 1; dx++) {
            for (int dz = -1; dz <= 1; dz++) {
                if (dx == 0 && dz == 0) continue;
                int nStatus = context.getNeighborStatus(SectionPos.of(pos.x() + dx, 0, pos.z() + dz));
                // 如果邻居已完成 STRUCTURE_REFERENCES 但未到 NOISE, 说明在等我们
                if (nStatus >= SectionGenerationStatus.STRUCTURE_REFERENCES.ordinal()
                        && nStatus < SectionGenerationStatus.NOISE.ordinal()) {
                    waiting++;
                }
            }
        }
        return Math.min(waiting, 0xFFFF);
    }
    
    // ========================================================================
    // 通知驱动锁获取 (替代 Observable.interval 轮询)
    // ========================================================================

    /**
     * 尝试获取锁并执行工作。失败时注册到 LockManager per-key 等待队列。
     *
     * <p>流程:
     * <ol>
     *   <li>tryAcquireOrWait → 成功 → 执行 work → 释放锁 → emitter.onComplete()</li>
     *   <li>失败 → 已自动注册到阻塞 key 的等待队列 → 锁释放时自动重试</li>
     * </ol>
     *
     * @param lockMgr 锁管理器
     * @param cx chunk X
     * @param cz chunk Z
     * @param radius 锁半径 (0=自身, 1=3×3)
     * @param cancellable 取消信号
     * @param emitter RxJava emitter
     * @param work 持锁期间执行的工作
     */
    private static void tryOrEnqueueLock(
            LockManager lockMgr, int cx, int cz, int radius,
            Cancellable cancellable, io.reactivex.rxjava3.core.CompletableEmitter emitter,
            Runnable work) {
        
        if (cancellable.isCancelled()) {
            emitter.onComplete();
            return;
        }
        
        if (lockMgr.tryAcquireOrWait(cx, cz, radius, LockManager.LockUsage.WORLDGEN,
                () -> tryOrEnqueueLock(lockMgr, cx, cz, radius, cancellable, emitter, work))) {
            try {
                work.run();
            } finally {
                lockMgr.releaseLocks(cx, cz, radius, LockManager.LockUsage.WORLDGEN);
            }
            emitter.onComplete();
        }
        // else: callback 已注册, 锁释放时自动重试
    }

    // ========================================================================
    // SURFACE — Lock radius=0 (完全并行)
    // ========================================================================

    /**
     * 异步 SURFACE 生成 (通知驱动 Lock Token)。
     *
     * blockStateWriteRadius=0 → 只锁中心 chunk (1 个锁) → 完全并行。
     * 锁竞争时注册到 LockManager 的等待队列, 释放锁时自动唤醒 (无轮询)。
     */
    private static Completable executeSurfaceAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();

        int cx = pos.x(), cz = pos.z();
        TheSectionSystem system = context.sectionSystem();
        LockManager lockMgr = system.getLockManager();

        return Completable.create(emitter -> {
            tryOrEnqueueLock(lockMgr, cx, cz, 0, cancellable, emitter, () -> {
                ChunkAccess chunk = context.getChunk();
                if (chunk == null) {
                    LOGGER.warn("[Crust] No ChunkAccess for SURFACE at ({},{})", cx, cz);
                    return;
                }
                VanillaGeneratorBridge bridge = getBridge(context.level());
                ChunkStep step = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.SURFACE);
                WorldGenRegion region = createWorldGenRegion(context, step);
                bridge.buildSurface(chunk, region);
            });
        });
    }

    // ========================================================================
    // CARVERS — Lock radius=0 (完全并行)
    // ========================================================================

    /**
     * 异步 CARVERS 生成 (通知驱动 Lock Token)。
     *
     * blockStateWriteRadius=0 → 只锁中心 chunk → 完全并行。
     */
    private static Completable executeCarversAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();

        int cx = pos.x(), cz = pos.z();
        TheSectionSystem system = context.sectionSystem();
        LockManager lockMgr = system.getLockManager();

        return Completable.create(emitter -> {
            tryOrEnqueueLock(lockMgr, cx, cz, 0, cancellable, emitter, () -> {
                ChunkAccess chunk = context.getChunk();
                if (chunk == null) {
                    LOGGER.warn("[Crust] No ChunkAccess for CARVERS at ({},{})", cx, cz);
                    return;
                }
                VanillaGeneratorBridge bridge = getBridge(context.level());
                ChunkStep step = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.CARVERS);
                WorldGenRegion region = createWorldGenRegion(context, step);
                bridge.applyCarvers(chunk, region);
            });
        });
    }

    // ========================================================================
    // FEATURES — Lock radius=1 (3×3, 非相邻可并行)
    // ========================================================================

    /**
     * 异步 FEATURES 生成 (通知驱动 Lock Token)。
     *
     * blockStateWriteRadius=1 → 9 个锁 (3×3 区域)。
     * 相邻 chunk 不能同时生成 features, 但间隔 2+ 的可以并行。
     * 额外步骤: Heightmap.primeHeightmaps + Blender.generateBorderTicks
     */
    private static Completable executeFeaturesAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();

        int cx = pos.x(), cz = pos.z();
        TheSectionSystem system = context.sectionSystem();
        LockManager lockMgr = system.getLockManager();

        return Completable.create(emitter -> {
            tryOrEnqueueLock(lockMgr, cx, cz, 1, cancellable, emitter, () -> {
                ChunkAccess chunk = context.getChunk();
                if (chunk == null) {
                    LOGGER.warn("[Crust] No ChunkAccess for FEATURES at ({},{})", cx, cz);
                    return;
                }
                // 原版 FEATURES 前先 prime heightmaps
                Heightmap.primeHeightmaps(chunk, EnumSet.of(
                        Heightmap.Types.OCEAN_FLOOR,
                        Heightmap.Types.WORLD_SURFACE,
                        Heightmap.Types.MOTION_BLOCKING,
                        Heightmap.Types.MOTION_BLOCKING_NO_LEAVES
                ));

                VanillaGeneratorBridge bridge = getBridge(context.level());
                ChunkStep step = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.FEATURES);
                WorldGenRegion region = createWorldGenRegion(context, step);
                bridge.applyBiomeDecoration(chunk, region);
            });
        });
    }

    // ========================================================================
    // SPAWN — 需要 WorldGenRegion, 无锁 (只读)
    // ========================================================================

    private static Completable executeSpawnAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();

        return Completable.fromAction(() -> {
            if (cancellable.isCancelled()) return;

            ChunkStep step = ChunkPyramid.GENERATION_PYRAMID.getStepTo(ChunkStatus.SPAWN);
            WorldGenRegion region = createWorldGenRegion(context, step);
            VanillaGeneratorBridge bridge = getBridge(context.level());
            bridge.spawnOriginalMobs(region);
        });
    }
    
    private static void executeInitializeLight(SectionGenContext context) {
        // INITIALIZE_LIGHT: 初始化光照 (Chunk 粒度: 处理所有 Y sections)
        var pos = context.pos();
        ServerLevel level = context.level();

        // vanilla 在此阶段设置 ProtoChunk.lightEngine —— FEATURES 需要它
        ChunkAccess chunk = context.getChunk();
        if (chunk instanceof ProtoChunk proto) {
            var lightEngine = level.getChunkSource().getLightEngine();
            chunk.initializeLightSources();
            proto.setLightEngine(lightEngine);
        }
        
        // Chunk 粒度: 遍历所有 section 设置 FLAG_LIGHT_INITIALIZED
        TheSectionSystem system = context.sectionSystem();
        int minY = level.getMinSectionY();
        int count = level.getSectionsCount();
        for (int i = 0; i < count; i++) {
            int y = minY + i;
            LevelChunkSection section = system.getSection(SectionPos.of(pos.x(), y, pos.z()));
            if (section instanceof ICrustSection cs) {
                MemorySegment sectionPtr = cs.ba_crust$getDirectPointer();
                if (sectionPtr != null && sectionPtr.address() != 0L) {
                    byte currentFlags = sectionPtr.get(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_FLAGS);
                    sectionPtr.set(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_FLAGS, 
                        (byte) (currentFlags | CrustMemory.FLAG_LIGHT_INITIALIZED));
                }
            }
        }
    }
    
    // ========================================================================
    // Native Light — 异步事件驱动
    // ========================================================================

    /** 光照完成轮询间隔 (微秒) */
    private static final long LIGHT_POLL_INTERVAL_US = 1000;

    /**
     * 异步光照计算。
     *
     * crust_lightChunkBatch() 本身是同步的 (BFS 在 native 线程完成后返回)。
     * 异步性来自依赖等待: 需要 3x3 邻居都到 INIT_LIGHT 才能提交。
     *
     * 流程:
     *   1. 通知 LightBatchScheduler 本 chunk 的 INIT_LIGHT 完成
     *   2. 检查 3x3 邻居, 就绪则加入 readyQueue
     *   3. flush() 同步执行 native 光照
     *   4. 返回时即完成
     *
     * 如果邻居尚未就绪, 需要等待。利用轮询重试:
     * 每次 interval 重新调用 onInitLightComplete + flush, 直到本 chunk 被处理。
     */
    private static Completable executeLightAsync(SectionGenContext context, Cancellable cancellable) {
        SectionPos pos = context.pos();
        TheSectionSystem system = context.sectionSystem();
        int cx = pos.x(), cz = pos.z();

        return Completable.create(emitter -> {
            if (cancellable.isCancelled()) {
                emitter.onComplete();
                return;
            }

            // 先尝试同步完成 (邻居全就绪时零延迟)
            system.onInitLightComplete(cx, cz);
            int flushed = system.getLightScheduler().flush();
            if (flushed > 0) {
                // flush 是同步的, 完成后直接更新状态
                completeLight(context);
                emitter.onComplete();
                return;
            }

            // 邻居未全就绪, 进入轮询等待
            Disposable d = Observable.interval(LIGHT_POLL_INTERVAL_US, TimeUnit.MICROSECONDS,
                            Schedulers.from(ChunkSystemExecutors.consolidatingBackgroundExecutor))
                    .subscribe(tick -> {
                        if (cancellable.isCancelled()) {
                            emitter.onComplete();
                            return;
                        }

                        // 重新检查邻居并刷新
                        system.onInitLightComplete(cx, cz);
                        int n = system.getLightScheduler().flush();
                        if (n > 0) {
                            completeLight(context);
                            emitter.onComplete();
                        }
                    }, emitter::onError);

            emitter.setCancellable(d::dispose);
        });
    }

    private static void completeLight(SectionGenContext context) {
        updateStatusCache(context, SectionGenerationStatus.LIGHT.ordinal());
        MemorySegment sectionPtr = context.getSectionPointer();
        if (sectionPtr != null) {
            sectionPtr.set(ValueLayout.JAVA_BYTE,
                    CrustMemory.SECTION_OFFSET_GENERATION_STATUS,
                    (byte) SectionGenerationStatus.LIGHT.ordinal());
        }
        context.updateState(context.currentState()
                .withStatus(SectionGenerationStatus.LIGHT));
    }
    
    // ========================================================================
    // WorldGenRegion 创建 (借鉴 vanilla ChunkGenerationTask)
    // ========================================================================

    /**
     * 从 vanilla ChunkMap 获取 GenerationChunkHolder, 构建 StaticCache2D,
     * 创建 WorldGenRegion。
     *
     * 原理: 优先使用 VanillaChunkCache 中 applyStep 传入的 StaticCache2D（vanilla 已验证邻居可用），
     * 回退到从 visibleChunkMap 查 ChunkHolder。
     */
    private static WorldGenRegion createWorldGenRegion(SectionGenContext context, ChunkStep step) {
        SectionPos pos = context.pos();
        ServerLevel level = context.level();
        int cx = pos.x(), cz = pos.z();

        // 优先从 VanillaChunkCache 获取 vanilla 传入的 cache（最可靠）
        VanillaChunkCache.CacheEntry cacheEntry =
                VanillaChunkCache.get(cx, cz, step.targetStatus());
        if (cacheEntry != null && cacheEntry.cache() != null) {
            ChunkAccess center = context.getChunk();
            return new WorldGenRegion(level, cacheEntry.cache(), step, center);
        }

        // 回退：手动构建 cache
        int radius = step.directDependencies().size() - 1;
        StaticCache2D<GenerationChunkHolder> cache = StaticCache2D.create(
                cx, cz, Math.max(radius, 0),
                (x, z) -> {
                    ChunkHolder holder = level.getChunkSource().chunkMap
                            .getVisibleChunkIfPresent(ChunkPos.asLong(x, z));
                    if (holder == null) {
                        throw new IllegalStateException(
                                "[Crust] Missing ChunkHolder at (" + x + "," + z
                                        + ") for " + step.targetStatus().getName()
                                        + " centered at (" + cx + "," + cz + ")");
                    }
                    return holder;
                }
        );

        ChunkAccess center = context.getChunk();
        return new WorldGenRegion(level, cache, step, center);
    }
    
    private static void executeFull(SectionGenContext context) {
        // FULL: 完成生成
        var pos = context.pos();
        
        // Section 级别：无特殊操作
        // Chunk 级别的 FULL 转换在其他地方处理（ProtoChunk → LevelChunk）
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 清理世界的 Bridge 缓存
     * 在世界卸载时调用
     */
    public static void cleanupWorld(ServerLevel level) {
        bridges.remove(level);
    }
}
