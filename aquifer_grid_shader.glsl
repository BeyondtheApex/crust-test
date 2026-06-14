#version 450

// ============================================================================
// Aquifer Grid 计算 Shader (Phase 2.5)
// 所有 C++ 端参数通过 ${VAR} 注入到 GLSL，然后 #include 组件文件
// ============================================================================

// === Region Cache2D 常量 (必须先于其他常量) ===
#define CUSTOM_NOISE_COUNT 15
#define CACHE2D_SLOT_SIZE_UINTS 6800
#define REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 6784
#define REGION_POOL_BINDING 3
// ============================================================================
// Region Cache2D 常量
// ============================================================================
// 使用方式: 在 include 前通过 #define 设置以下参数 (都有默认值):
//   CUSTOM_NOISE_COUNT (默认 0)
//   REGION_POOL_BINDING (默认 6)
//   CACHE2D_SLOT_SIZE_UINTS (默认根据 CUSTOM_NOISE_COUNT 计算)
//   REGION_SKIP_SAMPLING_Y_OFFSET_UINTS (默认根据 CUSTOM_NOISE_COUNT 计算)
// ============================================================================

#ifndef CUSTOM_NOISE_COUNT
#define CUSTOM_NOISE_COUNT 0
#endif

#ifndef REGION_POOL_BINDING
#define REGION_POOL_BINDING 6
#endif

const uint REGION_SIZE = 4u;
const uint CHUNKS_PER_REGION = 16u;
const uint REGION_STANDARD_NOISE_COUNT = 7u;  // 标准噪声 (0-6)
const uint REGION_LARGE_NOISE_COUNT = 4u;  // Large Biomes (7-10)
const uint REGION_BUILTIN_NOISE_COUNT = 11u;
const uint REGION_CUSTOM_NOISE_COUNT = uint(CUSTOM_NOISE_COUNT);
const uint REGION_TOTAL_NOISE_COUNT = 11u + uint(CUSTOM_NOISE_COUNT);
const uint REGION_POINTS_PER_NOISE = 16u;
const uint REGION_FLOATS_PER_CHUNK = REGION_TOTAL_NOISE_COUNT * 16u;
const uint REGION_FLOATS_PER_REGION = CHUNKS_PER_REGION * REGION_FLOATS_PER_CHUNK;
const uint REGION_SURFACE_HEIGHTS_PER_CHUNK = 16u;
const uint REGION_SKIP_SAMPLING_Y_PER_CHUNK = 1u;
const int SKIP_SAMPLING_Y_UNCOMPUTED = 0x80000000;  // INT32_MIN 表示未计算

// slot 大小和 skipSamplingY 偏移 (以 uint 为单位)
// 由 C++ 端计算后通过 define 传入
#ifndef CACHE2D_SLOT_SIZE_UINTS
// 默认计算: (floatsPerRegion * 4 + surfaceHeights * 2 + skipSamplingY * 4) / 4
// = (REGION_FLOATS_PER_REGION + REGION_SURFACE_HEIGHTS_PER_CHUNK * 16 / 2 + 16) / 4 ... too complex
// 使用 const 表达式:
#define CACHE2D_SLOT_SIZE_UINTS ((REGION_FLOATS_PER_REGION * 4u + CHUNKS_PER_REGION * 16u * 2u + CHUNKS_PER_REGION * 4u + 3u) / 4u)
#endif

#ifndef REGION_SKIP_SAMPLING_Y_OFFSET_UINTS
// 默认: (REGION_FLOATS_PER_REGION * 4 + CHUNKS_PER_REGION * 16 * 2 + 3) / 4
#define REGION_SKIP_SAMPLING_Y_OFFSET_UINTS ((REGION_FLOATS_PER_REGION * 4u + CHUNKS_PER_REGION * 16u * 2u + 3u) / 4u)
#endif

// 噪声类型索引
const uint NOISE_IDX_TEMPERATURE = 0u;
const uint NOISE_IDX_HUMIDITY = 1u;
const uint NOISE_IDX_CONTINENTALNESS = 2u;
const uint NOISE_IDX_EROSION = 3u;
const uint NOISE_IDX_RIDGES = 4u;
const uint NOISE_IDX_SHIFT_X = 5u;
const uint NOISE_IDX_SHIFT_Z = 6u;
const uint NOISE_IDX_TEMPERATURE_LARGE = 7u;
const uint NOISE_IDX_HUMIDITY_LARGE = 8u;
const uint NOISE_IDX_CONTINENTALNESS_LARGE = 9u;
const uint NOISE_IDX_EROSION_LARGE = 10u;

// === Aquifer Grid 常量 ===
// ============================================================================
// Aquifer Grid 常量
// Template variables (injected by ShaderBuilder):
//   -64            — 世界最小 Y 坐标
//   320            — 世界最大 Y 坐标
//   63              — 海平面
//   -54             — 岩浆层
//   219929577 / _LO_Y / _HI_X / _HI_Y — 位置随机种子
//   64             — 工作组大小
// ============================================================================

// 網格參數 (與 Minecraft Aquifer.java 一致)
const int AQUIFER_X_SPACING = 16;
const int AQUIFER_Y_SPACING = 12;
const int AQUIFER_Z_SPACING = 16;
const int AQUIFER_X_RANGE = 10;
const int AQUIFER_Y_RANGE = 9;
const int AQUIFER_Z_RANGE = 10;

// 世界參數
const int WORLD_MIN_Y = -64;
const int WORLD_MAX_Y = 320;
const int SEA_LEVEL = 63;
const int LAVA_LEVEL = -54;
// WAY_BELOW_MIN_Y = MIN_Y << 4, where MIN_Y = -2032 (from DimensionType.java)
// = -2032 * 16 = -32512
const int WAY_BELOW_MIN_Y = -32512;

// 流體類型
const uint FLUID_WATER = 0u;
const uint FLUID_LAVA = 1u;
const uint FLUID_AIR = 2u;
const uint FLUID_NONE = 3u;

// Aquifer positionalRandomFactory 種子
const uvec2 AQUIFER_FACTORY_SEED_LO = uvec2(219929577u, 1464223171u);
const uvec2 AQUIFER_FACTORY_SEED_HI = uvec2(2102337753u, 1395628229u);

// 所有 Aquifer 噪聲通過 IR 編譯函數評估:
// computeLavaNoise(), computeFloodedness(), computeBarrierNoise(),
// computeFluidSpread(), computeErosion(), computeDepth()

// 工作組大小
const uint LOCAL_SIZE = 64u;

// === RegionSlotParams + AquiferGrid 结构体 ===
// ============================================================================
// 通用 RegionSlotParams 结构 (所有 Phase 共用, 6 Slot 版本)
// 与 C++ FlatTaskStructures.h::RegionSlotParams 一致 (112 bytes)
// ============================================================================

struct RegionSlotParams {
    int currentChunkX; // 当前 Chunk X 坐标
    int currentChunkZ; // 当前 Chunk Z 坐标
    int zOffsetBase; // Z 方向偏移基准 (-1 或 0)
    int _pad0; // padding
    ivec4 regionSlots0; // Slot 0-3: 第一行 + 第二行第一个
    ivec4 regionSlots1; // Slot 4-7: 第二行剩余 + padding
    ivec4 regionBaseChunks0; // Region 0,1 基准 Chunk: .xy=R0(X,Z), .zw=R1(X,Z)
    ivec4 regionBaseChunks1; // Region 2,3 基准 Chunk: .xy=R2(X,Z), .zw=R3(X,Z)
    ivec4 regionBaseChunks2; // Region 4,5 基准 Chunk: .xy=R4(X,Z), .zw=R5(X,Z)
    ivec4 regionBaseChunks3; // padding
};
// ============================================================================
// Aquifer Grid 結構體 (64 bytes) - 優化後
// RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取
// ============================================================================

struct AquiferGridTask {
    // Group 1: 基本任務信息 (16 bytes)
    uint columnIdx; // Column 索引 (用于访问 ColumnInfo.regionParams)
    uint gridPointCount;
    uint sectionMask;
    uint gridOutputOffset; // FluidStatus 輸出 SSBO 偏移

    // Group 2: Y 區間信息 (16 bytes)
    int minGridY; // floorDiv(minBlockY + 1, 12) - 1
    int maxGridY; // floorDiv(maxBlockY + 1, 12) + 1
    uint _reserved0;
    uint _reserved1;

    // Group 3: 高精度坐標 - 整數部分 (16 bytes)
    int absIntX;
    int absIntY;
    int absIntZ;
    int _padInt;

    // Group 4: 高精度坐標 - 小數部分 (16 bytes)
    float absFracX;
    float absFracY;
    float absFracZ;
    float _padFrac;
};

// ColumnInfo 結構 (144 bytes) - 與 FlatTaskStructures.h 一致 (6 Slot 版本)
struct ColumnInfo {
    // Interp 佈局信息 (32 bytes)
    uint cornerOutputOffset;
    uint minCellY;
    uint activeCellCountY;
    uint sliceSize;
    uint totalSlices;
    uint interpNodeCount;
    uint cellWidth;
    uint cellHeight;
    // Region Slot 訪問參數 (112 bytes)
    RegionSlotParams regionParams;
};

struct AquiferGridPoint {
    int centerX;
    int centerY;
    int centerZ;
    int fluidLevel;
    uint fluidType;
    int gridX; // 可為負數
    int gridY; // 可為負數
    int gridZ; // 可為負數
};

struct FluidStatus {
    int fluidLevel;
    uint fluidType;
};

// === SSBO 布局 + NoiseData ===
#define TASK_BINDING 0
#define PREFIX_SUM_BINDING 1
#define OUTPUT_BINDING 2
#define NOISE_DATA_BINDING 4
#define COLUMN_INFO_BINDING 5
#define END_ISLAND_BINDING 6
// ============================================================================
// Aquifer Grid SSBO 布局 + NoiseData SSBO
// Template variables (injected by ShaderBuilder):
//   0            — Task SSBO binding
//   1      — PrefixSum SSBO binding
//   2          — Output SSBO binding
//   3     — Region Pool SSBO binding
//   4      — NoiseData SSBO binding
//   5     — ColumnInfo SSBO binding
//   6      — EndIsland SSBO binding
// ============================================================================

// Task SSBO
layout(set = 0, binding = 0) readonly buffer TaskSSBO {
    AquiferGridTask tasks[];
} uTasks;

// PrefixSum SSBO
layout(set = 0, binding = 1) readonly buffer PrefixSumSSBO {
    uint taskCount;
    uint totalItems;
    uint prefixSum[];
} uPrefixSum;

// Output SSBO
layout(set = 0, binding = 2) buffer OutputSSBO {
    AquiferGridPoint gridPoints[];
} uOutput;

// Region Pool SSBO (with coherent for atomic operations)
#define COHERENT_BUFFER
layout(set = 0, binding = 3) coherent buffer RegionCache2DPool {
    uint data[];
} uRegionPool;

// ColumnInfo SSBO (用于通过 columnIdx 访问 regionParams)
layout(set = 0, binding = 5) readonly buffer ColumnInfoBuffer {
    ColumnInfo columns[];
} uColumnInfo;

// ============================================================================
// NoiseData 結構定義 (與 set1_bindings.glsl 一致)
// ============================================================================

// PerlinNoise 定義結構
struct PerlinNoiseDef {
    uint octaveOffset;
    uint octaveCount;
    int firstOctave;
    float lowestFreqInputFactor;
    float lowestFreqValueFactor;
};

// NormalNoise 定義結構
struct NormalNoiseDef {
    PerlinNoiseDef first;
    PerlinNoiseDef second;
    float valueFactor;
};

// NoiseData SSBO (AquiferGrid 使用 Set 0，所有 binding 都在 Set 0)
layout(std430, set = 0, binding = 4) buffer NoiseDataSSBO {
    uint normalNoiseCount;
    uint octaveCount;
    uint defArrayOffset;
    uint metaArrayOffset;
    uint permArrayOffset;
    uint _pad[3];
    uint rawData[];
} uNoiseData;

// 直接採樣噪聲偏移量 (獨立複製)
// 注意: erosion/depth 通過 IR 編譯函數評估，偏移量由編譯器內部處理

// === 数学工具 ===
// ============================================================================
// floorDiv / floorMod - 向下取整除法和取模
// 精確匹配 Java Math.floorDiv / Math.floorMod 行為
// ============================================================================

int floorDivInt(int a, int b) {
    // 使用位運算實現，避免條件分支
    // 原理：當 a 和 b 異號且有餘數時，需要額外減 1
    int q = a / b;
    int r = a - q * b;
    return q - int((r != 0) && ((r ^ b) < 0));
}

int floorModInt(int a, int b) {
    // 結果始終非負（當 b > 0 時）
    return ((a % b) + b) % b;
}
// ============================================================================
// ivec4 動態索引讀取輔助函數
// GLSL 不支持 v[idx] 語法對 vec4 使用動態索引
// ============================================================================

int ivec4Get(ivec4 v, int idx) {
    if (idx == 0) return v.x;
    if (idx == 1) return v.y;
    if (idx == 2) return v.z;
    return v.w;
}

// === Region Cache2D 访问函数 ===
// ============================================================================
// Region Cache2D 通用访问函数 (基于 RegionSlotParams)
// ============================================================================
// 依赖:
//   - worldgen/common/cache2d/constants.glsl.in (REGION_SIZE, CACHE2D_SLOT_SIZE_UINTS 等)
//   - worldgen/common/cache2d/slot_params.glsl (RegionSlotParams)
//   - worldgen/common/math/floor_div.glsl (floorDivInt, floorModInt)
//   - worldgen/common/math/ivec4.glsl (ivec4Get)
// ============================================================================

// CACHE2D_FLOATS_PER_CHUNK 和 CACHE2D_POINTS_PER_NOISE 用于此处
// 允许调用方通过 define 覆盖
#ifndef CACHE2D_FLOATS_PER_CHUNK
#define CACHE2D_FLOATS_PER_CHUNK REGION_FLOATS_PER_CHUNK
#endif

#ifndef CACHE2D_POINTS_PER_NOISE
#define CACHE2D_POINTS_PER_NOISE 16u
#endif

// ivec4 动态索引读取 (使用 common/math/ivec4.glsl 中的 ivec4Get)
int ivec4GetRP(ivec4 v, int idx) {
    if (idx == 0) return v.x;
    if (idx == 1) return v.y;
    if (idx == 2) return v.z;
    return v.w;
}

// ivec4 读取辅助 (支持 2 个 ivec4, 6 个有效 slot)
int getRegionSlot(RegionSlotParams p, int idx) {
    if (idx < 4)  return ivec4GetRP(p.regionSlots0, idx);
    if (idx < 8)  return ivec4GetRP(p.regionSlots1, idx - 4);
    return -1;
}

ivec2 getRegionBaseChunk(RegionSlotParams p, int idx) {
    // 每个 ivec4 存储 2 个 Region 的坐标 (共 6 个有效)
    if (idx == 0) return p.regionBaseChunks0.xy;
    if (idx == 1) return p.regionBaseChunks0.zw;
    if (idx == 2) return p.regionBaseChunks1.xy;
    if (idx == 3) return p.regionBaseChunks1.zw;
    if (idx == 4) return p.regionBaseChunks2.xy;
    if (idx == 5) return p.regionBaseChunks2.zw;
    return ivec2(0, 0);
}

// 查找目标 Chunk 所属的 Region Slot 数组索引 (0-5)
// 返回 -1 表示未找到
int findRegionSlotArrayIdx(int chunkX, int chunkZ, RegionSlotParams p) {
    int regionX = floorDivInt(chunkX, int(REGION_SIZE));
    int regionZ = floorDivInt(chunkZ, int(REGION_SIZE));
    int baseChunkX = regionX * int(REGION_SIZE);
    int baseChunkZ = regionZ * int(REGION_SIZE);

    // 遍历 6 个 Slot 查找匹配的 Region
    for (int i = 0; i < 6; i++) {
        int slot = getRegionSlot(p, i);
        if (slot >= 0) {
            ivec2 base = getRegionBaseChunk(p, i);
            if (base.x == baseChunkX && base.y == baseChunkZ) return i;
        }
    }
    return -1;
}

// 根据采样网格坐标 (0-4) 读取 Cache2D 噪声值
// gridX, gridZ: 采样网格坐标 (0-4), 当 =4 时读取相邻 Chunk 的 point 0
// noiseType: 噪声类型索引 (0-10 内置, 11+ 自定义)
// p: RegionSlotParams 参数
float readCache2DByGrid(uint gridX, uint gridZ, uint noiseType, RegionSlotParams p) {
    // 计算目标 Chunk 坐标 (gridX/Z=4 时需要相邻 Chunk)
    int targetChunkX = p.currentChunkX + int(gridX / 4u);
    int targetChunkZ = p.currentChunkZ + int(gridZ / 4u);
    uint px = gridX & 3u;  // 4x4 网格内坐标 (0-3)
    uint pz = gridZ & 3u;

    // 查找 Region Slot
    int slotArrayIdx = findRegionSlotArrayIdx(targetChunkX, targetChunkZ, p);
    if (slotArrayIdx < 0) return 0.0;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return 0.0;

    // 计算 Chunk 在 Region 内的位置
    int localX = floorModInt(targetChunkX, int(REGION_SIZE));
    int localZ = floorModInt(targetChunkZ, int(REGION_SIZE));
    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * CACHE2D_FLOATS_PER_CHUNK;

    // 计算最终偏移并读取
    uint pointIdx = pz * 4u + px;
    uint offset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + chunkOffset + noiseType * CACHE2D_POINTS_PER_NOISE + pointIdx;
    return uintBitsToFloat(uRegionPool.data[offset]);
}

// 便捷函数: 从 quart 坐标读取 Cache2D (用于 Climate 参数)
// quartX, quartZ: quart 坐标 (0-4), 每 quart = 4 blocks
float readCache2DByQuart(uint quartX, uint quartZ, uint noiseType, RegionSlotParams p) {
    return readCache2DByGrid(quartX, quartZ, noiseType, p);
}

// 便捷函数: 从绝对 Chunk 坐标读取 Cache2D
float readCache2DByChunk(int chunkX, int chunkZ, uint noiseType, uint px, uint pz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 0.0;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return 0.0;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * CACHE2D_FLOATS_PER_CHUNK;
    uint pointIdx = pz * 4u + px;
    uint offset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + chunkOffset + noiseType * CACHE2D_POINTS_PER_NOISE + pointIdx;
    return uintBitsToFloat(uRegionPool.data[offset]);
}

// === Task Search (二分查找 + Shared Memory) ===
// ============================================================================
// 統一二分查找函數 (所有 Phase 共用)
// ============================================================================
// 找到任務索引 i 使得 prefixSum[i] <= globalId < prefixSum[i+1]
//
// 複雜度: O(log N), 其中 N = taskCount
//
// 前提條件:
//   - prefixSum[0] = 0
//   - prefixSum[taskCount] = totalItems
//   - prefixSum 單調遞增
// ============================================================================

uint binarySearchTask(uint globalId) {
    uint left = 0u;
    uint right = uPrefixSum.taskCount;

    while (left < right) {
        uint mid = (left + right) >> 1u;
        if (uPrefixSum.prefixSum[mid + 1u] <= globalId) {
            left = mid + 1u;
        } else {
            right = mid;
        }
    }
    return left;
}
// === Shared Memory: 工作組級別任務查找 ===
shared uint s_taskIdx; // 工作組起始任務索引
shared uint s_taskStartOffset; // 當前任務的起始偏移量

// === 噪声采样函数库 ===
// =============================================================================
// 噪声数据访问函数 (从 uNoiseData SSBO 读取)
// =============================================================================

PerlinNoiseDef getPerlinNoiseDef(uint idx) {
    PerlinNoiseDef def;
    def.octaveOffset = uNoiseData.rawData[idx + 0u];
    def.octaveCount = uNoiseData.rawData[idx + 1u];
    def.firstOctave = int(uNoiseData.rawData[idx + 2u]);
    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[idx + 3u]);
    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 4u]);
    return def;
}

NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {
    // header 大小是 32 bytes = 8 uints
    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;
    uint idx = baseOffset + noiseIdx * 20u; // NormalNoiseDef = 80 bytes = 20 uints
    NormalNoiseDef def;
    def.first = getPerlinNoiseDef(idx);
    def.second = getPerlinNoiseDef(idx + 8u);
    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);
    return def;
}

// 获取八度 permutation 表 (SoA: perm 在 meta 之后，每八度 256 int32)
int getOctavePerm(uint octaveIdx, int permIdx) {
    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveIdx * 256u; // 256 uints per octave
    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

// 获取八度原点偏移和振幅 (SoA: meta 在 def 之后，每八度 4 floats)
vec4 getOctaveData(uint octaveIdx) {
    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;
    uint metaBase = baseOffset + octaveIdx * 4u; // 4 uints per meta
    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);
    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);
    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);
    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);
    return vec4(xo, yo, zo, amplitude);
}
// =============================================================================
// 噪声基础函数
// =============================================================================

// PerlinNoise.wrap() - 防止大坐标时的精度问题
// 匹配 Java: value - Math.floor(value / ROUND_OFF + 0.5) * ROUND_OFF
const float PERLIN_ROUND_OFF = 3.3554432e7;

float perlinWrap(float value) {
    return value - floor(value / PERLIN_ROUND_OFF + 0.5) * PERLIN_ROUND_OFF;
}

float fade(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

float noiseLerp(float a, float b, float t) {
    return mix(a, b, t);
}

float grad(int hash, float x, float y, float z) {
    int h = hash & 15;
    float u = (h < 8) ? x : y;
    float v = (h < 4) ? y : ((h == 12 || h == 14) ? x : z);
    return (((h & 1) == 0) ? u : -u) + (((h & 2) == 0) ? v : -v);
}

// =============================================================================
// 单八度 Perlin 采样 (使用 getOctaveData 获取原点和振幅)
// =============================================================================

float sampleOctave(uint octaveIdx, float inX, float inY, float inZ) {
    // 获取八度数据: vec4(xo, yo, zo, amplitude)
    vec4 octaveData = getOctaveData(octaveIdx);

    // 应用原点偏移
    float x = inX + octaveData.x;
    float y = inY + octaveData.y;
    float z = inZ + octaveData.z;

    // 计算整数和小数部分
    int ix = int(floor(x)) & 255;
    int iy = int(floor(y)) & 255;
    int iz = int(floor(z)) & 255;
    float fx = x - floor(x);
    float fy = y - floor(y);
    float fz = z - floor(z);

    float u = fade(fx);
    float v = fade(fy);
    float w = fade(fz);

    // 使用偏移访问 permutation 表
    int A = (getOctavePerm(octaveIdx, ix) + iy) & 255;
    int AA = (getOctavePerm(octaveIdx, A) + iz) & 255;
    int AB = (getOctavePerm(octaveIdx, (A + 1) & 255) + iz) & 255;
    int B = (getOctavePerm(octaveIdx, (ix + 1) & 255) + iy) & 255;
    int BA = (getOctavePerm(octaveIdx, B) + iz) & 255;
    int BB = (getOctavePerm(octaveIdx, (B + 1) & 255) + iz) & 255;

    float g000 = grad(getOctavePerm(octaveIdx, AA), fx, fy, fz);
    float g100 = grad(getOctavePerm(octaveIdx, BA), fx - 1.0, fy, fz);
    float g010 = grad(getOctavePerm(octaveIdx, AB), fx, fy - 1.0, fz);
    float g110 = grad(getOctavePerm(octaveIdx, BB), fx - 1.0, fy - 1.0, fz);
    float g001 = grad(getOctavePerm(octaveIdx, (AA + 1) & 255), fx, fy, fz - 1.0);
    float g101 = grad(getOctavePerm(octaveIdx, (BA + 1) & 255), fx - 1.0, fy, fz - 1.0);
    float g011 = grad(getOctavePerm(octaveIdx, (AB + 1) & 255), fx, fy - 1.0, fz - 1.0);
    float g111 = grad(getOctavePerm(octaveIdx, (BB + 1) & 255), fx - 1.0, fy - 1.0, fz - 1.0);

    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);

    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);

    return noiseLerp(y0, y1, w);
}

// =============================================================================
// PerlinNoise 多八度采样 (匹配 Java PerlinNoiseData::getValue)
// =============================================================================

float samplePerlinNoise(PerlinNoiseDef def, float x, float y, float z) {
    float result = 0.0;
    float inputFactor = def.lowestFreqInputFactor;
    float valueFactor = def.lowestFreqValueFactor;

    // 对每个八度采样 - 匹配 Java 算法
    for (uint i = 0u; i < def.octaveCount; i++) {
        uint octaveIdx = def.octaveOffset + i;

        // 获取八度数据: vec4(xo, yo, zo, amplitude)
        vec4 octaveData = getOctaveData(octaveIdx);
        float amplitude = octaveData.w;

        // 只有当振幅非零时才采样
        if (amplitude != 0.0) {
            // 采样八度 - 使用 perlinWrap 防止大坐标精度问题
            // 匹配 Java: improvedNoise.noise(wrap(x * e), wrap(y * e), wrap(z * e))
            float octaveVal = sampleOctave(octaveIdx,
                    perlinWrap(x * inputFactor),
                    perlinWrap(y * inputFactor),
                    perlinWrap(z * inputFactor));
            result += amplitude * valueFactor * octaveVal;
        }

        inputFactor *= 2.0;
        valueFactor *= 0.5;
    }

    return result;
}

// =============================================================================
// NormalNoise 采样 (完整实现)
// =============================================================================

const float NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

float sampleNormalNoise(uint noiseIdx, float x, float y, float z) {
    NormalNoiseDef def = getNormalNoiseDef(noiseIdx);

    // First PerlinNoise
    float firstVal = samplePerlinNoise(def.first, x, y, z);

    // Second PerlinNoise (使用 INPUT_FACTOR 缩放坐标)
    float secondVal = samplePerlinNoise(def.second,
            x * NORMAL_NOISE_INPUT_FACTOR,
            y * NORMAL_NOISE_INPUT_FACTOR,
            z * NORMAL_NOISE_INPUT_FACTOR);

    return (firstVal + secondVal) * def.valueFactor;
}

// === EndIsland (条件性) ===
#if 0
// =============================================================================
// EndIsland Simplex Noise 2D
// =============================================================================

// Simplex Noise 常量
const float SQRT_3 = 1.7320508075688772;
const float F2 = 0.5 * (SQRT_3 - 1.0); // 0.3660254037844386
const float G2 = (3.0 - SQRT_3) / 6.0; // 0.21132486540518713

// 2D 梯度向量 (只需要 x,y 分量)
const vec2 GRAD2[12] = vec2[12](
        vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
        vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
        vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
    );

// 2D 梯度点积
float dot2(int gradIdx, float x, float y) {
    return GRAD2[gradIdx].x * x + GRAD2[gradIdx].y * y;
}

// Simplex Noise 角贡献
float cornerNoise2D(int gradIdx, float x, float y) {
    float t = 0.5 - x * x - y * y;
    if (t < 0.0) return 0.0;
    t = t * t;
    return t * t * dot2(gradIdx, x, y);
}

// 2D Simplex Noise - 使用 EndIsland 实例
float simplexNoise2D(uint islandIdx, float x, float y) {
    // 倾斜到单纯形网格
    float s = (x + y) * float(F2);
    int i = int(floor(x + s));
    int j = int(floor(y + s));

    // 反倾斜回笛卡尔坐标
    float t = float(i + j) * float(G2);
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;

    // 确定三角形顺序
    int i1, j1;
    if (x0 > y0) {
        i1 = 1;
        j1 = 0;
    }
    else {
        i1 = 0;
        j1 = 1;
    }

    float x1 = x0 - float(i1) + float(G2);
    float y1 = y0 - float(j1) + float(G2);
    float x2 = x0 - 1.0 + 2.0 * float(G2);
    float y2 = y0 - 1.0 + 2.0 * float(G2);

    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;
    int gi0 = uEndIsland.islands[islandIdx].perm[(ii + uEndIsland.islands[islandIdx].perm[jj]) & 255] % 12;
    int gi1 = uEndIsland.islands[islandIdx].perm[(ii + i1 + uEndIsland.islands[islandIdx].perm[(jj + j1) & 255]) & 255] % 12;
    int gi2 = uEndIsland.islands[islandIdx].perm[(ii + 1 + uEndIsland.islands[islandIdx].perm[(jj + 1) & 255]) & 255] % 12;

    // 累加各角贡献
    float n0 = cornerNoise2D(gi0, x0, y0);
    float n1 = cornerNoise2D(gi1, x1, y1);
    float n2 = cornerNoise2D(gi2, x2, y2);

    // 缩放到 [-1, 1]
    return 70.0 * (n0 + n1 + n2);
}

// 获取末地岛屿高度值
float getEndIslandHeight(uint islandIdx, int gridX, int gridZ) {
    int i = gridX / 2;
    int j = gridZ / 2;
    int k = gridX - i * 2; // gridX % 2
    int l = gridZ - j * 2; // gridZ % 2

    // 基础值: 距离中心的衰减
    float f = 100.0 - sqrt(float(gridX * gridX + gridZ * gridZ)) * 8.0;
    f = clamp(f, -100.0, 80.0);

    // 检查周围 25x25 网格寻找岛屿
    for (int i1 = -12; i1 <= 12; i1++) {
        for (int j1 = -12; j1 <= 12; j1++) {
            int k1 = i + i1;
            int l1 = j + j1;

            // 跳过太接近中心的位置
            if (k1 * k1 + l1 * l1 > 4096 &&
                    simplexNoise2D(islandIdx, float(k1), float(l1)) < -0.9) {
                // 根据坐标计算岛屿大小
                float f1 = mod(abs(float(k1)) * 3439.0 + abs(float(l1)) * 147.0, 13.0) + 9.0;

                float f2 = float(k - i1 * 2);
                float f3 = float(l - j1 * 2);
                float f4 = 100.0 - sqrt(f2 * f2 + f3 * f3) * f1;
                f4 = clamp(f4, -100.0, 80.0);
                f = max(f, f4);
            }
        }
    }

    return f;
}

// 完整的 EndIsland 计算
float computeEndIsland(uint islandIdx, int blockX, int blockZ) {
    return (getEndIslandHeight(islandIdx, blockX / 8, blockZ / 8) - 8.0) / 128.0;
}
#endif

// === BlendedNoise (条件性) ===
#if 0
// =============================================================================
// BlendedNoise 八度采样 - 使用 uBlendedNoise.octaves[]
// 匹配 CPU ImprovedNoiseOctave::sampleWithYScale()
// =============================================================================

// 带 yScale/yMax 的版本 - 匹配 Minecraft 的 ImprovedNoise.noise(x, y, z, yScale, yMax)
float blendedNoiseOctave(uint octaveIdx, float x, float y, float z, float yScale, float yMax) {
    // 应用八度偏移
    float d0 = x + uBlendedNoise.octaves[octaveIdx].xo;
    float d1 = y + uBlendedNoise.octaves[octaveIdx].yo;
    float d2 = z + uBlendedNoise.octaves[octaveIdx].zo;

    // 获取网格整数坐标
    int gridX = int(floor(d0));
    int gridY = int(floor(d1));
    int gridZ = int(floor(d2));

    // 获取分数增量
    float deltaX = d0 - floor(d0);
    float deltaY = d1 - floor(d1);
    float deltaZ = d2 - floor(d2);

    // 计算 d6 (yScale 调整) - 这是 "weird" 部分
    float d6 = 0.0;
    if (yScale != 0.0) {
        float d7 = (yMax >= 0.0 && yMax < deltaY) ? yMax : deltaY;
        d6 = floor(d7 / yScale + 1.0e-7) * yScale;
    }

    // weirdDeltaY 用于 gradient 计算，但 deltaY 用于 smoothstep
    float weirdDeltaY = deltaY - d6;

    // smoothstep 使用原始 deltaY，不是 weirdDeltaY
    float u = fade(deltaX);
    float v = fade(deltaY); // 原始 deltaY 用于插值
    float w = fade(deltaZ);

    // Hash 坐标
    int ix = gridX & 255;
    int iy = gridY & 255;
    int iz = gridZ & 255;

    // 从 BlendedNoise octaves 获取 permutation 表
    int A = (uBlendedNoise.octaves[octaveIdx].perm[ix] + iy) & 255;
    int AA = (uBlendedNoise.octaves[octaveIdx].perm[A] + iz) & 255;
    int AB = (uBlendedNoise.octaves[octaveIdx].perm[(A + 1) & 255] + iz) & 255;
    int B = (uBlendedNoise.octaves[octaveIdx].perm[(ix + 1) & 255] + iy) & 255;
    int BA = (uBlendedNoise.octaves[octaveIdx].perm[B] + iz) & 255;
    int BB = (uBlendedNoise.octaves[octaveIdx].perm[(B + 1) & 255] + iz) & 255;

    // Gradient 点积使用 weirdDeltaY
    float g000 = grad(uBlendedNoise.octaves[octaveIdx].perm[AA], deltaX, weirdDeltaY, deltaZ);
    float g100 = grad(uBlendedNoise.octaves[octaveIdx].perm[BA], deltaX - 1.0, weirdDeltaY, deltaZ);
    float g010 = grad(uBlendedNoise.octaves[octaveIdx].perm[AB], deltaX, weirdDeltaY - 1.0, deltaZ);
    float g110 = grad(uBlendedNoise.octaves[octaveIdx].perm[BB], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ);
    float g001 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AA + 1) & 255], deltaX, weirdDeltaY, deltaZ - 1.0);
    float g101 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BA + 1) & 255], deltaX - 1.0, weirdDeltaY, deltaZ - 1.0);
    float g011 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AB + 1) & 255], deltaX, weirdDeltaY - 1.0, deltaZ - 1.0);
    float g111 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BB + 1) & 255], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ - 1.0);

    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);

    // 使用 smoothstep 值进行三线性插值（使用原始 deltaY）
    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);

    return noiseLerp(y0, y1, w);
}
#endif

// === PerlinSimplex (条件性) ===
#if 0
// =============================================================================
// PerlinSimplexNoise 多八度 2D Simplex Noise (装饰阶段)
// =============================================================================

// 注意: 使用与 EndIsland 相同的 Simplex Noise 常量 (F2, G2, GRAD2 等)
// 如果 EndIsland 未启用，这里需要重新定义

#ifndef SIMPLEX_CONSTANTS_DEFINED
#define SIMPLEX_CONSTANTS_DEFINED
const float PS_SQRT_3 = 1.7320508075688772;
const float PS_F2 = 0.5 * (PS_SQRT_3 - 1.0);
const float PS_G2 = (3.0 - PS_SQRT_3) / 6.0;

const vec2 PS_GRAD2[12] = vec2[12](
        vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
        vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
        vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
    );
#endif

// 获取 PerlinSimplex 实例的八度数据
int getSimplexOctavePerm(uint instanceIdx, uint octaveOffset, int permIdx) {
    // SimplexOctave = 1040 bytes = 260 uints
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    return int(uPerlinSimplex.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

vec2 getSimplexOctaveOffset(uint instanceIdx, uint octaveOffset) {
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    float xo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 256u]);
    float yo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 257u]);
    return vec2(xo, yo);
}

// 获取 PerlinSimplex 实例头部信息
void getPerlinSimplexHeader(uint instanceIdx, out float freqInputFactor,
    out float freqValueFactor, out uint octaveCount,
    out uint validMask, out uint octaveArrayOffset) {
    // PerlinSimplexHeader = 32 bytes = 8 uints
    uint baseOffset = (uPerlinSimplex.headerArrayOffset / 4u) - 8u;
    uint headerBase = baseOffset + instanceIdx * 8u;

    freqInputFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 0u]);
    freqValueFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 1u]);
    octaveCount = uPerlinSimplex.rawData[headerBase + 2u];
    validMask = uPerlinSimplex.rawData[headerBase + 3u];
    octaveArrayOffset = uPerlinSimplex.rawData[headerBase + 4u];
}

// 单八度 Simplex Noise 2D (用于 PerlinSimplex)
float simplexNoise2D_PS(uint octaveArrayBase, uint localOctaveIdx, float x, float y) {
    uint octaveOffset = octaveArrayBase + localOctaveIdx;

    // 倾斜到单纯形网格
    float s = (x + y) * PS_F2;
    int i = int(floor(x + s));
    int j = int(floor(y + s));

    // 反倾斜
    float t = float(i + j) * PS_G2;
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;

    // 三角形顺序
    int i1 = x0 > y0 ? 1 : 0;
    int j1 = x0 > y0 ? 0 : 1;

    float x1 = x0 - float(i1) + PS_G2;
    float y1 = y0 - float(j1) + PS_G2;
    float x2 = x0 - 1.0 + 2.0 * PS_G2;
    float y2 = y0 - 1.0 + 2.0 * PS_G2;

    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;

    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;

    int pjj = int(uPerlinSimplex.rawData[octaveBase + uint(jj)]);
    int pjj1 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + j1) & 255)]);
    int pjj2 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + 1) & 255)]);

    int gi0 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + pjj) & 255)]) % 12;
    int gi1 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + i1 + pjj1) & 255)]) % 12;
    int gi2 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + 1 + pjj2) & 255)]) % 12;

    // 各角贡献
    float t0 = 0.5 - x0 * x0 - y0 * y0;
    float n0 = t0 < 0.0 ? 0.0 : t0 * t0 * t0 * t0 * dot(PS_GRAD2[gi0], vec2(x0, y0));

    float t1 = 0.5 - x1 * x1 - y1 * y1;
    float n1 = t1 < 0.0 ? 0.0 : t1 * t1 * t1 * t1 * dot(PS_GRAD2[gi1], vec2(x1, y1));

    float t2 = 0.5 - x2 * x2 - y2 * y2;
    float n2 = t2 < 0.0 ? 0.0 : t2 * t2 * t2 * t2 * dot(PS_GRAD2[gi2], vec2(x2, y2));

    return 70.0 * (n0 + n1 + n2);
}

// 完整的多八度 PerlinSimplexNoise
float computePerlinSimplexNoise(uint instanceIdx, float x, float y, bool useOffsets) {
    float freqInputFactor, freqValueFactor;
    uint octaveCount, validMask, octaveArrayBase;
    getPerlinSimplexHeader(instanceIdx, freqInputFactor, freqValueFactor,
        octaveCount, validMask, octaveArrayBase);

    float value = 0.0;
    float freq = freqInputFactor;
    uint localOctaveIdx = 0u;

    for (uint i = 0u; i < octaveCount && i < 16u; i++) {
        if ((validMask & (1u << i)) != 0u) {
            float sampleX = x * freq;
            float sampleY = y * freq;

            if (useOffsets) {
                vec2 offset = getSimplexOctaveOffset(instanceIdx, octaveArrayBase + localOctaveIdx);
                sampleX += offset.x;
                sampleY += offset.y;
            }

            float noiseVal = simplexNoise2D_PS(octaveArrayBase, localOctaveIdx, sampleX, sampleY);
            value += freqValueFactor * noiseVal;

            localOctaveIdx++;
        }

        freqValueFactor *= 2.0;
        freq /= 2.0;
    }

    return value;
}
#endif

// === Aquifer 随机数生成 ===
// ============================================================================
// Aquifer 網格坐標轉換函數
// ============================================================================

// 網格坐標轉換 (依賴 floorDivInt，已由 common/math/floor_div.glsl 提供)
int aquiferGridX(int x) {
    return floorDivInt(x - 5, AQUIFER_X_SPACING);
}
int aquiferGridY(int y) {
    return floorDivInt(y + 1, AQUIFER_Y_SPACING);
}
int aquiferGridZ(int z) {
    return floorDivInt(z - 5, AQUIFER_Z_SPACING);
}

// 從網格坐標轉回世界坐標
int fromGridX(int gridX, int offset) {
    return gridX * AQUIFER_X_SPACING + offset;
}
int fromGridY(int gridY, int offset) {
    return gridY * AQUIFER_Y_SPACING + offset;
}
int fromGridZ(int gridZ, int offset) {
    return gridZ * AQUIFER_Z_SPACING + offset;
}

// ============================================================================
// Xoroshiro128++ 隨機數生成器 (精確匹配 Java)
// ============================================================================

uvec2 aquifer_add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = uint(lo < a.x);
    uint hi = a.y + b.y + carry;
    return uvec2(lo, hi);
}

uvec2 aquifer_xor64(uvec2 a, uvec2 b) {
    return uvec2(a.x ^ b.x, a.y ^ b.y);
}

uvec2 aquifer_shl64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(0u, v.x << (k - 32u));
    return uvec2(v.x << k, (v.y << k) | (v.x >> (32u - k)));
}

uvec2 aquifer_shr64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(v.y >> (k - 32u), 0u);
    return uvec2((v.x >> k) | (v.y << (32u - k)), v.y >> k);
}

uvec2 aquifer_sar64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    bool negative = (a.y & 0x80000000u) != 0u;
    if (shift >= 64u) {
        return negative ? uvec2(0xFFFFFFFFu, 0xFFFFFFFFu) : uvec2(0u, 0u);
    }
    if (shift >= 32u) {
        uint lo = a.y >> (shift - 32u);
        uint hi = negative ? 0xFFFFFFFFu : 0u;
        if (negative && shift > 32u) {
            lo |= (0xFFFFFFFFu << (64u - shift));
        }
        return uvec2(lo, hi);
    }
    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    if (negative) {
        hi |= (0xFFFFFFFFu << (32u - shift));
    }
    return uvec2(lo, hi);
}

uvec2 aquifer_rotl64(uvec2 v, uint k) {
    uvec2 left = aquifer_shl64(v, k);
    uvec2 right = aquifer_shr64(v, 64u - k);
    return uvec2(left.x | right.x, left.y | right.y);
}

uvec2 aquifer_mul64_const(uvec2 a, uint b) {
    uint a_lo = a.x;
    uint a_hi = a.y;
    uint lo_lo = a_lo & 0xFFFFu;
    uint lo_hi = a_lo >> 16;
    uint b_lo = b & 0xFFFFu;
    uint b_hi = b >> 16;
    uint p0 = lo_lo * b_lo;
    uint p1 = lo_lo * b_hi;
    uint p2 = lo_hi * b_lo;
    uint p3 = lo_hi * b_hi;
    uint mid = (p0 >> 16) + (p1 & 0xFFFFu) + (p2 & 0xFFFFu);
    uint result_lo = (p0 & 0xFFFFu) | (mid << 16);
    uint carry = mid >> 16;
    uint result_hi = p3 + (p1 >> 16) + (p2 >> 16) + carry;
    result_hi += a_hi * b;
    return uvec2(result_lo, result_hi);
}

uvec2 aquifer_signExtend64(int x) {
    return uvec2(uint(x), (x < 0) ? 0xFFFFFFFFu : 0u);
}

uvec2 aquifer_mthGetSeed(int x, int y, int z) {
    // term_x: (long)(x * 3129871) - int 乘法後符號擴展
    int temp_x = x * 3129871; // 32 位 int 乘法
    uvec2 term_x = aquifer_signExtend64(temp_x);
    // term_z: (long)z * 116129781L - long 乘法 (有 L 後綴)
    uvec2 term_z = aquifer_mul64_const(aquifer_signExtend64(z), 116129781u);
    uvec2 term_y = aquifer_signExtend64(y);
    uvec2 i = aquifer_xor64(aquifer_xor64(term_x, term_z), term_y);
    uint i_lo = i.x;
    uint i_hi = i.y;
    uvec2 lo_sq = aquifer_mul64_const(uvec2(i_lo, 0u), i_lo);
    uint cross = i_hi * i_lo;
    lo_sq.y += cross * 2u;
    uvec2 i_squared = lo_sq;
    uvec2 part1 = aquifer_mul64_const(i_squared, 42317861u);
    uvec2 part2 = aquifer_mul64_const(i, 11u);
    uvec2 result = aquifer_add64(part1, part2);
    result = aquifer_sar64(result, 16u);
    return result;
}

uvec2 xoroshiroNextLong(inout uvec4 state) {
    uvec2 lo = state.xy;
    uvec2 hi = state.zw;
    uvec2 sum = aquifer_add64(lo, hi);
    uvec2 result = aquifer_add64(aquifer_rotl64(sum, 17u), lo);
    hi = aquifer_xor64(hi, lo);
    state.xy = aquifer_xor64(aquifer_xor64(aquifer_rotl64(lo, 49u), hi), aquifer_shl64(hi, 21u));
    state.zw = aquifer_rotl64(hi, 28u);
    return result;
}

uvec4 xoroshiroInit(int gridX, int gridY, int gridZ, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec2 posHash = aquifer_mthGetSeed(gridX, gridY, gridZ);
    // Java XoroshiroPositionalRandomFactory.at():
    //   long j = i ^ this.seedLo;
    //   return new XoroshiroRandomSource(j, this.seedHi);
    uvec2 lo = aquifer_xor64(posHash, factorySeedLo);
    uvec2 hi = factorySeedHi;
    if ((lo.x | lo.y | hi.x | hi.y) == 0u) {
        lo = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        hi = uvec2(0xF3BCC909u, 0x6A09E667u);
    }
    return uvec4(lo, hi);
}

int xoroshiroNextInt(inout uvec4 state, int bound) {
    if (bound <= 0) return 0;
    uvec2 longVal = xoroshiroNextLong(state);
    uint i = longVal.x; // 使用低 32 位
    uvec2 j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
    uint k = j.x;
    if (k < uint(bound)) {
        uint negBound = uint(-bound);
        uint threshold = negBound % uint(bound);
        while (k < threshold) {
            longVal = xoroshiroNextLong(state);
            i = longVal.x;
            j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
            k = j.x;
        }
    }
    return int(j.y);
}

// 生成 aquifer 中心點位置
ivec3 getAquiferCenter(int gridX, int gridY, int gridZ) {
    uvec4 rng = xoroshiroInit(gridX, gridY, gridZ, AQUIFER_FACTORY_SEED_LO, AQUIFER_FACTORY_SEED_HI);
    int offsetX = xoroshiroNextInt(rng, AQUIFER_X_RANGE);
    int offsetY = xoroshiroNextInt(rng, AQUIFER_Y_RANGE);
    int offsetZ = xoroshiroNextInt(rng, AQUIFER_Z_RANGE);
    return ivec3(
        fromGridX(gridX, offsetX),
        fromGridY(gridY, offsetY),
        fromGridZ(gridZ, offsetZ)
    );
}

// === Aquifer IR 评估函数 (动态生成) ===
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeLavaNoise(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

// Noise localIdx=0 globalIdx=20 - NormalNoise multi-octave sampling
    // Scale: xz=1.00000000, y=1.00000000, localNoiseIdx=0, globalNoiseIdx=20
    float coordX_v0 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 1.00000000;
    float coordY_v0 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 1.00000000;
    float coordZ_v0 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 1.00000000;
    float v0 = sampleNormalNoise(20u, coordX_v0, coordY_v0, coordZ_v0);
    return v0;
}
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeFloodedness(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

// Noise localIdx=0 globalIdx=21 - NormalNoise multi-octave sampling
    // Scale: xz=1.00000000, y=0.67000000, localNoiseIdx=0, globalNoiseIdx=21
    float coordX_v0 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 1.00000000;
    float coordY_v0 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.67000000;
    float coordZ_v0 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 1.00000000;
    float v0 = sampleNormalNoise(21u, coordX_v0, coordY_v0, coordZ_v0);
    return v0;
}
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeBarrierNoise(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

// Noise localIdx=0 globalIdx=22 - NormalNoise multi-octave sampling
    // Scale: xz=1.00000000, y=0.50000000, localNoiseIdx=0, globalNoiseIdx=22
    float coordX_v0 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 1.00000000;
    float coordY_v0 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.50000000;
    float coordZ_v0 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 1.00000000;
    float v0 = sampleNormalNoise(22u, coordX_v0, coordY_v0, coordZ_v0);
    return v0;
}
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeFluidSpread(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

// Noise localIdx=0 globalIdx=23 - NormalNoise multi-octave sampling
    // Scale: xz=1.00000000, y=0.71428571, localNoiseIdx=0, globalNoiseIdx=23
    float coordX_v0 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 1.00000000;
    float coordY_v0 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.71428571;
    float coordZ_v0 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 1.00000000;
    float v0 = sampleNormalNoise(23u, coordX_v0, coordY_v0, coordZ_v0);
    return v0;
}
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeErosion(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

// ShiftedNoise localIdx=2 globalIdx=11
// ShiftA: sample at (x*0.25, 0, z*0.25) * 4
    float coordX_v1 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000;
    float coordY_v1 = 0.0;
    float coordZ_v1 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000;
    float v1 = sampleNormalNoise(9u, coordX_v1, coordY_v1, coordZ_v1) * 4.0;
    float v2 = 0.00000000;
// ShiftB: sample at (z*0.25, x*0.25, 0) * 4
    float coordX_v3 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000;
    float coordY_v3 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000;
    float coordZ_v3 = 0.0;
    float v3 = sampleNormalNoise(9u, coordX_v3, coordY_v3, coordZ_v3) * 4.0;
    // Scale: xz=0.25000000, y=0.00000000, localNoiseIdx=2, globalNoiseIdx=11
    float coordX_v0 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000 + v1;
    float coordY_v0 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.00000000 + v2;
    float coordZ_v0 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000 + v3;
    float v0 = sampleNormalNoise(11u, coordX_v0, coordY_v0, coordZ_v0);
    return v0;
}
// ============================================
// computeDensity - IR 生成的密度计算函数
// ============================================
float computeDepth(float x, float y, float z) {
// 构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)
    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围
    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致
    const float ROUND_OFF = 33554432.0;
    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;
    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;

    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)
    struct { ivec4 absInt; vec4 absFrac; } uCoord;
    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);
    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);
    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0

    float v0 = mix(1.500000, -1.500000, clamp((y - -64.000000) / 384.000000, 0.0, 1.0));
    float v1 = 0.0; // BlendOffset
    float v2 = 1.00000000;
    float v3 = -1.00000000;
    float v4 = 1.0; // BlendAlpha
    float v5 = v3 * v4;
    float v6 = v2 + v5;
    float v7 = v1 * v6;
    float v8 = -0.50375003;
// ShiftedNoise localIdx=2 globalIdx=57
// ShiftA: sample at (x*0.25, 0, z*0.25) * 4
    float coordX_v10 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000;
    float coordY_v10 = 0.0;
    float coordZ_v10 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000;
    float v10 = sampleNormalNoise(55u, coordX_v10, coordY_v10, coordZ_v10) * 4.0;
    float v11 = 0.00000000;
// ShiftB: sample at (z*0.25, x*0.25, 0) * 4
    float coordX_v12 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000;
    float coordY_v12 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000;
    float coordZ_v12 = 0.0;
    float v12 = sampleNormalNoise(55u, coordX_v12, coordY_v12, coordZ_v12) * 4.0;
    // Scale: xz=0.25000000, y=0.00000000, localNoiseIdx=2, globalNoiseIdx=57
    float coordX_v9 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000 + v10;
    float coordY_v9 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.00000000 + v11;
    float coordZ_v9 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000 + v12;
    float v9 = sampleNormalNoise(57u, coordX_v9, coordY_v9, coordZ_v9);
// Spline[10pts] branchless
    float v14 = 0.04400000;
    float v15 = -0.22220001;
    float v16 = -0.22220001;
    float v17 = -0.12000000;
    float v18 = -0.12000000;
// ShiftedNoise localIdx=3 globalIdx=58
    // Scale: xz=0.25000000, y=0.00000000, localNoiseIdx=3, globalNoiseIdx=58
    float coordX_v19 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000 + v10;
    float coordY_v19 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.00000000 + v11;
    float coordZ_v19 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000 + v12;
    float v19 = sampleNormalNoise(58u, coordX_v19, coordY_v19, coordZ_v19);
// Spline[7pts] branchless
    float v21 = -3.00000000;
    float v22 = -0.33333333;
    float v23 = -0.66666667;
// ShiftedNoise localIdx=4 globalIdx=59
    // Scale: xz=0.25000000, y=0.00000000, localNoiseIdx=4, globalNoiseIdx=59
    float coordX_v24 = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * 0.25000000 + v10;
    float coordY_v24 = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * 0.00000000 + v11;
    float coordZ_v24 = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * 0.25000000 + v12;
    float v24 = sampleNormalNoise(59u, coordX_v24, coordY_v24, coordZ_v24);
    float v25 = abs(v24);
    float v26 = v23 + v25;
    float v27 = abs(v26);
    float v28 = v22 + v27;
    float v29 = v21 * v28;
// Spline[2pts] branchless
    float v31 = -0.08880186;
    float v32 = 0.69000006;
    float sp_x_v30 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v30 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v30 = int(dot(step(sp_locs0_v30, vec4(sp_x_v30)), vec4(1.0)));
    sp_seg_v30 = clamp(sp_seg_v30, 0, 0);
    float sp_loc0_v30 = float[1](-1.00000000)[sp_seg_v30];
    float sp_dx_v30 = float[1](2.00000000)[sp_seg_v30];
    float sp_m0_v30 = float[1](0.77880192)[sp_seg_v30];
    float sp_m1_v30 = float[1](0.77880192)[sp_seg_v30];
    float sp_v0_v30 = float[2](v31, v32)[sp_seg_v30];
    float sp_v1_v30 = float[2](v31, v32)[sp_seg_v30 + 1];
    // Hermite interpolation
    float sp_t_v30 = (sp_x_v30 - sp_loc0_v30) / sp_dx_v30;
    sp_t_v30 = clamp(sp_t_v30, 0.0, 1.0);
    float sp_dv_v30 = sp_v1_v30 - sp_v0_v30;
    float sp_h8_v30 = sp_m0_v30 - sp_dv_v30;
    float sp_h9_v30 = -sp_m1_v30 + sp_dv_v30;
    float sp_inner_v30 = mix(sp_v0_v30, sp_v1_v30, sp_t_v30) + sp_t_v30 * (1.0 - sp_t_v30) * mix(sp_h8_v30, sp_h9_v30, sp_t_v30);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v30 = v31 + 0.38940096 * (sp_x_v30 - -1.00000000);
    float sp_rightExtrap_v30 = v32 + 0.38940096 * (sp_x_v30 - 1.00000000);
    float sp_inLeft_v30 = 1.0 - step(-1.00000000, sp_x_v30);
    float sp_inRight_v30 = step(1.00000000, sp_x_v30);
    float v30 = mix(mix(sp_inner_v30, sp_rightExtrap_v30, sp_inRight_v30), sp_leftExtrap_v30, sp_inLeft_v30);
// Spline[2pts] branchless
    float v34 = -0.11576036;
    float v35 = 0.64000010;
    float sp_x_v33 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v33 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v33 = int(dot(step(sp_locs0_v33, vec4(sp_x_v33)), vec4(1.0)));
    sp_seg_v33 = clamp(sp_seg_v33, 0, 0);
    float sp_loc0_v33 = float[1](-1.00000000)[sp_seg_v33];
    float sp_dx_v33 = float[1](2.00000000)[sp_seg_v33];
    float sp_m0_v33 = float[1](0.75576043)[sp_seg_v33];
    float sp_m1_v33 = float[1](0.75576043)[sp_seg_v33];
    float sp_v0_v33 = float[2](v34, v35)[sp_seg_v33];
    float sp_v1_v33 = float[2](v34, v35)[sp_seg_v33 + 1];
    // Hermite interpolation
    float sp_t_v33 = (sp_x_v33 - sp_loc0_v33) / sp_dx_v33;
    sp_t_v33 = clamp(sp_t_v33, 0.0, 1.0);
    float sp_dv_v33 = sp_v1_v33 - sp_v0_v33;
    float sp_h8_v33 = sp_m0_v33 - sp_dv_v33;
    float sp_h9_v33 = -sp_m1_v33 + sp_dv_v33;
    float sp_inner_v33 = mix(sp_v0_v33, sp_v1_v33, sp_t_v33) + sp_t_v33 * (1.0 - sp_t_v33) * mix(sp_h8_v33, sp_h9_v33, sp_t_v33);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v33 = v34 + 0.37788022 * (sp_x_v33 - -1.00000000);
    float sp_rightExtrap_v33 = v35 + 0.37788022 * (sp_x_v33 - 1.00000000);
    float sp_inLeft_v33 = 1.0 - step(-1.00000000, sp_x_v33);
    float sp_inRight_v33 = step(1.00000000, sp_x_v33);
    float v33 = mix(mix(sp_inner_v33, sp_rightExtrap_v33, sp_inRight_v33), sp_leftExtrap_v33, sp_inLeft_v33);
// Spline[6pts] branchless
    float v37 = -0.22220001;
    float v38 = -0.22220001;
    float v39 = 0.00000000;
    float v40 = 0.00000003;
    float v41 = 0.00000003;
    float v42 = 0.10000002;
    float sp_x_v36 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v36 = vec4(-0.75000000, -0.64999998, 0.59545469, 0.60545468);
    vec4 sp_locs1_v36 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v36 = int(dot(step(sp_locs0_v36, vec4(sp_x_v36)), vec4(1.0)) + dot(step(sp_locs1_v36, vec4(sp_x_v36)), vec4(1.0)));
    sp_seg_v36 = clamp(sp_seg_v36, 0, 4);
    float sp_loc0_v36 = float[5](-1.00000000, -0.75000000, -0.64999998, 0.59545469, 0.60545468)[sp_seg_v36];
    float sp_dx_v36 = float[5](0.25000000, 0.10000002, 1.24545467, 0.00999999, 0.39454532)[sp_seg_v36];
    float sp_m0_v36 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.09999999)[sp_seg_v36];
    float sp_m1_v36 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00253456, 0.09999999)[sp_seg_v36];
    float sp_v0_v36 = float[6](v37, v38, v39, v40, v41, v42)[sp_seg_v36];
    float sp_v1_v36 = float[6](v37, v38, v39, v40, v41, v42)[sp_seg_v36 + 1];
    // Hermite interpolation
    float sp_t_v36 = (sp_x_v36 - sp_loc0_v36) / sp_dx_v36;
    sp_t_v36 = clamp(sp_t_v36, 0.0, 1.0);
    float sp_dv_v36 = sp_v1_v36 - sp_v0_v36;
    float sp_h8_v36 = sp_m0_v36 - sp_dv_v36;
    float sp_h9_v36 = -sp_m1_v36 + sp_dv_v36;
    float sp_inner_v36 = mix(sp_v0_v36, sp_v1_v36, sp_t_v36) + sp_t_v36 * (1.0 - sp_t_v36) * mix(sp_h8_v36, sp_h9_v36, sp_t_v36);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v36 = v37;
    float sp_rightExtrap_v36 = v42 + 0.25345629 * (sp_x_v36 - 1.00000000);
    float sp_inLeft_v36 = 1.0 - step(-1.00000000, sp_x_v36);
    float sp_inRight_v36 = step(1.00000000, sp_x_v36);
    float v36 = mix(mix(sp_inner_v36, sp_rightExtrap_v36, sp_inRight_v36), sp_leftExtrap_v36, sp_inLeft_v36);
// Spline[5pts] branchless
    float v44 = -0.30000001;
    float v45 = 0.05000000;
    float v46 = 0.05000000;
    float v47 = 0.05000000;
    float v48 = 0.06000000;
    float sp_x_v43 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v43 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v43 = int(dot(step(sp_locs0_v43, vec4(sp_x_v43)), vec4(1.0)));
    sp_seg_v43 = clamp(sp_seg_v43, 0, 3);
    float sp_loc0_v43 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v43];
    float sp_dx_v43 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v43];
    float sp_m0_v43 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v43];
    float sp_m1_v43 = float[4](0.00000000, 0.00000000, 0.00000000, 0.00420000)[sp_seg_v43];
    float sp_v0_v43 = float[5](v44, v45, v46, v47, v48)[sp_seg_v43];
    float sp_v1_v43 = float[5](v44, v45, v46, v47, v48)[sp_seg_v43 + 1];
    // Hermite interpolation
    float sp_t_v43 = (sp_x_v43 - sp_loc0_v43) / sp_dx_v43;
    sp_t_v43 = clamp(sp_t_v43, 0.0, 1.0);
    float sp_dv_v43 = sp_v1_v43 - sp_v0_v43;
    float sp_h8_v43 = sp_m0_v43 - sp_dv_v43;
    float sp_h9_v43 = -sp_m1_v43 + sp_dv_v43;
    float sp_inner_v43 = mix(sp_v0_v43, sp_v1_v43, sp_t_v43) + sp_t_v43 * (1.0 - sp_t_v43) * mix(sp_h8_v43, sp_h9_v43, sp_t_v43);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v43 = v44 + 0.50000000 * (sp_x_v43 - -1.00000000);
    float sp_rightExtrap_v43 = v48 + 0.00700000 * (sp_x_v43 - 1.00000000);
    float sp_inLeft_v43 = 1.0 - step(-1.00000000, sp_x_v43);
    float sp_inRight_v43 = step(1.00000000, sp_x_v43);
    float v43 = mix(mix(sp_inner_v43, sp_rightExtrap_v43, sp_inRight_v43), sp_leftExtrap_v43, sp_inLeft_v43);
// Spline[5pts] branchless
    float v50 = -0.15000001;
    float v51 = 0.00000000;
    float v52 = 0.00000000;
    float v53 = 0.05000000;
    float v54 = 0.06000000;
    float sp_x_v49 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v49 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v49 = int(dot(step(sp_locs0_v49, vec4(sp_x_v49)), vec4(1.0)));
    sp_seg_v49 = clamp(sp_seg_v49, 0, 3);
    float sp_loc0_v49 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v49];
    float sp_dx_v49 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v49];
    float sp_m0_v49 = float[4](0.30000001, 0.00000000, 0.00000000, 0.06000000)[sp_seg_v49];
    float sp_m1_v49 = float[4](0.00000000, 0.00000000, 0.04000000, 0.00420000)[sp_seg_v49];
    float sp_v0_v49 = float[5](v50, v51, v52, v53, v54)[sp_seg_v49];
    float sp_v1_v49 = float[5](v50, v51, v52, v53, v54)[sp_seg_v49 + 1];
    // Hermite interpolation
    float sp_t_v49 = (sp_x_v49 - sp_loc0_v49) / sp_dx_v49;
    sp_t_v49 = clamp(sp_t_v49, 0.0, 1.0);
    float sp_dv_v49 = sp_v1_v49 - sp_v0_v49;
    float sp_h8_v49 = sp_m0_v49 - sp_dv_v49;
    float sp_h9_v49 = -sp_m1_v49 + sp_dv_v49;
    float sp_inner_v49 = mix(sp_v0_v49, sp_v1_v49, sp_t_v49) + sp_t_v49 * (1.0 - sp_t_v49) * mix(sp_h8_v49, sp_h9_v49, sp_t_v49);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v49 = v50 + 0.50000000 * (sp_x_v49 - -1.00000000);
    float sp_rightExtrap_v49 = v54 + 0.00700000 * (sp_x_v49 - 1.00000000);
    float sp_inLeft_v49 = 1.0 - step(-1.00000000, sp_x_v49);
    float sp_inRight_v49 = step(1.00000000, sp_x_v49);
    float v49 = mix(mix(sp_inner_v49, sp_rightExtrap_v49, sp_inRight_v49), sp_leftExtrap_v49, sp_inLeft_v49);
// Spline[5pts] branchless
    float v56 = -0.15000001;
    float v57 = 0.00000000;
    float v58 = 0.00000000;
    float v59 = 0.00000000;
    float v60 = 0.00000000;
    float sp_x_v55 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v55 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v55 = int(dot(step(sp_locs0_v55, vec4(sp_x_v55)), vec4(1.0)));
    sp_seg_v55 = clamp(sp_seg_v55, 0, 3);
    float sp_loc0_v55 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v55];
    float sp_dx_v55 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v55];
    float sp_m0_v55 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v55];
    float sp_m1_v55 = float[4](0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v55];
    float sp_v0_v55 = float[5](v56, v57, v58, v59, v60)[sp_seg_v55];
    float sp_v1_v55 = float[5](v56, v57, v58, v59, v60)[sp_seg_v55 + 1];
    // Hermite interpolation
    float sp_t_v55 = (sp_x_v55 - sp_loc0_v55) / sp_dx_v55;
    sp_t_v55 = clamp(sp_t_v55, 0.0, 1.0);
    float sp_dv_v55 = sp_v1_v55 - sp_v0_v55;
    float sp_h8_v55 = sp_m0_v55 - sp_dv_v55;
    float sp_h9_v55 = -sp_m1_v55 + sp_dv_v55;
    float sp_inner_v55 = mix(sp_v0_v55, sp_v1_v55, sp_t_v55) + sp_t_v55 * (1.0 - sp_t_v55) * mix(sp_h8_v55, sp_h9_v55, sp_t_v55);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v55 = v56 + 0.50000000 * (sp_x_v55 - -1.00000000);
    float sp_rightExtrap_v55 = v60;
    float sp_inLeft_v55 = 1.0 - step(-1.00000000, sp_x_v55);
    float sp_inRight_v55 = step(1.00000000, sp_x_v55);
    float v55 = mix(mix(sp_inner_v55, sp_rightExtrap_v55, sp_inRight_v55), sp_leftExtrap_v55, sp_inLeft_v55);
// Spline[5pts] branchless
    float v62 = -0.02000000;
    float v63 = -0.03000000;
    float v64 = -0.03000000;
    float v65 = 0.00000000;
    float v66 = 0.00000000;
    float sp_x_v61 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v61 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v61 = int(dot(step(sp_locs0_v61, vec4(sp_x_v61)), vec4(1.0)));
    sp_seg_v61 = clamp(sp_seg_v61, 0, 3);
    float sp_loc0_v61 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v61];
    float sp_dx_v61 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v61];
    float sp_m0_v61 = float[4](0.00000000, 0.00000000, 0.00000000, 0.03600000)[sp_seg_v61];
    float sp_m1_v61 = float[4](0.00000000, 0.00000000, 0.02400000, 0.00000000)[sp_seg_v61];
    float sp_v0_v61 = float[5](v62, v63, v64, v65, v66)[sp_seg_v61];
    float sp_v1_v61 = float[5](v62, v63, v64, v65, v66)[sp_seg_v61 + 1];
    // Hermite interpolation
    float sp_t_v61 = (sp_x_v61 - sp_loc0_v61) / sp_dx_v61;
    sp_t_v61 = clamp(sp_t_v61, 0.0, 1.0);
    float sp_dv_v61 = sp_v1_v61 - sp_v0_v61;
    float sp_h8_v61 = sp_m0_v61 - sp_dv_v61;
    float sp_h9_v61 = -sp_m1_v61 + sp_dv_v61;
    float sp_inner_v61 = mix(sp_v0_v61, sp_v1_v61, sp_t_v61) + sp_t_v61 * (1.0 - sp_t_v61) * mix(sp_h8_v61, sp_h9_v61, sp_t_v61);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v61 = v62;
    float sp_rightExtrap_v61 = v66;
    float sp_inLeft_v61 = 1.0 - step(-1.00000000, sp_x_v61);
    float sp_inRight_v61 = step(1.00000000, sp_x_v61);
    float v61 = mix(mix(sp_inner_v61, sp_rightExtrap_v61, sp_inRight_v61), sp_leftExtrap_v61, sp_inLeft_v61);
    float sp_x_v20 = v19;
    // Vectorized segment index lookup
    vec4 sp_locs0_v20 = vec4(-0.69999999, -0.40000001, -0.34999999, -0.10000000);
    vec4 sp_locs1_v20 = vec4(0.20000000, 0.69999999, 1e30, 1e30);
    int sp_seg_v20 = int(dot(step(sp_locs0_v20, vec4(sp_x_v20)), vec4(1.0)) + dot(step(sp_locs1_v20, vec4(sp_x_v20)), vec4(1.0)));
    sp_seg_v20 = clamp(sp_seg_v20, 0, 5);
    float sp_loc0_v20 = float[6](-0.85000002, -0.69999999, -0.40000001, -0.34999999, -0.10000000, 0.20000000)[sp_seg_v20];
    float sp_dx_v20 = float[6](0.15000004, 0.29999998, 0.05000001, 0.25000000, 0.30000001, 0.50000000)[sp_seg_v20];
    float sp_m0_v20 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v20];
    float sp_m1_v20 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v20];
    float sp_v0_v20 = float[7](v30, v33, v36, v43, v49, v55, v61)[sp_seg_v20];
    float sp_v1_v20 = float[7](v30, v33, v36, v43, v49, v55, v61)[sp_seg_v20 + 1];
    // Hermite interpolation
    float sp_t_v20 = (sp_x_v20 - sp_loc0_v20) / sp_dx_v20;
    sp_t_v20 = clamp(sp_t_v20, 0.0, 1.0);
    float sp_dv_v20 = sp_v1_v20 - sp_v0_v20;
    float sp_h8_v20 = sp_m0_v20 - sp_dv_v20;
    float sp_h9_v20 = -sp_m1_v20 + sp_dv_v20;
    float sp_inner_v20 = mix(sp_v0_v20, sp_v1_v20, sp_t_v20) + sp_t_v20 * (1.0 - sp_t_v20) * mix(sp_h8_v20, sp_h9_v20, sp_t_v20);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v20 = v30;
    float sp_rightExtrap_v20 = v61;
    float sp_inLeft_v20 = 1.0 - step(-0.85000002, sp_x_v20);
    float sp_inRight_v20 = step(0.69999999, sp_x_v20);
    float v20 = mix(mix(sp_inner_v20, sp_rightExtrap_v20, sp_inRight_v20), sp_leftExtrap_v20, sp_inLeft_v20);
// Spline[7pts] branchless
// Spline[2pts] branchless
    float v69 = -0.08880186;
    float v70 = 0.69000006;
    float sp_x_v68 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v68 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v68 = int(dot(step(sp_locs0_v68, vec4(sp_x_v68)), vec4(1.0)));
    sp_seg_v68 = clamp(sp_seg_v68, 0, 0);
    float sp_loc0_v68 = float[1](-1.00000000)[sp_seg_v68];
    float sp_dx_v68 = float[1](2.00000000)[sp_seg_v68];
    float sp_m0_v68 = float[1](0.77880192)[sp_seg_v68];
    float sp_m1_v68 = float[1](0.77880192)[sp_seg_v68];
    float sp_v0_v68 = float[2](v69, v70)[sp_seg_v68];
    float sp_v1_v68 = float[2](v69, v70)[sp_seg_v68 + 1];
    // Hermite interpolation
    float sp_t_v68 = (sp_x_v68 - sp_loc0_v68) / sp_dx_v68;
    sp_t_v68 = clamp(sp_t_v68, 0.0, 1.0);
    float sp_dv_v68 = sp_v1_v68 - sp_v0_v68;
    float sp_h8_v68 = sp_m0_v68 - sp_dv_v68;
    float sp_h9_v68 = -sp_m1_v68 + sp_dv_v68;
    float sp_inner_v68 = mix(sp_v0_v68, sp_v1_v68, sp_t_v68) + sp_t_v68 * (1.0 - sp_t_v68) * mix(sp_h8_v68, sp_h9_v68, sp_t_v68);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v68 = v69 + 0.38940096 * (sp_x_v68 - -1.00000000);
    float sp_rightExtrap_v68 = v70 + 0.38940096 * (sp_x_v68 - 1.00000000);
    float sp_inLeft_v68 = 1.0 - step(-1.00000000, sp_x_v68);
    float sp_inRight_v68 = step(1.00000000, sp_x_v68);
    float v68 = mix(mix(sp_inner_v68, sp_rightExtrap_v68, sp_inRight_v68), sp_leftExtrap_v68, sp_inLeft_v68);
// Spline[2pts] branchless
    float v72 = -0.11576036;
    float v73 = 0.64000010;
    float sp_x_v71 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v71 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v71 = int(dot(step(sp_locs0_v71, vec4(sp_x_v71)), vec4(1.0)));
    sp_seg_v71 = clamp(sp_seg_v71, 0, 0);
    float sp_loc0_v71 = float[1](-1.00000000)[sp_seg_v71];
    float sp_dx_v71 = float[1](2.00000000)[sp_seg_v71];
    float sp_m0_v71 = float[1](0.75576043)[sp_seg_v71];
    float sp_m1_v71 = float[1](0.75576043)[sp_seg_v71];
    float sp_v0_v71 = float[2](v72, v73)[sp_seg_v71];
    float sp_v1_v71 = float[2](v72, v73)[sp_seg_v71 + 1];
    // Hermite interpolation
    float sp_t_v71 = (sp_x_v71 - sp_loc0_v71) / sp_dx_v71;
    sp_t_v71 = clamp(sp_t_v71, 0.0, 1.0);
    float sp_dv_v71 = sp_v1_v71 - sp_v0_v71;
    float sp_h8_v71 = sp_m0_v71 - sp_dv_v71;
    float sp_h9_v71 = -sp_m1_v71 + sp_dv_v71;
    float sp_inner_v71 = mix(sp_v0_v71, sp_v1_v71, sp_t_v71) + sp_t_v71 * (1.0 - sp_t_v71) * mix(sp_h8_v71, sp_h9_v71, sp_t_v71);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v71 = v72 + 0.37788022 * (sp_x_v71 - -1.00000000);
    float sp_rightExtrap_v71 = v73 + 0.37788022 * (sp_x_v71 - 1.00000000);
    float sp_inLeft_v71 = 1.0 - step(-1.00000000, sp_x_v71);
    float sp_inRight_v71 = step(1.00000000, sp_x_v71);
    float v71 = mix(mix(sp_inner_v71, sp_rightExtrap_v71, sp_inRight_v71), sp_leftExtrap_v71, sp_inLeft_v71);
// Spline[6pts] branchless
    float v75 = -0.22220001;
    float v76 = -0.22220001;
    float v77 = 0.00000000;
    float v78 = 0.00000003;
    float v79 = 0.00000003;
    float v80 = 0.10000002;
    float sp_x_v74 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v74 = vec4(-0.75000000, -0.64999998, 0.59545469, 0.60545468);
    vec4 sp_locs1_v74 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v74 = int(dot(step(sp_locs0_v74, vec4(sp_x_v74)), vec4(1.0)) + dot(step(sp_locs1_v74, vec4(sp_x_v74)), vec4(1.0)));
    sp_seg_v74 = clamp(sp_seg_v74, 0, 4);
    float sp_loc0_v74 = float[5](-1.00000000, -0.75000000, -0.64999998, 0.59545469, 0.60545468)[sp_seg_v74];
    float sp_dx_v74 = float[5](0.25000000, 0.10000002, 1.24545467, 0.00999999, 0.39454532)[sp_seg_v74];
    float sp_m0_v74 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.09999999)[sp_seg_v74];
    float sp_m1_v74 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00253456, 0.09999999)[sp_seg_v74];
    float sp_v0_v74 = float[6](v75, v76, v77, v78, v79, v80)[sp_seg_v74];
    float sp_v1_v74 = float[6](v75, v76, v77, v78, v79, v80)[sp_seg_v74 + 1];
    // Hermite interpolation
    float sp_t_v74 = (sp_x_v74 - sp_loc0_v74) / sp_dx_v74;
    sp_t_v74 = clamp(sp_t_v74, 0.0, 1.0);
    float sp_dv_v74 = sp_v1_v74 - sp_v0_v74;
    float sp_h8_v74 = sp_m0_v74 - sp_dv_v74;
    float sp_h9_v74 = -sp_m1_v74 + sp_dv_v74;
    float sp_inner_v74 = mix(sp_v0_v74, sp_v1_v74, sp_t_v74) + sp_t_v74 * (1.0 - sp_t_v74) * mix(sp_h8_v74, sp_h9_v74, sp_t_v74);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v74 = v75;
    float sp_rightExtrap_v74 = v80 + 0.25345629 * (sp_x_v74 - 1.00000000);
    float sp_inLeft_v74 = 1.0 - step(-1.00000000, sp_x_v74);
    float sp_inRight_v74 = step(1.00000000, sp_x_v74);
    float v74 = mix(mix(sp_inner_v74, sp_rightExtrap_v74, sp_inRight_v74), sp_leftExtrap_v74, sp_inLeft_v74);
// Spline[5pts] branchless
    float v82 = -0.30000001;
    float v83 = 0.05000000;
    float v84 = 0.05000000;
    float v85 = 0.05000000;
    float v86 = 0.06000000;
    float sp_x_v81 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v81 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v81 = int(dot(step(sp_locs0_v81, vec4(sp_x_v81)), vec4(1.0)));
    sp_seg_v81 = clamp(sp_seg_v81, 0, 3);
    float sp_loc0_v81 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v81];
    float sp_dx_v81 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v81];
    float sp_m0_v81 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v81];
    float sp_m1_v81 = float[4](0.00000000, 0.00000000, 0.00000000, 0.00420000)[sp_seg_v81];
    float sp_v0_v81 = float[5](v82, v83, v84, v85, v86)[sp_seg_v81];
    float sp_v1_v81 = float[5](v82, v83, v84, v85, v86)[sp_seg_v81 + 1];
    // Hermite interpolation
    float sp_t_v81 = (sp_x_v81 - sp_loc0_v81) / sp_dx_v81;
    sp_t_v81 = clamp(sp_t_v81, 0.0, 1.0);
    float sp_dv_v81 = sp_v1_v81 - sp_v0_v81;
    float sp_h8_v81 = sp_m0_v81 - sp_dv_v81;
    float sp_h9_v81 = -sp_m1_v81 + sp_dv_v81;
    float sp_inner_v81 = mix(sp_v0_v81, sp_v1_v81, sp_t_v81) + sp_t_v81 * (1.0 - sp_t_v81) * mix(sp_h8_v81, sp_h9_v81, sp_t_v81);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v81 = v82 + 0.50000000 * (sp_x_v81 - -1.00000000);
    float sp_rightExtrap_v81 = v86 + 0.00700000 * (sp_x_v81 - 1.00000000);
    float sp_inLeft_v81 = 1.0 - step(-1.00000000, sp_x_v81);
    float sp_inRight_v81 = step(1.00000000, sp_x_v81);
    float v81 = mix(mix(sp_inner_v81, sp_rightExtrap_v81, sp_inRight_v81), sp_leftExtrap_v81, sp_inLeft_v81);
// Spline[5pts] branchless
    float v88 = -0.15000001;
    float v89 = 0.00000000;
    float v90 = 0.00000000;
    float v91 = 0.05000000;
    float v92 = 0.06000000;
    float sp_x_v87 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v87 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v87 = int(dot(step(sp_locs0_v87, vec4(sp_x_v87)), vec4(1.0)));
    sp_seg_v87 = clamp(sp_seg_v87, 0, 3);
    float sp_loc0_v87 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v87];
    float sp_dx_v87 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v87];
    float sp_m0_v87 = float[4](0.30000001, 0.00000000, 0.00000000, 0.06000000)[sp_seg_v87];
    float sp_m1_v87 = float[4](0.00000000, 0.00000000, 0.04000000, 0.00420000)[sp_seg_v87];
    float sp_v0_v87 = float[5](v88, v89, v90, v91, v92)[sp_seg_v87];
    float sp_v1_v87 = float[5](v88, v89, v90, v91, v92)[sp_seg_v87 + 1];
    // Hermite interpolation
    float sp_t_v87 = (sp_x_v87 - sp_loc0_v87) / sp_dx_v87;
    sp_t_v87 = clamp(sp_t_v87, 0.0, 1.0);
    float sp_dv_v87 = sp_v1_v87 - sp_v0_v87;
    float sp_h8_v87 = sp_m0_v87 - sp_dv_v87;
    float sp_h9_v87 = -sp_m1_v87 + sp_dv_v87;
    float sp_inner_v87 = mix(sp_v0_v87, sp_v1_v87, sp_t_v87) + sp_t_v87 * (1.0 - sp_t_v87) * mix(sp_h8_v87, sp_h9_v87, sp_t_v87);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v87 = v88 + 0.50000000 * (sp_x_v87 - -1.00000000);
    float sp_rightExtrap_v87 = v92 + 0.00700000 * (sp_x_v87 - 1.00000000);
    float sp_inLeft_v87 = 1.0 - step(-1.00000000, sp_x_v87);
    float sp_inRight_v87 = step(1.00000000, sp_x_v87);
    float v87 = mix(mix(sp_inner_v87, sp_rightExtrap_v87, sp_inRight_v87), sp_leftExtrap_v87, sp_inLeft_v87);
// Spline[5pts] branchless
    float v94 = -0.15000001;
    float v95 = 0.00000000;
    float v96 = 0.00000000;
    float v97 = 0.00000000;
    float v98 = 0.00000000;
    float sp_x_v93 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v93 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v93 = int(dot(step(sp_locs0_v93, vec4(sp_x_v93)), vec4(1.0)));
    sp_seg_v93 = clamp(sp_seg_v93, 0, 3);
    float sp_loc0_v93 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v93];
    float sp_dx_v93 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v93];
    float sp_m0_v93 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v93];
    float sp_m1_v93 = float[4](0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v93];
    float sp_v0_v93 = float[5](v94, v95, v96, v97, v98)[sp_seg_v93];
    float sp_v1_v93 = float[5](v94, v95, v96, v97, v98)[sp_seg_v93 + 1];
    // Hermite interpolation
    float sp_t_v93 = (sp_x_v93 - sp_loc0_v93) / sp_dx_v93;
    sp_t_v93 = clamp(sp_t_v93, 0.0, 1.0);
    float sp_dv_v93 = sp_v1_v93 - sp_v0_v93;
    float sp_h8_v93 = sp_m0_v93 - sp_dv_v93;
    float sp_h9_v93 = -sp_m1_v93 + sp_dv_v93;
    float sp_inner_v93 = mix(sp_v0_v93, sp_v1_v93, sp_t_v93) + sp_t_v93 * (1.0 - sp_t_v93) * mix(sp_h8_v93, sp_h9_v93, sp_t_v93);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v93 = v94 + 0.50000000 * (sp_x_v93 - -1.00000000);
    float sp_rightExtrap_v93 = v98;
    float sp_inLeft_v93 = 1.0 - step(-1.00000000, sp_x_v93);
    float sp_inRight_v93 = step(1.00000000, sp_x_v93);
    float v93 = mix(mix(sp_inner_v93, sp_rightExtrap_v93, sp_inRight_v93), sp_leftExtrap_v93, sp_inLeft_v93);
// Spline[5pts] branchless
    float v100 = -0.02000000;
    float v101 = -0.03000000;
    float v102 = -0.03000000;
    float v103 = 0.00000000;
    float v104 = 0.00000000;
    float sp_x_v99 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v99 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v99 = int(dot(step(sp_locs0_v99, vec4(sp_x_v99)), vec4(1.0)));
    sp_seg_v99 = clamp(sp_seg_v99, 0, 3);
    float sp_loc0_v99 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v99];
    float sp_dx_v99 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v99];
    float sp_m0_v99 = float[4](0.00000000, 0.00000000, 0.00000000, 0.03600000)[sp_seg_v99];
    float sp_m1_v99 = float[4](0.00000000, 0.00000000, 0.02400000, 0.00000000)[sp_seg_v99];
    float sp_v0_v99 = float[5](v100, v101, v102, v103, v104)[sp_seg_v99];
    float sp_v1_v99 = float[5](v100, v101, v102, v103, v104)[sp_seg_v99 + 1];
    // Hermite interpolation
    float sp_t_v99 = (sp_x_v99 - sp_loc0_v99) / sp_dx_v99;
    sp_t_v99 = clamp(sp_t_v99, 0.0, 1.0);
    float sp_dv_v99 = sp_v1_v99 - sp_v0_v99;
    float sp_h8_v99 = sp_m0_v99 - sp_dv_v99;
    float sp_h9_v99 = -sp_m1_v99 + sp_dv_v99;
    float sp_inner_v99 = mix(sp_v0_v99, sp_v1_v99, sp_t_v99) + sp_t_v99 * (1.0 - sp_t_v99) * mix(sp_h8_v99, sp_h9_v99, sp_t_v99);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v99 = v100;
    float sp_rightExtrap_v99 = v104;
    float sp_inLeft_v99 = 1.0 - step(-1.00000000, sp_x_v99);
    float sp_inRight_v99 = step(1.00000000, sp_x_v99);
    float v99 = mix(mix(sp_inner_v99, sp_rightExtrap_v99, sp_inRight_v99), sp_leftExtrap_v99, sp_inLeft_v99);
    float sp_x_v67 = v19;
    // Vectorized segment index lookup
    vec4 sp_locs0_v67 = vec4(-0.69999999, -0.40000001, -0.34999999, -0.10000000);
    vec4 sp_locs1_v67 = vec4(0.20000000, 0.69999999, 1e30, 1e30);
    int sp_seg_v67 = int(dot(step(sp_locs0_v67, vec4(sp_x_v67)), vec4(1.0)) + dot(step(sp_locs1_v67, vec4(sp_x_v67)), vec4(1.0)));
    sp_seg_v67 = clamp(sp_seg_v67, 0, 5);
    float sp_loc0_v67 = float[6](-0.85000002, -0.69999999, -0.40000001, -0.34999999, -0.10000000, 0.20000000)[sp_seg_v67];
    float sp_dx_v67 = float[6](0.15000004, 0.29999998, 0.05000001, 0.25000000, 0.30000001, 0.50000000)[sp_seg_v67];
    float sp_m0_v67 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v67];
    float sp_m1_v67 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v67];
    float sp_v0_v67 = float[7](v68, v71, v74, v81, v87, v93, v99)[sp_seg_v67];
    float sp_v1_v67 = float[7](v68, v71, v74, v81, v87, v93, v99)[sp_seg_v67 + 1];
    // Hermite interpolation
    float sp_t_v67 = (sp_x_v67 - sp_loc0_v67) / sp_dx_v67;
    sp_t_v67 = clamp(sp_t_v67, 0.0, 1.0);
    float sp_dv_v67 = sp_v1_v67 - sp_v0_v67;
    float sp_h8_v67 = sp_m0_v67 - sp_dv_v67;
    float sp_h9_v67 = -sp_m1_v67 + sp_dv_v67;
    float sp_inner_v67 = mix(sp_v0_v67, sp_v1_v67, sp_t_v67) + sp_t_v67 * (1.0 - sp_t_v67) * mix(sp_h8_v67, sp_h9_v67, sp_t_v67);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v67 = v68;
    float sp_rightExtrap_v67 = v99;
    float sp_inLeft_v67 = 1.0 - step(-0.85000002, sp_x_v67);
    float sp_inRight_v67 = step(0.69999999, sp_x_v67);
    float v67 = mix(mix(sp_inner_v67, sp_rightExtrap_v67, sp_inRight_v67), sp_leftExtrap_v67, sp_inLeft_v67);
// Spline[7pts] branchless
// Spline[2pts] branchless
    float v107 = -0.08880186;
    float v108 = 0.69000006;
    float sp_x_v106 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v106 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v106 = int(dot(step(sp_locs0_v106, vec4(sp_x_v106)), vec4(1.0)));
    sp_seg_v106 = clamp(sp_seg_v106, 0, 0);
    float sp_loc0_v106 = float[1](-1.00000000)[sp_seg_v106];
    float sp_dx_v106 = float[1](2.00000000)[sp_seg_v106];
    float sp_m0_v106 = float[1](0.77880192)[sp_seg_v106];
    float sp_m1_v106 = float[1](0.77880192)[sp_seg_v106];
    float sp_v0_v106 = float[2](v107, v108)[sp_seg_v106];
    float sp_v1_v106 = float[2](v107, v108)[sp_seg_v106 + 1];
    // Hermite interpolation
    float sp_t_v106 = (sp_x_v106 - sp_loc0_v106) / sp_dx_v106;
    sp_t_v106 = clamp(sp_t_v106, 0.0, 1.0);
    float sp_dv_v106 = sp_v1_v106 - sp_v0_v106;
    float sp_h8_v106 = sp_m0_v106 - sp_dv_v106;
    float sp_h9_v106 = -sp_m1_v106 + sp_dv_v106;
    float sp_inner_v106 = mix(sp_v0_v106, sp_v1_v106, sp_t_v106) + sp_t_v106 * (1.0 - sp_t_v106) * mix(sp_h8_v106, sp_h9_v106, sp_t_v106);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v106 = v107 + 0.38940096 * (sp_x_v106 - -1.00000000);
    float sp_rightExtrap_v106 = v108 + 0.38940096 * (sp_x_v106 - 1.00000000);
    float sp_inLeft_v106 = 1.0 - step(-1.00000000, sp_x_v106);
    float sp_inRight_v106 = step(1.00000000, sp_x_v106);
    float v106 = mix(mix(sp_inner_v106, sp_rightExtrap_v106, sp_inRight_v106), sp_leftExtrap_v106, sp_inLeft_v106);
// Spline[2pts] branchless
    float v110 = -0.11576036;
    float v111 = 0.64000010;
    float sp_x_v109 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v109 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v109 = int(dot(step(sp_locs0_v109, vec4(sp_x_v109)), vec4(1.0)));
    sp_seg_v109 = clamp(sp_seg_v109, 0, 0);
    float sp_loc0_v109 = float[1](-1.00000000)[sp_seg_v109];
    float sp_dx_v109 = float[1](2.00000000)[sp_seg_v109];
    float sp_m0_v109 = float[1](0.75576043)[sp_seg_v109];
    float sp_m1_v109 = float[1](0.75576043)[sp_seg_v109];
    float sp_v0_v109 = float[2](v110, v111)[sp_seg_v109];
    float sp_v1_v109 = float[2](v110, v111)[sp_seg_v109 + 1];
    // Hermite interpolation
    float sp_t_v109 = (sp_x_v109 - sp_loc0_v109) / sp_dx_v109;
    sp_t_v109 = clamp(sp_t_v109, 0.0, 1.0);
    float sp_dv_v109 = sp_v1_v109 - sp_v0_v109;
    float sp_h8_v109 = sp_m0_v109 - sp_dv_v109;
    float sp_h9_v109 = -sp_m1_v109 + sp_dv_v109;
    float sp_inner_v109 = mix(sp_v0_v109, sp_v1_v109, sp_t_v109) + sp_t_v109 * (1.0 - sp_t_v109) * mix(sp_h8_v109, sp_h9_v109, sp_t_v109);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v109 = v110 + 0.37788022 * (sp_x_v109 - -1.00000000);
    float sp_rightExtrap_v109 = v111 + 0.37788022 * (sp_x_v109 - 1.00000000);
    float sp_inLeft_v109 = 1.0 - step(-1.00000000, sp_x_v109);
    float sp_inRight_v109 = step(1.00000000, sp_x_v109);
    float v109 = mix(mix(sp_inner_v109, sp_rightExtrap_v109, sp_inRight_v109), sp_leftExtrap_v109, sp_inLeft_v109);
// Spline[6pts] branchless
    float v113 = -0.22220001;
    float v114 = -0.22220001;
    float v115 = 0.00000000;
    float v116 = 0.00000003;
    float v117 = 0.00000003;
    float v118 = 0.10000002;
    float sp_x_v112 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v112 = vec4(-0.75000000, -0.64999998, 0.59545469, 0.60545468);
    vec4 sp_locs1_v112 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v112 = int(dot(step(sp_locs0_v112, vec4(sp_x_v112)), vec4(1.0)) + dot(step(sp_locs1_v112, vec4(sp_x_v112)), vec4(1.0)));
    sp_seg_v112 = clamp(sp_seg_v112, 0, 4);
    float sp_loc0_v112 = float[5](-1.00000000, -0.75000000, -0.64999998, 0.59545469, 0.60545468)[sp_seg_v112];
    float sp_dx_v112 = float[5](0.25000000, 0.10000002, 1.24545467, 0.00999999, 0.39454532)[sp_seg_v112];
    float sp_m0_v112 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.09999999)[sp_seg_v112];
    float sp_m1_v112 = float[5](0.00000000, 0.00000000, 0.00000000, 0.00253456, 0.09999999)[sp_seg_v112];
    float sp_v0_v112 = float[6](v113, v114, v115, v116, v117, v118)[sp_seg_v112];
    float sp_v1_v112 = float[6](v113, v114, v115, v116, v117, v118)[sp_seg_v112 + 1];
    // Hermite interpolation
    float sp_t_v112 = (sp_x_v112 - sp_loc0_v112) / sp_dx_v112;
    sp_t_v112 = clamp(sp_t_v112, 0.0, 1.0);
    float sp_dv_v112 = sp_v1_v112 - sp_v0_v112;
    float sp_h8_v112 = sp_m0_v112 - sp_dv_v112;
    float sp_h9_v112 = -sp_m1_v112 + sp_dv_v112;
    float sp_inner_v112 = mix(sp_v0_v112, sp_v1_v112, sp_t_v112) + sp_t_v112 * (1.0 - sp_t_v112) * mix(sp_h8_v112, sp_h9_v112, sp_t_v112);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v112 = v113;
    float sp_rightExtrap_v112 = v118 + 0.25345629 * (sp_x_v112 - 1.00000000);
    float sp_inLeft_v112 = 1.0 - step(-1.00000000, sp_x_v112);
    float sp_inRight_v112 = step(1.00000000, sp_x_v112);
    float v112 = mix(mix(sp_inner_v112, sp_rightExtrap_v112, sp_inRight_v112), sp_leftExtrap_v112, sp_inLeft_v112);
// Spline[5pts] branchless
    float v120 = -0.25000000;
    float v121 = 0.05000000;
    float v122 = 0.05000000;
    float v123 = 0.05000000;
    float v124 = 0.06000000;
    float sp_x_v119 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v119 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v119 = int(dot(step(sp_locs0_v119, vec4(sp_x_v119)), vec4(1.0)));
    sp_seg_v119 = clamp(sp_seg_v119, 0, 3);
    float sp_loc0_v119 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v119];
    float sp_dx_v119 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v119];
    float sp_m0_v119 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v119];
    float sp_m1_v119 = float[4](0.00000000, 0.00000000, 0.00000000, 0.00420000)[sp_seg_v119];
    float sp_v0_v119 = float[5](v120, v121, v122, v123, v124)[sp_seg_v119];
    float sp_v1_v119 = float[5](v120, v121, v122, v123, v124)[sp_seg_v119 + 1];
    // Hermite interpolation
    float sp_t_v119 = (sp_x_v119 - sp_loc0_v119) / sp_dx_v119;
    sp_t_v119 = clamp(sp_t_v119, 0.0, 1.0);
    float sp_dv_v119 = sp_v1_v119 - sp_v0_v119;
    float sp_h8_v119 = sp_m0_v119 - sp_dv_v119;
    float sp_h9_v119 = -sp_m1_v119 + sp_dv_v119;
    float sp_inner_v119 = mix(sp_v0_v119, sp_v1_v119, sp_t_v119) + sp_t_v119 * (1.0 - sp_t_v119) * mix(sp_h8_v119, sp_h9_v119, sp_t_v119);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v119 = v120 + 0.50000000 * (sp_x_v119 - -1.00000000);
    float sp_rightExtrap_v119 = v124 + 0.00700000 * (sp_x_v119 - 1.00000000);
    float sp_inLeft_v119 = 1.0 - step(-1.00000000, sp_x_v119);
    float sp_inRight_v119 = step(1.00000000, sp_x_v119);
    float v119 = mix(mix(sp_inner_v119, sp_rightExtrap_v119, sp_inRight_v119), sp_leftExtrap_v119, sp_inLeft_v119);
// Spline[5pts] branchless
    float v126 = -0.10000000;
    float v127 = 0.00100000;
    float v128 = 0.00300000;
    float v129 = 0.05000000;
    float v130 = 0.06000000;
    float sp_x_v125 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v125 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v125 = int(dot(step(sp_locs0_v125, vec4(sp_x_v125)), vec4(1.0)));
    sp_seg_v125 = clamp(sp_seg_v125, 0, 3);
    float sp_loc0_v125 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v125];
    float sp_dx_v125 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v125];
    float sp_m0_v125 = float[4](0.30000001, 0.00400000, 0.00400000, 0.05640000)[sp_seg_v125];
    float sp_m1_v125 = float[4](0.00600000, 0.00400000, 0.03760000, 0.00420000)[sp_seg_v125];
    float sp_v0_v125 = float[5](v126, v127, v128, v129, v130)[sp_seg_v125];
    float sp_v1_v125 = float[5](v126, v127, v128, v129, v130)[sp_seg_v125 + 1];
    // Hermite interpolation
    float sp_t_v125 = (sp_x_v125 - sp_loc0_v125) / sp_dx_v125;
    sp_t_v125 = clamp(sp_t_v125, 0.0, 1.0);
    float sp_dv_v125 = sp_v1_v125 - sp_v0_v125;
    float sp_h8_v125 = sp_m0_v125 - sp_dv_v125;
    float sp_h9_v125 = -sp_m1_v125 + sp_dv_v125;
    float sp_inner_v125 = mix(sp_v0_v125, sp_v1_v125, sp_t_v125) + sp_t_v125 * (1.0 - sp_t_v125) * mix(sp_h8_v125, sp_h9_v125, sp_t_v125);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v125 = v126 + 0.50000000 * (sp_x_v125 - -1.00000000);
    float sp_rightExtrap_v125 = v130 + 0.00700000 * (sp_x_v125 - 1.00000000);
    float sp_inLeft_v125 = 1.0 - step(-1.00000000, sp_x_v125);
    float sp_inRight_v125 = step(1.00000000, sp_x_v125);
    float v125 = mix(mix(sp_inner_v125, sp_rightExtrap_v125, sp_inRight_v125), sp_leftExtrap_v125, sp_inLeft_v125);
// Spline[5pts] branchless
    float v132 = -0.10000000;
    float v133 = 0.01000000;
    float v134 = 0.01000000;
    float v135 = 0.03000000;
    float v136 = 0.10000000;
    float sp_x_v131 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v131 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v131 = int(dot(step(sp_locs0_v131, vec4(sp_x_v131)), vec4(1.0)));
    sp_seg_v131 = clamp(sp_seg_v131, 0, 3);
    float sp_loc0_v131 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v131];
    float sp_dx_v131 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v131];
    float sp_m0_v131 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v131];
    float sp_m1_v131 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v131];
    float sp_v0_v131 = float[5](v132, v133, v134, v135, v136)[sp_seg_v131];
    float sp_v1_v131 = float[5](v132, v133, v134, v135, v136)[sp_seg_v131 + 1];
    // Hermite interpolation
    float sp_t_v131 = (sp_x_v131 - sp_loc0_v131) / sp_dx_v131;
    sp_t_v131 = clamp(sp_t_v131, 0.0, 1.0);
    float sp_dv_v131 = sp_v1_v131 - sp_v0_v131;
    float sp_h8_v131 = sp_m0_v131 - sp_dv_v131;
    float sp_h9_v131 = -sp_m1_v131 + sp_dv_v131;
    float sp_inner_v131 = mix(sp_v0_v131, sp_v1_v131, sp_t_v131) + sp_t_v131 * (1.0 - sp_t_v131) * mix(sp_h8_v131, sp_h9_v131, sp_t_v131);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v131 = v132 + 0.50000000 * (sp_x_v131 - -1.00000000);
    float sp_rightExtrap_v131 = v136 + 0.04900000 * (sp_x_v131 - 1.00000000);
    float sp_inLeft_v131 = 1.0 - step(-1.00000000, sp_x_v131);
    float sp_inRight_v131 = step(1.00000000, sp_x_v131);
    float v131 = mix(mix(sp_inner_v131, sp_rightExtrap_v131, sp_inRight_v131), sp_leftExtrap_v131, sp_inLeft_v131);
// Spline[5pts] branchless
    float v138 = -0.02000000;
    float v139 = -0.03000000;
    float v140 = -0.03000000;
    float v141 = 0.03000000;
    float v142 = 0.10000000;
    float sp_x_v137 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v137 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v137 = int(dot(step(sp_locs0_v137, vec4(sp_x_v137)), vec4(1.0)));
    sp_seg_v137 = clamp(sp_seg_v137, 0, 3);
    float sp_loc0_v137 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v137];
    float sp_dx_v137 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v137];
    float sp_m0_v137 = float[4](0.00000000, 0.00000000, 0.00000000, 0.07200000)[sp_seg_v137];
    float sp_m1_v137 = float[4](0.00000000, 0.00000000, 0.04800000, 0.02940000)[sp_seg_v137];
    float sp_v0_v137 = float[5](v138, v139, v140, v141, v142)[sp_seg_v137];
    float sp_v1_v137 = float[5](v138, v139, v140, v141, v142)[sp_seg_v137 + 1];
    // Hermite interpolation
    float sp_t_v137 = (sp_x_v137 - sp_loc0_v137) / sp_dx_v137;
    sp_t_v137 = clamp(sp_t_v137, 0.0, 1.0);
    float sp_dv_v137 = sp_v1_v137 - sp_v0_v137;
    float sp_h8_v137 = sp_m0_v137 - sp_dv_v137;
    float sp_h9_v137 = -sp_m1_v137 + sp_dv_v137;
    float sp_inner_v137 = mix(sp_v0_v137, sp_v1_v137, sp_t_v137) + sp_t_v137 * (1.0 - sp_t_v137) * mix(sp_h8_v137, sp_h9_v137, sp_t_v137);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v137 = v138;
    float sp_rightExtrap_v137 = v142 + 0.04900000 * (sp_x_v137 - 1.00000000);
    float sp_inLeft_v137 = 1.0 - step(-1.00000000, sp_x_v137);
    float sp_inRight_v137 = step(1.00000000, sp_x_v137);
    float v137 = mix(mix(sp_inner_v137, sp_rightExtrap_v137, sp_inRight_v137), sp_leftExtrap_v137, sp_inLeft_v137);
    float sp_x_v105 = v19;
    // Vectorized segment index lookup
    vec4 sp_locs0_v105 = vec4(-0.69999999, -0.40000001, -0.34999999, -0.10000000);
    vec4 sp_locs1_v105 = vec4(0.20000000, 0.69999999, 1e30, 1e30);
    int sp_seg_v105 = int(dot(step(sp_locs0_v105, vec4(sp_x_v105)), vec4(1.0)) + dot(step(sp_locs1_v105, vec4(sp_x_v105)), vec4(1.0)));
    sp_seg_v105 = clamp(sp_seg_v105, 0, 5);
    float sp_loc0_v105 = float[6](-0.85000002, -0.69999999, -0.40000001, -0.34999999, -0.10000000, 0.20000000)[sp_seg_v105];
    float sp_dx_v105 = float[6](0.15000004, 0.29999998, 0.05000001, 0.25000000, 0.30000001, 0.50000000)[sp_seg_v105];
    float sp_m0_v105 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v105];
    float sp_m1_v105 = float[6](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v105];
    float sp_v0_v105 = float[7](v106, v109, v112, v119, v125, v131, v137)[sp_seg_v105];
    float sp_v1_v105 = float[7](v106, v109, v112, v119, v125, v131, v137)[sp_seg_v105 + 1];
    // Hermite interpolation
    float sp_t_v105 = (sp_x_v105 - sp_loc0_v105) / sp_dx_v105;
    sp_t_v105 = clamp(sp_t_v105, 0.0, 1.0);
    float sp_dv_v105 = sp_v1_v105 - sp_v0_v105;
    float sp_h8_v105 = sp_m0_v105 - sp_dv_v105;
    float sp_h9_v105 = -sp_m1_v105 + sp_dv_v105;
    float sp_inner_v105 = mix(sp_v0_v105, sp_v1_v105, sp_t_v105) + sp_t_v105 * (1.0 - sp_t_v105) * mix(sp_h8_v105, sp_h9_v105, sp_t_v105);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v105 = v106;
    float sp_rightExtrap_v105 = v137;
    float sp_inLeft_v105 = 1.0 - step(-0.85000002, sp_x_v105);
    float sp_inRight_v105 = step(0.69999999, sp_x_v105);
    float v105 = mix(mix(sp_inner_v105, sp_rightExtrap_v105, sp_inRight_v105), sp_leftExtrap_v105, sp_inLeft_v105);
// Spline[11pts] branchless
// Spline[3pts] branchless
    float v145 = 0.20235021;
    float v146 = 0.71617508;
    float v147 = 1.23000002;
    float sp_x_v144 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v144 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v144 = int(dot(step(sp_locs0_v144, vec4(sp_x_v144)), vec4(1.0)));
    sp_seg_v144 = clamp(sp_seg_v144, 0, 1);
    float sp_loc0_v144 = float[2](-1.00000000, 0.00000000)[sp_seg_v144];
    float sp_dx_v144 = float[2](1.00000000, 1.00000000)[sp_seg_v144];
    float sp_m0_v144 = float[2](0.00000000, 0.51382488)[sp_seg_v144];
    float sp_m1_v144 = float[2](0.51382488, 0.51382488)[sp_seg_v144];
    float sp_v0_v144 = float[3](v145, v146, v147)[sp_seg_v144];
    float sp_v1_v144 = float[3](v145, v146, v147)[sp_seg_v144 + 1];
    // Hermite interpolation
    float sp_t_v144 = (sp_x_v144 - sp_loc0_v144) / sp_dx_v144;
    sp_t_v144 = clamp(sp_t_v144, 0.0, 1.0);
    float sp_dv_v144 = sp_v1_v144 - sp_v0_v144;
    float sp_h8_v144 = sp_m0_v144 - sp_dv_v144;
    float sp_h9_v144 = -sp_m1_v144 + sp_dv_v144;
    float sp_inner_v144 = mix(sp_v0_v144, sp_v1_v144, sp_t_v144) + sp_t_v144 * (1.0 - sp_t_v144) * mix(sp_h8_v144, sp_h9_v144, sp_t_v144);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v144 = v145;
    float sp_rightExtrap_v144 = v147 + 0.51382488 * (sp_x_v144 - 1.00000000);
    float sp_inLeft_v144 = 1.0 - step(-1.00000000, sp_x_v144);
    float sp_inRight_v144 = step(1.00000000, sp_x_v144);
    float v144 = mix(mix(sp_inner_v144, sp_rightExtrap_v144, sp_inRight_v144), sp_leftExtrap_v144, sp_inLeft_v144);
// Spline[3pts] branchless
    float v149 = 0.20000000;
    float v150 = 0.44682026;
    float v151 = 0.88000000;
    float sp_x_v148 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v148 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v148 = int(dot(step(sp_locs0_v148, vec4(sp_x_v148)), vec4(1.0)));
    sp_seg_v148 = clamp(sp_seg_v148, 0, 1);
    float sp_loc0_v148 = float[2](-1.00000000, 0.00000000)[sp_seg_v148];
    float sp_dx_v148 = float[2](1.00000000, 1.00000000)[sp_seg_v148];
    float sp_m0_v148 = float[2](0.00000000, 0.43317974)[sp_seg_v148];
    float sp_m1_v148 = float[2](0.43317974, 0.43317974)[sp_seg_v148];
    float sp_v0_v148 = float[3](v149, v150, v151)[sp_seg_v148];
    float sp_v1_v148 = float[3](v149, v150, v151)[sp_seg_v148 + 1];
    // Hermite interpolation
    float sp_t_v148 = (sp_x_v148 - sp_loc0_v148) / sp_dx_v148;
    sp_t_v148 = clamp(sp_t_v148, 0.0, 1.0);
    float sp_dv_v148 = sp_v1_v148 - sp_v0_v148;
    float sp_h8_v148 = sp_m0_v148 - sp_dv_v148;
    float sp_h9_v148 = -sp_m1_v148 + sp_dv_v148;
    float sp_inner_v148 = mix(sp_v0_v148, sp_v1_v148, sp_t_v148) + sp_t_v148 * (1.0 - sp_t_v148) * mix(sp_h8_v148, sp_h9_v148, sp_t_v148);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v148 = v149;
    float sp_rightExtrap_v148 = v151 + 0.43317974 * (sp_x_v148 - 1.00000000);
    float sp_inLeft_v148 = 1.0 - step(-1.00000000, sp_x_v148);
    float sp_inRight_v148 = step(1.00000000, sp_x_v148);
    float v148 = mix(mix(sp_inner_v148, sp_rightExtrap_v148, sp_inRight_v148), sp_leftExtrap_v148, sp_inLeft_v148);
// Spline[3pts] branchless
    float v153 = 0.20000000;
    float v154 = 0.30829495;
    float v155 = 0.70000005;
    float sp_x_v152 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v152 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v152 = int(dot(step(sp_locs0_v152, vec4(sp_x_v152)), vec4(1.0)));
    sp_seg_v152 = clamp(sp_seg_v152, 0, 1);
    float sp_loc0_v152 = float[2](-1.00000000, 0.00000000)[sp_seg_v152];
    float sp_dx_v152 = float[2](1.00000000, 1.00000000)[sp_seg_v152];
    float sp_m0_v152 = float[2](0.00000000, 0.39170510)[sp_seg_v152];
    float sp_m1_v152 = float[2](0.39170510, 0.39170510)[sp_seg_v152];
    float sp_v0_v152 = float[3](v153, v154, v155)[sp_seg_v152];
    float sp_v1_v152 = float[3](v153, v154, v155)[sp_seg_v152 + 1];
    // Hermite interpolation
    float sp_t_v152 = (sp_x_v152 - sp_loc0_v152) / sp_dx_v152;
    sp_t_v152 = clamp(sp_t_v152, 0.0, 1.0);
    float sp_dv_v152 = sp_v1_v152 - sp_v0_v152;
    float sp_h8_v152 = sp_m0_v152 - sp_dv_v152;
    float sp_h9_v152 = -sp_m1_v152 + sp_dv_v152;
    float sp_inner_v152 = mix(sp_v0_v152, sp_v1_v152, sp_t_v152) + sp_t_v152 * (1.0 - sp_t_v152) * mix(sp_h8_v152, sp_h9_v152, sp_t_v152);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v152 = v153;
    float sp_rightExtrap_v152 = v155 + 0.39170510 * (sp_x_v152 - 1.00000000);
    float sp_inLeft_v152 = 1.0 - step(-1.00000000, sp_x_v152);
    float sp_inRight_v152 = step(1.00000000, sp_x_v152);
    float v152 = mix(mix(sp_inner_v152, sp_rightExtrap_v152, sp_inRight_v152), sp_leftExtrap_v152, sp_inLeft_v152);
// Spline[5pts] branchless
    float v157 = -0.25000000;
    float v158 = 0.34999999;
    float v159 = 0.34999999;
    float v160 = 0.34999999;
    float v161 = 0.42000002;
    float sp_x_v156 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v156 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v156 = int(dot(step(sp_locs0_v156, vec4(sp_x_v156)), vec4(1.0)));
    sp_seg_v156 = clamp(sp_seg_v156, 0, 3);
    float sp_loc0_v156 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v156];
    float sp_dx_v156 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v156];
    float sp_m0_v156 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v156];
    float sp_m1_v156 = float[4](0.00000000, 0.00000000, 0.00000000, 0.02940001)[sp_seg_v156];
    float sp_v0_v156 = float[5](v157, v158, v159, v160, v161)[sp_seg_v156];
    float sp_v1_v156 = float[5](v157, v158, v159, v160, v161)[sp_seg_v156 + 1];
    // Hermite interpolation
    float sp_t_v156 = (sp_x_v156 - sp_loc0_v156) / sp_dx_v156;
    sp_t_v156 = clamp(sp_t_v156, 0.0, 1.0);
    float sp_dv_v156 = sp_v1_v156 - sp_v0_v156;
    float sp_h8_v156 = sp_m0_v156 - sp_dv_v156;
    float sp_h9_v156 = -sp_m1_v156 + sp_dv_v156;
    float sp_inner_v156 = mix(sp_v0_v156, sp_v1_v156, sp_t_v156) + sp_t_v156 * (1.0 - sp_t_v156) * mix(sp_h8_v156, sp_h9_v156, sp_t_v156);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v156 = v157 + 0.50000000 * (sp_x_v156 - -1.00000000);
    float sp_rightExtrap_v156 = v161 + 0.04900001 * (sp_x_v156 - 1.00000000);
    float sp_inLeft_v156 = 1.0 - step(-1.00000000, sp_x_v156);
    float sp_inRight_v156 = step(1.00000000, sp_x_v156);
    float v156 = mix(mix(sp_inner_v156, sp_rightExtrap_v156, sp_inRight_v156), sp_leftExtrap_v156, sp_inLeft_v156);
// Spline[5pts] branchless
    float v163 = -0.10000000;
    float v164 = 0.00700000;
    float v165 = 0.02100000;
    float v166 = 0.34999999;
    float v167 = 0.42000002;
    float sp_x_v162 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v162 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v162 = int(dot(step(sp_locs0_v162, vec4(sp_x_v162)), vec4(1.0)));
    sp_seg_v162 = clamp(sp_seg_v162, 0, 3);
    float sp_loc0_v162 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v162];
    float sp_dx_v162 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v162];
    float sp_m0_v162 = float[4](0.30000001, 0.02800000, 0.02800000, 0.39480001)[sp_seg_v162];
    float sp_m1_v162 = float[4](0.04200000, 0.02800000, 0.26320001, 0.02940001)[sp_seg_v162];
    float sp_v0_v162 = float[5](v163, v164, v165, v166, v167)[sp_seg_v162];
    float sp_v1_v162 = float[5](v163, v164, v165, v166, v167)[sp_seg_v162 + 1];
    // Hermite interpolation
    float sp_t_v162 = (sp_x_v162 - sp_loc0_v162) / sp_dx_v162;
    sp_t_v162 = clamp(sp_t_v162, 0.0, 1.0);
    float sp_dv_v162 = sp_v1_v162 - sp_v0_v162;
    float sp_h8_v162 = sp_m0_v162 - sp_dv_v162;
    float sp_h9_v162 = -sp_m1_v162 + sp_dv_v162;
    float sp_inner_v162 = mix(sp_v0_v162, sp_v1_v162, sp_t_v162) + sp_t_v162 * (1.0 - sp_t_v162) * mix(sp_h8_v162, sp_h9_v162, sp_t_v162);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v162 = v163 + 0.50000000 * (sp_x_v162 - -1.00000000);
    float sp_rightExtrap_v162 = v167 + 0.04900001 * (sp_x_v162 - 1.00000000);
    float sp_inLeft_v162 = 1.0 - step(-1.00000000, sp_x_v162);
    float sp_inRight_v162 = step(1.00000000, sp_x_v162);
    float v162 = mix(mix(sp_inner_v162, sp_rightExtrap_v162, sp_inRight_v162), sp_leftExtrap_v162, sp_inLeft_v162);
// Spline[5pts] branchless
    float v169 = -0.10000000;
    float v170 = 0.01000000;
    float v171 = 0.01000000;
    float v172 = 0.03000000;
    float v173 = 0.10000000;
    float sp_x_v168 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v168 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v168 = int(dot(step(sp_locs0_v168, vec4(sp_x_v168)), vec4(1.0)));
    sp_seg_v168 = clamp(sp_seg_v168, 0, 3);
    float sp_loc0_v168 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v168];
    float sp_dx_v168 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v168];
    float sp_m0_v168 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v168];
    float sp_m1_v168 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v168];
    float sp_v0_v168 = float[5](v169, v170, v171, v172, v173)[sp_seg_v168];
    float sp_v1_v168 = float[5](v169, v170, v171, v172, v173)[sp_seg_v168 + 1];
    // Hermite interpolation
    float sp_t_v168 = (sp_x_v168 - sp_loc0_v168) / sp_dx_v168;
    sp_t_v168 = clamp(sp_t_v168, 0.0, 1.0);
    float sp_dv_v168 = sp_v1_v168 - sp_v0_v168;
    float sp_h8_v168 = sp_m0_v168 - sp_dv_v168;
    float sp_h9_v168 = -sp_m1_v168 + sp_dv_v168;
    float sp_inner_v168 = mix(sp_v0_v168, sp_v1_v168, sp_t_v168) + sp_t_v168 * (1.0 - sp_t_v168) * mix(sp_h8_v168, sp_h9_v168, sp_t_v168);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v168 = v169 + 0.50000000 * (sp_x_v168 - -1.00000000);
    float sp_rightExtrap_v168 = v173 + 0.04900000 * (sp_x_v168 - 1.00000000);
    float sp_inLeft_v168 = 1.0 - step(-1.00000000, sp_x_v168);
    float sp_inRight_v168 = step(1.00000000, sp_x_v168);
    float v168 = mix(mix(sp_inner_v168, sp_rightExtrap_v168, sp_inRight_v168), sp_leftExtrap_v168, sp_inLeft_v168);
// Spline[5pts] branchless
    float v175 = -0.10000000;
    float v176 = 0.01000000;
    float v177 = 0.01000000;
    float v178 = 0.03000000;
    float v179 = 0.10000000;
    float sp_x_v174 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v174 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v174 = int(dot(step(sp_locs0_v174, vec4(sp_x_v174)), vec4(1.0)));
    sp_seg_v174 = clamp(sp_seg_v174, 0, 3);
    float sp_loc0_v174 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v174];
    float sp_dx_v174 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v174];
    float sp_m0_v174 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v174];
    float sp_m1_v174 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v174];
    float sp_v0_v174 = float[5](v175, v176, v177, v178, v179)[sp_seg_v174];
    float sp_v1_v174 = float[5](v175, v176, v177, v178, v179)[sp_seg_v174 + 1];
    // Hermite interpolation
    float sp_t_v174 = (sp_x_v174 - sp_loc0_v174) / sp_dx_v174;
    sp_t_v174 = clamp(sp_t_v174, 0.0, 1.0);
    float sp_dv_v174 = sp_v1_v174 - sp_v0_v174;
    float sp_h8_v174 = sp_m0_v174 - sp_dv_v174;
    float sp_h9_v174 = -sp_m1_v174 + sp_dv_v174;
    float sp_inner_v174 = mix(sp_v0_v174, sp_v1_v174, sp_t_v174) + sp_t_v174 * (1.0 - sp_t_v174) * mix(sp_h8_v174, sp_h9_v174, sp_t_v174);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v174 = v175 + 0.50000000 * (sp_x_v174 - -1.00000000);
    float sp_rightExtrap_v174 = v179 + 0.04900000 * (sp_x_v174 - 1.00000000);
    float sp_inLeft_v174 = 1.0 - step(-1.00000000, sp_x_v174);
    float sp_inRight_v174 = step(1.00000000, sp_x_v174);
    float v174 = mix(mix(sp_inner_v174, sp_rightExtrap_v174, sp_inRight_v174), sp_leftExtrap_v174, sp_inLeft_v174);
// Spline[3pts] branchless
    float v181 = -0.10000000;
// Spline[5pts] branchless
    float v183 = -0.10000000;
    float v184 = 0.01000000;
    float v185 = 0.01000000;
    float v186 = 0.03000000;
    float v187 = 0.10000000;
    float sp_x_v182 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v182 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v182 = int(dot(step(sp_locs0_v182, vec4(sp_x_v182)), vec4(1.0)));
    sp_seg_v182 = clamp(sp_seg_v182, 0, 3);
    float sp_loc0_v182 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v182];
    float sp_dx_v182 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v182];
    float sp_m0_v182 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v182];
    float sp_m1_v182 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v182];
    float sp_v0_v182 = float[5](v183, v184, v185, v186, v187)[sp_seg_v182];
    float sp_v1_v182 = float[5](v183, v184, v185, v186, v187)[sp_seg_v182 + 1];
    // Hermite interpolation
    float sp_t_v182 = (sp_x_v182 - sp_loc0_v182) / sp_dx_v182;
    sp_t_v182 = clamp(sp_t_v182, 0.0, 1.0);
    float sp_dv_v182 = sp_v1_v182 - sp_v0_v182;
    float sp_h8_v182 = sp_m0_v182 - sp_dv_v182;
    float sp_h9_v182 = -sp_m1_v182 + sp_dv_v182;
    float sp_inner_v182 = mix(sp_v0_v182, sp_v1_v182, sp_t_v182) + sp_t_v182 * (1.0 - sp_t_v182) * mix(sp_h8_v182, sp_h9_v182, sp_t_v182);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v182 = v183 + 0.50000000 * (sp_x_v182 - -1.00000000);
    float sp_rightExtrap_v182 = v187 + 0.04900000 * (sp_x_v182 - 1.00000000);
    float sp_inLeft_v182 = 1.0 - step(-1.00000000, sp_x_v182);
    float sp_inRight_v182 = step(1.00000000, sp_x_v182);
    float v182 = mix(mix(sp_inner_v182, sp_rightExtrap_v182, sp_inRight_v182), sp_leftExtrap_v182, sp_inLeft_v182);
    float v188 = 0.17000000;
    float sp_x_v180 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v180 = vec4(-0.40000001, 0.00000000, 1e30, 1e30);
    int sp_seg_v180 = int(dot(step(sp_locs0_v180, vec4(sp_x_v180)), vec4(1.0)));
    sp_seg_v180 = clamp(sp_seg_v180, 0, 1);
    float sp_loc0_v180 = float[2](-1.00000000, -0.40000001)[sp_seg_v180];
    float sp_dx_v180 = float[2](0.60000002, 0.40000001)[sp_seg_v180];
    float sp_m0_v180 = float[2](0.00000000, 0.00000000)[sp_seg_v180];
    float sp_m1_v180 = float[2](0.00000000, 0.00000000)[sp_seg_v180];
    float sp_v0_v180 = float[3](v181, v182, v188)[sp_seg_v180];
    float sp_v1_v180 = float[3](v181, v182, v188)[sp_seg_v180 + 1];
    // Hermite interpolation
    float sp_t_v180 = (sp_x_v180 - sp_loc0_v180) / sp_dx_v180;
    sp_t_v180 = clamp(sp_t_v180, 0.0, 1.0);
    float sp_dv_v180 = sp_v1_v180 - sp_v0_v180;
    float sp_h8_v180 = sp_m0_v180 - sp_dv_v180;
    float sp_h9_v180 = -sp_m1_v180 + sp_dv_v180;
    float sp_inner_v180 = mix(sp_v0_v180, sp_v1_v180, sp_t_v180) + sp_t_v180 * (1.0 - sp_t_v180) * mix(sp_h8_v180, sp_h9_v180, sp_t_v180);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v180 = v181;
    float sp_rightExtrap_v180 = v188;
    float sp_inLeft_v180 = 1.0 - step(-1.00000000, sp_x_v180);
    float sp_inRight_v180 = step(0.00000000, sp_x_v180);
    float v180 = mix(mix(sp_inner_v180, sp_rightExtrap_v180, sp_inRight_v180), sp_leftExtrap_v180, sp_inLeft_v180);
// Spline[3pts] branchless
    float v190 = -0.10000000;
// Spline[5pts] branchless
    float v192 = -0.10000000;
    float v193 = 0.01000000;
    float v194 = 0.01000000;
    float v195 = 0.03000000;
    float v196 = 0.10000000;
    float sp_x_v191 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v191 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v191 = int(dot(step(sp_locs0_v191, vec4(sp_x_v191)), vec4(1.0)));
    sp_seg_v191 = clamp(sp_seg_v191, 0, 3);
    float sp_loc0_v191 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v191];
    float sp_dx_v191 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v191];
    float sp_m0_v191 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v191];
    float sp_m1_v191 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v191];
    float sp_v0_v191 = float[5](v192, v193, v194, v195, v196)[sp_seg_v191];
    float sp_v1_v191 = float[5](v192, v193, v194, v195, v196)[sp_seg_v191 + 1];
    // Hermite interpolation
    float sp_t_v191 = (sp_x_v191 - sp_loc0_v191) / sp_dx_v191;
    sp_t_v191 = clamp(sp_t_v191, 0.0, 1.0);
    float sp_dv_v191 = sp_v1_v191 - sp_v0_v191;
    float sp_h8_v191 = sp_m0_v191 - sp_dv_v191;
    float sp_h9_v191 = -sp_m1_v191 + sp_dv_v191;
    float sp_inner_v191 = mix(sp_v0_v191, sp_v1_v191, sp_t_v191) + sp_t_v191 * (1.0 - sp_t_v191) * mix(sp_h8_v191, sp_h9_v191, sp_t_v191);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v191 = v192 + 0.50000000 * (sp_x_v191 - -1.00000000);
    float sp_rightExtrap_v191 = v196 + 0.04900000 * (sp_x_v191 - 1.00000000);
    float sp_inLeft_v191 = 1.0 - step(-1.00000000, sp_x_v191);
    float sp_inRight_v191 = step(1.00000000, sp_x_v191);
    float v191 = mix(mix(sp_inner_v191, sp_rightExtrap_v191, sp_inRight_v191), sp_leftExtrap_v191, sp_inLeft_v191);
    float v197 = 0.17000000;
    float sp_x_v189 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v189 = vec4(-0.40000001, 0.00000000, 1e30, 1e30);
    int sp_seg_v189 = int(dot(step(sp_locs0_v189, vec4(sp_x_v189)), vec4(1.0)));
    sp_seg_v189 = clamp(sp_seg_v189, 0, 1);
    float sp_loc0_v189 = float[2](-1.00000000, -0.40000001)[sp_seg_v189];
    float sp_dx_v189 = float[2](0.60000002, 0.40000001)[sp_seg_v189];
    float sp_m0_v189 = float[2](0.00000000, 0.00000000)[sp_seg_v189];
    float sp_m1_v189 = float[2](0.00000000, 0.00000000)[sp_seg_v189];
    float sp_v0_v189 = float[3](v190, v191, v197)[sp_seg_v189];
    float sp_v1_v189 = float[3](v190, v191, v197)[sp_seg_v189 + 1];
    // Hermite interpolation
    float sp_t_v189 = (sp_x_v189 - sp_loc0_v189) / sp_dx_v189;
    sp_t_v189 = clamp(sp_t_v189, 0.0, 1.0);
    float sp_dv_v189 = sp_v1_v189 - sp_v0_v189;
    float sp_h8_v189 = sp_m0_v189 - sp_dv_v189;
    float sp_h9_v189 = -sp_m1_v189 + sp_dv_v189;
    float sp_inner_v189 = mix(sp_v0_v189, sp_v1_v189, sp_t_v189) + sp_t_v189 * (1.0 - sp_t_v189) * mix(sp_h8_v189, sp_h9_v189, sp_t_v189);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v189 = v190;
    float sp_rightExtrap_v189 = v197;
    float sp_inLeft_v189 = 1.0 - step(-1.00000000, sp_x_v189);
    float sp_inRight_v189 = step(0.00000000, sp_x_v189);
    float v189 = mix(mix(sp_inner_v189, sp_rightExtrap_v189, sp_inRight_v189), sp_leftExtrap_v189, sp_inLeft_v189);
// Spline[5pts] branchless
    float v199 = -0.10000000;
    float v200 = 0.01000000;
    float v201 = 0.01000000;
    float v202 = 0.03000000;
    float v203 = 0.10000000;
    float sp_x_v198 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v198 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v198 = int(dot(step(sp_locs0_v198, vec4(sp_x_v198)), vec4(1.0)));
    sp_seg_v198 = clamp(sp_seg_v198, 0, 3);
    float sp_loc0_v198 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v198];
    float sp_dx_v198 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v198];
    float sp_m0_v198 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v198];
    float sp_m1_v198 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v198];
    float sp_v0_v198 = float[5](v199, v200, v201, v202, v203)[sp_seg_v198];
    float sp_v1_v198 = float[5](v199, v200, v201, v202, v203)[sp_seg_v198 + 1];
    // Hermite interpolation
    float sp_t_v198 = (sp_x_v198 - sp_loc0_v198) / sp_dx_v198;
    sp_t_v198 = clamp(sp_t_v198, 0.0, 1.0);
    float sp_dv_v198 = sp_v1_v198 - sp_v0_v198;
    float sp_h8_v198 = sp_m0_v198 - sp_dv_v198;
    float sp_h9_v198 = -sp_m1_v198 + sp_dv_v198;
    float sp_inner_v198 = mix(sp_v0_v198, sp_v1_v198, sp_t_v198) + sp_t_v198 * (1.0 - sp_t_v198) * mix(sp_h8_v198, sp_h9_v198, sp_t_v198);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v198 = v199 + 0.50000000 * (sp_x_v198 - -1.00000000);
    float sp_rightExtrap_v198 = v203 + 0.04900000 * (sp_x_v198 - 1.00000000);
    float sp_inLeft_v198 = 1.0 - step(-1.00000000, sp_x_v198);
    float sp_inRight_v198 = step(1.00000000, sp_x_v198);
    float v198 = mix(mix(sp_inner_v198, sp_rightExtrap_v198, sp_inRight_v198), sp_leftExtrap_v198, sp_inLeft_v198);
// Spline[5pts] branchless
    float v205 = -0.02000000;
    float v206 = -0.03000000;
    float v207 = -0.03000000;
    float v208 = 0.03000000;
    float v209 = 0.10000000;
    float sp_x_v204 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v204 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v204 = int(dot(step(sp_locs0_v204, vec4(sp_x_v204)), vec4(1.0)));
    sp_seg_v204 = clamp(sp_seg_v204, 0, 3);
    float sp_loc0_v204 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v204];
    float sp_dx_v204 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v204];
    float sp_m0_v204 = float[4](0.00000000, 0.00000000, 0.00000000, 0.07200000)[sp_seg_v204];
    float sp_m1_v204 = float[4](0.00000000, 0.00000000, 0.04800000, 0.02940000)[sp_seg_v204];
    float sp_v0_v204 = float[5](v205, v206, v207, v208, v209)[sp_seg_v204];
    float sp_v1_v204 = float[5](v205, v206, v207, v208, v209)[sp_seg_v204 + 1];
    // Hermite interpolation
    float sp_t_v204 = (sp_x_v204 - sp_loc0_v204) / sp_dx_v204;
    sp_t_v204 = clamp(sp_t_v204, 0.0, 1.0);
    float sp_dv_v204 = sp_v1_v204 - sp_v0_v204;
    float sp_h8_v204 = sp_m0_v204 - sp_dv_v204;
    float sp_h9_v204 = -sp_m1_v204 + sp_dv_v204;
    float sp_inner_v204 = mix(sp_v0_v204, sp_v1_v204, sp_t_v204) + sp_t_v204 * (1.0 - sp_t_v204) * mix(sp_h8_v204, sp_h9_v204, sp_t_v204);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v204 = v205;
    float sp_rightExtrap_v204 = v209 + 0.04900000 * (sp_x_v204 - 1.00000000);
    float sp_inLeft_v204 = 1.0 - step(-1.00000000, sp_x_v204);
    float sp_inRight_v204 = step(1.00000000, sp_x_v204);
    float v204 = mix(mix(sp_inner_v204, sp_rightExtrap_v204, sp_inRight_v204), sp_leftExtrap_v204, sp_inLeft_v204);
    float sp_x_v143 = v19;
    // Vectorized segment index lookup
    vec4 sp_locs0_v143 = vec4(-0.69999999, -0.40000001, -0.34999999, -0.10000000);
    vec4 sp_locs1_v143 = vec4(0.20000000, 0.40000001, 0.44999999, 0.55000001);
    vec4 sp_locs2_v143 = vec4(0.57999998, 0.69999999, 1e30, 1e30);
    int sp_seg_v143 = int(dot(step(sp_locs0_v143, vec4(sp_x_v143)), vec4(1.0)) + dot(step(sp_locs1_v143, vec4(sp_x_v143)), vec4(1.0)) + dot(step(sp_locs2_v143, vec4(sp_x_v143)), vec4(1.0)));
    sp_seg_v143 = clamp(sp_seg_v143, 0, 9);
    float sp_loc0_v143 = float[10](-0.85000002, -0.69999999, -0.40000001, -0.34999999, -0.10000000, 0.20000000, 0.40000001, 0.44999999, 0.55000001, 0.57999998)[sp_seg_v143];
    float sp_dx_v143 = float[10](0.15000004, 0.29999998, 0.05000001, 0.25000000, 0.30000001, 0.20000000, 0.04999998, 0.10000002, 0.02999997, 0.12000000)[sp_seg_v143];
    float sp_m0_v143 = float[10](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v143];
    float sp_m1_v143 = float[10](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v143];
    float sp_v0_v143 = float[11](v144, v148, v152, v156, v162, v168, v174, v180, v189, v198, v204)[sp_seg_v143];
    float sp_v1_v143 = float[11](v144, v148, v152, v156, v162, v168, v174, v180, v189, v198, v204)[sp_seg_v143 + 1];
    // Hermite interpolation
    float sp_t_v143 = (sp_x_v143 - sp_loc0_v143) / sp_dx_v143;
    sp_t_v143 = clamp(sp_t_v143, 0.0, 1.0);
    float sp_dv_v143 = sp_v1_v143 - sp_v0_v143;
    float sp_h8_v143 = sp_m0_v143 - sp_dv_v143;
    float sp_h9_v143 = -sp_m1_v143 + sp_dv_v143;
    float sp_inner_v143 = mix(sp_v0_v143, sp_v1_v143, sp_t_v143) + sp_t_v143 * (1.0 - sp_t_v143) * mix(sp_h8_v143, sp_h9_v143, sp_t_v143);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v143 = v144;
    float sp_rightExtrap_v143 = v204;
    float sp_inLeft_v143 = 1.0 - step(-0.85000002, sp_x_v143);
    float sp_inRight_v143 = step(0.69999999, sp_x_v143);
    float v143 = mix(mix(sp_inner_v143, sp_rightExtrap_v143, sp_inRight_v143), sp_leftExtrap_v143, sp_inLeft_v143);
// Spline[11pts] branchless
// Spline[3pts] branchless
    float v212 = 0.34792626;
    float v213 = 0.92396313;
    float v214 = 1.50000000;
    float sp_x_v211 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v211 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v211 = int(dot(step(sp_locs0_v211, vec4(sp_x_v211)), vec4(1.0)));
    sp_seg_v211 = clamp(sp_seg_v211, 0, 1);
    float sp_loc0_v211 = float[2](-1.00000000, 0.00000000)[sp_seg_v211];
    float sp_dx_v211 = float[2](1.00000000, 1.00000000)[sp_seg_v211];
    float sp_m0_v211 = float[2](0.00000000, 0.57603687)[sp_seg_v211];
    float sp_m1_v211 = float[2](0.57603687, 0.57603687)[sp_seg_v211];
    float sp_v0_v211 = float[3](v212, v213, v214)[sp_seg_v211];
    float sp_v1_v211 = float[3](v212, v213, v214)[sp_seg_v211 + 1];
    // Hermite interpolation
    float sp_t_v211 = (sp_x_v211 - sp_loc0_v211) / sp_dx_v211;
    sp_t_v211 = clamp(sp_t_v211, 0.0, 1.0);
    float sp_dv_v211 = sp_v1_v211 - sp_v0_v211;
    float sp_h8_v211 = sp_m0_v211 - sp_dv_v211;
    float sp_h9_v211 = -sp_m1_v211 + sp_dv_v211;
    float sp_inner_v211 = mix(sp_v0_v211, sp_v1_v211, sp_t_v211) + sp_t_v211 * (1.0 - sp_t_v211) * mix(sp_h8_v211, sp_h9_v211, sp_t_v211);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v211 = v212;
    float sp_rightExtrap_v211 = v214 + 0.57603687 * (sp_x_v211 - 1.00000000);
    float sp_inLeft_v211 = 1.0 - step(-1.00000000, sp_x_v211);
    float sp_inRight_v211 = step(1.00000000, sp_x_v211);
    float v211 = mix(mix(sp_inner_v211, sp_rightExtrap_v211, sp_inRight_v211), sp_leftExtrap_v211, sp_inLeft_v211);
// Spline[3pts] branchless
    float v216 = 0.20000000;
    float v217 = 0.53917050;
    float v218 = 1.00000000;
    float sp_x_v215 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v215 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v215 = int(dot(step(sp_locs0_v215, vec4(sp_x_v215)), vec4(1.0)));
    sp_seg_v215 = clamp(sp_seg_v215, 0, 1);
    float sp_loc0_v215 = float[2](-1.00000000, 0.00000000)[sp_seg_v215];
    float sp_dx_v215 = float[2](1.00000000, 1.00000000)[sp_seg_v215];
    float sp_m0_v215 = float[2](0.00000000, 0.46082950)[sp_seg_v215];
    float sp_m1_v215 = float[2](0.46082950, 0.46082950)[sp_seg_v215];
    float sp_v0_v215 = float[3](v216, v217, v218)[sp_seg_v215];
    float sp_v1_v215 = float[3](v216, v217, v218)[sp_seg_v215 + 1];
    // Hermite interpolation
    float sp_t_v215 = (sp_x_v215 - sp_loc0_v215) / sp_dx_v215;
    sp_t_v215 = clamp(sp_t_v215, 0.0, 1.0);
    float sp_dv_v215 = sp_v1_v215 - sp_v0_v215;
    float sp_h8_v215 = sp_m0_v215 - sp_dv_v215;
    float sp_h9_v215 = -sp_m1_v215 + sp_dv_v215;
    float sp_inner_v215 = mix(sp_v0_v215, sp_v1_v215, sp_t_v215) + sp_t_v215 * (1.0 - sp_t_v215) * mix(sp_h8_v215, sp_h9_v215, sp_t_v215);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v215 = v216;
    float sp_rightExtrap_v215 = v218 + 0.46082950 * (sp_x_v215 - 1.00000000);
    float sp_inLeft_v215 = 1.0 - step(-1.00000000, sp_x_v215);
    float sp_inRight_v215 = step(1.00000000, sp_x_v215);
    float v215 = mix(mix(sp_inner_v215, sp_rightExtrap_v215, sp_inRight_v215), sp_leftExtrap_v215, sp_inLeft_v215);
// Spline[3pts] branchless
    float v220 = 0.20000000;
    float v221 = 0.53917050;
    float v222 = 1.00000000;
    float sp_x_v219 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v219 = vec4(0.00000000, 1.00000000, 1e30, 1e30);
    int sp_seg_v219 = int(dot(step(sp_locs0_v219, vec4(sp_x_v219)), vec4(1.0)));
    sp_seg_v219 = clamp(sp_seg_v219, 0, 1);
    float sp_loc0_v219 = float[2](-1.00000000, 0.00000000)[sp_seg_v219];
    float sp_dx_v219 = float[2](1.00000000, 1.00000000)[sp_seg_v219];
    float sp_m0_v219 = float[2](0.00000000, 0.46082950)[sp_seg_v219];
    float sp_m1_v219 = float[2](0.46082950, 0.46082950)[sp_seg_v219];
    float sp_v0_v219 = float[3](v220, v221, v222)[sp_seg_v219];
    float sp_v1_v219 = float[3](v220, v221, v222)[sp_seg_v219 + 1];
    // Hermite interpolation
    float sp_t_v219 = (sp_x_v219 - sp_loc0_v219) / sp_dx_v219;
    sp_t_v219 = clamp(sp_t_v219, 0.0, 1.0);
    float sp_dv_v219 = sp_v1_v219 - sp_v0_v219;
    float sp_h8_v219 = sp_m0_v219 - sp_dv_v219;
    float sp_h9_v219 = -sp_m1_v219 + sp_dv_v219;
    float sp_inner_v219 = mix(sp_v0_v219, sp_v1_v219, sp_t_v219) + sp_t_v219 * (1.0 - sp_t_v219) * mix(sp_h8_v219, sp_h9_v219, sp_t_v219);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v219 = v220;
    float sp_rightExtrap_v219 = v222 + 0.46082950 * (sp_x_v219 - 1.00000000);
    float sp_inLeft_v219 = 1.0 - step(-1.00000000, sp_x_v219);
    float sp_inRight_v219 = step(1.00000000, sp_x_v219);
    float v219 = mix(mix(sp_inner_v219, sp_rightExtrap_v219, sp_inRight_v219), sp_leftExtrap_v219, sp_inLeft_v219);
// Spline[5pts] branchless
    float v224 = -0.20000000;
    float v225 = 0.50000000;
    float v226 = 0.50000000;
    float v227 = 0.50000000;
    float v228 = 0.60000002;
    float sp_x_v223 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v223 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v223 = int(dot(step(sp_locs0_v223, vec4(sp_x_v223)), vec4(1.0)));
    sp_seg_v223 = clamp(sp_seg_v223, 0, 3);
    float sp_loc0_v223 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v223];
    float sp_dx_v223 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v223];
    float sp_m0_v223 = float[4](0.30000001, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v223];
    float sp_m1_v223 = float[4](0.00000000, 0.00000000, 0.00000000, 0.04200001)[sp_seg_v223];
    float sp_v0_v223 = float[5](v224, v225, v226, v227, v228)[sp_seg_v223];
    float sp_v1_v223 = float[5](v224, v225, v226, v227, v228)[sp_seg_v223 + 1];
    // Hermite interpolation
    float sp_t_v223 = (sp_x_v223 - sp_loc0_v223) / sp_dx_v223;
    sp_t_v223 = clamp(sp_t_v223, 0.0, 1.0);
    float sp_dv_v223 = sp_v1_v223 - sp_v0_v223;
    float sp_h8_v223 = sp_m0_v223 - sp_dv_v223;
    float sp_h9_v223 = -sp_m1_v223 + sp_dv_v223;
    float sp_inner_v223 = mix(sp_v0_v223, sp_v1_v223, sp_t_v223) + sp_t_v223 * (1.0 - sp_t_v223) * mix(sp_h8_v223, sp_h9_v223, sp_t_v223);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v223 = v224 + 0.50000000 * (sp_x_v223 - -1.00000000);
    float sp_rightExtrap_v223 = v228 + 0.07000002 * (sp_x_v223 - 1.00000000);
    float sp_inLeft_v223 = 1.0 - step(-1.00000000, sp_x_v223);
    float sp_inRight_v223 = step(1.00000000, sp_x_v223);
    float v223 = mix(mix(sp_inner_v223, sp_rightExtrap_v223, sp_inRight_v223), sp_leftExtrap_v223, sp_inLeft_v223);
// Spline[5pts] branchless
    float v230 = -0.05000000;
    float v231 = 0.01000000;
    float v232 = 0.03000000;
    float v233 = 0.50000000;
    float v234 = 0.60000002;
    float sp_x_v229 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v229 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v229 = int(dot(step(sp_locs0_v229, vec4(sp_x_v229)), vec4(1.0)));
    sp_seg_v229 = clamp(sp_seg_v229, 0, 3);
    float sp_loc0_v229 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v229];
    float sp_dx_v229 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v229];
    float sp_m0_v229 = float[4](0.30000001, 0.04000000, 0.04000000, 0.56400001)[sp_seg_v229];
    float sp_m1_v229 = float[4](0.06000000, 0.04000000, 0.37600002, 0.04200001)[sp_seg_v229];
    float sp_v0_v229 = float[5](v230, v231, v232, v233, v234)[sp_seg_v229];
    float sp_v1_v229 = float[5](v230, v231, v232, v233, v234)[sp_seg_v229 + 1];
    // Hermite interpolation
    float sp_t_v229 = (sp_x_v229 - sp_loc0_v229) / sp_dx_v229;
    sp_t_v229 = clamp(sp_t_v229, 0.0, 1.0);
    float sp_dv_v229 = sp_v1_v229 - sp_v0_v229;
    float sp_h8_v229 = sp_m0_v229 - sp_dv_v229;
    float sp_h9_v229 = -sp_m1_v229 + sp_dv_v229;
    float sp_inner_v229 = mix(sp_v0_v229, sp_v1_v229, sp_t_v229) + sp_t_v229 * (1.0 - sp_t_v229) * mix(sp_h8_v229, sp_h9_v229, sp_t_v229);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v229 = v230 + 0.50000000 * (sp_x_v229 - -1.00000000);
    float sp_rightExtrap_v229 = v234 + 0.07000002 * (sp_x_v229 - 1.00000000);
    float sp_inLeft_v229 = 1.0 - step(-1.00000000, sp_x_v229);
    float sp_inRight_v229 = step(1.00000000, sp_x_v229);
    float v229 = mix(mix(sp_inner_v229, sp_rightExtrap_v229, sp_inRight_v229), sp_leftExtrap_v229, sp_inLeft_v229);
// Spline[5pts] branchless
    float v236 = -0.05000000;
    float v237 = 0.01000000;
    float v238 = 0.01000000;
    float v239 = 0.03000000;
    float v240 = 0.10000000;
    float sp_x_v235 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v235 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v235 = int(dot(step(sp_locs0_v235, vec4(sp_x_v235)), vec4(1.0)));
    sp_seg_v235 = clamp(sp_seg_v235, 0, 3);
    float sp_loc0_v235 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v235];
    float sp_dx_v235 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v235];
    float sp_m0_v235 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v235];
    float sp_m1_v235 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v235];
    float sp_v0_v235 = float[5](v236, v237, v238, v239, v240)[sp_seg_v235];
    float sp_v1_v235 = float[5](v236, v237, v238, v239, v240)[sp_seg_v235 + 1];
    // Hermite interpolation
    float sp_t_v235 = (sp_x_v235 - sp_loc0_v235) / sp_dx_v235;
    sp_t_v235 = clamp(sp_t_v235, 0.0, 1.0);
    float sp_dv_v235 = sp_v1_v235 - sp_v0_v235;
    float sp_h8_v235 = sp_m0_v235 - sp_dv_v235;
    float sp_h9_v235 = -sp_m1_v235 + sp_dv_v235;
    float sp_inner_v235 = mix(sp_v0_v235, sp_v1_v235, sp_t_v235) + sp_t_v235 * (1.0 - sp_t_v235) * mix(sp_h8_v235, sp_h9_v235, sp_t_v235);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v235 = v236 + 0.50000000 * (sp_x_v235 - -1.00000000);
    float sp_rightExtrap_v235 = v240 + 0.04900000 * (sp_x_v235 - 1.00000000);
    float sp_inLeft_v235 = 1.0 - step(-1.00000000, sp_x_v235);
    float sp_inRight_v235 = step(1.00000000, sp_x_v235);
    float v235 = mix(mix(sp_inner_v235, sp_rightExtrap_v235, sp_inRight_v235), sp_leftExtrap_v235, sp_inLeft_v235);
// Spline[5pts] branchless
    float v242 = -0.05000000;
    float v243 = 0.01000000;
    float v244 = 0.01000000;
    float v245 = 0.03000000;
    float v246 = 0.10000000;
    float sp_x_v241 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v241 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v241 = int(dot(step(sp_locs0_v241, vec4(sp_x_v241)), vec4(1.0)));
    sp_seg_v241 = clamp(sp_seg_v241, 0, 3);
    float sp_loc0_v241 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v241];
    float sp_dx_v241 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v241];
    float sp_m0_v241 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v241];
    float sp_m1_v241 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v241];
    float sp_v0_v241 = float[5](v242, v243, v244, v245, v246)[sp_seg_v241];
    float sp_v1_v241 = float[5](v242, v243, v244, v245, v246)[sp_seg_v241 + 1];
    // Hermite interpolation
    float sp_t_v241 = (sp_x_v241 - sp_loc0_v241) / sp_dx_v241;
    sp_t_v241 = clamp(sp_t_v241, 0.0, 1.0);
    float sp_dv_v241 = sp_v1_v241 - sp_v0_v241;
    float sp_h8_v241 = sp_m0_v241 - sp_dv_v241;
    float sp_h9_v241 = -sp_m1_v241 + sp_dv_v241;
    float sp_inner_v241 = mix(sp_v0_v241, sp_v1_v241, sp_t_v241) + sp_t_v241 * (1.0 - sp_t_v241) * mix(sp_h8_v241, sp_h9_v241, sp_t_v241);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v241 = v242 + 0.50000000 * (sp_x_v241 - -1.00000000);
    float sp_rightExtrap_v241 = v246 + 0.04900000 * (sp_x_v241 - 1.00000000);
    float sp_inLeft_v241 = 1.0 - step(-1.00000000, sp_x_v241);
    float sp_inRight_v241 = step(1.00000000, sp_x_v241);
    float v241 = mix(mix(sp_inner_v241, sp_rightExtrap_v241, sp_inRight_v241), sp_leftExtrap_v241, sp_inLeft_v241);
// Spline[3pts] branchless
    float v248 = -0.05000000;
// Spline[5pts] branchless
    float v250 = -0.05000000;
    float v251 = 0.01000000;
    float v252 = 0.01000000;
    float v253 = 0.03000000;
    float v254 = 0.10000000;
    float sp_x_v249 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v249 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v249 = int(dot(step(sp_locs0_v249, vec4(sp_x_v249)), vec4(1.0)));
    sp_seg_v249 = clamp(sp_seg_v249, 0, 3);
    float sp_loc0_v249 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v249];
    float sp_dx_v249 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v249];
    float sp_m0_v249 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v249];
    float sp_m1_v249 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v249];
    float sp_v0_v249 = float[5](v250, v251, v252, v253, v254)[sp_seg_v249];
    float sp_v1_v249 = float[5](v250, v251, v252, v253, v254)[sp_seg_v249 + 1];
    // Hermite interpolation
    float sp_t_v249 = (sp_x_v249 - sp_loc0_v249) / sp_dx_v249;
    sp_t_v249 = clamp(sp_t_v249, 0.0, 1.0);
    float sp_dv_v249 = sp_v1_v249 - sp_v0_v249;
    float sp_h8_v249 = sp_m0_v249 - sp_dv_v249;
    float sp_h9_v249 = -sp_m1_v249 + sp_dv_v249;
    float sp_inner_v249 = mix(sp_v0_v249, sp_v1_v249, sp_t_v249) + sp_t_v249 * (1.0 - sp_t_v249) * mix(sp_h8_v249, sp_h9_v249, sp_t_v249);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v249 = v250 + 0.50000000 * (sp_x_v249 - -1.00000000);
    float sp_rightExtrap_v249 = v254 + 0.04900000 * (sp_x_v249 - 1.00000000);
    float sp_inLeft_v249 = 1.0 - step(-1.00000000, sp_x_v249);
    float sp_inRight_v249 = step(1.00000000, sp_x_v249);
    float v249 = mix(mix(sp_inner_v249, sp_rightExtrap_v249, sp_inRight_v249), sp_leftExtrap_v249, sp_inLeft_v249);
    float v255 = 0.17000000;
    float sp_x_v247 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v247 = vec4(-0.40000001, 0.00000000, 1e30, 1e30);
    int sp_seg_v247 = int(dot(step(sp_locs0_v247, vec4(sp_x_v247)), vec4(1.0)));
    sp_seg_v247 = clamp(sp_seg_v247, 0, 1);
    float sp_loc0_v247 = float[2](-1.00000000, -0.40000001)[sp_seg_v247];
    float sp_dx_v247 = float[2](0.60000002, 0.40000001)[sp_seg_v247];
    float sp_m0_v247 = float[2](0.00000000, 0.00000000)[sp_seg_v247];
    float sp_m1_v247 = float[2](0.00000000, 0.00000000)[sp_seg_v247];
    float sp_v0_v247 = float[3](v248, v249, v255)[sp_seg_v247];
    float sp_v1_v247 = float[3](v248, v249, v255)[sp_seg_v247 + 1];
    // Hermite interpolation
    float sp_t_v247 = (sp_x_v247 - sp_loc0_v247) / sp_dx_v247;
    sp_t_v247 = clamp(sp_t_v247, 0.0, 1.0);
    float sp_dv_v247 = sp_v1_v247 - sp_v0_v247;
    float sp_h8_v247 = sp_m0_v247 - sp_dv_v247;
    float sp_h9_v247 = -sp_m1_v247 + sp_dv_v247;
    float sp_inner_v247 = mix(sp_v0_v247, sp_v1_v247, sp_t_v247) + sp_t_v247 * (1.0 - sp_t_v247) * mix(sp_h8_v247, sp_h9_v247, sp_t_v247);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v247 = v248;
    float sp_rightExtrap_v247 = v255;
    float sp_inLeft_v247 = 1.0 - step(-1.00000000, sp_x_v247);
    float sp_inRight_v247 = step(0.00000000, sp_x_v247);
    float v247 = mix(mix(sp_inner_v247, sp_rightExtrap_v247, sp_inRight_v247), sp_leftExtrap_v247, sp_inLeft_v247);
// Spline[3pts] branchless
    float v257 = -0.05000000;
// Spline[5pts] branchless
    float v259 = -0.05000000;
    float v260 = 0.01000000;
    float v261 = 0.01000000;
    float v262 = 0.03000000;
    float v263 = 0.10000000;
    float sp_x_v258 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v258 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v258 = int(dot(step(sp_locs0_v258, vec4(sp_x_v258)), vec4(1.0)));
    sp_seg_v258 = clamp(sp_seg_v258, 0, 3);
    float sp_loc0_v258 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v258];
    float sp_dx_v258 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v258];
    float sp_m0_v258 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v258];
    float sp_m1_v258 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v258];
    float sp_v0_v258 = float[5](v259, v260, v261, v262, v263)[sp_seg_v258];
    float sp_v1_v258 = float[5](v259, v260, v261, v262, v263)[sp_seg_v258 + 1];
    // Hermite interpolation
    float sp_t_v258 = (sp_x_v258 - sp_loc0_v258) / sp_dx_v258;
    sp_t_v258 = clamp(sp_t_v258, 0.0, 1.0);
    float sp_dv_v258 = sp_v1_v258 - sp_v0_v258;
    float sp_h8_v258 = sp_m0_v258 - sp_dv_v258;
    float sp_h9_v258 = -sp_m1_v258 + sp_dv_v258;
    float sp_inner_v258 = mix(sp_v0_v258, sp_v1_v258, sp_t_v258) + sp_t_v258 * (1.0 - sp_t_v258) * mix(sp_h8_v258, sp_h9_v258, sp_t_v258);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v258 = v259 + 0.50000000 * (sp_x_v258 - -1.00000000);
    float sp_rightExtrap_v258 = v263 + 0.04900000 * (sp_x_v258 - 1.00000000);
    float sp_inLeft_v258 = 1.0 - step(-1.00000000, sp_x_v258);
    float sp_inRight_v258 = step(1.00000000, sp_x_v258);
    float v258 = mix(mix(sp_inner_v258, sp_rightExtrap_v258, sp_inRight_v258), sp_leftExtrap_v258, sp_inLeft_v258);
    float v264 = 0.17000000;
    float sp_x_v256 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v256 = vec4(-0.40000001, 0.00000000, 1e30, 1e30);
    int sp_seg_v256 = int(dot(step(sp_locs0_v256, vec4(sp_x_v256)), vec4(1.0)));
    sp_seg_v256 = clamp(sp_seg_v256, 0, 1);
    float sp_loc0_v256 = float[2](-1.00000000, -0.40000001)[sp_seg_v256];
    float sp_dx_v256 = float[2](0.60000002, 0.40000001)[sp_seg_v256];
    float sp_m0_v256 = float[2](0.00000000, 0.00000000)[sp_seg_v256];
    float sp_m1_v256 = float[2](0.00000000, 0.00000000)[sp_seg_v256];
    float sp_v0_v256 = float[3](v257, v258, v264)[sp_seg_v256];
    float sp_v1_v256 = float[3](v257, v258, v264)[sp_seg_v256 + 1];
    // Hermite interpolation
    float sp_t_v256 = (sp_x_v256 - sp_loc0_v256) / sp_dx_v256;
    sp_t_v256 = clamp(sp_t_v256, 0.0, 1.0);
    float sp_dv_v256 = sp_v1_v256 - sp_v0_v256;
    float sp_h8_v256 = sp_m0_v256 - sp_dv_v256;
    float sp_h9_v256 = -sp_m1_v256 + sp_dv_v256;
    float sp_inner_v256 = mix(sp_v0_v256, sp_v1_v256, sp_t_v256) + sp_t_v256 * (1.0 - sp_t_v256) * mix(sp_h8_v256, sp_h9_v256, sp_t_v256);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v256 = v257;
    float sp_rightExtrap_v256 = v264;
    float sp_inLeft_v256 = 1.0 - step(-1.00000000, sp_x_v256);
    float sp_inRight_v256 = step(0.00000000, sp_x_v256);
    float v256 = mix(mix(sp_inner_v256, sp_rightExtrap_v256, sp_inRight_v256), sp_leftExtrap_v256, sp_inLeft_v256);
// Spline[5pts] branchless
    float v266 = -0.05000000;
    float v267 = 0.01000000;
    float v268 = 0.01000000;
    float v269 = 0.03000000;
    float v270 = 0.10000000;
    float sp_x_v265 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v265 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v265 = int(dot(step(sp_locs0_v265, vec4(sp_x_v265)), vec4(1.0)));
    sp_seg_v265 = clamp(sp_seg_v265, 0, 3);
    float sp_loc0_v265 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v265];
    float sp_dx_v265 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v265];
    float sp_m0_v265 = float[4](0.30000001, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v265];
    float sp_m1_v265 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v265];
    float sp_v0_v265 = float[5](v266, v267, v268, v269, v270)[sp_seg_v265];
    float sp_v1_v265 = float[5](v266, v267, v268, v269, v270)[sp_seg_v265 + 1];
    // Hermite interpolation
    float sp_t_v265 = (sp_x_v265 - sp_loc0_v265) / sp_dx_v265;
    sp_t_v265 = clamp(sp_t_v265, 0.0, 1.0);
    float sp_dv_v265 = sp_v1_v265 - sp_v0_v265;
    float sp_h8_v265 = sp_m0_v265 - sp_dv_v265;
    float sp_h9_v265 = -sp_m1_v265 + sp_dv_v265;
    float sp_inner_v265 = mix(sp_v0_v265, sp_v1_v265, sp_t_v265) + sp_t_v265 * (1.0 - sp_t_v265) * mix(sp_h8_v265, sp_h9_v265, sp_t_v265);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v265 = v266 + 0.50000000 * (sp_x_v265 - -1.00000000);
    float sp_rightExtrap_v265 = v270 + 0.04900000 * (sp_x_v265 - 1.00000000);
    float sp_inLeft_v265 = 1.0 - step(-1.00000000, sp_x_v265);
    float sp_inRight_v265 = step(1.00000000, sp_x_v265);
    float v265 = mix(mix(sp_inner_v265, sp_rightExtrap_v265, sp_inRight_v265), sp_leftExtrap_v265, sp_inLeft_v265);
// Spline[5pts] branchless
    float v272 = -0.02000000;
    float v273 = 0.01000000;
    float v274 = 0.01000000;
    float v275 = 0.03000000;
    float v276 = 0.10000000;
    float sp_x_v271 = v29;
    // Vectorized segment index lookup
    vec4 sp_locs0_v271 = vec4(-0.40000001, 0.00000000, 0.40000001, 1.00000000);
    int sp_seg_v271 = int(dot(step(sp_locs0_v271, vec4(sp_x_v271)), vec4(1.0)));
    sp_seg_v271 = clamp(sp_seg_v271, 0, 3);
    float sp_loc0_v271 = float[4](-1.00000000, -0.40000001, 0.00000000, 0.40000001)[sp_seg_v271];
    float sp_dx_v271 = float[4](0.60000002, 0.40000001, 0.40000001, 0.60000002)[sp_seg_v271];
    float sp_m0_v271 = float[4](0.00900000, 0.00000000, 0.00000000, 0.02400000)[sp_seg_v271];
    float sp_m1_v271 = float[4](0.00000000, 0.00000000, 0.01600000, 0.02940000)[sp_seg_v271];
    float sp_v0_v271 = float[5](v272, v273, v274, v275, v276)[sp_seg_v271];
    float sp_v1_v271 = float[5](v272, v273, v274, v275, v276)[sp_seg_v271 + 1];
    // Hermite interpolation
    float sp_t_v271 = (sp_x_v271 - sp_loc0_v271) / sp_dx_v271;
    sp_t_v271 = clamp(sp_t_v271, 0.0, 1.0);
    float sp_dv_v271 = sp_v1_v271 - sp_v0_v271;
    float sp_h8_v271 = sp_m0_v271 - sp_dv_v271;
    float sp_h9_v271 = -sp_m1_v271 + sp_dv_v271;
    float sp_inner_v271 = mix(sp_v0_v271, sp_v1_v271, sp_t_v271) + sp_t_v271 * (1.0 - sp_t_v271) * mix(sp_h8_v271, sp_h9_v271, sp_t_v271);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v271 = v272 + 0.01500000 * (sp_x_v271 - -1.00000000);
    float sp_rightExtrap_v271 = v276 + 0.04900000 * (sp_x_v271 - 1.00000000);
    float sp_inLeft_v271 = 1.0 - step(-1.00000000, sp_x_v271);
    float sp_inRight_v271 = step(1.00000000, sp_x_v271);
    float v271 = mix(mix(sp_inner_v271, sp_rightExtrap_v271, sp_inRight_v271), sp_leftExtrap_v271, sp_inLeft_v271);
    float sp_x_v210 = v19;
    // Vectorized segment index lookup
    vec4 sp_locs0_v210 = vec4(-0.69999999, -0.40000001, -0.34999999, -0.10000000);
    vec4 sp_locs1_v210 = vec4(0.20000000, 0.40000001, 0.44999999, 0.55000001);
    vec4 sp_locs2_v210 = vec4(0.57999998, 0.69999999, 1e30, 1e30);
    int sp_seg_v210 = int(dot(step(sp_locs0_v210, vec4(sp_x_v210)), vec4(1.0)) + dot(step(sp_locs1_v210, vec4(sp_x_v210)), vec4(1.0)) + dot(step(sp_locs2_v210, vec4(sp_x_v210)), vec4(1.0)));
    sp_seg_v210 = clamp(sp_seg_v210, 0, 9);
    float sp_loc0_v210 = float[10](-0.85000002, -0.69999999, -0.40000001, -0.34999999, -0.10000000, 0.20000000, 0.40000001, 0.44999999, 0.55000001, 0.57999998)[sp_seg_v210];
    float sp_dx_v210 = float[10](0.15000004, 0.29999998, 0.05000001, 0.25000000, 0.30000001, 0.20000000, 0.04999998, 0.10000002, 0.02999997, 0.12000000)[sp_seg_v210];
    float sp_m0_v210 = float[10](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v210];
    float sp_m1_v210 = float[10](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v210];
    float sp_v0_v210 = float[11](v211, v215, v219, v223, v229, v235, v241, v247, v256, v265, v271)[sp_seg_v210];
    float sp_v1_v210 = float[11](v211, v215, v219, v223, v229, v235, v241, v247, v256, v265, v271)[sp_seg_v210 + 1];
    // Hermite interpolation
    float sp_t_v210 = (sp_x_v210 - sp_loc0_v210) / sp_dx_v210;
    sp_t_v210 = clamp(sp_t_v210, 0.0, 1.0);
    float sp_dv_v210 = sp_v1_v210 - sp_v0_v210;
    float sp_h8_v210 = sp_m0_v210 - sp_dv_v210;
    float sp_h9_v210 = -sp_m1_v210 + sp_dv_v210;
    float sp_inner_v210 = mix(sp_v0_v210, sp_v1_v210, sp_t_v210) + sp_t_v210 * (1.0 - sp_t_v210) * mix(sp_h8_v210, sp_h9_v210, sp_t_v210);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v210 = v211;
    float sp_rightExtrap_v210 = v271;
    float sp_inLeft_v210 = 1.0 - step(-0.85000002, sp_x_v210);
    float sp_inRight_v210 = step(0.69999999, sp_x_v210);
    float v210 = mix(mix(sp_inner_v210, sp_rightExtrap_v210, sp_inRight_v210), sp_leftExtrap_v210, sp_inLeft_v210);
    float sp_x_v13 = v9;
    // Vectorized segment index lookup
    vec4 sp_locs0_v13 = vec4(-1.01999998, -0.50999999, -0.44000000, -0.18000001);
    vec4 sp_locs1_v13 = vec4(-0.16000000, -0.15000001, -0.10000000, 0.25000000);
    vec4 sp_locs2_v13 = vec4(1.00000000, 1e30, 1e30, 1e30);
    int sp_seg_v13 = int(dot(step(sp_locs0_v13, vec4(sp_x_v13)), vec4(1.0)) + dot(step(sp_locs1_v13, vec4(sp_x_v13)), vec4(1.0)) + dot(step(sp_locs2_v13, vec4(sp_x_v13)), vec4(1.0)));
    sp_seg_v13 = clamp(sp_seg_v13, 0, 8);
    float sp_loc0_v13 = float[9](-1.10000002, -1.01999998, -0.50999999, -0.44000000, -0.18000001, -0.16000000, -0.15000001, -0.10000000, 0.25000000)[sp_seg_v13];
    float sp_dx_v13 = float[9](0.08000004, 0.50999999, 0.06999999, 0.25999999, 0.02000001, 0.00999999, 0.05000000, 0.34999999, 0.75000000)[sp_seg_v13];
    float sp_m0_v13 = float[9](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v13];
    float sp_m1_v13 = float[9](0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000, 0.00000000)[sp_seg_v13];
    float sp_v0_v13 = float[10](v14, v15, v16, v17, v18, v20, v67, v105, v143, v210)[sp_seg_v13];
    float sp_v1_v13 = float[10](v14, v15, v16, v17, v18, v20, v67, v105, v143, v210)[sp_seg_v13 + 1];
    // Hermite interpolation
    float sp_t_v13 = (sp_x_v13 - sp_loc0_v13) / sp_dx_v13;
    sp_t_v13 = clamp(sp_t_v13, 0.0, 1.0);
    float sp_dv_v13 = sp_v1_v13 - sp_v0_v13;
    float sp_h8_v13 = sp_m0_v13 - sp_dv_v13;
    float sp_h9_v13 = -sp_m1_v13 + sp_dv_v13;
    float sp_inner_v13 = mix(sp_v0_v13, sp_v1_v13, sp_t_v13) + sp_t_v13 * (1.0 - sp_t_v13) * mix(sp_h8_v13, sp_h9_v13, sp_t_v13);
    // Branchless boundary extrapolation
    float sp_leftExtrap_v13 = v14;
    float sp_rightExtrap_v13 = v210;
    float sp_inLeft_v13 = 1.0 - step(-1.10000002, sp_x_v13);
    float sp_inRight_v13 = step(1.00000000, sp_x_v13);
    float v13 = mix(mix(sp_inner_v13, sp_rightExtrap_v13, sp_inRight_v13), sp_leftExtrap_v13, sp_inLeft_v13);
    float v277 = v8 + v13;
    float v278 = v277 * v4;
    float v279 = v7 + v278;
    float v280 = v0 + v279;
    return v280;
}

// === 流体状态和表面高度 ===
// ============================================================================
// 全局流體狀態
// ============================================================================

FluidStatus getGlobalFluidStatus(int x, int y, int z) {
    FluidStatus status;
    if (y < LAVA_LEVEL) {
        status.fluidLevel = LAVA_LEVEL;
        status.fluidType = FLUID_LAVA;
    } else {
        status.fluidLevel = SEA_LEVEL;
        status.fluidType = FLUID_WATER;
    }
    return status;
}

uint fluidStatusAt(FluidStatus status, int y) {
    if (y < status.fluidLevel) {
        return status.fluidType;
    }
    return FLUID_AIR;
}

// 表面採樣偏移 (13 個採樣點)
const ivec2 SURFACE_SAMPLING_OFFSETS[13] = ivec2[13](
        ivec2(0, 0), ivec2(-2, -1), ivec2(-1, -1), ivec2(0, -1), ivec2(1, -1),
        ivec2(-3, 0), ivec2(-2, 0), ivec2(-1, 0), ivec2(1, 0),
        ivec2(-2, 1), ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1)
    );
// ============================================================================
// Region Pool 訪問輔助函數 (為 Aquifer Grid 調整)
// 使用統一的 RegionSlotParams 結構
// ============================================================================

// 從 Region Pool 讀取表面高度 (使用 RegionSlotParams)
int readSurfaceHeightForTask(int chunkX, int chunkZ, uint qx, uint qz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默認海平面

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    ivec2 base = getRegionBaseChunk(p, slotArrayIdx);
    int baseX = base.x;
    int baseZ = base.y;

    int localX = chunkX - baseX;
    int localZ = chunkZ - baseZ;

    // 表面高度在 Cache2D 數據之後 (使用頂部定義的常量)
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);
    uint quartIdx = qz * 4u + qx;
    uint surfaceIdx = chunkIdx * REGION_SURFACE_HEIGHTS_PER_CHUNK + quartIdx;

    // 每個 uint 包含 2 個 int16 (VE 使用偏移編碼: value + 32768)
    // 使用 CACHE2D_SLOT_SIZE_UINTS 作為 slot 大小，與 region_cache2d_glsl.h 一致
    uint globalUintOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_FLOATS_PER_REGION + surfaceIdx / 2u;
    // 注意: uRegionPool.data 是 uint[]，直接讀取即可，不需要 floatBitsToUint
    uint packed = uRegionPool.data[globalUintOffset];

    // 提取 uint16 並解碼 (VE 寫入時加了 32768 偏移)
    uint raw16;
    if ((surfaceIdx & 1u) == 0u) {
        raw16 = packed & 0xFFFFu;
    } else {
        raw16 = packed >> 16u;
    }

    // 減去偏移量恢復原始 int16 值
    return int(raw16) - 32768;
}

// ============================================================================
// PreliminarySurfaceLevel 查詢 (從 Phase 3 移植)
// ============================================================================

// 從 Region Pool 讀取預計算的表面高度
// 優化版本：直接接收 RegionSlotParams，避免每次調用都從 SSBO 讀取
int getPreliminarySurfaceLevel(int worldX, int worldZ, RegionSlotParams p) {
    // 計算 Chunk 坐標
    int chunkX = floorDivInt(worldX, 16);
    int chunkZ = floorDivInt(worldZ, 16);

    // QuartPos 對齊 (4 block 粒度)
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;

    // 計算 QuartPos 在 Chunk 內的索引 (0-3)
    uint quartX = uint((qx >> 2) & 3);
    uint quartZ = uint((qz >> 2) & 3);

    return readSurfaceHeightForTask(chunkX, chunkZ, quartX, quartZ, p);
}

// ============================================================================
// skipSamplingAboveY 函數 (從 Phase 3 移植)
// ============================================================================

// 原子讀取 skipSamplingAboveY (使用 RegionSlotParams)
int readSkipSamplingAboveYForTask(int chunkX, int chunkZ, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默認值

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);

    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    return int(atomicOr(uRegionPool.data[globalOffset], 0u));
}

// 原子寫入 skipSamplingAboveY (僅當當前值為 UNCOMPUTED 時)
int writeSkipSamplingAboveYForTask(int chunkX, int chunkZ, int value, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return value;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);

    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;

    // atomicCompSwap: 如果當前值 == UNCOMPUTED, 則寫入 value, 返回舊值
    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));

    if (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) {
        return value;
    } else {
        return int(oldVal);
    }
}

// 計算 Aquifer 採樣範圍內的 maxPreliminarySurfaceLevel
// 優化版本：直接接收 RegionSlotParams，避免每次調用 getPreliminarySurfaceLevel 都從 SSBO 讀取
int computeMaxPreliminarySurfaceLevelForAquifer(int chunkX, int chunkZ, RegionSlotParams p) {
    // Aquifer 網格邊界計算 (與 Java Aquifer.java 一致)
    int minBlockX = chunkX * 16;
    int minBlockZ = chunkZ * 16;
    int minGridX = floorDivInt(minBlockX - 5, 16);
    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;
    int minGridZ = floorDivInt(minBlockZ - 5, 16);
    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;

    // 轉換為方塊坐標範圍
    int sampleMinX = minGridX * 16;
    int sampleMaxX = maxGridX * 16 + 9;
    int sampleMinZ = minGridZ * 16;
    int sampleMaxZ = maxGridZ * 16 + 9;

    // 遍歷範圍內的所有 QuartPos (步長 4)
    int maxSurface = -2147483648;
    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {
        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {
            int surfaceY = getPreliminarySurfaceLevel(x, z, p);
            maxSurface = max(maxSurface, surfaceY);
        }
    }
    return maxSurface;
}

// 計算 skipSamplingAboveY 值
// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1
// 原版 Java Aquifer.java: adjustSurfaceLevel(level) = level + 8 (沒有 clamp)
int computeSkipSamplingAboveYValue(int maxSurface) {
    // adjustSurfaceLevel: 只是加 8 (原版 Java)
    int adjustedSurface = maxSurface + 8;
    // gridY of (adjustedSurface + 12)
    int gridY = floorDivInt(adjustedSurface + 12, 12);
    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10
    return (gridY + 1) * 12 + 10;
}

// 獲取或計算 skipSamplingAboveY (懶惰計算，線程安全)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {
    // 1. 嘗試讀取已計算的值
    int cached = readSkipSamplingAboveYForTask(chunkX, chunkZ, p);
    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {
        return cached;
    }

    // 2. 計算 maxPreliminarySurfaceLevel
    int maxSurface = computeMaxPreliminarySurfaceLevelForAquifer(chunkX, chunkZ, p);

    // 3. 計算 skipSamplingAboveY
    int skipY = computeSkipSamplingAboveYValue(maxSurface);

    // 4. 原子寫入
    return writeSkipSamplingAboveYForTask(chunkX, chunkZ, skipY, p);
}

// === 核心计算 ===
// ============================================================================
// computeFluid - 在水體中心計算 FluidStatus
// ============================================================================

bool isDeepDarkRegion(float erosion, float depth) {
    return erosion < -0.225 && depth > 0.9;
}

int computeRandomizedFluidSurfaceLevel(int x, int y, int z, int maxSurfaceLevel, float spreadNoise) {
    int gridY = floorDivInt(y, 40);
    int baseLevel = gridY * 40 + 20;
    float d0 = spreadNoise * 10.0;
    int spreadOffset = int(floor(d0 / 3.0)) * 3;
    int finalLevel = baseLevel + spreadOffset;
    return min(maxSurfaceLevel, finalLevel);
}

int computeSurfaceLevel(
    int x, int y, int z,
    FluidStatus globalStatus,
    int minSurfaceLevel,
    bool fluidPresent,
    float floodednessNoise,
    float spreadNoise,
    float erosion,
    float depth
) {
    float d0, d1;
    if (isDeepDarkRegion(erosion, depth)) {
        d0 = -1.0;
        d1 = -1.0;
    } else {
        int surfaceDistance = minSurfaceLevel + 8 - y;
        float d2 = fluidPresent ? (1.0 - clamp(float(surfaceDistance) / 64.0, 0.0, 1.0)) : 0.0;
        float d3 = clamp(floodednessNoise, -1.0, 1.0);
        float d4 = mix(-0.3, 0.8, 1.0 - d2);
        float d5 = mix(-0.8, 0.4, 1.0 - d2);
        d0 = d3 - d5;
        d1 = d3 - d4;
    }

    if (d1 > 0.0) {
        return globalStatus.fluidLevel;
    } else if (d0 > 0.0) {
        return computeRandomizedFluidSurfaceLevel(x, y, z, minSurfaceLevel, spreadNoise);
    } else {
        return WAY_BELOW_MIN_Y;
    }
}

uint computeFluidType(
    int x, int y, int z,
    FluidStatus globalStatus,
    int fluidLevel,
    float lavaNoise
) {
    uint fluidType = globalStatus.fluidType;
    if (fluidLevel <= -10 && fluidLevel != WAY_BELOW_MIN_Y && fluidType != FLUID_LAVA) {
        if (abs(lavaNoise) > 0.3) {
            fluidType = FLUID_LAVA;
        }
    }
    return fluidType;
}

// 在水體中心計算 FluidStatus (核心函數)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
FluidStatus computeFluid(int x, int y, int z, RegionSlotParams regionParams) {
    FluidStatus globalStatus = getGlobalFluidStatus(x, y, z);

    // 計算噪聲值 - 函數名與 IR 編譯器生成的一致
    float floodednessNoise = computeFloodedness(float(x), float(y), float(z));
    float spreadNoise = computeFluidSpread(
            float(floorDivInt(x, 16)),
            float(floorDivInt(y, 40)),
            float(floorDivInt(z, 16))
        );
    float lavaNoise = computeLavaNoise(
            float(floorDivInt(x, 64)),
            float(floorDivInt(y, 40)),
            float(floorDivInt(z, 64))
        );
    float erosion = computeErosion(float(x), float(y), float(z));
    float depth = computeDepth(float(x), float(y), float(z));

    int minSurfaceLevel = 2147483647;
    int centerSurfaceY = 0; // 記錄中心點的 surfaceY
    int centerSlotIdx = -999; // 記錄中心點的 slot index
    int j = y + 12;
    int k = y - 12;
    bool fluidPresent = false;

    // 遍歷 13 個表面採樣點
    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];
        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;

        int surfaceY = getPreliminarySurfaceLevel(sampleX, sampleZ, regionParams);
        int surfaceYPlus8 = surfaceY + 8;

        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);

        // 記錄中心點的值用於調試
        if (isCurrentPoint) {
            centerSurfaceY = surfaceY;
            // 計算 slot index 用於調試
            int chunkX = floorDivInt(sampleX, 16);
            int chunkZ = floorDivInt(sampleZ, 16);
            centerSlotIdx = findRegionSlotArrayIdx(chunkX, chunkZ, regionParams);
        }

        if (isCurrentPoint && k > surfaceYPlus8) {
            return globalStatus;
        }

        bool aboveSurface = (j > surfaceYPlus8);

        if (aboveSurface || isCurrentPoint) {
            FluidStatus surfaceFluid = getGlobalFluidStatus(sampleX, surfaceYPlus8, sampleZ);

            if (fluidStatusAt(surfaceFluid, surfaceYPlus8) != FLUID_AIR) {
                if (isCurrentPoint) {
                    fluidPresent = true;
                }
                if (aboveSurface) {
                    return surfaceFluid;
                }
            }
        }

        minSurfaceLevel = min(minSurfaceLevel, surfaceY);
    }

    int computedLevel = computeSurfaceLevel(x, y, z, globalStatus, minSurfaceLevel, fluidPresent,
            floodednessNoise, spreadNoise, erosion, depth);
    uint computedType = computeFluidType(x, y, z, globalStatus, computedLevel, lavaNoise);

    FluidStatus result;
    result.fluidLevel = computedLevel;
    result.fluidType = computedType;
    return result;
}

// === 主函数 ===
// ============================================================================
// Main 函數 (Shared Memory 優化版)
// Template variable:
//   64 — 工作组大小
// ============================================================================

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

void main() {
    uint globalId = gl_GlobalInvocationID.x;

    // 超出範圍檢查
    if (globalId >= uPrefixSum.totalItems) {
        return;
    }

    // 使用 Group-Level 查找代码 (含跨界处理)
#define GLOBAL_ID_VAR globalId
#define TASK_IDX_VAR taskIdx
// ============================================================================
// Group-Level 查找代碼片段 (用於 main 函數內)
// ============================================================================
//
// 假設:
//   - binarySearchTask() 函數已定義
//   - s_taskIdx, s_taskStartOffset 已聲明
//   - globalId 變量已定義
//
// @param globalIdVar 全局 ID 變量名 (默認 "globalId")
// 使用方式: 在 C++ 端通過 #define 設置 GLOBAL_ID_VAR 後 #include
// ============================================================================

#ifndef GLOBAL_ID_VAR
#define GLOBAL_ID_VAR globalId
#endif

#ifndef TASK_IDX_VAR
#define TASK_IDX_VAR taskIdx
#endif

    // === Group-Level Binary Search ===
    // 工作組的第一個線程執行二分查找，結果存入 shared memory
    uint groupStartGlobalId = gl_WorkGroupID.x * gl_WorkGroupSize.x;
    if (gl_LocalInvocationID.x == 0u) {
        s_taskIdx = binarySearchTask(groupStartGlobalId);
        s_taskStartOffset = uPrefixSum.prefixSum[s_taskIdx];
    }
    barrier();

    // === 跨界處理 ===
    // 大多數線程不會進入循環 (任務 pointCount >> workGroupSize)
    uint TASK_IDX_VAR = s_taskIdx;
    while (TASK_IDX_VAR < uPrefixSum.taskCount && GLOBAL_ID_VAR >= uPrefixSum.prefixSum[TASK_IDX_VAR + 1u]) {
        TASK_IDX_VAR++;
    }
    uint taskStartOffset = uPrefixSum.prefixSum[TASK_IDX_VAR];

    // 讀取任務數據
    AquiferGridTask task = uTasks.tasks[taskIdx];

    // 計算任務內的本地索引
    uint localIdx = globalId - taskStartOffset;

    // 計算網格坐標
    // gridPointCount = (maxGridY - minGridY + 1) * gridSizeX * gridSizeZ
    // 其中 gridSizeX = 3, gridSizeZ = 3 (覆蓋 chunk 及其鄰居)
    int gridSizeX = 3;
    int gridSizeZ = 3;
    int gridSizeY = task.maxGridY - task.minGridY + 1;

    int localY = int(localIdx) / (gridSizeX * gridSizeZ);
    int remainder = int(localIdx) % (gridSizeX * gridSizeZ);
    int localZ = remainder / gridSizeX;
    int localX = remainder % gridSizeX;

    // 從 ColumnInfo SSBO 獲取 currentChunkX/Z
    RegionSlotParams regionParams = uColumnInfo.columns[task.columnIdx].regionParams;
    int currentChunkX = regionParams.currentChunkX;
    int currentChunkZ = regionParams.currentChunkZ;

    // 計算實際網格索引
    // 原版 Aquifer.java 構造函數:
    //   minGridX = gridX(chunkPos.getMinBlockX() - 5) = gridX(chunkX * 16 - 5)
    //   maxGridX = gridX(chunkPos.getMaxBlockX() - 5) + 1 = gridX(chunkX * 16 + 15 - 5) + 1
    //   gridSizeX = maxGridX - minGridX + 1 = 3 (對於單個 chunk)
    int baseGridX = aquiferGridX(currentChunkX * 16);
    int baseGridZ = aquiferGridZ(currentChunkZ * 16);

    int gridX = baseGridX + localX;
    int gridY = task.minGridY + localY;
    int gridZ = baseGridZ + localZ;

    // 生成水體中心點
    ivec3 center = getAquiferCenter(gridX, gridY, gridZ);

    // ========================================================================
    // 計算 skipSamplingAboveY 並寫入 Region Pool (供 Phase 3 per-block 使用)
    // 注意: 不在此處使用 skipY 跳過 computeFluid()。
    // 原版 Java Aquifer.java 中，skipSamplingAboveY 僅在 computeSubstance()
    // (per-block 級別) 使用，而 getAquiferStatus() → computeFluid()
    // (per-grid-point 級別) 始終執行完整計算 (見 Aquifer.java L412-414)。
    // 之前的 GPU 實現錯誤地在 grid-point 級別跳過了 computeFluid()，
    // 導致相鄰 chunk 的重疊 grid point 因使用不同的 skipY 閾值
    // 而產生不同的 FluidStatus，造成區塊邊界水量不一致。
    // ========================================================================
    getOrComputeSkipSamplingAboveY(currentChunkX, currentChunkZ, regionParams);
    FluidStatus status = computeFluid(center.x, center.y, center.z, regionParams);

    // 寫入輸出
    uint outputIdx = task.gridOutputOffset + localIdx;
    uOutput.gridPoints[outputIdx].centerX = center.x;
    uOutput.gridPoints[outputIdx].centerY = center.y;
    uOutput.gridPoints[outputIdx].centerZ = center.z;
    uOutput.gridPoints[outputIdx].fluidLevel = status.fluidLevel;
    uOutput.gridPoints[outputIdx].fluidType = status.fluidType;
    uOutput.gridPoints[outputIdx].gridX = gridX;
    uOutput.gridPoints[outputIdx].gridY = gridY;
    uOutput.gridPoints[outputIdx].gridZ = gridZ;
}
