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
import net.minecraft.server.level.ChunkHolder;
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
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.biome.MultiNoiseBiomeSource;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.core.Holder;
import net.minecraft.core.registries.Registries;
import net.minecraft.core.Registry;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;

import io.reactivex.rxjava3.core.Observable;
import io.reactivex.rxjava3.disposables.Disposable;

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
 */
@SuppressWarnings("preview")
public class TheSectionSystem extends StatusAdvancingScheduler<SectionPos, SectionState, SectionGenContext, SectionHolder>
        implements IColumnProvider {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(TheSectionSystem.class);


    private static final Executor BACKGROUND_EXECUTOR = ChunkSystemExecutors.consolidatingBackgroundExecutor;
    private static final Scheduler BACKGROUND_SCHEDULER = Schedulers.from(BACKGROUND_EXECUTOR);
    
    private final ServerLevel level;
    private final int worldId;

    // === 调度器组件 ===
    private final BucketPriorityQueue gpuQueue = new BucketPriorityQueue();
    private final GpuRingWriter ringWriter = new GpuRingWriter();
    private final AtomicInteger downstreamWaiting = new AtomicInteger();
    private final AdaptiveBatchScheduler batchScheduler;
    private final LightBatchScheduler lightScheduler;
    private final LockManager lockManager = new LockManager();

    // === GPU 集中轮询器 (1 poller 替代 N 个 per-request poller) ===
    private static final long GPU_POLL_INTERVAL_MS = 1; // 1ms (原 500µs per-request)
    private final ConcurrentHashMap<Long, GpuPendingEntry> gpuPendingEntries = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<Long, Integer> gpuWriteIndices = new ConcurrentHashMap<>();
    private volatile Disposable gpuPollerDisposable;

    /**
     * GPU 待完成条目: 注册后由集中轮询器扫描 ring buffer,
     * COMPLETE 时调用 onComplete, ERROR 时调用 onError。
     */
    public record GpuPendingEntry(
        int cx, int cz,
        com.ishland.flowsched.scheduler.Cancellable cancellable,
        Runnable onComplete,
        Consumer<Throwable> onError
    ) {}
    
    public TheSectionSystem(ServerLevel level) {
        super(SpeedyObjectFactory.INSTANCE);
        this.level = level;
        this.worldId = CrustWorldManager.getWorldId(level);
        
        // 初始化调度器组件
        this.batchScheduler = new AdaptiveBatchScheduler(gpuQueue, ringWriter, downstreamWaiting);
        this.batchScheduler.setWriteCallback((entry, writeIdx) ->
                gpuWriteIndices.put(ChunkPos.asLong(entry.chunkX(), entry.chunkZ()), writeIdx));
        this.lightScheduler = new LightBatchScheduler(worldId);
        
        // 设置世界种子 + Aquifer/OreVein 种子
        initSeeds();
        
        // 初始化 Block IDs (BlockState 注册表 → Native) — 必须在 IR 前，WorldGenerator 初始化时需要
        initBlockIds();
        
        // 初始化 Biome 搜索树 — 必须在 IR 前，WorldGenerator 初始化时需要
        initBiomeSearchTree();
        
        // 初始化 GPU DensityIR
        initGpuDensityIR();
        
        // 初始化 VE 阶段专用 DensityIRs (最后一个 IR 触发 WorldGenerator 初始化)
        initVEDensityIRs();
        
        // 启动 GPU 生成管线: Scheduler → GpuGenService → RingBuffer
        initGpuPipeline();
        
        LOGGER.info("[Crust] TheSectionSystem created for world {} (id={})", 
            level.dimension().identifier(), worldId);
    }
    
    /**
     * 初始化世界种子 + Aquifer/OreVein PositionalRandomFactory 种子
     *
     * <p>从 RandomState 中提取：
     * <ul>
     *   <li>worldSeed — 世界种子</li>
     *   <li>aquiferRandom — Aquifer 的 PositionalRandomFactory (seedLo/seedHi)</li>
     *   <li>oreRandom — OreVein 的 PositionalRandomFactory (seedLo/seedHi)</li>
     * </ul>
     * 通过反射访问私有字段，将 128-bit 种子拆分为 4 个 uint32 传递到 Native 端。</p>
     */
    private void initSeeds() {
        try {
            // 1. 世界种子
            long worldSeed = level.getSeed();
            CrustNative.crust_setWorldSeed(worldId, worldSeed);
            LOGGER.info("[Crust] World seed set: {} for world {}", worldSeed, worldId);

            // 2. Aquifer / OreVein PositionalRandomFactory 种子
            RandomState randomState = level.getChunkSource().randomState();
            if (randomState == null) {
                LOGGER.warn("[Crust] RandomState not available, skipping aquifer/ore seed init");
                return;
            }

            // 反射获取 aquiferRandom 字段
            long[] aquiferSeeds = extractPositionalRandomSeeds(randomState, "aquiferRandom");
            if (aquiferSeeds != null) {
                CrustNative.crust_setAquiferSeeds(worldId,
                        (int)(aquiferSeeds[0]),        // loX: seedLo lower 32
                        (int)(aquiferSeeds[0] >>> 32),  // loY: seedLo upper 32
                        (int)(aquiferSeeds[1]),        // hiX: seedHi lower 32
                        (int)(aquiferSeeds[1] >>> 32)); // hiY: seedHi upper 32
                LOGGER.info("[Crust] Aquifer seeds set for world {}", worldId);
            }

            // 反射获取 oreRandom 字段
            long[] oreSeeds = extractPositionalRandomSeeds(randomState, "oreRandom");
            if (oreSeeds != null) {
                CrustNative.crust_setOreVeinSeeds(worldId,
                        (int)(oreSeeds[0]),
                        (int)(oreSeeds[0] >>> 32),
                        (int)(oreSeeds[1]),
                        (int)(oreSeeds[1] >>> 32));
                LOGGER.info("[Crust] OreVein seeds set for world {}", worldId);
            }

        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing seeds: {}", e.getMessage(), e);
        }
    }

    /**
     * 通过反射从 RandomState 中提取 PositionalRandomFactory 的 seedLo/seedHi
     *
     * @param randomState RandomState 实例
     * @param fieldName 字段名 ("aquiferRandom" 或 "oreRandom")
     * @return [seedLo, seedHi]，失败返回 null
     */
    private static long[] extractPositionalRandomSeeds(RandomState randomState, String fieldName) {
        try {
            // 获取 RandomState.aquiferRandom / oreRandom 字段
            java.lang.reflect.Field randomField = RandomState.class.getDeclaredField(fieldName);
            randomField.setAccessible(true);
            Object positionalFactory = randomField.get(randomState);

            // 获取 XoroshiroPositionalRandomFactory.seedLo / seedHi
            Class<?> factoryClass = positionalFactory.getClass();
            java.lang.reflect.Field seedLoField = factoryClass.getDeclaredField("seedLo");
            java.lang.reflect.Field seedHiField = factoryClass.getDeclaredField("seedHi");
            seedLoField.setAccessible(true);
            seedHiField.setAccessible(true);

            long seedLo = seedLoField.getLong(positionalFactory);
            long seedHi = seedHiField.getLong(positionalFactory);

            return new long[]{seedLo, seedHi};
        } catch (Exception e) {
            LOGGER.warn("[Crust] Failed to extract {} seeds: {}", fieldName, e.getMessage());
            return null;
        }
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
            if (CrustWorld.isIRInitialized(worldId, CrustWorld.IRType.FINAL_DENSITY)) {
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
            if (CrustWorld.initIR(worldId, CrustWorld.IRType.FINAL_DENSITY, irData)) {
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
            if (CrustWorld.isAllCoreIRInitialized(worldId)) {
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
            serializeAndSendIR(serializer, CrustWorld.IRType.TEMPERATURE, 
                                  router.temperature(), "temperature");
            serializeAndSendIR(serializer, CrustWorld.IRType.HUMIDITY, 
                                  router.vegetation(), "humidity/vegetation");
            serializeAndSendIR(serializer, CrustWorld.IRType.CONTINENTALNESS, 
                                  router.continents(), "continentalness");
            serializeAndSendIR(serializer, CrustWorld.IRType.EROSION, 
                                  router.erosion(), "erosion");
            serializeAndSendIR(serializer, CrustWorld.IRType.RIDGES, 
                                  router.ridges(), "ridges");
            
            // 正确提取 shift_x 和 shift_z (从 temperature 的 ShiftedNoise 结构中获取)
            DensityFunction shiftX = serializer.extractShiftX(router);
            DensityFunction shiftZ = serializer.extractShiftZ(router);
            if (shiftX != null) {
                serializeAndSendIR(serializer, CrustWorld.IRType.SHIFT_X, shiftX, "shift_x");
            } else {
                LOGGER.warn("[Crust] Could not extract shift_x from NoiseRouter, using zero");
                serializeAndSendIR(serializer, CrustWorld.IRType.SHIFT_X, 
                                      DensityFunctions.zero(), "shift_x (zero fallback)");
            }
            if (shiftZ != null) {
                serializeAndSendIR(serializer, CrustWorld.IRType.SHIFT_Z, shiftZ, "shift_z");
            } else {
                LOGGER.warn("[Crust] Could not extract shift_z from NoiseRouter, using zero");
                serializeAndSendIR(serializer, CrustWorld.IRType.SHIFT_Z, 
                                      DensityFunctions.zero(), "shift_z (zero fallback)");
            }
            
            // ========== 3 个其他 IR ==========
            serializeAndSendIR(serializer, CrustWorld.IRType.PRELIMINARY_SURFACE_LEVEL, 
                                  router.preliminarySurfaceLevel(), "preliminarySurfaceLevel");
            serializeAndSendIR(serializer, CrustWorld.IRType.LAVA_NOISE, 
                                  router.lavaNoise(), "lavaNoise");
            serializeAndSendIR(serializer, CrustWorld.IRType.FLOODEDNESS, 
                                  router.fluidLevelFloodednessNoise(), "floodedness");
            
            // ========== 5 个可选 Aquifer/OreVein IR ==========
            // Aquifer: barrierNoise(10), fluidLevelSpreadNoise(11)
            serializeAndSendIR(serializer, CrustWorld.IRType.BARRIER_NOISE,
                                  router.barrierNoise(), "barrierNoise");
            serializeAndSendIR(serializer, CrustWorld.IRType.FLUID_SPREAD,
                                  router.fluidLevelSpreadNoise(), "fluidLevelSpreadNoise");
            // OreVein: veinToggle(12), veinRidged(13), veinGap(14)
            serializeAndSendIR(serializer, CrustWorld.IRType.VEIN_TOGGLE,
                                  router.veinToggle(), "veinToggle");
            serializeAndSendIR(serializer, CrustWorld.IRType.VEIN_RIDGED,
                                  router.veinRidged(), "veinRidged");
            serializeAndSendIR(serializer, CrustWorld.IRType.VEIN_GAP,
                                  router.veinGap(), "veinGap");
            
            // ========== Depth IR (16) ==========
            serializeAndSendIR(serializer, CrustWorld.IRType.DEPTH,
                                  router.depth(), "depth");
            
            if (CrustWorld.isAllCoreIRInitialized(worldId)) {
                LOGGER.info("[Crust] All {} core IRs initialized for world {}", 
                    CrustWorld.IRType.COUNT_CORE, worldId);
            } else {
                LOGGER.warn("[Crust] Some VE DensityIRs failed to initialize");
            }
            
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing VE DensityIRs: {}", e.getMessage(), e);
        }
    }
    
    private void serializeAndSendIR(DensityFunctionSerializer serializer, 
                                       CrustWorld.IRType irType,
                                       DensityFunction function,
                                       String name) {
        try {
            byte[] irData = serializer.serialize(function);
            if (irData == null || irData.length == 0) {
                LOGGER.error("[Crust] Failed to serialize IR: {}", name);
                return;
            }
            
            if (CrustWorld.initIR(worldId, irType, irData)) {
                // success
            } else {
                LOGGER.error("[Crust] Failed to init IR: {}", name);
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Error serializing IR [{}]: {}", name, e.getMessage());
        }
    }
    
    /**
     * 初始化 Block IDs — 从 MC BlockState 注册表获取数字 ID 传递到 Native 端
     * 
     * Native 端 WorldGenerator 需要这些 ID 来生成正确的方块:
     * air, stone, bedrock, water, lava, deepslate (基础方块)
     * copperOre, rawCopperBlock, granite (铜矿脉)
     * deepslateIronOre, rawIronBlock, tuff (铁矿脉)
     */
    private void initBlockIds() {
        try {
            CrustNative.crust_setBlockIds(worldId,
                (short) Block.getId(Blocks.AIR.defaultBlockState()),
                (short) Block.getId(Blocks.STONE.defaultBlockState()),
                (short) Block.getId(Blocks.BEDROCK.defaultBlockState()),
                (short) Block.getId(Blocks.WATER.defaultBlockState()),
                (short) Block.getId(Blocks.LAVA.defaultBlockState()),
                (short) Block.getId(Blocks.DEEPSLATE.defaultBlockState()),
                (short) Block.getId(Blocks.COPPER_ORE.defaultBlockState()),
                (short) Block.getId(Blocks.RAW_COPPER_BLOCK.defaultBlockState()),
                (short) Block.getId(Blocks.GRANITE.defaultBlockState()),
                (short) Block.getId(Blocks.DEEPSLATE_IRON_ORE.defaultBlockState()),
                (short) Block.getId(Blocks.RAW_IRON_BLOCK.defaultBlockState()),
                (short) Block.getId(Blocks.TUFF.defaultBlockState()));
            LOGGER.info("[Crust] Block IDs set for world {}", worldId);
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing block IDs: {}", e.getMessage(), e);
        }
    }
    
    /**
     * 初始化 Biome 搜索树 — 从 MultiNoiseBiomeSource 序列化 BiomeEntry 数据
     * 
     * 每个 BiomeEntry = 112 bytes:
     * 6 × ClimateParameter range (min/max long) = 96 bytes
     * + offset (long) = 8 bytes
     * + biomeId (int) = 4 bytes
     * + padding (int) = 4 bytes
     */
    private void initBiomeSearchTree() {
        try {
            var generator = level.getChunkSource().getGenerator();
            if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
                LOGGER.warn("[Crust] Not a NoiseBasedChunkGenerator, skipping biome search tree init");
                return;
            }
            
            var biomeSource = noiseGen.getBiomeSource();
            if (!(biomeSource instanceof MultiNoiseBiomeSource mnbs)) {
                LOGGER.warn("[Crust] Not a MultiNoiseBiomeSource, skipping biome search tree init");
                return;
            }
            
            Climate.ParameterList<Holder<Biome>> parameterList = mnbs.parameters();
            Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
            
            var entries = parameterList.values();
            int entryCount = entries.size();
            
            // 序列化: 112 bytes per entry
            ByteBuffer buffer = ByteBuffer.allocate(entryCount * 112);
            buffer.order(ByteOrder.LITTLE_ENDIAN);
            
            for (var pair : entries) {
                Climate.ParameterPoint params = pair.getFirst();
                Holder<Biome> biomeHolder = pair.getSecond();
                int biomeId = biomeRegistry.getId(biomeHolder.value());
                
                buffer.putLong(params.temperature().min());
                buffer.putLong(params.temperature().max());
                buffer.putLong(params.humidity().min());
                buffer.putLong(params.humidity().max());
                buffer.putLong(params.continentalness().min());
                buffer.putLong(params.continentalness().max());
                buffer.putLong(params.erosion().min());
                buffer.putLong(params.erosion().max());
                buffer.putLong(params.depth().min());
                buffer.putLong(params.depth().max());
                buffer.putLong(params.weirdness().min());
                buffer.putLong(params.weirdness().max());
                buffer.putLong(params.offset());
                buffer.putInt(biomeId);
                buffer.putInt(0); // padding
            }
            
            byte[] data = buffer.array();
            try (Arena arena = Arena.ofConfined()) {
                MemorySegment nativeData = arena.allocate(data.length);
                nativeData.copyFrom(MemorySegment.ofArray(data));
                
                int result = CrustNative.crust_setBiomeSearchTree(worldId, nativeData, data.length, entryCount);
                if (result != 0) {
                    LOGGER.info("[Crust] BiomeSearchTree set for world {}: {} entries ({} bytes)", 
                        worldId, entryCount, data.length);
                } else {
                    LOGGER.warn("[Crust] Failed to set BiomeSearchTree for world {}", worldId);
                }
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing biome search tree: {}", e.getMessage(), e);
        }
    }
    
    /**
     * 初始化 GPU 生成管线
     * 
     * 顺序:
     * 1. 确保 Scheduler 已启动 (全局单例，多世界共用)
     * 2. 创建 GPU 生成服务 (需要 WorldGenerator 已就绪)
     * 3. 绑定 Ring Buffer (供 Java 写入 GPU 请求)
     */
    private void initGpuPipeline() {
        try {
            // 1. 启动 Scheduler (幂等 — 已运行则跳过)
            var isRunning = CrustNative.crust_schedulerIsRunning.makeInvoker();
            if (isRunning.apply() == 0) {
                int workerCount = Math.max(1, Runtime.getRuntime().availableProcessors() / 2);
                int started = CrustNative.crust_schedulerStart(workerCount);
                if (started != 0) {
                    LOGGER.info("[Crust] ServiceScheduler started with {} workers", workerCount);
                } else {
                    LOGGER.warn("[Crust] Failed to start ServiceScheduler");
                }
            }
            
            // 2. 创建 GPU 生成服务 (Ring capacity=512, batch=32 为默认值)
            int created = CrustNative.crust_gpuGenServiceCreate(worldId, 0, 0);
            if (created != 0) {
                LOGGER.info("[Crust] GPU generation service created for world {}", worldId);
            } else {
                LOGGER.warn("[Crust] GPU generation service not available for world {} " +
                    "(WorldGenerator may not be ready yet)", worldId);
            }
            
            // 3. 绑定 GPU ring buffer
            if (!ringWriter.bind(worldId)) {
                LOGGER.warn("[Crust] GPU ring buffer not available for world {}, GPU noise disabled", worldId);
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Error initializing GPU pipeline: {}", e.getMessage(), e);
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
    }
    
    @Override
    protected void onItemRemoval(ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder) {
        super.onItemRemoval(holder);
        
        SectionPos pos = holder.getKey();
    }
    
    @Override
    protected void onItemUpgrade(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> statusReached) {
        super.onItemUpgrade(holder, statusReached);
        
        // 状态更新由 SectionTaskExecutor 完成，这里只记录日志
        SectionPos pos = holder.getKey();
    }
    
    @Override
    protected void onItemDowngrade(
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            ItemStatus<SectionPos, SectionState, SectionGenContext> statusReached) {
        super.onItemDowngrade(holder, statusReached);
        
        SectionPos pos = holder.getKey();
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
        // Chunk 粒度调度：只在 y=0 创建 holder，避免 24x 调度开销
        initHolder(SectionPos.of(chunkX, 0, chunkZ));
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
        // Chunk 粒度调度：只推进 y=0 holder
        requestAdvance(SectionPos.of(chunkX, 0, chunkZ), targetStatus);
    }
    
    /**
     * 批量请求整个 Chunk 的 Section 推进，返回 CompletableFuture。
     *
     * <p>当该 Chunk 的所有 Section 都到达 targetStatus 时 Future 完成。
     * 由 ChunkMapHook.applyStep() 调用，是连接原版 ChunkMap 和 FlowSched 的桥梁。</p>
     *
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @param minY 最小 Section Y (inclusive)
     * @param maxY 最大 Section Y (inclusive)
     * @param targetStatus 目标状态
     * @return CompletableFuture，所有 Section 到达目标状态时完成
     */
    @SuppressWarnings("unchecked")
    public java.util.concurrent.CompletableFuture<Void> requestChunkAdvanceWithFuture(
            int chunkX, int chunkZ, int minY, int maxY,
            SectionGenerationStatus targetStatus) {

        // Chunk 粒度调度：只有 1 个 y=0 holder，无需 allOf
        SectionPos pos = SectionPos.of(chunkX, 0, chunkZ);

        ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder;
        try {
            holder = addTicket(pos, TicketTypes.GENERATION, pos, targetStatus, NO_OP);
        } catch (RuntimeException e) {
            if (e.getCause() instanceof IllegalStateException) {
                // Ticket 已存在，获取现有 holder
                holder = getHolder(pos);
                if (holder == null) {
                    LOGGER.error("[Crust] Ticket exists but holder is null for {} at status {}",
                            pos, targetStatus);
                    throw e;
                }
            } else {
                throw e;
            }
        }
        return holder.getFutureForStatus(targetStatus);
    }

    /**
     * Chunk 卸载时移除所有相关 Section 的 ticket。
     *
     * <p>FlowSched 在所有 ticket 移除后会将 section 降级到 UNLOADED，
     * 释放资源。下次该 chunk 再被请求时可以从头重新生成。</p>
     *
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     */
    public void onChunkUnload(int chunkX, int chunkZ) {
        // Chunk 粒度调度：只有 y=0 的 holder
        SectionPos pos = SectionPos.of(chunkX, 0, chunkZ);
        ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder = getHolder(pos);
        if (holder == null) return;

        for (SectionGenerationStatus status : SectionGenerationStatus.ALL_STATUSES) {
            try {
                removeTicket(pos, TicketTypes.GENERATION, pos, status);
            } catch (Exception ignored) {
                // ticket 不存在或 holder 已清理
            }
        }
        
        // 清理锁 (防止 LockManager 锁表无限增长)
        lockManager.evictLocks(chunkX, chunkZ);
    }
    
    // ========================================================================
    // 事件驱动调度 (GPU / 光照)
    // ========================================================================

    /**
     * 将就绪的 chunk 加入 GPU noise 队列, 并立即尝试提交 batch。
     * 由 SectionTaskExecutor.executeNoiseAsync() 调用 (事件驱动)。
     *
     * 调用时机: StatusAdvancingScheduler 推进 STRUCTURE_REFERENCES → NOISE, 依赖满足后
     * 在 WorkStealingPool 工作线程上执行。
     */
    public void queueForGpuNoise(int chunkX, int chunkZ, long columnAddr,
                                   int sectionMask, int beardifierMask,
                                   int playerDistance, int unlockValue) {
        gpuQueue.push(new BucketPriorityQueue.Entry(
                SectionPos.of(chunkX, 0, chunkZ),
                chunkX, chunkZ, unlockValue, playerDistance,
                columnAddr, sectionMask, beardifierMask
        ));
        // 事件驱动: 入队后立即尝试提交 batch
        batchScheduler.tick();
    }

    /**
     * 当 chunk 完成 NOISE 阶段时调用。
     * 减少下游饥饿计数。
     */
    public void onNoiseComplete(int chunkX, int chunkZ) {
        downstreamWaiting.decrementAndGet();
    }

    // ========================================================================
    // GPU 集中轮询器
    // ========================================================================

    /**
     * 注册 GPU 待完成条目, 由集中轮询器统一扫描。
     * 替代 per-request {@code Observable.interval(500µs)} 轮询。
     *
     * @param cx chunk X
     * @param cz chunk Z
     * @param cancellable 取消信号
     * @param onComplete COMPLETE 时的回调 (更新状态 + 通知 FlowSched)
     * @param onError ERROR 时的回调
     */
    public void registerGpuPending(int cx, int cz,
                                    com.ishland.flowsched.scheduler.Cancellable cancellable,
                                    Runnable onComplete,
                                    Consumer<Throwable> onError) {
        long key = ChunkPos.asLong(cx, cz);
        gpuPendingEntries.put(key, new GpuPendingEntry(cx, cz, cancellable, onComplete, onError));
        ensureGpuPollerRunning();
    }

    /**
     * 确保集中轮询器在运行。惰性启动, 无待处理条目时自动停止。
     */
    private synchronized void ensureGpuPollerRunning() {
        if (gpuPollerDisposable != null && !gpuPollerDisposable.isDisposed()) return;
        gpuPollerDisposable = Observable.interval(
                GPU_POLL_INTERVAL_MS, java.util.concurrent.TimeUnit.MILLISECONDS,
                BACKGROUND_SCHEDULER
        ).subscribe(tick -> pollGpuCompletions());
    }

    /**
     * 集中轮询 GPU 完成状态 — 单次扫描处理所有待完成条目。
     * 替代 N 个独立 Observable.interval(500µs): 1ms × 1 次 vs 0.5ms × N 次。
     */
    private void pollGpuCompletions() {
        // 驱动 batch 提交
        batchScheduler.tick();

        if (gpuPendingEntries.isEmpty()) {
            // 无待处理, 停止轮询
            Disposable d = gpuPollerDisposable;
            if (d != null) d.dispose();
            gpuPollerDisposable = null;
            return;
        }

        // 一次扫描处理所有条目
        for (var entry : gpuPendingEntries.entrySet()) {
            GpuPendingEntry pending = entry.getValue();

            if (pending.cancellable().isCancelled()) {
                gpuPendingEntries.remove(entry.getKey());
                gpuWriteIndices.remove(entry.getKey());
                pending.onComplete().run();
                continue;
            }

            int status;
            Integer writeIndex = gpuWriteIndices.get(entry.getKey());
            if (writeIndex != null) {
                // O(1) 直接读 slot 状态
                status = ringWriter.readRequestStatus(writeIndex);
            } else {
                // 尚未写入 ring (batch 未提交), 继续等待
                continue;
            }
            if (status == GpuRingWriter.STATUS_COMPLETE) {
                gpuPendingEntries.remove(entry.getKey());
                gpuWriteIndices.remove(entry.getKey());
                pending.onComplete().run();
            } else if (status == GpuRingWriter.STATUS_ERROR) {
                gpuPendingEntries.remove(entry.getKey());
                gpuWriteIndices.remove(entry.getKey());
                pending.onError().accept(new RuntimeException(
                        "GPU noise error at (" + pending.cx() + "," + pending.cz() + ")"));
            }
            // PENDING / PROCESSING: 继续等待
        }
    }

    /**
     * 当 chunk 完成 INIT_LIGHT 时调用。
     * 触发 LightBatchScheduler 检查邻居就绪状态。
     */
    public void onInitLightComplete(int chunkX, int chunkZ) {
        lightScheduler.onInitLightComplete(chunkX, chunkZ, this::hasChunkReachedInitLight);
    }

    /**
     * 检查指定 chunk 的所有 section 是否都已到达 INIT_LIGHT。
     */
    private boolean hasChunkReachedInitLight(int chunkX, int chunkZ) {
        MemorySegment col = getColumnPointer(chunkX, chunkZ);
        if (col == null) return false;
        // 检查 y=0 section 的状态 (chunk-level 阶段只在 y=0 执行)
        int status = SectionStatusCache.getStatus(col, 0);
        return status >= SectionGenerationStatus.INITIALIZE_LIGHT.ordinal();
    }

    /**
     * 增加下游饥饿计数 (Java 阶段等待 GPU 输出时)。
     */
    public void incrementDownstreamWaiting() {
        downstreamWaiting.incrementAndGet();
    }

    /**
     * 尝试获取 WORLDGEN lock tokens (用于 SURFACE/CARVERS/FEATURES)。
     */
    public boolean tryAcquireWorldgenLocks(int chunkX, int chunkZ) {
        return lockManager.tryAcquireNeighborLocks(chunkX, chunkZ, LockManager.LockUsage.WORLDGEN);
    }

    /**
     * 释放 WORLDGEN lock tokens。
     */
    public void releaseWorldgenLocks(int chunkX, int chunkZ) {
        lockManager.releaseNeighborLocks(chunkX, chunkZ, LockManager.LockUsage.WORLDGEN);
    }

    // === 组件访问 ===

    public BucketPriorityQueue getGpuQueue() { return gpuQueue; }
    public GpuRingWriter getRingWriter() { return ringWriter; }
    public AdaptiveBatchScheduler getBatchScheduler() { return batchScheduler; }
    public LightBatchScheduler getLightScheduler() { return lightScheduler; }
    public LockManager getLockManager() { return lockManager; }

    // ========================================================================
    // Section 访问
    // ========================================================================
    
    /**
     * 获取 LevelChunkSection（用于任务执行时获取指针）
     * 
     * <p>不能使用 {@code level.getChunk(int,int)} — 那个方法请求 {@code ChunkStatus.FULL}
     * 并强转为 {@code LevelChunk}，在后台线程生成期间 chunk 还是 {@code ProtoChunk}，
     * 会抛 {@code ClassCastException}。</p>
     * 
     * @param pos Section 位置
     * @return LevelChunkSection，未加载返回 null
     */
    public LevelChunkSection getSection(SectionPos pos) {
        ChunkAccess chunk = getChunkSafe(pos.x(), pos.z());
        if (chunk == null) return null;
        
        int sectionIndex = chunk.getSectionIndexFromSectionY(pos.y());
        LevelChunkSection[] sections = chunk.getSections();
        
        if (sectionIndex < 0 || sectionIndex >= sections.length) {
            return null;
        }
        
        return sections[sectionIndex];
    }

    /**
     * 安全获取 ChunkAccess，不经过 {@code Level.getChunk(int,int)}。
     * 先查 VanillaChunkCache（覆盖正在生成的 chunk），再查 visibleChunkMap。
     */
    private ChunkAccess getChunkSafe(int chunkX, int chunkZ) {
        // 1. VanillaChunkCache — 正在生成的 chunk
        ChunkAccess cached = VanillaChunkCache.findBestChunk(chunkX, chunkZ);
        if (cached != null) return cached;

        // 2. visibleChunkMap — 已经可见的 chunk（可能是 ProtoChunk 或 LevelChunk）
        ChunkHolder holder = level.getChunkSource().chunkMap
                .getVisibleChunkIfPresent(ChunkPos.asLong(chunkX, chunkZ));
        if (holder != null) {
            ChunkAccess chunk = holder.getChunkIfPresentUnchecked(net.minecraft.world.level.chunk.status.ChunkStatus.EMPTY);
            if (chunk != null) return chunk;
        }
        return null;
    }
    
    /**
     * 关闭调度系统
     */
    public void shutdown() {
        LOGGER.info("[Crust] TheSectionSystem shutting down for world {}", 
            level.dimension().identifier());
        
        // 停止 GPU 集中轮询器
        Disposable d = gpuPollerDisposable;
        if (d != null) d.dispose();
        gpuPollerDisposable = null;
        gpuPendingEntries.clear();
        gpuWriteIndices.clear();
        
        gpuQueue.clear();
        lightScheduler.clear();
        lockManager.clear();
        
        LOGGER.info("[Crust] TheSectionSystem shutdown complete");
    }
}
