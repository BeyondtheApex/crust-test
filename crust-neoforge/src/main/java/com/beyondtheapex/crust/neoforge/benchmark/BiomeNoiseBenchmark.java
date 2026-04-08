package com.beyondtheapex.crust.neoforge.benchmark;

import net.minecraft.util.Util;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.core.QuartPos;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeSource;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.levelgen.*;
import net.minecraft.world.level.levelgen.blending.Blender;
import net.minecraft.world.level.levelgen.structure.BoundingBox;
import net.minecraft.world.level.levelgen.structure.TerrainAdjustment;
import net.minecraft.world.level.levelgen.structure.pools.JigsawJunction;
import net.minecraft.util.RandomSource;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicLong;

/**
 * BiomeNoise 階段的性能基準測試
 * 
 * 模擬真實的 Minecraft chunk 生成流程：
 * 1. 創建 ProtoChunk
 * 2. 創建 NoiseChunk (與遊戲相同的方式)
 * 3. Biome 採樣 (fillBiomesFromNoise)
 * 4. Noise 計算 + Block 生成 (doFill 邏輯)
 * 
 * 使用 Access Transformer 公開的方法來訪問內部 API
 */
public class BiomeNoiseBenchmark {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(BiomeNoiseBenchmark.class);
    private static final String BENCHMARK_DIR = "crust_dumps/benchmark";
    
    private final ServerLevel level;
    private final int centerX;
    private final int centerZ;
    private final int radius;
    private final int iterations;
    
    public BiomeNoiseBenchmark(ServerLevel level, int centerX, int centerZ, int radius, int iterations) {
        this.level = level;
        this.centerX = centerX;
        this.centerZ = centerZ;
        this.radius = radius;
        this.iterations = iterations;
    }
    
    /**
     * 基準測試結果
     */
    public static class BenchmarkResult {
        public int totalChunks;
        public int iterations;
        public double biomeTimeMs;
        public double blockTimeMs;
        public double biomeChunksPerSec;
        public double blockChunksPerSec;
        public String exportPath;
        
        // 並行測試相關
        public boolean isParallel;
        public int maxConcurrency;
        public int workerThreads;
        public double totalWallTimeMs;
        public double effectiveChunksPerSec;
    }
    
    /**
     * 單個 chunk 的計時結果
     * 數據現在按 chunk 立即寫入磁盤，不再保存在內存中
     */
    private static class ChunkBenchmarkResult {
        int chunkX;
        int chunkZ;
        long biomeNanos;
        long noiseNanos;
    }
    
    /**
     * 單個 chunk 的 Beardifier 數據 (用於 GPU 測試的結構數據轉儲)
     * 
     * 二進制格式:
     * [Header 24B]
     *   int32 chunkX, chunkZ
     *   uint32 affectedSectionMask
     *   uint32 rigidCount
     *   uint32 junctionCount
     *   uint32 reserved (0)
     * [Rigid[] rigidCount * 32B each]
     *   int32 minX, minY, minZ, maxX, maxY, maxZ
     *   int32 groundLevelDelta
     *   uint32 terrainAdjustment (0=NONE,1=BURY,2=BEARD_THIN,3=BEARD_BOX,4=ENCAPSULATE)
     * [Junction[] junctionCount * 12B each]
     *   int32 sourceX, sourceGroundY, sourceZ
     */
    private static class BeardifierChunkInfo {
        int chunkX;
        int chunkZ;
        int affectedSectionMask;
        List<RigidInfo> rigids = new ArrayList<>();
        List<JunctionInfo> junctions = new ArrayList<>();
        
        boolean hasBeardifier() {
            return !rigids.isEmpty() || !junctions.isEmpty();
        }
    }
    
    private static class RigidInfo {
        int minX, minY, minZ, maxX, maxY, maxZ;
        int groundLevelDelta;
        int terrainAdjustment; // 0=NONE,1=BURY,2=BEARD_THIN,3=BEARD_BOX,4=ENCAPSULATE
    }
    
    private static class JunctionInfo {
        int sourceX, sourceGroundY, sourceZ;
    }
    
    /**
     * 運行基準測試 - 模擬真實的 chunk 生成流程
     */
    public BenchmarkResult run() {
        LOGGER.info("========== BiomeNoise Benchmark ==========");
        LOGGER.info("Center: ({}, {}), Radius: {}, Iterations: {}", centerX, centerZ, radius, iterations);
        
        var chunkSource = level.getChunkSource();
        var generator = chunkSource.getGenerator();
        
        if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
            throw new IllegalStateException("Not a NoiseBasedChunkGenerator");
        }
        
        RandomState randomState = chunkSource.randomState();
        long seed = level.getSeed();
        LOGGER.info("Seed: {}", seed);
        
        // 準備區塊列表
        List<ChunkPos> chunks = new ArrayList<>();
        for (int dx = -radius; dx <= radius; dx++) {
            for (int dz = -radius; dz <= radius; dz++) {
                chunks.add(new ChunkPos(centerX + dx, centerZ + dz));
            }
        }
        LOGGER.info("Total chunks: {}", chunks.size());
        
        var settings = noiseGen.generatorSettings().value();
        var biomeSource = noiseGen.getBiomeSource();
        NoiseSettings noiseSettings = settings.noiseSettings().clampToHeightAccessor(level);
        
        // === Step 1: 創建導出目錄並導出 IR (先導出，再測試) ===
        String timestamp = java.time.LocalDateTime.now()
            .format(java.time.format.DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss"));
        Path exportDir = Path.of(BENCHMARK_DIR, "benchmark_" + timestamp);
        try {
            Files.createDirectories(exportDir);
            Files.createDirectories(exportDir.resolve("biome_results"));
            Files.createDirectories(exportDir.resolve("block_results"));
            Files.createDirectories(exportDir.resolve("aquifer_results"));
            Files.createDirectories(exportDir.resolve("vein_noise_grid"));
            Files.createDirectories(exportDir.resolve("ir"));
        } catch (IOException e) {
            throw new RuntimeException("Failed to create export directory", e);
        }
        
        LOGGER.info("Exporting IR to benchmark directory...");
        exportIR(exportDir.resolve("ir"), randomState, noiseGen);
        LOGGER.info("IR export complete. Starting benchmark...");
        
        StructureManager structureManager = level.structureManager();
        
        // 短暫等待，讓系統穩定
        try { Thread.sleep(100); } catch (InterruptedException ignored) {}
        
        // === Step 2: 預熱 (1 次迭代) ===
        LOGGER.info("Warming up...");
        runIteration(noiseGen, randomState, settings, biomeSource, noiseSettings, chunks, null,
            structureManager);
        
        // === Step 3: 第一次迭代 - 收集並導出數據 (不計入統計) ===
        LOGGER.info("Iteration 1/{} (data collection, not counted in stats)", iterations);
        List<ChunkBenchmarkResult> firstIterResults = runIterationWithExport(
            noiseGen, randomState, settings, biomeSource, noiseSettings, chunks, exportDir,
            structureManager);
        
        // === Step 4: 後續迭代 - 純計時 ===
        long totalBiomeNanos = 0;
        long totalBlockNanos = 0;
        int measuredIterations = iterations - 1;
        
        for (int iter = 1; iter < iterations; iter++) {
            LOGGER.info("Iteration {}/{}", iter + 1, iterations);
            
            List<ChunkBenchmarkResult> iterResults = runIteration(
                noiseGen, randomState, settings, biomeSource, noiseSettings, chunks, null,
                structureManager);
            
            for (var result : iterResults) {
                totalBiomeNanos += result.biomeNanos;
                totalBlockNanos += result.noiseNanos;
            }
        }
        
        // 計算統計 (平均後續迭代，不含第一次)
        double biomeMs = measuredIterations > 0 
            ? totalBiomeNanos / 1_000_000.0 / measuredIterations 
            : firstIterResults.stream().mapToLong(r -> r.biomeNanos).sum() / 1_000_000.0;
        double blockMs = measuredIterations > 0 
            ? totalBlockNanos / 1_000_000.0 / measuredIterations
            : firstIterResults.stream().mapToLong(r -> r.noiseNanos).sum() / 1_000_000.0;
        
        LOGGER.info("========== Results ==========");
        LOGGER.info("Biome phase: {} ms ({} chunks/s)", 
            String.format("%.2f", biomeMs), 
            String.format("%.2f", chunks.size() * 1000.0 / biomeMs));
        LOGGER.info("Block phase: {} ms ({} chunks/s)", 
            String.format("%.2f", blockMs), 
            String.format("%.2f", chunks.size() * 1000.0 / blockMs));
        
        // === Step 5: 導出 metadata (數據已在第一次迭代中按 chunk 導出) ===
        exportMetadata(exportDir, seed, chunks.size(), firstIterResults, biomeMs, blockMs);
        
        // 構建結果
        BenchmarkResult result = new BenchmarkResult();
        result.totalChunks = chunks.size();
        result.iterations = iterations;
        result.biomeTimeMs = biomeMs;
        result.blockTimeMs = blockMs;
        result.biomeChunksPerSec = chunks.size() * 1000.0 / biomeMs;
        result.blockChunksPerSec = chunks.size() * 1000.0 / blockMs;
        result.exportPath = exportDir.toString();
        
        return result;
    }
    
    /**
     * 導出 IR 到指定目錄
     */
    private void exportIR(Path irDir, RandomState randomState, NoiseBasedChunkGenerator noiseGen) {
        NoiseRouter router = randomState.router();
        var serializer = new com.beyondtheapex.crust.mc.native_bridge.DensityFunctionSerializer();
        
        // 導出所有 NoiseRouter 函數
        String[] functionNames = {
            "barrierNoise", "fluidLevelFloodednessNoise", "fluidLevelSpreadNoise", "lavaNoise",
            "temperature", "vegetation", "continents", "erosion", "depth", "ridges",
            "preliminarySurfaceLevel", "finalDensity", "veinToggle", "veinRidged", "veinGap"
        };
        
        DensityFunction[] functions = {
            router.barrierNoise(), router.fluidLevelFloodednessNoise(), router.fluidLevelSpreadNoise(),
            router.lavaNoise(), router.temperature(), router.vegetation(), router.continents(),
            router.erosion(), router.depth(), router.ridges(), router.preliminarySurfaceLevel(),
            router.finalDensity(), router.veinToggle(), router.veinRidged(), router.veinGap()
        };
        
        for (int i = 0; i < functionNames.length; i++) {
            try {
                byte[] irData = serializer.serialize(functions[i]);
                Path irPath = irDir.resolve(functionNames[i] + ".bin");
                Files.write(irPath, irData, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
                LOGGER.info("  Exported IR: {} ({} bytes)", functionNames[i], irData.length);
            } catch (Exception e) {
                LOGGER.error("  Failed to export IR {}: {}", functionNames[i], e.getMessage());
            }
        }
        
        // 導出 BiomeSearchTree
        var biomeSource = noiseGen.getBiomeSource();
        if (biomeSource instanceof net.minecraft.world.level.biome.MultiNoiseBiomeSource mnbs) {
            try {
                var parameters = mnbs.parameters();
                LOGGER.info("  BiomeSource: MultiNoiseBiomeSource with {} entries", 
                    parameters.values().size());
                
                // 導出 biomeSearchTree.bin (與 DensityIRExporter 格式一致)
                Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
                exportBiomeSearchTree(parameters, biomeRegistry, irDir);
            } catch (Exception e) {
                LOGGER.error("  Failed to export BiomeSearchTree: {}", e.getMessage());
            }
        }
        
        // 導出 BlockState ID 映射表和隨機種子
        exportBlockStateRegistry(irDir, randomState);
    }
    
    /**
     * 導出 BlockState ID 映射表
     * 用於 GPU 端與遊戲端的方塊 ID 對應
     * 
     * 格式: JSON 文件，包含所有需要的方塊 ID
     * 
     * 方塊列表:
     * - 基礎方塊: air, stone, deepslate, bedrock, water, lava
     * - OreVein: copper_ore, raw_copper_block, granite, deepslate_iron_ore, raw_iron_block, tuff
     */
    private void exportBlockStateRegistry(Path irDir, RandomState randomState) {
        LOGGER.info("  Exporting BlockState ID registry...");
        
        try {
            StringBuilder json = new StringBuilder();
            json.append("{\n");
            json.append("  \"version\": 2,\n");
            json.append("  \"description\": \"BlockState ID mapping and random seeds for GPU comparison\",\n");
            json.append("  \"blocks\": {\n");
            
            // 基礎方塊
            json.append("    \"air\": ").append(Block.getId(Blocks.AIR.defaultBlockState())).append(",\n");
            json.append("    \"stone\": ").append(Block.getId(Blocks.STONE.defaultBlockState())).append(",\n");
            json.append("    \"deepslate\": ").append(Block.getId(Blocks.DEEPSLATE.defaultBlockState())).append(",\n");
            json.append("    \"bedrock\": ").append(Block.getId(Blocks.BEDROCK.defaultBlockState())).append(",\n");
            json.append("    \"water\": ").append(Block.getId(Blocks.WATER.defaultBlockState())).append(",\n");
            json.append("    \"lava\": ").append(Block.getId(Blocks.LAVA.defaultBlockState())).append(",\n");
            
            // OreVein 方塊
            json.append("    \"copper_ore\": ").append(Block.getId(Blocks.COPPER_ORE.defaultBlockState())).append(",\n");
            json.append("    \"raw_copper_block\": ").append(Block.getId(Blocks.RAW_COPPER_BLOCK.defaultBlockState())).append(",\n");
            json.append("    \"granite\": ").append(Block.getId(Blocks.GRANITE.defaultBlockState())).append(",\n");
            json.append("    \"deepslate_iron_ore\": ").append(Block.getId(Blocks.DEEPSLATE_IRON_ORE.defaultBlockState())).append(",\n");
            json.append("    \"raw_iron_block\": ").append(Block.getId(Blocks.RAW_IRON_BLOCK.defaultBlockState())).append(",\n");
            json.append("    \"tuff\": ").append(Block.getId(Blocks.TUFF.defaultBlockState())).append("\n");
            
            json.append("  },\n");
            
            // 導出 Aquifer 和 OreVein 隨機種子
            // 這些種子用於 GPU 端的 positionalRandom 計算
            exportRandomSeeds(json, randomState);
            
            json.append("}\n");
            
            Path jsonPath = irDir.resolve("blockStateRegistry.json");
            Files.writeString(jsonPath, json.toString(), 
                StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            LOGGER.info("  Exported BlockState registry to: {}", jsonPath);
            
        } catch (Exception e) {
            LOGGER.error("  Failed to export BlockState registry: {}", e.getMessage());
        }
    }
    
    /**
     * 導出 Aquifer 和 OreVein 的隨機種子
     * 
     * GPU 需要這些種子來計算 positionalRandom.at(x, y, z)
     * 種子來自 XoroshiroPositionalRandomFactory 的 seedLo 和 seedHi
     */
    private void exportRandomSeeds(StringBuilder json, RandomState randomState) {
        try {
            // 獲取 Aquifer 種子 (通過 Access Transformer 公開，AT 同時在根項目和子模塊中聲明)
            var aquiferFactory = randomState.aquiferRandom();
            var aquiferImpl = (net.minecraft.world.level.levelgen.XoroshiroRandomSource.XoroshiroPositionalRandomFactory) aquiferFactory;
            long aquiferSeedLo = aquiferImpl.seedLo;
            long aquiferSeedHi = aquiferImpl.seedHi;
            
            // 獲取 OreVein 種子
            var oreFactory = randomState.oreRandom();
            var oreImpl = (net.minecraft.world.level.levelgen.XoroshiroRandomSource.XoroshiroPositionalRandomFactory) oreFactory;
            long oreSeedLo = oreImpl.seedLo;
            long oreSeedHi = oreImpl.seedHi;
            
            json.append("  \"aquiferSeed\": {\n");
            json.append("    \"seedLo\": ").append(aquiferSeedLo).append(",\n");
            json.append("    \"seedHi\": ").append(aquiferSeedHi).append(",\n");
            // 分解為 32 位部分 (C++ 方便讀取)
            json.append("    \"seedLoX\": ").append((int)(aquiferSeedLo & 0xFFFFFFFFL)).append(",\n");
            json.append("    \"seedLoY\": ").append((int)(aquiferSeedLo >>> 32)).append(",\n");
            json.append("    \"seedHiX\": ").append((int)(aquiferSeedHi & 0xFFFFFFFFL)).append(",\n");
            json.append("    \"seedHiY\": ").append((int)(aquiferSeedHi >>> 32)).append("\n");
            json.append("  },\n");
            
            json.append("  \"oreSeed\": {\n");
            json.append("    \"seedLo\": ").append(oreSeedLo).append(",\n");
            json.append("    \"seedHi\": ").append(oreSeedHi).append(",\n");
            // 分解為 32 位部分
            json.append("    \"seedLoX\": ").append((int)(oreSeedLo & 0xFFFFFFFFL)).append(",\n");
            json.append("    \"seedLoY\": ").append((int)(oreSeedLo >>> 32)).append(",\n");
            json.append("    \"seedHiX\": ").append((int)(oreSeedHi & 0xFFFFFFFFL)).append(",\n");
            json.append("    \"seedHiY\": ").append((int)(oreSeedHi >>> 32)).append("\n");
            json.append("  }\n");
            
            LOGGER.info("  Aquifer seeds: lo=0x{}, hi=0x{}", 
                Long.toHexString(aquiferSeedLo), Long.toHexString(aquiferSeedHi));
            LOGGER.info("  OreVein seeds: lo=0x{}, hi=0x{}", 
                Long.toHexString(oreSeedLo), Long.toHexString(oreSeedHi));
            
        } catch (Exception e) {
            LOGGER.error("  Failed to export random seeds: {}", e.getMessage());
            // 如果失敗，使用空值
            json.append("  \"aquiferSeed\": null,\n");
            json.append("  \"oreSeed\": null\n");
        }
    }
    
    /**
     * 導出 BiomeSearchTree 二進制數據
     * 格式與 C++ BiomeEntry 一致 (112 bytes per entry)
     */
    private void exportBiomeSearchTree(Climate.ParameterList<Holder<Biome>> parameterList,
                                       Registry<Biome> biomeRegistry, Path irDir) throws Exception {
        var entries = parameterList.values();
        int entryCount = entries.size();
        
        // 每個 BiomeEntry = 112 bytes
        ByteBuffer buffer = ByteBuffer.allocate(entryCount * 112);
        buffer.order(ByteOrder.LITTLE_ENDIAN);
        
        for (var pair : entries) {
            Climate.ParameterPoint params = pair.getFirst();
            Holder<Biome> biomeHolder = pair.getSecond();
            int biomeId = biomeRegistry.getId(biomeHolder.value());
            
            // Write 6 ClimateParameter ranges (6 * 16 = 96 bytes)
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
            // offset (8 bytes)
            buffer.putLong(params.offset());
            // biomeId (4 bytes) + padding (4 bytes)
            buffer.putInt(biomeId);
            buffer.putInt(0);
        }
        
        Path binPath = irDir.resolve("biomeSearchTree.bin");
        Files.write(binPath, buffer.array(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
        LOGGER.info("  Exported BiomeSearchTree: {} entries ({} bytes)", entryCount, buffer.capacity());
    }
    
    /**
     * 執行單次迭代 - 純計時，不收集數據
     * @param exportDir 如果非 null，則立即將每個 chunk 的數據寫入磁盤
     */
    private List<ChunkBenchmarkResult> runIteration(
            NoiseBasedChunkGenerator noiseGen,
            RandomState randomState,
            NoiseGeneratorSettings settings,
            BiomeSource biomeSource,
            NoiseSettings noiseSettings,
            List<ChunkPos> chunks,
            Path exportDir,
            StructureManager structureManager) {
        
        List<ChunkBenchmarkResult> results = new ArrayList<>();
        Aquifer.FluidPicker fluidPicker = createFluidPicker(settings);
        
        for (ChunkPos pos : chunks) {
            ChunkBenchmarkResult result = new ChunkBenchmarkResult();
            result.chunkX = pos.x;
            result.chunkZ = pos.z;
            
            // ======== 創建 NoiseChunk (使用真實 Beardifier) ========
            Beardifier beardifier = Beardifier.forStructuresInChunk(structureManager, pos);
            NoiseChunk noiseChunk = NoiseChunk.forChunk(
                createMockChunkAccess(pos, noiseSettings),
                randomState,
                beardifier,
                settings,
                fluidPicker,
                Blender.empty()
            );
            
            // ======== Phase 1: Biome 採樣 ========
            long biomeStart = System.nanoTime();
            
            Climate.Sampler climateSampler = noiseChunk.cachedClimateSampler(
                randomState.router(), 
                settings.spawnTarget()
            );
            
            sampleBiomesNoCollect(biomeSource, climateSampler, pos);
            
            result.biomeNanos = System.nanoTime() - biomeStart;
            
            // ======== Phase 2: Noise 計算 + Block 生成 ========
            long noiseStart = System.nanoTime();
            
            generateBlocksNoCollect(noiseChunk, noiseSettings, settings, pos);
            
            result.noiseNanos = System.nanoTime() - noiseStart;
            
            results.add(result);
        }
        
        return results;
    }
    
    /**
     * 執行迭代並按 chunk 導出數據到磁盤
     * 每個 chunk 處理完立即寫入，避免持有大量數據在內存中
     */
    private List<ChunkBenchmarkResult> runIterationWithExport(
            NoiseBasedChunkGenerator noiseGen,
            RandomState randomState,
            NoiseGeneratorSettings settings,
            BiomeSource biomeSource,
            NoiseSettings noiseSettings,
            List<ChunkPos> chunks,
            Path exportDir,
            StructureManager structureManager) {
        
        List<ChunkBenchmarkResult> results = new ArrayList<>();
        Aquifer.FluidPicker fluidPicker = createFluidPicker(settings);
        Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
        
        Path biomeDir = exportDir.resolve("biome_results");
        Path blockDir = exportDir.resolve("block_results");
        Path aquiferDir = exportDir.resolve("aquifer_results");
        
        for (ChunkPos pos : chunks) {
            ChunkBenchmarkResult result = new ChunkBenchmarkResult();
            result.chunkX = pos.x;
            result.chunkZ = pos.z;
            
            // ======== 創建 NoiseChunk (使用真實 Beardifier) ========
            Beardifier beardifier = Beardifier.forStructuresInChunk(structureManager, pos);
            NoiseChunk noiseChunk = NoiseChunk.forChunk(
                createMockChunkAccess(pos, noiseSettings),
                randomState,
                beardifier,
                settings,
                fluidPicker,
                Blender.empty()
            );
            
            // ======== Phase 1: Biome 採樣 ========
            long biomeStart = System.nanoTime();
            
            Climate.Sampler climateSampler = noiseChunk.cachedClimateSampler(
                randomState.router(), 
                settings.spawnTarget()
            );
            
            short[] biomeData = sampleBiomes(biomeRegistry, biomeSource, climateSampler, pos);
            
            result.biomeNanos = System.nanoTime() - biomeStart;
            
            // ======== Phase 2: Noise 計算 + Block 生成 ========
            long noiseStart = System.nanoTime();
            
            short[] blockData = generateBlocks(noiseChunk, noiseSettings, settings, pos);
            
            result.noiseNanos = System.nanoTime() - noiseStart;
            
            // ======== 立即寫入磁盤，釋放內存 ========
            try {
                Path biomePath = biomeDir.resolve(String.format("chunk_%d_%d.bin", pos.x, pos.z));
                exportShortArray(biomePath, biomeData);
                
                Path blockPath = blockDir.resolve(String.format("chunk_%d_%d.bin", pos.x, pos.z));
                exportShortArray(blockPath, blockData);
                
                // ======== 導出 Aquifer Grid 數據 (用於偵錯) ========
                Path aquiferPath = aquiferDir.resolve(String.format("chunk_%d_%d.csv", pos.x, pos.z));
                exportAquiferGrid(noiseChunk, pos, aquiferPath, noiseSettings);
                
                // ======== 導出 OreVein 噪聲網格 (用於 CPU vs GPU 比較) ========
                Path veinDir = exportDir.resolve("vein_noise_grid");
                Files.createDirectories(veinDir);
                Path veinPath = veinDir.resolve(String.format("chunk_%d_%d.txt", pos.x, pos.z));
                exportVeinNoiseGrid(randomState, pos, veinPath, noiseSettings);
            } catch (IOException e) {
                LOGGER.error("Failed to export chunk {},{}: {}", pos.x, pos.z, e.getMessage());
            }
            
            // biomeData 和 blockData 會在下次循環時被 GC
            results.add(result);
        }
        
        return results;
    }
    
    /**
     * 創建模擬的 ChunkAccess (用於 NoiseChunk.forChunk)
     */
    private ChunkAccess createMockChunkAccess(ChunkPos pos, NoiseSettings noiseSettings) {
        // 使用與 ChunkMap.createEmptyChunk 相同的方式
        return new ProtoChunk(
            pos,
            UpgradeData.EMPTY,
            level,
            level.palettedContainerFactory(),
            null  // BlendingData
        );
    }
    
    /**
     * 創建流體選擇器 (與 NoiseBasedChunkGenerator.createFluidPicker 相同)
     */
    private Aquifer.FluidPicker createFluidPicker(NoiseGeneratorSettings settings) {
        Aquifer.FluidStatus lava = new Aquifer.FluidStatus(-54, Blocks.LAVA.defaultBlockState());
        int seaLevel = settings.seaLevel();
        Aquifer.FluidStatus water = new Aquifer.FluidStatus(seaLevel, settings.defaultFluid());
        return (x, y, z) -> y < Math.min(-54, seaLevel) ? lava : water;
    }
    
    /**
     * 導出 Aquifer Grid 數據到 CSV 文件
     * 
     * 格式與 GPU 導出一致，用於比較:
     * gridX,gridY,gridZ,centerX,centerY,centerZ,fluidLevel,fluidType
     * 
     * fluidType: WATER=0, LAVA=1, AIR=2, NONE=3
     * 
     * @param noiseChunk NoiseChunk 實例 (包含 Aquifer)
     * @param chunkPos Chunk 坐標
     * @param outputPath 輸出文件路徑
     * @param noiseSettings 噪聲設置
     */
    private void exportAquiferGrid(NoiseChunk noiseChunk, ChunkPos chunkPos, 
                                    Path outputPath, NoiseSettings noiseSettings) throws IOException {
        Aquifer aquifer = noiseChunk.aquifer();
        
        // 確保是 NoiseBasedAquifer
        if (!(aquifer instanceof Aquifer.NoiseBasedAquifer noiseBasedAquifer)) {
            LOGGER.warn("Chunk {},{}: Aquifer is not NoiseBasedAquifer, skipping export", 
                chunkPos.x, chunkPos.z);
            return;
        }
        
        // 通过 Access Transformer 直接訪問內部字段
        int minGridX = noiseBasedAquifer.minGridX;
        int minGridY = noiseBasedAquifer.minGridY;
        int minGridZ = noiseBasedAquifer.minGridZ;
        int gridSizeX = noiseBasedAquifer.gridSizeX;
        int gridSizeZ = noiseBasedAquifer.gridSizeZ;
        
        // 計算 gridSizeY (與 Aquifer 構造函數邏輯一致)
        int minY = noiseSettings.minY();
        int height = noiseSettings.height();
        int maxGridY = gridY(minY + height + 1) + 1;
        int gridSizeY = maxGridY - minGridY + 1;
        
        long[] locationCache = noiseBasedAquifer.aquiferLocationCache;
        Aquifer.FluidStatus[] statusCache = noiseBasedAquifer.aquiferCache;
        PositionalRandomFactory randomFactory = noiseBasedAquifer.positionalRandomFactory;
        
        try (BufferedWriter writer = Files.newBufferedWriter(outputPath, 
                StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING)) {
            
            // 寫入標題行
            writer.write("gridX,gridY,gridZ,centerX,centerY,centerZ,fluidLevel,fluidType\n");
            
            int totalPoints = 0;
            
            // 遍歷所有 grid 點
            for (int gx = 0; gx < gridSizeX; gx++) {
                for (int gy = 0; gy < gridSizeY; gy++) {
                    for (int gz = 0; gz < gridSizeZ; gz++) {
                        int gridX = minGridX + gx;
                        int gridY = minGridY + gy;
                        int gridZ = minGridZ + gz;
                        
                        int index = getAquiferIndex(gx, gy, gz, gridSizeX, gridSizeZ);
                        if (index < 0 || index >= locationCache.length) continue;
                        
                        // 獲取或計算中心座標
                        long packedPos = locationCache[index];
                        int centerX, centerY, centerZ;
                        
                        if (packedPos == Long.MAX_VALUE) {
                            // 未初始化，需要計算
                            RandomSource random = randomFactory.at(gridX, gridY, gridZ);
                            centerX = fromGridX(gridX, random.nextInt(10));
                            centerY = fromGridY(gridY, random.nextInt(9));
                            centerZ = fromGridZ(gridZ, random.nextInt(10));
                        } else {
                            centerX = BlockPos.getX(packedPos);
                            centerY = BlockPos.getY(packedPos);
                            centerZ = BlockPos.getZ(packedPos);
                        }
                        
                        // 獲取 FluidStatus
                        Aquifer.FluidStatus status = statusCache[index];
                        int fluidLevel;
                        int fluidType; // 0=WATER, 1=LAVA, 2=AIR, 3=NONE
                        
                        if (status == null) {
                            // 未計算的 grid 點，使用 computeFluid 進行正確計算
                            // 注意：必須使用 invokeComputeFluid 而非 globalFluidPicker.computeFluid
                            // 因為後者只返回簡化的全局流體狀態（63, WATER 或 -54, LAVA）
                            // 而 computeFluid 會考慮地形、floodednessNoise 等因素
                            Aquifer.FluidStatus computedStatus = noiseBasedAquifer.computeFluid(centerX, centerY, centerZ);
                            fluidLevel = computedStatus.fluidLevel();
                            fluidType = getFluidTypeId(computedStatus.fluidType());
                        } else {
                            fluidLevel = status.fluidLevel();
                            fluidType = getFluidTypeId(status.fluidType());
                        }
                        
                        // 寫入 CSV 行
                        writer.write(String.format("%d,%d,%d,%d,%d,%d,%d,%d\n",
                            gridX, gridY, gridZ, centerX, centerY, centerZ, fluidLevel, fluidType));
                        totalPoints++;
                    }
                }
            }
            
            LOGGER.debug("Exported {} aquifer grid points for chunk {},{}", 
                totalPoints, chunkPos.x, chunkPos.z);
        }
    }
    
    // Aquifer grid 座標轉換函數 (與 Aquifer.NoiseBasedAquifer 一致)
    private static int gridX(int x) { return x >> 4; }
    private static int gridY(int y) { return Math.floorDiv(y, 12); }
    private static int gridZ(int z) { return z >> 4; }
    private static int fromGridX(int gridX, int offset) { return (gridX << 4) + offset; }
    private static int fromGridY(int gridY, int offset) { return gridY * 12 + offset; }
    private static int fromGridZ(int gridZ, int offset) { return (gridZ << 4) + offset; }
    
    private static int getAquiferIndex(int gx, int gy, int gz, int gridSizeX, int gridSizeZ) {
        return (gy * gridSizeZ + gz) * gridSizeX + gx;
    }
    
    private static int getFluidTypeId(BlockState fluidType) {
        if (fluidType.is(Blocks.WATER)) return 0;
        if (fluidType.is(Blocks.LAVA)) return 1;
        if (fluidType.isAir()) return 2;
        return 3; // NONE or unknown
    }

    /**
     * 導出 OreVein 噪聲網格 (veinToggle, veinRidged, veinGap)
     * 
     * 在與 GPU Phase 2 相同的採樣網格位置評估這三個 DensityFunction，
     * 用於偵錯 CPU vs GPU 的礦脈差異。
     * 
     * 採樣網格:
     *   cellWidth = 4, cellHeight = 8
     *   X: 5 points (minX + 0, 4, 8, 12, 16)
     *   Z: 5 points (minZ + 0, 4, 8, 12, 16)  
     *   Y per section: 3 points (sectionBaseY + 0, 8, 16)
     *   Total: 5 × 3 × 5 = 75 samples per section
     * 
     * @param randomState RandomState (提供 router)
     * @param chunkPos Chunk 坐標
     * @param outputPath 輸出文件路徑
     * @param noiseSettings 噪聲設置
     */
    private void exportVeinNoiseGrid(RandomState randomState, ChunkPos chunkPos,
                                     Path outputPath, NoiseSettings noiseSettings) throws IOException {
        NoiseRouter router = randomState.router();
        DensityFunction veinToggleFn = router.veinToggle();
        DensityFunction veinRidgedFn = router.veinRidged();
        DensityFunction veinGapFn = router.veinGap();
        
        int minX = chunkPos.getMinBlockX();
        int minZ = chunkPos.getMinBlockZ();
        int minY = noiseSettings.minY();       // -64
        int height = noiseSettings.height();    // 384
        int cellWidth = noiseSettings.getCellWidth();   // 4
        int cellHeight = noiseSettings.getCellHeight(); // 8
        
        int pointsX = 16 / cellWidth + 1;  // 5
        int pointsZ = 16 / cellWidth + 1;  // 5
        int pointsY = 16 / cellHeight + 1; // 3
        int sectionCount = height / 16;     // 24
        int samplesPerSection = pointsX * pointsY * pointsZ; // 75
        
        try (BufferedWriter writer = Files.newBufferedWriter(outputPath,
                StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING)) {
            
            writer.write("=== Java Vein Noise Grid (veinToggle + veinRidged + veinGap) ===\n");
            writer.write(String.format("Chunk: (%d, %d)\n", chunkPos.x, chunkPos.z));
            writer.write(String.format("Section count: %d\n", sectionCount));
            writer.write(String.format("Samples per section: %d\n", samplesPerSection));
            writer.write(String.format("Channel count: 3\n"));
            writer.write(String.format("Base Y: %d\n", minY));
            writer.write(String.format("Grid: X=%d, Y=%d, Z=%d (cellW=%d, cellH=%d)\n",
                pointsX, pointsY, pointsZ, cellWidth, cellHeight));
            writer.write("\n");
            
            String[] channelNames = {"veinToggle", "veinRidged", "veinGap"};
            DensityFunction[] functions = {veinToggleFn, veinRidgedFn, veinGapFn};
            
            for (int secIdx = 0; secIdx < sectionCount; secIdx++) {
                int sectionBaseY = minY + secIdx * 16;
                int worldYMin = sectionBaseY;
                int worldYMax = sectionBaseY + 15;
                
                writer.write(String.format("--- Section %d (Y=%d~%d) ---\n", secIdx, worldYMin, worldYMax));
                
                for (int ch = 0; ch < 3; ch++) {
                    DensityFunction fn = functions[ch];
                    
                    // 收集此 section 的所有採樣值
                    double[] samples = new double[samplesPerSection];
                    double minVal = Double.MAX_VALUE, maxVal = -Double.MAX_VALUE, sum = 0;
                    int idx = 0;
                    
                    // 遍歷順序: Z → Y → X (與 GPU Phase 2 一致)
                    for (int pz = 0; pz < pointsZ; pz++) {
                        for (int py = 0; py < pointsY; py++) {
                            for (int px = 0; px < pointsX; px++) {
                                int worldX = minX + px * cellWidth;
                                int worldY = sectionBaseY + py * cellHeight;
                                int worldZ = minZ + pz * cellWidth;
                                
                                DensityFunction.SinglePointContext ctx =
                                    new DensityFunction.SinglePointContext(worldX, worldY, worldZ);
                                double val = fn.compute(ctx);
                                
                                samples[idx] = val;
                                minVal = Math.min(minVal, val);
                                maxVal = Math.max(maxVal, val);
                                sum += val;
                                idx++;
                            }
                        }
                    }
                    double avg = sum / samplesPerSection;
                    
                    writer.write(String.format("  [%s] Min: %g, Max: %g, Avg: %g\n",
                        channelNames[ch], minVal, maxVal, avg));
                    
                    // 輸出採樣網格 (與 GPU vein_results 格式一致)
                    writer.write("    Sample grid:\n");
                    for (int pz = 0; pz < pointsZ; pz++) {
                        for (int py = 0; py < pointsY; py++) {
                            writer.write(String.format("      Z=%d,Y=%d: ", pz, py));
                            for (int px = 0; px < pointsX; px++) {
                                int sampleIdx = pz * pointsY * pointsX + py * pointsX + px;
                                writer.write(String.format("%8.4f ", samples[sampleIdx]));
                            }
                            writer.write("\n");
                        }
                    }
                }
                writer.write("\n");
            }
        }
        
        LOGGER.info("Exported vein noise grid for chunk {},{} to: {}", 
            chunkPos.x, chunkPos.z, outputPath);
    }

    /**
     * 採樣群系 (收集數據)
     * 每個 section 有 4x4x4=64 個 biome quarts
     * 返回: 24 sections × 64 quarts = 1536 個 biome IDs
     */
    private short[] sampleBiomes(Registry<Biome> biomeRegistry, BiomeSource biomeSource,
                                  Climate.Sampler climateSampler, ChunkPos pos) {
        short[] biomeIds = new short[24 * 64];
        int minY = level.getMinY();
        
        int index = 0;
        for (int sectionY = 0; sectionY < 24; sectionY++) {
            int worldSectionY = sectionY + (minY >> 4);
            int baseQuartY = QuartPos.fromSection(worldSectionY);
            
            for (int qy = 0; qy < 4; qy++) {
                for (int qz = 0; qz < 4; qz++) {
                    for (int qx = 0; qx < 4; qx++) {
                        int worldQuartX = QuartPos.fromBlock(pos.getMinBlockX()) + qx;
                        int worldQuartZ = QuartPos.fromBlock(pos.getMinBlockZ()) + qz;
                        int worldQuartY = baseQuartY + qy;
                        
                        Holder<Biome> biome = biomeSource.getNoiseBiome(
                            worldQuartX, worldQuartY, worldQuartZ, climateSampler);
                        
                        int biomeId = biomeRegistry.getId(biome.value());
                        biomeIds[index++] = (short) biomeId;
                    }
                }
            }
        }
        
        return biomeIds;
    }
    
    /**
     * 採樣群系 (不收集數據)
     */
    private void sampleBiomesNoCollect(BiomeSource biomeSource, Climate.Sampler climateSampler, ChunkPos pos) {
        int minY = level.getMinY();
        
        for (int sectionY = 0; sectionY < 24; sectionY++) {
            int worldSectionY = sectionY + (minY >> 4);
            int baseQuartY = QuartPos.fromSection(worldSectionY);
            
            for (int qy = 0; qy < 4; qy++) {
                for (int qz = 0; qz < 4; qz++) {
                    for (int qx = 0; qx < 4; qx++) {
                        int worldQuartX = QuartPos.fromBlock(pos.getMinBlockX()) + qx;
                        int worldQuartZ = QuartPos.fromBlock(pos.getMinBlockZ()) + qz;
                        int worldQuartY = baseQuartY + qy;
                        
                        biomeSource.getNoiseBiome(worldQuartX, worldQuartY, worldQuartZ, climateSampler);
                    }
                }
            }
        }
    }
    
    /**
     * 生成方塊 (收集數據)
     * 與 NoiseBasedChunkGenerator.doFill 相同的邏輯
     * 返回: 24 sections × 4096 blocks = 98304 個 block IDs
     */
    private short[] generateBlocks(NoiseChunk noiseChunk, NoiseSettings noiseSettings,
                                   NoiseGeneratorSettings settings, ChunkPos chunkPos) {
        short[] blockIds = new short[24 * 4096];
        
        int cellHeight = noiseSettings.getCellHeight();
        int cellWidth = noiseSettings.getCellWidth();
        int cellCountY = noiseSettings.height() / cellHeight;
        int cellCountXZ = 16 / cellWidth;
        int minCellY = Math.floorDiv(noiseSettings.minY(), cellHeight);
        int minY = noiseSettings.minY();
        
        int minX = chunkPos.getMinBlockX();
        int minZ = chunkPos.getMinBlockZ();
        
        // 開始插值循環 - 與 doFill 相同
        noiseChunk.initializeForFirstCellX();
        
        for (int cellX = 0; cellX < cellCountXZ; cellX++) {
            noiseChunk.advanceCellX(cellX);
            
            for (int cellZ = 0; cellZ < cellCountXZ; cellZ++) {
                for (int cellY = cellCountY - 1; cellY >= 0; cellY--) {
                    noiseChunk.selectCellYZ(cellY, cellZ);
                    
                    for (int inCellY = cellHeight - 1; inCellY >= 0; inCellY--) {
                        int blockY = (minCellY + cellY) * cellHeight + inCellY;
                        double yFrac = (double) inCellY / cellHeight;
                        noiseChunk.updateForY(blockY, yFrac);
                        
                        for (int inCellX = 0; inCellX < cellWidth; inCellX++) {
                            int localBlockX = cellX * cellWidth + inCellX;
                            int blockX = minX + localBlockX;
                            double xFrac = (double) inCellX / cellWidth;
                            noiseChunk.updateForX(blockX, xFrac);
                            
                            for (int inCellZ = 0; inCellZ < cellWidth; inCellZ++) {
                                int localBlockZ = cellZ * cellWidth + inCellZ;
                                int blockZ = minZ + localBlockZ;
                                double zFrac = (double) inCellZ / cellWidth;
                                noiseChunk.updateForZ(blockZ, zFrac);
                                
                                // 獲取插值後的方塊 (通過 AT 公開的方法)
                                BlockState state = noiseChunk.getInterpolatedState();
                                if (state == null) {
                                    state = settings.defaultBlock();
                                }
                                
                                // 計算在數組中的位置
                                int sectionY = (blockY - minY) / 16;
                                int localY = (blockY - minY) % 16;
                                
                                if (sectionY >= 0 && sectionY < 24) {
                                    int localIndex = localY * 256 + localBlockZ * 16 + localBlockX;
                                    int globalIndex = sectionY * 4096 + localIndex;
                                    blockIds[globalIndex] = (short) Block.getId(state);
                                }
                            }
                        }
                    }
                }
            }
            
            noiseChunk.swapSlices();
        }
        
        noiseChunk.stopInterpolation();
        
        return blockIds;
    }
    
    /**
     * 生成方塊 (不收集數據) - 僅計算
     */
    private void generateBlocksNoCollect(NoiseChunk noiseChunk, NoiseSettings noiseSettings,
                                          NoiseGeneratorSettings settings, ChunkPos chunkPos) {
        int cellHeight = noiseSettings.getCellHeight();
        int cellWidth = noiseSettings.getCellWidth();
        int cellCountY = noiseSettings.height() / cellHeight;
        int cellCountXZ = 16 / cellWidth;
        int minCellY = Math.floorDiv(noiseSettings.minY(), cellHeight);
        
        int minX = chunkPos.getMinBlockX();
        int minZ = chunkPos.getMinBlockZ();
        
        noiseChunk.initializeForFirstCellX();
        
        for (int cellX = 0; cellX < cellCountXZ; cellX++) {
            noiseChunk.advanceCellX(cellX);
            
            for (int cellZ = 0; cellZ < cellCountXZ; cellZ++) {
                for (int cellY = cellCountY - 1; cellY >= 0; cellY--) {
                    noiseChunk.selectCellYZ(cellY, cellZ);
                    
                    for (int inCellY = cellHeight - 1; inCellY >= 0; inCellY--) {
                        int blockY = (minCellY + cellY) * cellHeight + inCellY;
                        double yFrac = (double) inCellY / cellHeight;
                        noiseChunk.updateForY(blockY, yFrac);
                        
                        for (int inCellX = 0; inCellX < cellWidth; inCellX++) {
                            int localBlockX = cellX * cellWidth + inCellX;
                            int blockX = minX + localBlockX;
                            double xFrac = (double) inCellX / cellWidth;
                            noiseChunk.updateForX(blockX, xFrac);
                            
                            for (int inCellZ = 0; inCellZ < cellWidth; inCellZ++) {
                                int localBlockZ = cellZ * cellWidth + inCellZ;
                                int blockZ = minZ + localBlockZ;
                                double zFrac = (double) inCellZ / cellWidth;
                                noiseChunk.updateForZ(blockZ, zFrac);
                                
                                // 只做計算，不收集
                                noiseChunk.getInterpolatedState();
                            }
                        }
                    }
                }
            }
            
            noiseChunk.swapSlices();
        }
        
        noiseChunk.stopInterpolation();
    }
    
    /**
     * 導出 metadata (數據已在 runIterationWithExport 中按 chunk 導出)
     */
    private void exportMetadata(Path exportDir, long seed, int chunkCount, 
                                List<ChunkBenchmarkResult> results,
                                double biomeMs, double blockMs) {
        try {
            StringBuilder json = new StringBuilder();
            json.append("{\n");
            json.append("  \"seed\": ").append(seed).append(",\n");
            json.append("  \"centerX\": ").append(centerX).append(",\n");
            json.append("  \"centerZ\": ").append(centerZ).append(",\n");
            json.append("  \"radius\": ").append(radius).append(",\n");
            json.append("  \"iterations\": ").append(iterations).append(",\n");
            json.append("  \"measuredIterations\": ").append(iterations - 1).append(",\n");
            json.append("  \"chunkCount\": ").append(chunkCount).append(",\n");
            json.append("  \"sectionsPerChunk\": 24,\n");
            json.append("  \"blocksPerSection\": 4096,\n");
            json.append("  \"biomeQuartsPerSection\": 64,\n");
            json.append("  \"note\": \"Statistics are averaged from iterations 2 to N (first iteration used for data export only)\",\n");
            json.append("  \"statistics\": {\n");
            json.append("    \"biomePhaseMs\": ").append(biomeMs).append(",\n");
            json.append("    \"blockPhaseMs\": ").append(blockMs).append(",\n");
            json.append("    \"biomeChunksPerSec\": ").append(chunkCount * 1000.0 / biomeMs).append(",\n");
            json.append("    \"blockChunksPerSec\": ").append(chunkCount * 1000.0 / blockMs).append("\n");
            json.append("  },\n");
            json.append("  \"firstIterationTiming\": [\n");
            
            for (int i = 0; i < results.size(); i++) {
                var r = results.get(i);
                json.append("    {\"x\": ").append(r.chunkX)
                    .append(", \"z\": ").append(r.chunkZ)
                    .append(", \"biomeNanos\": ").append(r.biomeNanos)
                    .append(", \"blockNanos\": ").append(r.noiseNanos)
                    .append("}");
                if (i < results.size() - 1) json.append(",");
                json.append("\n");
            }
            
            json.append("  ]\n");
            json.append("}\n");
            
            Files.writeString(exportDir.resolve("metadata.json"), json.toString(),
                StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            LOGGER.info("Metadata exported to: {}", exportDir);
            
        } catch (IOException e) {
            LOGGER.error("Failed to export metadata: {}", e.getMessage());
        }
    }
    
    private void exportShortArray(Path path, short[] data) throws IOException {
        ByteBuffer buffer = ByteBuffer.allocate(data.length * 2);
        buffer.order(ByteOrder.LITTLE_ENDIAN);
        for (short s : data) {
            buffer.putShort(s);
        }
        Files.write(path, buffer.array(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
    }
    
    // ========================================================================
    // 並行測試 - 模擬遊戲真實調度
    // ========================================================================
    
    /**
     * 遊戲中 ThrottlingChunkTaskDispatcher 的默認值
     * @see net.minecraft.server.level.DistanceManager 第54行
     */
    private static final int DEFAULT_MAX_CHUNKS_IN_EXECUTION = 4;
    
    /**
     * 運行並行基準測試 - 模擬遊戲的填充噪聲流程
     * 
     * 使用 Executors.newFixedThreadPool(maxConcurrency) 專用線程池
     * 主線程預創建 Beardifier 實例（模擬 WorldGenRegion 預加載的效果）
     * 工作線程只做 NoiseChunk 計算，不訪問 StructureManager
     */
    public BenchmarkResult runParallel() {
        return runParallel(DEFAULT_MAX_CHUNKS_IN_EXECUTION);
    }
    
    /**
     * 運行並行基準測試 - 可自定義並發數
     * @param maxConcurrency 最大同時處理的 chunk 數量 (遊戲默認為 4)
     */
    public BenchmarkResult runParallel(int maxConcurrency) {
        LOGGER.info("========== BiomeNoise Parallel Benchmark ==========");
        LOGGER.info("Center: ({}, {}), Radius: {}, Iterations: {}", centerX, centerZ, radius, iterations);
        LOGGER.info("Max concurrency: {} (game default: {})", maxConcurrency, DEFAULT_MAX_CHUNKS_IN_EXECUTION);
        
        int workerThreads = Util.maxAllowedExecutorThreads();
        LOGGER.info("Worker threads: {} (game ForkJoinPool size), using {} (dedicated pool)", workerThreads, maxConcurrency);
        
        var chunkSource = level.getChunkSource();
        var generator = chunkSource.getGenerator();
        
        if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
            throw new IllegalStateException("Not a NoiseBasedChunkGenerator");
        }
        
        RandomState randomState = chunkSource.randomState();
        long seed = level.getSeed();
        LOGGER.info("Seed: {}", seed);
        
        // 準備區塊列表
        List<ChunkPos> chunks = new ArrayList<>();
        for (int dx = -radius; dx <= radius; dx++) {
            for (int dz = -radius; dz <= radius; dz++) {
                chunks.add(new ChunkPos(centerX + dx, centerZ + dz));
            }
        }
        LOGGER.info("Total chunks: {}", chunks.size());
        
        var settings = noiseGen.generatorSettings().value();
        var biomeSource = noiseGen.getBiomeSource();
        NoiseSettings noiseSettings = settings.noiseSettings().clampToHeightAccessor(level);
        
        // === Step 1: 創建導出目錄並導出 IR ===
        String timestamp = java.time.LocalDateTime.now()
            .format(java.time.format.DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss"));
        Path exportDir = Path.of(BENCHMARK_DIR, "parallel_benchmark_" + timestamp);
        try {
            Files.createDirectories(exportDir);
            Files.createDirectories(exportDir.resolve("biome_results"));
            Files.createDirectories(exportDir.resolve("block_results"));
            Files.createDirectories(exportDir.resolve("aquifer_results"));
            Files.createDirectories(exportDir.resolve("vein_noise_grid"));
            Files.createDirectories(exportDir.resolve("beardifier_data"));
            Files.createDirectories(exportDir.resolve("ir"));
        } catch (IOException e) {
            throw new RuntimeException("Failed to create export directory", e);
        }
        
        LOGGER.info("Exporting IR to benchmark directory...");
        exportIR(exportDir.resolve("ir"), randomState, noiseGen);
        LOGGER.info("IR export complete.");
        
        // === Beardifier 數據收集 (主線程，需要 StructureManager) ===
        StructureManager structureManager = level.structureManager();
        int minY = noiseSettings.minY();
        int maxY = minY + noiseSettings.height();
        List<BeardifierChunkInfo> beardifierInfos = new ArrayList<>();
        int beardifierChunkCount = 0;
        
        LOGGER.info("Collecting Beardifier data for {} chunks...", chunks.size());
        Path beardifierDir = exportDir.resolve("beardifier_data");
        for (ChunkPos pos : chunks) {
            BeardifierChunkInfo bInfo = collectBeardifierData(structureManager, pos, minY, maxY);
            beardifierInfos.add(bInfo);
            if (bInfo.hasBeardifier()) {
                beardifierChunkCount++;
                try {
                    exportBeardifierBinary(beardifierDir, bInfo);
                } catch (IOException e) {
                    LOGGER.error("Failed to export beardifier data for chunk {},{}: {}", 
                        pos.x, pos.z, e.getMessage());
                }
            }
        }
        LOGGER.info("Beardifier: {} / {} chunks have structures", beardifierChunkCount, chunks.size());
        
        // === 主線程預創建所有 Beardifier 實例 ===
        // 遊戲中 WorldGenRegion 會預加載鄰居區塊，Beardifier.forStructuresInChunk
        // 通過 WorldGenRegion.getChunk() 查找（純內存）。
        // Benchmark 無 WorldGenRegion，直接在主線程（服務器線程）上創建 Beardifier
        // 避免工作線程訪問 ServerLevel.getChunk() 觸發區塊加載導致死鎖。
        LOGGER.info("Pre-creating Beardifier instances on main thread...");
        Map<ChunkPos, Beardifier> beardifierMap = new HashMap<>();
        for (ChunkPos pos : chunks) {
            beardifierMap.put(pos, Beardifier.forStructuresInChunk(structureManager, pos));
        }
        LOGGER.info("Beardifier instances ready.");
        
        // 短暫等待，讓系統穩定
        try { Thread.sleep(100); } catch (InterruptedException ignored) {}
        
        // 使用專用線程池（遊戲使用 backgroundExecutor("wgen_fill_noise")，即 ForkJoinPool）
        // 線程數 = maxConcurrency，直接控制並發度，不需要 Semaphore
        ExecutorService executor = Executors.newFixedThreadPool(maxConcurrency);
        
        // 創建共享的 FluidPicker (線程安全)
        Aquifer.FluidPicker fluidPicker = createFluidPicker(settings);
        Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
        
        try {
        // === Step 2: 預熱 ===
        LOGGER.info("Warming up (parallel)...");
        runParallelIteration(executor, noiseGen, randomState, settings, 
            biomeSource, noiseSettings, fluidPicker, biomeRegistry, chunks, beardifierMap);
        
        // === Step 3: 第一次迭代 - 收集並導出數據 (不計入統計) ===
        LOGGER.info("Iteration 1/{} (data collection, not counted in stats)", iterations);
        List<ChunkBenchmarkResult> firstIterResults = runParallelIterationWithExport(
            executor, noiseGen, randomState, settings, 
            biomeSource, noiseSettings, fluidPicker, biomeRegistry, chunks, exportDir,
            beardifierMap);
        
        // === Step 4: 後續迭代 - 測量 wall time ===
        AtomicLong totalBiomeNanos = new AtomicLong(0);
        AtomicLong totalBlockNanos = new AtomicLong(0);
        long totalWallTimeNanos = 0;
        int measuredIterations = iterations - 1;
        
        for (int iter = 1; iter < iterations; iter++) {
            LOGGER.info("Iteration {}/{}", iter + 1, iterations);
            
            long wallStart = System.nanoTime();
            List<ChunkBenchmarkResult> iterResults = runParallelIteration(
                executor, noiseGen, randomState, settings, 
                biomeSource, noiseSettings, fluidPicker, biomeRegistry, chunks,
                beardifierMap);
            long wallEnd = System.nanoTime();
            
            totalWallTimeNanos += (wallEnd - wallStart);
            
            for (var result : iterResults) {
                totalBiomeNanos.addAndGet(result.biomeNanos);
                totalBlockNanos.addAndGet(result.noiseNanos);
            }
        }
        
        // 計算統計
        double avgWallTimeMs = measuredIterations > 0 
            ? totalWallTimeNanos / 1_000_000.0 / measuredIterations 
            : 0;
        double biomeMs = measuredIterations > 0 
            ? totalBiomeNanos.get() / 1_000_000.0 / measuredIterations 
            : firstIterResults.stream().mapToLong(r -> r.biomeNanos).sum() / 1_000_000.0;
        double blockMs = measuredIterations > 0 
            ? totalBlockNanos.get() / 1_000_000.0 / measuredIterations
            : firstIterResults.stream().mapToLong(r -> r.noiseNanos).sum() / 1_000_000.0;
        
        LOGGER.info("========== Parallel Results ==========");
        LOGGER.info("Wall time per iteration: {} ms", String.format("%.2f", avgWallTimeMs));
        LOGGER.info("Effective throughput: {} chunks/s", 
            String.format("%.2f", chunks.size() * 1000.0 / avgWallTimeMs));
        LOGGER.info("Sum of biome phase times: {} ms (single-thread equivalent)", String.format("%.2f", biomeMs));
        LOGGER.info("Sum of block phase times: {} ms (single-thread equivalent)", String.format("%.2f", blockMs));
        
        // === Step 5: 導出 metadata ===
        exportParallelMetadata(exportDir, seed, chunks.size(), firstIterResults, 
            biomeMs, blockMs, avgWallTimeMs, maxConcurrency, workerThreads, beardifierInfos);
        
        // 構建結果
        BenchmarkResult result = new BenchmarkResult();
        result.totalChunks = chunks.size();
        result.iterations = iterations;
        result.biomeTimeMs = biomeMs;
        result.blockTimeMs = blockMs;
        result.biomeChunksPerSec = chunks.size() * 1000.0 / biomeMs;
        result.blockChunksPerSec = chunks.size() * 1000.0 / blockMs;
        result.exportPath = exportDir.toString();
        result.isParallel = true;
        result.maxConcurrency = maxConcurrency;
        result.workerThreads = workerThreads;
        result.totalWallTimeMs = avgWallTimeMs;
        result.effectiveChunksPerSec = chunks.size() * 1000.0 / avgWallTimeMs;
        
        return result;
        
        } finally {
            executor.shutdown();
        }
    }
    
    /**
     * 並行執行迭代 - 純計時
     * 使用預創建的 Beardifier 實例，模擬遊戲中 WorldGenRegion 預加載的效果
     */
    private List<ChunkBenchmarkResult> runParallelIteration(
            ExecutorService executor,
            NoiseBasedChunkGenerator noiseGen,
            RandomState randomState,
            NoiseGeneratorSettings settings,
            BiomeSource biomeSource,
            NoiseSettings noiseSettings,
            Aquifer.FluidPicker fluidPicker,
            Registry<Biome> biomeRegistry,
            List<ChunkPos> chunks,
            Map<ChunkPos, Beardifier> beardifierMap) {
        
        List<CompletableFuture<ChunkBenchmarkResult>> futures = new ArrayList<>();
        
        for (ChunkPos pos : chunks) {
            Beardifier beardifier = beardifierMap.get(pos);
            CompletableFuture<ChunkBenchmarkResult> future = CompletableFuture.supplyAsync(() -> {
                return processChunk(pos, noiseGen, randomState, settings, 
                    biomeSource, noiseSettings, fluidPicker, biomeRegistry,
                    beardifier);
            }, executor);
            futures.add(future);
        }
        
        // 等待所有完成
        CompletableFuture.allOf(futures.toArray(new CompletableFuture[0])).join();
        
        // 收集結果
        List<ChunkBenchmarkResult> results = new ArrayList<>();
        for (var future : futures) {
            results.add(future.join());
        }
        return results;
    }
    
    /**
     * 並行執行迭代並導出數據
     * 使用預創建的 Beardifier 實例
     */
    private List<ChunkBenchmarkResult> runParallelIterationWithExport(
            ExecutorService executor,
            NoiseBasedChunkGenerator noiseGen,
            RandomState randomState,
            NoiseGeneratorSettings settings,
            BiomeSource biomeSource,
            NoiseSettings noiseSettings,
            Aquifer.FluidPicker fluidPicker,
            Registry<Biome> biomeRegistry,
            List<ChunkPos> chunks,
            Path exportDir,
            Map<ChunkPos, Beardifier> beardifierMap) {
        
        Path biomeDir = exportDir.resolve("biome_results");
        Path blockDir = exportDir.resolve("block_results");
        Path aquiferDir = exportDir.resolve("aquifer_results");
        
        List<CompletableFuture<ChunkBenchmarkResult>> futures = new ArrayList<>();
        
        for (ChunkPos pos : chunks) {
            Beardifier beardifier = beardifierMap.get(pos);
            CompletableFuture<ChunkBenchmarkResult> future = CompletableFuture.supplyAsync(() -> {
                ChunkBenchmarkResult result = new ChunkBenchmarkResult();
                result.chunkX = pos.x;
                result.chunkZ = pos.z;
                
                // 創建 NoiseChunk (使用預創建的 Beardifier)
                NoiseChunk noiseChunk = NoiseChunk.forChunk(
                    createMockChunkAccess(pos, noiseSettings),
                    randomState,
                    beardifier,
                    settings,
                    fluidPicker,
                    Blender.empty()
                );
                
                // Phase 1: Biome
                long biomeStart = System.nanoTime();
                Climate.Sampler climateSampler = noiseChunk.cachedClimateSampler(
                    randomState.router(), settings.spawnTarget());
                short[] biomeData = sampleBiomes(biomeRegistry, biomeSource, climateSampler, pos);
                result.biomeNanos = System.nanoTime() - biomeStart;
                
                // Phase 2: Block
                long noiseStart = System.nanoTime();
                short[] blockData = generateBlocks(noiseChunk, noiseSettings, settings, pos);
                result.noiseNanos = System.nanoTime() - noiseStart;
                
                // 立即導出 (同步寫入)
                try {
                    exportShortArray(biomeDir.resolve(
                        String.format("chunk_%d_%d.bin", pos.x, pos.z)), biomeData);
                    exportShortArray(blockDir.resolve(
                        String.format("chunk_%d_%d.bin", pos.x, pos.z)), blockData);
                    
                    // 導出 Aquifer Grid 數據 (用於偵錯)
                    Path aquiferPath = aquiferDir.resolve(String.format("chunk_%d_%d.csv", pos.x, pos.z));
                    exportAquiferGrid(noiseChunk, pos, aquiferPath, noiseSettings);
                    
                    // 導出 OreVein 噪聲網格 (用於 CPU vs GPU 比較)
                    Path veinDir = exportDir.resolve("vein_noise_grid");
                    Files.createDirectories(veinDir);
                    Path veinPath = veinDir.resolve(String.format("chunk_%d_%d.txt", pos.x, pos.z));
                    exportVeinNoiseGrid(randomState, pos, veinPath, noiseSettings);
                } catch (IOException e) {
                    LOGGER.error("Failed to export chunk {},{}: {}", pos.x, pos.z, e.getMessage());
                }
                
                return result;
            }, executor);
            futures.add(future);
        }
        
        CompletableFuture.allOf(futures.toArray(new CompletableFuture[0])).join();
        
        List<ChunkBenchmarkResult> results = new ArrayList<>();
        for (var future : futures) {
            results.add(future.join());
        }
        return results;
    }
    
    /**
     * 處理單個 chunk (供並行調用)
     * 接受預創建的 Beardifier，避免在工作線程上訪問 StructureManager
     */
    private ChunkBenchmarkResult processChunk(
            ChunkPos pos,
            NoiseBasedChunkGenerator noiseGen,
            RandomState randomState,
            NoiseGeneratorSettings settings,
            BiomeSource biomeSource,
            NoiseSettings noiseSettings,
            Aquifer.FluidPicker fluidPicker,
            Registry<Biome> biomeRegistry,
            Beardifier beardifier) {
        
        ChunkBenchmarkResult result = new ChunkBenchmarkResult();
        result.chunkX = pos.x;
        result.chunkZ = pos.z;
        
        // 創建 NoiseChunk (使用預創建的 Beardifier)
        NoiseChunk noiseChunk = NoiseChunk.forChunk(
            createMockChunkAccess(pos, noiseSettings),
            randomState,
            beardifier,
            settings,
            fluidPicker,
            Blender.empty()
        );
        
        // Phase 1: Biome
        long biomeStart = System.nanoTime();
        Climate.Sampler climateSampler = noiseChunk.cachedClimateSampler(
            randomState.router(), settings.spawnTarget());
        sampleBiomesNoCollect(biomeSource, climateSampler, pos);
        result.biomeNanos = System.nanoTime() - biomeStart;
        
        // Phase 2: Block
        long noiseStart = System.nanoTime();
        generateBlocksNoCollect(noiseChunk, noiseSettings, settings, pos);
        result.noiseNanos = System.nanoTime() - noiseStart;
        
        return result;
    }
    
    // ========================================================================
    // Beardifier 數據收集與導出
    // ========================================================================
    
    /**
     * 收集單個 chunk 的 Beardifier 數據
     */
    private BeardifierChunkInfo collectBeardifierData(StructureManager structureManager, 
                                                       ChunkPos pos, int minY, int maxY) {
        BeardifierChunkInfo info = new BeardifierChunkInfo();
        info.chunkX = pos.x;
        info.chunkZ = pos.z;
        
        Beardifier beardifier = Beardifier.forStructuresInChunk(structureManager, pos);
        if (beardifier == Beardifier.EMPTY) {
            info.affectedSectionMask = 0;
            return info;
        }
        
        // 通過 AT 訪問 protected 字段
        for (Beardifier.Rigid rigid : beardifier.pieces) {
            RigidInfo ri = new RigidInfo();
            BoundingBox box = rigid.box();
            ri.minX = box.minX();
            ri.minY = box.minY();
            ri.minZ = box.minZ();
            ri.maxX = box.maxX();
            ri.maxY = box.maxY();
            ri.maxZ = box.maxZ();
            ri.groundLevelDelta = rigid.groundLevelDelta();
            ri.terrainAdjustment = terrainAdjustmentToInt(rigid.terrainAdjustment());
            info.rigids.add(ri);
        }
        
        for (JigsawJunction junction : beardifier.junctions) {
            JunctionInfo ji = new JunctionInfo();
            ji.sourceX = junction.getSourceX();
            ji.sourceGroundY = junction.getSourceGroundY();
            ji.sourceZ = junction.getSourceZ();
            info.junctions.add(ji);
        }
        
        // 計算 affectedSectionMask：哪些 section 受 Beardifier 影響
        info.affectedSectionMask = computeAffectedSectionMask(info, minY, maxY);
        
        return info;
    }
    
    /**
     * TerrainAdjustment → int (與 C++ BeardifierRigid::TerrainAdjustmentType 對齊)
     */
    private static int terrainAdjustmentToInt(TerrainAdjustment ta) {
        return switch (ta) {
            case NONE -> 0;
            case BURY -> 1;
            case BEARD_THIN -> 2;
            case BEARD_BOX -> 3;
            case ENCAPSULATE -> 4;
        };
    }
    
    /**
     * 計算受 Beardifier 影響的 section 位掩碼。
     * Beardifier 影響範圍是結構 BoundingBox ± 12 blocks (BEARD_KERNEL_RADIUS)。
     */
    private static int computeAffectedSectionMask(BeardifierChunkInfo info, int minY, int maxY) {
        int mask = 0;
        int sectionsPerColumn = (maxY - minY) / 16;
        int minSectionY = minY >> 4;
        
        for (RigidInfo rigid : info.rigids) {
            // 影響範圍: [minY - 12, maxY + 12]
            int affMinY = rigid.minY - 12;
            int affMaxY = rigid.maxY + 12;
            for (int s = 0; s < sectionsPerColumn && s < 24; s++) {
                int secMinY = (minSectionY + s) * 16;
                int secMaxY = secMinY + 15;
                if (affMaxY >= secMinY && affMinY <= secMaxY) {
                    mask |= (1 << s);
                }
            }
        }
        
        for (JunctionInfo junction : info.junctions) {
            // Junction 影響 Y 範圍約 ±12
            int affMinY = junction.sourceGroundY - 12;
            int affMaxY = junction.sourceGroundY + 12;
            for (int s = 0; s < sectionsPerColumn && s < 24; s++) {
                int secMinY = (minSectionY + s) * 16;
                int secMaxY = secMinY + 15;
                if (affMaxY >= secMinY && affMinY <= secMaxY) {
                    mask |= (1 << s);
                }
            }
        }
        
        return mask;
    }
    
    /**
     * 導出 Beardifier 數據為二進制文件
     * 
     * 格式: BeardifierChunkData header (24B) + Rigid[] (32B each) + Junction[] (12B each)
     * 與 C++ BeardifierChunkData / BeardifierRigid / BeardifierJunction 完全對齊
     */
    private static void exportBeardifierBinary(Path dir, BeardifierChunkInfo info) throws IOException {
        int rigidBytes = info.rigids.size() * 32;
        int junctionBytes = info.junctions.size() * 12;
        int totalBytes = 24 + rigidBytes + junctionBytes;
        
        ByteBuffer buf = ByteBuffer.allocate(totalBytes).order(ByteOrder.LITTLE_ENDIAN);
        
        // Header (24 bytes) — matches BeardifierChunkData struct
        buf.putInt(info.chunkX);
        buf.putInt(info.chunkZ);
        buf.putInt(info.affectedSectionMask);
        buf.putInt(info.rigids.size());
        buf.putInt(info.junctions.size());
        buf.putInt(0); // reserved
        
        // Rigid[] (32 bytes each) — matches BeardifierRigid struct
        for (RigidInfo ri : info.rigids) {
            buf.putInt(ri.minX);
            buf.putInt(ri.minY);
            buf.putInt(ri.minZ);
            buf.putInt(ri.maxX);
            buf.putInt(ri.maxY);
            buf.putInt(ri.maxZ);
            buf.putInt(ri.groundLevelDelta);
            buf.putInt(ri.terrainAdjustment);
        }
        
        // Junction[] (12 bytes each) — matches BeardifierJunction struct
        for (JunctionInfo ji : info.junctions) {
            buf.putInt(ji.sourceX);
            buf.putInt(ji.sourceGroundY);
            buf.putInt(ji.sourceZ);
        }
        
        Path filePath = dir.resolve(String.format("chunk_%d_%d.bin", info.chunkX, info.chunkZ));
        Files.write(filePath, buf.array(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
    }
    
    /**
     * 導出並行測試的 metadata
     */
    private void exportParallelMetadata(Path exportDir, long seed, int chunkCount, 
                                        List<ChunkBenchmarkResult> results,
                                        double biomeMs, double blockMs, double wallTimeMs,
                                        int maxConcurrency, int workerThreads,
                                        List<BeardifierChunkInfo> beardifierInfos) {
        try {
            StringBuilder json = new StringBuilder();
            json.append("{\n");
            json.append("  \"mode\": \"parallel\",\n");
            json.append("  \"seed\": ").append(seed).append(",\n");
            json.append("  \"centerX\": ").append(centerX).append(",\n");
            json.append("  \"centerZ\": ").append(centerZ).append(",\n");
            json.append("  \"radius\": ").append(radius).append(",\n");
            json.append("  \"iterations\": ").append(iterations).append(",\n");
            json.append("  \"measuredIterations\": ").append(iterations - 1).append(",\n");
            json.append("  \"chunkCount\": ").append(chunkCount).append(",\n");
            json.append("  \"parallelConfig\": {\n");
            json.append("    \"maxConcurrency\": ").append(maxConcurrency).append(",\n");
            json.append("    \"workerThreads\": ").append(workerThreads).append(",\n");
            json.append("    \"executor\": \"Executors.newFixedThreadPool(maxConcurrency)\"\n");
            json.append("  },\n");
            json.append("  \"sectionsPerChunk\": 24,\n");
            json.append("  \"blocksPerSection\": 4096,\n");
            json.append("  \"biomeQuartsPerSection\": 64,\n");
            json.append("  \"statistics\": {\n");
            json.append("    \"wallTimeMs\": ").append(wallTimeMs).append(",\n");
            json.append("    \"effectiveChunksPerSec\": ").append(chunkCount * 1000.0 / wallTimeMs).append(",\n");
            json.append("    \"sumBiomePhaseMs\": ").append(biomeMs).append(",\n");
            json.append("    \"sumBlockPhaseMs\": ").append(blockMs).append(",\n");
            json.append("    \"singleThreadEquivalentBiomeChunksPerSec\": ").append(chunkCount * 1000.0 / biomeMs).append(",\n");
            json.append("    \"singleThreadEquivalentBlockChunksPerSec\": ").append(chunkCount * 1000.0 / blockMs).append("\n");
            json.append("  },\n");
            
            // Beardifier 統計
            long beardifierCount = beardifierInfos.stream().filter(BeardifierChunkInfo::hasBeardifier).count();
            int totalRigids = beardifierInfos.stream().mapToInt(b -> b.rigids.size()).sum();
            int totalJunctions = beardifierInfos.stream().mapToInt(b -> b.junctions.size()).sum();
            json.append("  \"beardifierStats\": {\n");
            json.append("    \"chunksWithBeardifier\": ").append(beardifierCount).append(",\n");
            json.append("    \"totalRigids\": ").append(totalRigids).append(",\n");
            json.append("    \"totalJunctions\": ").append(totalJunctions).append("\n");
            json.append("  },\n");
            
            json.append("  \"firstIterationTiming\": [\n");
            
            for (int i = 0; i < results.size(); i++) {
                var r = results.get(i);
                // 查找對應的 beardifier info
                BeardifierChunkInfo bInfo = beardifierInfos.get(i);
                json.append("    {\"x\": ").append(r.chunkX)
                    .append(", \"z\": ").append(r.chunkZ)
                    .append(", \"biomeNanos\": ").append(r.biomeNanos)
                    .append(", \"blockNanos\": ").append(r.noiseNanos);
                if (bInfo.hasBeardifier()) {
                    json.append(", \"hasBeardifier\": true")
                        .append(", \"beardifierMask\": ").append(bInfo.affectedSectionMask)
                        .append(", \"rigidCount\": ").append(bInfo.rigids.size())
                        .append(", \"junctionCount\": ").append(bInfo.junctions.size());
                }
                json.append("}");
                if (i < results.size() - 1) json.append(",");
                json.append("\n");
            }
            
            json.append("  ]\n");
            json.append("}\n");
            
            Files.writeString(exportDir.resolve("metadata.json"), json.toString(),
                StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            LOGGER.info("Parallel metadata exported to: {}", exportDir);
            
        } catch (IOException e) {
            LOGGER.error("Failed to export parallel metadata: {}", e.getMessage());
        }
    }
}
