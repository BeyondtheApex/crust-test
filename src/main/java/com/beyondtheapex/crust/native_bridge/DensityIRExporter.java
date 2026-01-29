package com.beyondtheapex.crust.native_bridge;

import net.minecraft.core.Holder;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.ResourceKey;
import net.minecraft.resources.Identifier;
import net.minecraft.server.MinecraftServer;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.biome.MultiNoiseBiomeSource;
import com.beyondtheapex.crust.mixin.server.MultiNoiseBiomeSourceAccessor;
import net.minecraft.world.level.chunk.ChunkGenerator;
import net.minecraft.world.level.levelgen.DensityFunction;
import net.minecraft.world.level.levelgen.DensityFunctions;
import net.minecraft.world.level.levelgen.NoiseBasedChunkGenerator;
import net.minecraft.world.level.levelgen.NoiseRouter;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.synth.PerlinSimplexNoise;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;
import java.util.function.BiConsumer;

/**
 * 导出 DensityIR 二进制文件和 CSV 测试用例
 * 
 * 用于脱离游戏环境的独立 C++ 测试
 * 
 * 导出目录结构:
 *   run/crust_dumps/ir_export/
 *     ├── barrierNoise.bin          // IR 二进制
 *     ├── barrierNoise.csv          // 测试用例: x,y,z,expected
 *     ├── temperature.bin
 *     ├── temperature.csv
 *     ├── ...
 *     └── metadata.json             // 种子、版本等信息
 */
public class DensityIRExporter {
    
    private static final Logger LOGGER = LoggerFactory.getLogger(DensityIRExporter.class);
    
    // 每个函数的测试点数量
    private static final int SAMPLES_PER_FUNCTION = 1000;
    
    // 导出目录
    private static final String EXPORT_DIR = "crust_dumps/ir_export";
    
    private final DensityFunctionSerializer serializer = new DensityFunctionSerializer();
    private final List<ExportResult> results = new ArrayList<>();
    
    /**
     * 单个函数的导出结果
     */
    public static class ExportResult {
        public final String name;
        public final int irBytes;
        public final int testCases;
        public final boolean success;
        public final String error;
        
        public ExportResult(String name, int irBytes, int testCases, boolean success, String error) {
            this.name = name;
            this.irBytes = irBytes;
            this.testCases = testCases;
            this.success = success;
            this.error = error;
        }
    }
    
    /**
     * 获取导出结果列表
     */
    public List<ExportResult> getResults() {
        return results;
    }
    
    /**
     * 导出服务器实例的所有 NoiseRouter 函数
     * 
     * @param server MinecraftServer 实例
     * @param progressCallback 进度回调 (name, message)
     * @return 成功导出的函数数量
     */
    public int exportAll(MinecraftServer server, BiConsumer<String, String> progressCallback) {
        results.clear();
        
        // 获取 Overworld
        var level = server.getLevel(Level.OVERWORLD);
        if (level == null) {
            LOGGER.error("Cannot get overworld level");
            return 0;
        }
        
        ChunkGenerator generator = level.getChunkSource().getGenerator();
        if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
            LOGGER.error("Not a NoiseBasedChunkGenerator");
            return 0;
        }
        
        // 获取 RandomState 和 NoiseRouter
        long seed = level.getSeed();
        RandomState randomState = level.getChunkSource().randomState();
        NoiseRouter router = randomState.router();
        
        // 创建导出目录
        Path exportDir = Path.of(EXPORT_DIR);
        try {
            Files.createDirectories(exportDir);
        } catch (IOException e) {
            LOGGER.error("Failed to create export directory: {}", e.getMessage());
            return 0;
        }
        
        LOGGER.info("========== Exporting NoiseRouter IR ==========");
        LOGGER.info("Seed: {}", seed);
        LOGGER.info("Export directory: {}", exportDir.toAbsolutePath());
        
        if (progressCallback != null) {
            progressCallback.accept("init", "开始导出 NoiseRouter...");
        }
        
        // 导出所有 NoiseRouter 函数
        int successCount = 0;
        
        successCount += exportFunction("barrierNoise", router.barrierNoise(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("fluidLevelFloodednessNoise", router.fluidLevelFloodednessNoise(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("fluidLevelSpreadNoise", router.fluidLevelSpreadNoise(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("lavaNoise", router.lavaNoise(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("temperature", router.temperature(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("vegetation", router.vegetation(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("continents", router.continents(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("erosion", router.erosion(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("depth", router.depth(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("ridges", router.ridges(), exportDir, progressCallback) ? 1 : 0;
        // MC 1.21.11: initialDensityWithoutJaggedness -> preliminarySurfaceLevel
        successCount += exportFunction("preliminarySurfaceLevel", router.preliminarySurfaceLevel(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("finalDensity", router.finalDensity(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("veinToggle", router.veinToggle(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("veinRidged", router.veinRidged(), exportDir, progressCallback) ? 1 : 0;
        successCount += exportFunction("veinGap", router.veinGap(), exportDir, progressCallback) ? 1 : 0;
        
        // 导出 metadata.json
        exportMetadata(exportDir, seed, successCount);
        
        LOGGER.info("========== Export Complete: {}/15 functions ==========", successCount);
        
        if (progressCallback != null) {
            progressCallback.accept("done", String.format("导出完成: %d/15 个函数", successCount));
        }
        
        return successCount;
    }
    
    /**
     * 导出单个 DensityFunction
     * 
     * @param name 函数名称
     * @param func DensityFunction 实例
     * @param exportDir 导出目录
     * @param progressCallback 进度回调
     * @return 是否成功
     */
    private boolean exportFunction(String name, DensityFunction func, Path exportDir, 
                                   BiConsumer<String, String> progressCallback) {
        LOGGER.info("Exporting: {}", name);
        
        if (progressCallback != null) {
            progressCallback.accept(name, "正在导出 " + name + "...");
        }
        
        try {
            // 1. 序列化为 IR 二进制
            byte[] irData = serializer.serialize(func);
            Path irPath = exportDir.resolve(name + ".bin");
            Files.write(irPath, irData, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            LOGGER.info("  IR binary: {} bytes -> {}", irData.length, irPath.getFileName());
            
            // 2. 生成测试用例 CSV
            List<TestCase> testCases = generateTestCases(func);
            Path csvPath = exportDir.resolve(name + ".csv");
            writeTestCasesCSV(csvPath, testCases);
            LOGGER.info("  Test cases: {} points -> {}", testCases.size(), csvPath.getFileName());
            
            results.add(new ExportResult(name, irData.length, testCases.size(), true, null));
            return true;
            
        } catch (Exception e) {
            LOGGER.error("  Failed to export {}: {}", name, e.getMessage());
            results.add(new ExportResult(name, 0, 0, false, e.getMessage()));
            return false;
        }
    }
    
    /**
     * 单个测试用例
     */
    private static class TestCase {
        int x, y, z;
        double expected;
        
        TestCase(int x, int y, int z, double expected) {
            this.x = x;
            this.y = y;
            this.z = z;
            this.expected = expected;
        }
    }
    
    /**
     * 生成测试用例
     * 使用与 DensityIRValidator 相同的坐标模式
     */
    private List<TestCase> generateTestCases(DensityFunction func) {
        List<TestCase> cases = new ArrayList<>();
        Random rand = new Random(42);  // 确定性种子，保证可重复
        
        // Pattern 1: 随机采样 (40%)
        for (int i = 0; i < SAMPLES_PER_FUNCTION * 0.4; i++) {
            int x = rand.nextInt(16384) - 8192;
            int y = rand.nextInt(384) - 64;
            int z = rand.nextInt(16384) - 8192;
            double value = evaluateVanilla(func, x, y, z);
            cases.add(new TestCase(x, y, z, value));
        }
        
        // Pattern 2: Y轴扫描 (重要的地形生成)
        int[][] xzPositions = {{0, 0}, {100, 100}, {-100, -100}, {1000, 1000}, {-5000, 3000}};
        for (int[] xz : xzPositions) {
            for (int y = -64; y <= 320; y += 4) {
                double value = evaluateVanilla(func, xz[0], y, xz[1]);
                cases.add(new TestCase(xz[0], y, xz[1], value));
            }
        }
        
        // Pattern 3: 区块边界 (每16格)
        for (int cx = -10; cx <= 10; cx++) {
            for (int cz = -10; cz <= 10; cz++) {
                int x = cx * 16;
                int z = cz * 16;
                cases.add(new TestCase(x, 64, z, evaluateVanilla(func, x, 64, z)));
                cases.add(new TestCase(x, 0, z, evaluateVanilla(func, x, 0, z)));
            }
        }
        
        // Pattern 4: 原点附近密集采样
        for (int x = -32; x <= 32; x += 2) {
            for (int z = -32; z <= 32; z += 2) {
                double value = evaluateVanilla(func, x, 64, z);
                cases.add(new TestCase(x, 64, z, value));
            }
        }
        
        // Pattern 5: 极端坐标 (与 DensityIRValidator 一致)
        int[] extremeCoords = {0, 1, -1, 16, -16, 100, -100, 1000, -1000, 10000, -10000};
        for (int x : extremeCoords) {
            for (int z : extremeCoords) {
                for (int y : new int[]{-64, 0, 64, 128, 256, 320}) {
                    cases.add(new TestCase(x, y, z, evaluateVanilla(func, x, y, z)));
                }
            }
        }
        
        // Pattern 6: 超极端坐标 (世界边界附近)
        int[] superExtremes = {-30000000, -1000000, -10000, 10000, 1000000, 30000000};
        for (int ext : superExtremes) {
            cases.add(new TestCase(ext, 64, 0, evaluateVanilla(func, ext, 64, 0)));
            cases.add(new TestCase(0, 64, ext, evaluateVanilla(func, 0, 64, ext)));
        }
        
        return cases;
    }
    /**
     * ???? DensityFunction
     */
    private double evaluateVanilla(DensityFunction func, int x, int y, int z) {
        DensityFunction.SinglePointContext ctx = new DensityFunction.SinglePointContext(x, y, z);
        return func.compute(ctx);
    }

    /**
     * ??????? CSV ??
     */
    private void writeTestCasesCSV(Path path, List<TestCase> cases) throws IOException {
        StringBuilder sb = new StringBuilder();
        sb.append("x,y,z,expected\n");
        for (TestCase tc : cases) {
            // ????????????
            sb.append(tc.x).append(",")
              .append(tc.y).append(",")
              .append(tc.z).append(",")
              .append(String.format("%.17g", tc.expected))
              .append("\n");
        }
        Files.writeString(path, sb.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
    }

    /**
     * ????? JSON
     */
    private void exportMetadata(Path exportDir, long seed, int successCount) {
        try {
            StringBuilder json = new StringBuilder();
            json.append("{\n");
            json.append("  \"seed\": ").append(seed).append(",\n");
            json.append("  \"version\": 5,\n");
            json.append("  \"exportTime\": \"").append(java.time.Instant.now()).append("\",\n");
            json.append("  \"samplesPerFunction\": ").append(SAMPLES_PER_FUNCTION).append(",\n");
            json.append("  \"successCount\": ").append(successCount).append(",\n");
            json.append("  \"totalFunctions\": 15,\n");
            json.append("  \"functions\": [\n");

            for (int i = 0; i < results.size(); i++) {
                ExportResult r = results.get(i);
                json.append("    {\n");
                json.append("      \"name\": \"").append(r.name).append("\",\n");
                json.append("      \"irBytes\": ").append(r.irBytes).append(",\n");
                json.append("      \"testCases\": ").append(r.testCases).append(",\n");
                json.append("      \"success\": ").append(r.success);
                if (r.error != null) {
                    json.append(",\n      \"error\": \"").append(r.error.replace("\"", "\\\"")).append("\"");
                }
                json.append("\n    }");
                if (i < results.size() - 1) json.append(",");
                json.append("\n");
            }

            json.append("  ]\n");
            json.append("}\n");

            Path metaPath = exportDir.resolve("metadata.json");
            Files.writeString(metaPath, json.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            LOGGER.info("Metadata written to: {}", metaPath);

        } catch (IOException e) {
            LOGGER.error("Failed to write metadata: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // BiomeSearchTree 导出 (v6)
    // ========================================================================
    
    /**
     * 导出 BiomeSearchTree 数据和测试用例
     * 
     * 导出文件:
     *   - biomeSearchTree.bin : BiomeEntry 二进制数据
     *   - biomeSearchTree.csv : 测试用例 (temp,humid,cont,eros,depth,weird,expectedBiomeId,biomeName)
     *   - biomeRegistry.csv  : biomeId -> 生物群系名称映射
     * 
     * @param server MinecraftServer 实例
     * @param progressCallback 进度回调
     * @return 是否成功
     */
    public boolean exportBiomeSearchTree(MinecraftServer server, BiConsumer<String, String> progressCallback) {
        LOGGER.info("========== Exporting BiomeSearchTree ==========");
        
        if (progressCallback != null) {
            progressCallback.accept("biome_init", "正在导出 BiomeSearchTree...");
        }
        
        try {
            // 获取 Overworld
            var level = server.getLevel(Level.OVERWORLD);
            if (level == null) {
                LOGGER.error("Cannot get overworld level");
                return false;
            }
            
            ChunkGenerator generator = level.getChunkSource().getGenerator();
            if (!(generator instanceof NoiseBasedChunkGenerator noiseGen)) {
                LOGGER.error("Not a NoiseBasedChunkGenerator");
                return false;
            }
            
            // 获取 BiomeSource
            var biomeSource = noiseGen.getBiomeSource();
            if (!(biomeSource instanceof MultiNoiseBiomeSource mnbs)) {
                LOGGER.error("Not a MultiNoiseBiomeSource");
                return false;
            }
            
            // 获取 Climate.ParameterList (通过 mixin accessor 访问私有方法)
            Climate.ParameterList<Holder<Biome>> parameterList = ((MultiNoiseBiomeSourceAccessor)(Object)mnbs).invokeParameters();
            
            // MC 1.21.11: registryOrThrow -> lookupOrThrow
            Registry<Biome> biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
            
            // 创建导出目录
            Path exportDir = Path.of(EXPORT_DIR);
            Files.createDirectories(exportDir);
            
            // 1. 导出 BiomeEntry 二进制 (与 DensityFunctionSerializer 格式一致)
            exportBiomeEntriesBinary(parameterList, biomeRegistry, exportDir);
            
            // 2. 导出 biome 注册表映射
            exportBiomeRegistry(biomeRegistry, exportDir);
            
            // 3. 生成并导出测试用例
            exportBiomeTestCases(parameterList, biomeRegistry, level.getChunkSource().randomState(), exportDir);
            
            LOGGER.info("========== BiomeSearchTree Export Complete ==========");
            
            if (progressCallback != null) {
                progressCallback.accept("biome_done", "BiomeSearchTree 导出完成");
            }
            
            return true;
            
        } catch (Exception e) {
            LOGGER.error("Failed to export BiomeSearchTree: {}", e.getMessage(), e);
            if (progressCallback != null) {
                progressCallback.accept("biome_error", "BiomeSearchTree 导出失败: " + e.getMessage());
            }
            return false;
        }
    }
    
    /**
     * 导出 BiomeEntry 二进制数据
     * 格式与 DensityFunctionSerializer.BiomeEntryData 一致 (112 bytes per entry)
     */
    private void exportBiomeEntriesBinary(Climate.ParameterList<Holder<Biome>> parameterList,
                                          Registry<Biome> biomeRegistry, Path exportDir) throws IOException {
        var entries = parameterList.values();
        int entryCount = entries.size();
        
        // 每个 BiomeEntry = 112 bytes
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
        
        Path binPath = exportDir.resolve("biomeSearchTree.bin");
        Files.write(binPath, buffer.array(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
        LOGGER.info("Exported {} biome entries ({} bytes) to {}", entryCount, buffer.capacity(), binPath.getFileName());
    }
    
    /**
     * 导出 biome 注册表映射
     */
    private void exportBiomeRegistry(Registry<Biome> biomeRegistry, Path exportDir) throws IOException {
        StringBuilder sb = new StringBuilder();
        sb.append("biomeId,biomeName\n");
        
        for (var entry : biomeRegistry.entrySet()) {
            int id = biomeRegistry.getId(entry.getValue());
            // MC 1.21.11: location() -> identifier()
            String name = entry.getKey().identifier().toString();
            sb.append(id).append(",").append(name).append("\n");
        }
        
        Path csvPath = exportDir.resolve("biomeRegistry.csv");
        Files.writeString(csvPath, sb.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
        LOGGER.info("Exported biome registry ({} entries) to {}", biomeRegistry.size(), csvPath.getFileName());
    }
    
    /**
     * 生成并导出 BiomeSearchTree 测试用例
     * 使用 NoiseRouter 采样真实气候参数
     */
    private void exportBiomeTestCases(Climate.ParameterList<Holder<Biome>> parameterList,
                                      Registry<Biome> biomeRegistry,
                                      RandomState randomState, Path exportDir) throws IOException {
        NoiseRouter router = randomState.router();
        Climate.Sampler sampler = new Climate.Sampler(
            router.temperature(),
            router.vegetation(),
            router.continents(),
            router.erosion(),
            router.depth(),
            router.ridges(),
            randomState.sampler().spawnTarget()
        );
        
        List<BiomeTestCase> testCases = new ArrayList<>();
        Random rand = new Random(42);
        
        // Pattern 1: 随机世界坐标采样
        for (int i = 0; i < 500; i++) {
            int x = rand.nextInt(16384) - 8192;
            int y = rand.nextInt(320) - 64;
            int z = rand.nextInt(16384) - 8192;
            
            // 采样气候参数 (quartPos)
            Climate.TargetPoint target = sampler.sample(x >> 2, y >> 2, z >> 2);
            
            // 查找 biome
            Holder<Biome> biome = parameterList.findValue(target);
            int biomeId = biomeRegistry.getId(biome.value());
            String biomeName = biomeRegistry.getKey(biome.value()).toString();
            
            testCases.add(new BiomeTestCase(target, biomeId, biomeName));
        }
        
        // Pattern 2: Y轴扫描 (不同高度的 biome 变化)
        int[][] xzPositions = {{0, 0}, {1000, 1000}, {-2000, 3000}, {5000, -1000}};
        for (int[] xz : xzPositions) {
            for (int y = -64; y <= 256; y += 8) {
                Climate.TargetPoint target = sampler.sample(xz[0] >> 2, y >> 2, xz[1] >> 2);
                Holder<Biome> biome = parameterList.findValue(target);
                int biomeId = biomeRegistry.getId(biome.value());
                String biomeName = biomeRegistry.getKey(biome.value()).toString();
                testCases.add(new BiomeTestCase(target, biomeId, biomeName));
            }
        }
        
        // Pattern 3: 极端气候参数 (直接构造)
        float[] extremeValues = {-2.0f, -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, 2.0f};
        for (float temp : extremeValues) {
            for (float humid : new float[]{-1.0f, 0.0f, 1.0f}) {
                for (float cont : new float[]{-1.0f, 0.0f, 1.0f}) {
                    Climate.TargetPoint target = Climate.target(temp, humid, cont, 0.0f, 0.0f, 0.0f);
                    Holder<Biome> biome = parameterList.findValue(target);
                    int biomeId = biomeRegistry.getId(biome.value());
                    String biomeName = biomeRegistry.getKey(biome.value()).toString();
                    testCases.add(new BiomeTestCase(target, biomeId, biomeName));
                }
            }
        }
        
        // 写入 CSV
        StringBuilder sb = new StringBuilder();
        sb.append("temperature,humidity,continentalness,erosion,depth,weirdness,expectedBiomeId,biomeName\n");
        for (BiomeTestCase tc : testCases) {
            sb.append(tc.target.temperature()).append(",");
            sb.append(tc.target.humidity()).append(",");
            sb.append(tc.target.continentalness()).append(",");
            sb.append(tc.target.erosion()).append(",");
            sb.append(tc.target.depth()).append(",");
            sb.append(tc.target.weirdness()).append(",");
            sb.append(tc.expectedBiomeId).append(",");
            sb.append(tc.biomeName).append("\n");
        }
        
        Path csvPath = exportDir.resolve("biomeSearchTree.csv");
        Files.writeString(csvPath, sb.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
        LOGGER.info("Exported {} biome test cases to {}", testCases.size(), csvPath.getFileName());
    }
    
    /**
     * Biome 测试用例
     */
    private static class BiomeTestCase {
        Climate.TargetPoint target;
        int expectedBiomeId;
        String biomeName;
        
        BiomeTestCase(Climate.TargetPoint target, int expectedBiomeId, String biomeName) {
            this.target = target;
            this.expectedBiomeId = expectedBiomeId;
            this.biomeName = biomeName;
        }
    }
    
    // ========================================================================
    // PerlinSimplexNoise 导出 (装饰阶段噪声)
    // ========================================================================
    
    /**
     * 导出 PerlinSimplexNoise 数据和测试用例
     * 用于装饰阶段的植被/温度噪声
     */
    public boolean exportPerlinSimplexNoise(MinecraftServer server, BiConsumer<String, String> progressCallback) {
        LOGGER.info("========== Exporting PerlinSimplexNoise ==========");
        
        if (progressCallback != null) {
            progressCallback.accept("perlin_simplex", "正在导出 PerlinSimplexNoise...");
        }
        
        try {
            Path exportDir = Path.of(EXPORT_DIR);
            Files.createDirectories(exportDir);
            
            // 使用固定种子创建测试用的 PerlinSimplexNoise
            net.minecraft.util.RandomSource rng = 
                new net.minecraft.world.level.levelgen.XoroshiroRandomSource(12345L);
            
            // 测试不同八度配置
            int[][] octaveConfigs = {
                {0},                       // 单八度
                {0, 1},                    // 两个连续八度
                {-2, -1, 0},               // 三个负八度
                {-4, -3, -2, -1, 0, 1}     // 六个八度 (典型植被噪声)
            };
            
            int successCount = 0;
            for (int[] octaves : octaveConfigs) {
                if (exportPerlinSimplexNoiseConfig(rng.fork(), octaves, exportDir)) {
                    successCount++;
                }
            }
            
            LOGGER.info("Exported {}/{} PerlinSimplexNoise configs", successCount, octaveConfigs.length);
            results.add(new ExportResult("PerlinSimplexNoise", 0, successCount * 100, 
                successCount == octaveConfigs.length, null));
            
            if (progressCallback != null) {
                progressCallback.accept("perlin_simplex_done", 
                    String.format("PerlinSimplexNoise 导出完成: %d/%d", successCount, octaveConfigs.length));
            }
            
            return successCount == octaveConfigs.length;
            
        } catch (Exception e) {
            LOGGER.error("Failed to export PerlinSimplexNoise: {}", e.getMessage(), e);
            results.add(new ExportResult("PerlinSimplexNoise", 0, 0, false, e.getMessage()));
            return false;
        }
    }
    
    private boolean exportPerlinSimplexNoiseConfig(net.minecraft.util.RandomSource rng, 
                                                    int[] octaves, Path exportDir) {
        String configName = "perlinSimplex_oct" + octaves.length;
        try {
            // 创建 PerlinSimplexNoise
            PerlinSimplexNoise noise = new PerlinSimplexNoise(rng, 
                it.unimi.dsi.fastutil.ints.IntArrayList.wrap(octaves));
            
            // 序列化到 IR
            DensityFunctionSerializer testSerializer = new DensityFunctionSerializer();
            testSerializer.addPerlinSimplexNoise(noise);
            byte[] irData = testSerializer.serializePreservingPerlinSimplex(DensityFunctions.constant(0.0));
            
            // 写入 .bin 文件
            Path binPath = exportDir.resolve(configName + ".bin");
            Files.write(binPath, irData, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            // 生成测试用例
            List<PerlinSimplexTestCase> testCases = new ArrayList<>();
            double[] testCoords = {0, 0, 1, 1, -1, -1, 100, 100, -100, 200, 0.5, 0.5, 
                                   -0.5, 0.25, 1000, -1000, 0.001, 0.001, 123.456, 789.012};
            
            for (int i = 0; i < testCoords.length; i += 2) {
                double x = testCoords[i], y = testCoords[i + 1];
                // 测试两种模式
                testCases.add(new PerlinSimplexTestCase(x, y, false, noise.getValue(x, y, false)));
                testCases.add(new PerlinSimplexTestCase(x, y, true, noise.getValue(x, y, true)));
            }
            
            // 写入 .csv 文件
            StringBuilder sb = new StringBuilder();
            sb.append("x,y,useNoiseOffsets,expected\n");
            for (PerlinSimplexTestCase tc : testCases) {
                sb.append(String.format("%.17g,%.17g,%d,%.17g\n", 
                    tc.x, tc.y, tc.useOffsets ? 1 : 0, tc.expected));
            }
            Path csvPath = exportDir.resolve(configName + ".csv");
            Files.writeString(csvPath, sb.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            LOGGER.info("  Exported {}: {} bytes, {} test cases", configName, irData.length, testCases.size());
            return true;
            
        } catch (Exception e) {
            LOGGER.error("  Failed to export {}: {}", configName, e.getMessage());
            return false;
        }
    }
    
    private static class PerlinSimplexTestCase {
        double x, y;
        boolean useOffsets;
        double expected;
        
        PerlinSimplexTestCase(double x, double y, boolean useOffsets, double expected) {
            this.x = x; this.y = y; this.useOffsets = useOffsets; this.expected = expected;
        }
    }
    
    // ========================================================================
    // EndIslandDensityFunction 导出 (末地岛屿噪声)
    // ========================================================================
    
    /**
     * 导出 EndIslandDensityFunction 数据和测试用例
     * 用于末地维度的岛屿生成
     */
    public boolean exportEndIslandNoise(MinecraftServer server, BiConsumer<String, String> progressCallback) {
        LOGGER.info("========== Exporting EndIslandDensityFunction ==========");
        
        if (progressCallback != null) {
            progressCallback.accept("end_island", "正在导出 EndIslandDensityFunction...");
        }
        
        try {
            Path exportDir = Path.of(EXPORT_DIR);
            Files.createDirectories(exportDir);
            
            // 使用服务器种子创建 EndIslandDensityFunction
            long seed = server.getLevel(Level.OVERWORLD) != null 
                ? server.getLevel(Level.OVERWORLD).getSeed() : 12345L;
            
            DensityFunction func = DensityFunctions.endIslands(seed);
            
            // 序列化到 IR
            byte[] irData = serializer.serialize(func);
            Path binPath = exportDir.resolve("endIsland.bin");
            Files.write(binPath, irData, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            // 生成测试用例 (EndIsland 只使用 X 和 Z 坐标)
            List<EndIslandTestCase> testCases = new ArrayList<>();
            int[][] testCoords = {
                {0, 64, 0}, {100, 64, 100}, {-200, 64, -200},
                {1000, 64, 1000}, {500, 64, 600}, {0, 64, 1024},
                {1024, 64, 0}, {2000, 64, 2000}, {-3000, 64, 1500},
                {5000, 64, 5000}, {-10000, 64, -10000}
            };
            
            for (int[] coord : testCoords) {
                double value = func.compute(new DensityFunction.SinglePointContext(coord[0], coord[1], coord[2]));
                testCases.add(new EndIslandTestCase(coord[0], coord[1], coord[2], value));
            }
            
            // 额外随机采样
            Random rand = new Random(42);
            for (int i = 0; i < 100; i++) {
                int x = rand.nextInt(20000) - 10000;
                int z = rand.nextInt(20000) - 10000;
                double value = func.compute(new DensityFunction.SinglePointContext(x, 64, z));
                testCases.add(new EndIslandTestCase(x, 64, z, value));
            }
            
            // 写入 .csv 文件
            StringBuilder sb = new StringBuilder();
            sb.append("x,y,z,expected\n");
            for (EndIslandTestCase tc : testCases) {
                sb.append(String.format("%d,%d,%d,%.17g\n", tc.x, tc.y, tc.z, tc.expected));
            }
            Path csvPath = exportDir.resolve("endIsland.csv");
            Files.writeString(csvPath, sb.toString(), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
            
            LOGGER.info("Exported endIsland: {} bytes, {} test cases", irData.length, testCases.size());
            results.add(new ExportResult("endIsland", irData.length, testCases.size(), true, null));
            
            if (progressCallback != null) {
                progressCallback.accept("end_island_done", "EndIslandDensityFunction 导出完成");
            }
            
            return true;
            
        } catch (Exception e) {
            LOGGER.error("Failed to export EndIslandDensityFunction: {}", e.getMessage(), e);
            results.add(new ExportResult("endIsland", 0, 0, false, e.getMessage()));
            return false;
        }
    }
    
    private static class EndIslandTestCase {
        int x, y, z;
        double expected;
        
        EndIslandTestCase(int x, int y, int z, double expected) {
            this.x = x; this.y = y; this.z = z; this.expected = expected;
        }
    }
    
    // ========================================================================
    // 统一导出方法
    // ========================================================================
    
    /**
     * 导出所有内容：NoiseRouter、BiomeSearchTree、PerlinSimplexNoise、EndIsland
     * 
     * @param server MinecraftServer 实例
     * @param progressCallback 进度回调
     * @return 总成功数
     */
    public int exportEverything(MinecraftServer server, BiConsumer<String, String> progressCallback) {
        results.clear();
        int totalSuccess = 0;
        
        LOGGER.info("========== Exporting Everything ==========");
        
        if (progressCallback != null) {
            progressCallback.accept("start", "开始导出所有 IR 数据...");
        }
        
        // 1. NoiseRouter 函数 (15个)
        totalSuccess += exportAll(server, progressCallback);
        
        // 2. BiomeSearchTree
        if (exportBiomeSearchTree(server, progressCallback)) {
            totalSuccess++;
        }
        
        // 3. PerlinSimplexNoise
        if (exportPerlinSimplexNoise(server, progressCallback)) {
            totalSuccess++;
        }
        
        // 4. EndIslandDensityFunction
        if (exportEndIslandNoise(server, progressCallback)) {
            totalSuccess++;
        }
        
        LOGGER.info("========== Export Everything Complete: {} items ==========", totalSuccess);
        
        if (progressCallback != null) {
            progressCallback.accept("complete", String.format("全部导出完成: %d 项", totalSuccess));
        }
        
        return totalSuccess;
    }
}
