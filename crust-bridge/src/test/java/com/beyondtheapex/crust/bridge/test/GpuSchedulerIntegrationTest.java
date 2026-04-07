package com.beyondtheapex.crust.bridge.test;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustGpu;
import com.beyondtheapex.crust.bridge.native_bridge.CrustWorld;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import org.junit.jupiter.api.*;

import java.io.IOException;
import java.lang.foreign.*;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.*;

import static org.junit.jupiter.api.Assertions.*;

/**
 * Java 端 GPU Scheduler 集成测试。
 *
 * 严格按照 native TEST_F(WorldGeneratorTest, SchedulerIntegration) 的顺序初始化:
 * 1. 加载 DLL + 初始化 GPU
 * 2. 创建 World
 * 3. 设置种子 + Block IDs + Biome 搜索树 (在 IR 之前!)
 * 4. 初始化所有 VE IR (10-14 先于 0-9，确保 initWorldGenerator 时数据完整)
 * 5. 初始化 FinalDensity IR
 * 6. 启动 Scheduler + 创建 GPU Gen Service + 绑定 Ring
 * 7. 写入请求 + 轮询完成
 *
 * 运行方式: gradlew :crust-bridge:test --tests "*GpuSchedulerIntegrationTest"
 */
@TestMethodOrder(MethodOrderer.OrderAnnotation.class)
public class GpuSchedulerIntegrationTest {

    // ====== 常量 ======
    static final int WORLD_ID = 0;
    static final long WORLD_SEED = -8694908790437976172L;
    static final int CENTER_X = -9;
    static final int CENTER_Z = -22;
    static final int RADIUS = 128; // 大批量测试 (原 8)

    // Block IDs (来自 blockStateRegistry.json)
    static final short BLK_AIR = 0, BLK_STONE = 1, BLK_DEEPSLATE = 27722;
    static final short BLK_BEDROCK = 85, BLK_WATER = 86, BLK_LAVA = 102;
    static final short BLK_COPPER_ORE = 25111, BLK_RAW_COPPER = 29376, BLK_GRANITE = 2;
    static final short BLK_DS_IRON_ORE = 132, BLK_RAW_IRON = 29375, BLK_TUFF = 23250;

    // Aquifer seeds (来自 blockStateRegistry.json)
    static final int AQ_LOX = -1581119532, AQ_LOY = -991853206;
    static final int AQ_HIX = 1164671424, AQ_HIY = -707162109;
    // OreVein seeds
    static final int ORE_LOX = -47082846, ORE_LOY = 761112378;
    static final int ORE_HIX = -99586174, ORE_HIY = 1470637435;

    // Ring buffer 布局
    static final int HEADER_SIZE = 64;
    static final int REQUEST_SIZE = 32;
    static final int STATUS_PENDING = 1;
    static final int STATUS_COMPLETE = 3;
    static final int STATUS_ERROR = 4;

    // 路径
    static Path projectRoot;
    static Path irDir;
    static Path dllPath;
    static boolean gpuAvailable = false;

    // ====== VE IR 文件映射 ======
    static final String[] VE_IR_FILES = {
        "temperature.bin",             // 0
        "vegetation.bin",              // 1
        "continents.bin",              // 2
        "erosion.bin",                 // 3
        "ridges.bin",                  // 4
        null,                          // 5 = shift_x (constant 0)
        null,                          // 6 = shift_z (constant 0)
        "preliminarySurfaceLevel.bin", // 7
        "lavaNoise.bin",               // 8
        "fluidLevelFloodednessNoise.bin", // 9
        "barrierNoise.bin",            // 10
        "fluidLevelSpreadNoise.bin",   // 11
        "veinToggle.bin",              // 12
        "veinRidged.bin",              // 13
        "veinGap.bin",                 // 14
    };

    @BeforeAll
    static void initNative() throws Exception {
        // 解析项目根目录
        projectRoot = Path.of("").toAbsolutePath();
        // 如果 cwd 不是 crust 根目录，尝试向上查找
        if (!Files.exists(projectRoot.resolve("native"))) {
            projectRoot = Path.of("f:/code/mc/crust");
        }
        System.out.println("[Test] Project root: " + projectRoot);

        irDir = projectRoot.resolve(
            "run/crust_dumps/benchmark/parallel_benchmark_20260404_161233/ir");
        assertTrue(Files.exists(irDir), "IR directory not found: " + irDir);

        // 查找 DLL
        dllPath = projectRoot.resolve("run/native/crust_native.dll");
        if (!Files.exists(dllPath)) {
            dllPath = projectRoot.resolve("native/build/bin/Release/crust_native.dll");
        }
        if (!Files.exists(dllPath)) {
            dllPath = projectRoot.resolve("native/build/Release/crust_native.dll");
        }
        assertTrue(Files.exists(dllPath), "DLL not found: " + dllPath);

        // 通过 NativeLoader 初始化 (加载 DLL + 初始化 FFM + GPU)
        System.out.println("[Test] Loading DLL via NativeLoader: " + dllPath);
        boolean loaded = NativeLoader.initialize(dllPath);
        assertTrue(loaded, "NativeLoader.initialize failed");

        gpuAvailable = CrustGpu.isAvailable();
        System.out.println("[Test] GPU available: " + gpuAvailable);
        assertTrue(gpuAvailable, "GPU not available");
    }

    @AfterAll
    static void cleanup() {
        System.out.println("[Test] Cleaning up...");
        try {
            var stopInvoker = CrustNative.crust_schedulerStop.makeInvoker();
            stopInvoker.apply();
        } catch (Exception ignored) {}
        CrustWorld.destroyWorld(WORLD_ID);
        CrustGpu.shutdown();
    }

    @Test
    @Order(1)
    void schedulerIntegration() throws Throwable {
        System.out.println("======================================");
        System.out.println("GPU Scheduler Integration Test (Java)");
        System.out.println("======================================");

        // ====== Step 1: 创建 World ======
        System.out.println("[Step 1] Creating world...");
        long worldPtr = CrustWorld.createWorld(WORLD_ID, false);
        assertTrue(worldPtr != 0, "createWorld failed");
        System.out.println("  World created: ptr=0x" + Long.toHexString(worldPtr));

        // ====== Step 2: 设置种子 (在 IR 之前!) ======
        System.out.println("[Step 2] Setting seeds...");
        CrustNative.crust_setWorldSeed(WORLD_ID, WORLD_SEED);
        CrustNative.crust_setAquiferSeeds(WORLD_ID, AQ_LOX, AQ_LOY, AQ_HIX, AQ_HIY);
        CrustNative.crust_setOreVeinSeeds(WORLD_ID, ORE_LOX, ORE_LOY, ORE_HIX, ORE_HIY);

        // ====== Step 3: 设置 Block IDs (在 IR 之前!) ======
        System.out.println("[Step 3] Setting block IDs...");
        CrustNative.crust_setBlockIds(WORLD_ID,
            BLK_AIR, BLK_STONE, BLK_BEDROCK, BLK_WATER, BLK_LAVA, BLK_DEEPSLATE,
            BLK_COPPER_ORE, BLK_RAW_COPPER, BLK_GRANITE,
            BLK_DS_IRON_ORE, BLK_RAW_IRON, BLK_TUFF);

        // ====== Step 4: 设置 Biome 搜索树 (在 IR 之前!) ======
        System.out.println("[Step 4] Loading biome search tree...");
        byte[] biomeTreeData = loadBinary(irDir.resolve("biomeSearchTree.bin"));
        assertTrue(biomeTreeData.length > 0, "biomeSearchTree.bin empty");
        int biomeEntrySize = 112; // 每个 BiomeEntry 112 bytes
        int biomeCount = biomeTreeData.length / biomeEntrySize;
        System.out.println("  Biome entries: " + biomeCount);
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment nativeBiome = arena.allocate(biomeTreeData.length);
            nativeBiome.copyFrom(MemorySegment.ofArray(biomeTreeData));
            int res = CrustNative.crust_setBiomeSearchTree(
                WORLD_ID, nativeBiome, biomeTreeData.length, biomeCount);
            assertTrue(res != 0, "setBiomeSearchTree failed");
        }
        // ====== Step 5: 初始化所有 VE IRs (0-14) ======
        System.out.println("[Step 5] Loading VE IRs (0-14)...");
        byte[] constantIR = createConstantIR(0.0);

        for (int i = 0; i <= 14; i++) {
            byte[] data = loadVEIR(i, constantIR);
            assertTrue(CrustWorld.initIR(WORLD_ID,
                CrustWorld.IRType.values()[i], data),
                "IR " + i + " init failed");
            System.out.println("  IR " + i + " OK (" + data.length + " bytes)");
        }

        // ====== Step 6: 初始化 Depth IR (Aquifer 需要) ======
        System.out.println("[Step 6] Loading Depth IR...");
        Path depthPath = irDir.resolve("depth.bin");
        if (Files.exists(depthPath)) {
            byte[] depthData = loadBinary(depthPath);
            assertTrue(depthData.length > 0, "depth.bin empty");
            assertTrue(CrustWorld.initIR(WORLD_ID, CrustWorld.IRType.DEPTH, depthData),
                "Depth IR init failed");
            System.out.println("  Depth IR OK (" + depthData.length + " bytes)");
        } else {
            System.out.println("  depth.bin not found, skipping (aquifer may fail)");
        }

        // ====== Step 7: 初始化 FinalDensity IR (最后一个, 触发 WorldGenerator) ======
        System.out.println("[Step 7] Loading FinalDensity IR...");
        byte[] finalDensityData = loadBinary(irDir.resolve("finalDensity.bin"));
        assertTrue(finalDensityData.length > 0, "finalDensity.bin empty");
        assertTrue(CrustWorld.initIR(WORLD_ID, CrustWorld.IRType.FINAL_DENSITY, finalDensityData),
            "FinalDensity IR init failed");
        System.out.println("  FinalDensity OK (" + finalDensityData.length + " bytes)");
        assertTrue(CrustWorld.isAllCoreIRInitialized(WORLD_ID),
            "Not all IRs initialized");

        // ====== Step 8: 启动 Scheduler + GPU Gen Service ======
        System.out.println("[Step 8] Starting scheduler and GPU pipeline...");
        int workerCount = Math.max(1, Runtime.getRuntime().availableProcessors() / 2);
        int started = CrustNative.crust_schedulerStart(workerCount);
        assertTrue(started != 0, "Scheduler start failed");
        System.out.println("  Scheduler started with " + workerCount + " workers");

        int created = CrustNative.crust_gpuGenServiceCreate(WORLD_ID, 0, 0);
        assertTrue(created != 0, "GPU Gen Service create failed");
        System.out.println("  GPU Gen Service created");

        // 绑定 Ring Buffer
        long ringAddr = CrustNative.crust_gpuGenRingAddress(WORLD_ID);
        long ringSize = CrustNative.crust_gpuGenRingSize(WORLD_ID);
        assertTrue(ringAddr != 0, "Ring address is null");
        assertTrue(ringSize > 0, "Ring size is 0");
        MemorySegment ring = MemorySegment.ofAddress(ringAddr).reinterpret(ringSize);
        int capacity = ring.get(ValueLayout.JAVA_INT_UNALIGNED, 0x08);
        System.out.println("  Ring bound: addr=0x" + Long.toHexString(ringAddr)
            + " capacity=" + capacity);

        // 绑定 CompletionRing (Native → Java)
        long crAddr = CrustNative.crust_gpuCompletionRingAddress(WORLD_ID);
        long crSize = CrustNative.crust_gpuCompletionRingSize(WORLD_ID);
        assertTrue(crAddr != 0, "CompletionRing address is null");
        assertTrue(crSize > 0, "CompletionRing size is 0");
        MemorySegment compRing = MemorySegment.ofAddress(crAddr).reinterpret(crSize);
        int crCapacity = compRing.get(ValueLayout.JAVA_INT_UNALIGNED, 0x08);
        System.out.println("  CompletionRing bound: addr=0x" + Long.toHexString(crAddr)
            + " capacity=" + crCapacity);

        // GPU 延迟释放: gpuInflightCount 偏移
        long GPU_INFLIGHT_OFFSET = CrustNative.CRUST_COLUMN_OFFSET_GPU_INFLIGHT_COUNT();
        VarHandle VH_INT = ValueLayout.JAVA_INT_UNALIGNED.varHandle();

        // ====== Step 9: 写入请求 + 轮询 ======
        int side = 2 * RADIUS + 1;
        int totalChunks = side * side;
        System.out.println("[Step 9] Submitting " + totalChunks + " chunks (radius="
            + RADIUS + ")...");

        // 预分配所有 ChunkColumn (匹配 C++ 测试的 world.getOrCreateColumn)
        long[] columnAddrs = new long[totalChunks];
        int[][] chunkCoords = new int[totalChunks][2];
        int idx = 0;
        for (int dx = -RADIUS; dx <= RADIUS; dx++) {
            for (int dz = -RADIUS; dz <= RADIUS; dz++) {
                int cx = CENTER_X + dx;
                int cz = CENTER_Z + dz;
                chunkCoords[idx] = new int[]{cx, cz};
                columnAddrs[idx] = CrustNative.crust_getOrCreateChunkColumnAddress(
                    WORLD_ID, cx, cz);
                assertTrue(columnAddrs[idx] != 0,
                    "Failed to create ChunkColumn at (" + cx + "," + cz + ")");
                idx++;
            }
        }
        System.out.println("  " + totalChunks + " ChunkColumns allocated");

        long t0 = System.nanoTime();
        // 批量写入所有请求数据到 ring slots，最后一次性更新 writeIndex
        int wi = ring.get(ValueLayout.JAVA_INT_UNALIGNED, 0x00);
        for (int i = 0; i < totalChunks; i++) {
            // gpuAcquire: 原子递增 ChunkColumn.gpuInflightCount
            MemorySegment inflightSlice = MemorySegment.ofAddress(
                columnAddrs[i] + GPU_INFLIGHT_OFFSET).reinterpret(4);
            int prev = (int) VH_INT.getAndAdd(inflightSlice, 1);
            assertTrue(prev >= 0, "gpuInflightCount negative at (" 
                + chunkCoords[i][0] + "," + chunkCoords[i][1] + ")");

            int slot = (wi + i) % capacity;
            long base = HEADER_SIZE + (long) slot * REQUEST_SIZE;
            ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + 0x00, chunkCoords[i][0]);
            ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + 0x04, chunkCoords[i][1]);
            ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + 0x08, 0x00FFFFFF); // sectionMask
            ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + 0x0C, 0);          // beardifierMask
            ring.set(ValueLayout.JAVA_LONG_UNALIGNED, base + 0x10, columnAddrs[i]); // columnAddr
            ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + 0x18, (short) i);
            ring.set(ValueLayout.JAVA_BYTE, base + 0x1A, (byte) 1);  // priority NORMAL
            ring.set(ValueLayout.JAVA_BYTE, base + 0x1B, (byte) STATUS_PENDING);
            ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + 0x1C, (short) 0); // playerDist
            ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + 0x1E, (short) 0); // unlockValue
        }
        // 一次性 release writeIndex，让 PrepThread 批量拾取
        VarHandle.storeStoreFence();
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, 0x00, wi + totalChunks);
        System.out.println("  All " + totalChunks + " requests submitted (with gpuAcquire)");

        // 通过 CompletionRing 等待完成
        System.out.println("[Step 10] Draining CompletionRing for completion...");
        int completed = 0;
        int errors = 0;
        long deadline = System.currentTimeMillis() + 120_000; // 120s timeout

        while (completed + errors < totalChunks) {
            int crWriteIdx = compRing.get(ValueLayout.JAVA_INT_UNALIGNED, 0x00);
            int crReadIdx = compRing.get(ValueLayout.JAVA_INT_UNALIGNED, 0x04);
            int avail = crWriteIdx - crReadIdx;

            if (avail > 0) {
                for (int i = 0; i < avail; i++) {
                    int slot = (crReadIdx + i) % crCapacity;
                    long evtBase = 64 + (long) slot * 16; // header=64, event=16
                    int evtStatus = Byte.toUnsignedInt(
                        compRing.get(ValueLayout.JAVA_BYTE, evtBase + 0x08));
                    if (evtStatus == STATUS_COMPLETE) completed++;
                    else if (evtStatus == STATUS_ERROR) errors++;
                }
                // 推进 readIndex
                compRing.set(ValueLayout.JAVA_INT_UNALIGNED, 0x04, crWriteIdx);
            }

            if (completed + errors >= totalChunks) break;
            if (System.currentTimeMillis() > deadline) {
                fail("Timeout: " + completed + " completed, " + errors
                    + " errors out of " + totalChunks);
            }
            Thread.sleep(1);
        }
        long elapsed = (System.nanoTime() - t0) / 1_000_000;

        System.out.println("======================================");
        System.out.println("RESULTS:");
        System.out.printf("  Chunks: %d completed, %d errors%n", completed, errors);
        System.out.printf("  Time: %d ms%n", elapsed);
        if (elapsed > 0) {
            System.out.printf("  Throughput: %.1f chunks/sec%n",
                totalChunks * 1000.0 / elapsed);
        }
        System.out.println("======================================");

        assertEquals(0, errors, "Some requests had errors");
        assertEquals(totalChunks, completed, "Not all requests completed");

        // 验证 gpuInflightCount 归零 (无泄漏)
        System.out.println("[Step 11] Verifying gpuInflightCount == 0 (leak check)...");
        int leaks = 0;
        for (int i = 0; i < totalChunks; i++) {
            MemorySegment inflightSlice = MemorySegment.ofAddress(
                columnAddrs[i] + GPU_INFLIGHT_OFFSET).reinterpret(4);
            int inflight = (int) VH_INT.getVolatile(inflightSlice);
            if (inflight != 0) {
                System.err.println("  LEAK at (" + chunkCoords[i][0] + ","
                    + chunkCoords[i][1] + "): gpuInflightCount=" + inflight);
                leaks++;
            }
        }
        assertEquals(0, leaks, leaks + " ChunkColumns have non-zero gpuInflightCount");
        System.out.println("  All gpuInflightCount == 0, no leaks");

        // 释放 ChunkColumns
        for (int i = 0; i < totalChunks; i++) {
            CrustNative.crust_unloadChunk(WORLD_ID, chunkCoords[i][0], chunkCoords[i][1]);
        }

        System.out.println("PASSED!");
    }

    // ====== 工具方法 ======

    byte[] loadVEIR(int index, byte[] constantIR) throws IOException {
        String fileName = VE_IR_FILES[index];
        if (fileName == null) return constantIR; // shift_x/z = constant 0
        Path path = irDir.resolve(fileName);
        if (!Files.exists(path)) return constantIR;
        return loadBinary(path);
    }

    static byte[] loadBinary(Path path) throws IOException {
        return Files.readAllBytes(path);
    }

    /**
     * 创建常量 DensityIR 二进制 (v1 header + 1 Constant node)
     * 与 C++ createConstantDensityIR(value) 等价
     */
    static byte[] createConstantIR(double value) {
        // v1 Header = 48 bytes, IRNode = 48 bytes, total = 96
        ByteBuffer buf = ByteBuffer.allocate(96).order(ByteOrder.LITTLE_ENDIAN);
        // Header
        buf.putInt(0x52494443); // magic 'CDIR'
        buf.putInt(1);          // version
        buf.putInt(1);          // nodeCount
        buf.putInt(0);          // noiseCount
        buf.putInt(0);          // splineCount
        buf.putInt(0);          // splinePointCount
        buf.putInt(0);          // rootIndex
        buf.putInt(0);          // noiseDataOffset (v1 reserved)
        buf.putDouble(value);   // minValue
        buf.putDouble(value);   // maxValue
        // IRNode (48 bytes)
        buf.put((byte) 0);     // type = Constant
        buf.put((byte) 0);     // noiseTypeHint
        buf.putShort((short) 0); // _pad
        buf.putInt(0xFFFFFFFF); // child1 = none
        buf.putInt(0xFFFFFFFF); // child2 = none
        buf.putInt(0xFFFFFFFF); // child3 = none
        buf.putInt(0xFFFFFFFF); // child4 = none
        buf.putInt(0);          // padding for 8-byte alignment
        buf.putDouble(value);   // data.constant.value
        buf.putLong(0);         // data.constant._pad1
        buf.putLong(0);         // data.constant._pad2
        return buf.array();
    }
}
