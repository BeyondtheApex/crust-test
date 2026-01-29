/**
 * @file region_cache2d_glsl.h
 * @brief Region Cache2D GPU 访问的 GLSL 代码生成
 *
 * =============================================================================
 * 功能
 * =============================================================================
 *
 * 为 Phase 3 Block Generation 提供:
 * - 邻居 Chunk 的 Cache2D 数据查询
 * - 邻居 Chunk 的表面高度查询 (4×4 QuartPos)
 *
 * =============================================================================
 * Region 布局 (每 Slot)
 * =============================================================================
 *
 * Region = 4×4 Chunks, Slot 内存布局:
 *
 * ┌─────────────────────────────────────────────────────────────────────────┐
 * │ Chunk[0,0] Cache2D │ Chunk[1,0] │ Chunk[2,0] │ ... │ Chunk[3,3] │ Surface │
 * │  (7+N)×25 floats   │            │            │     │            │ 256×int16│
 * └─────────────────────────────────────────────────────────────────────────┘
 *
 * 索引计算:
 *   chunkOffset = (localZ * 4 + localX) * FLOATS_PER_CHUNK
 *   noiseOffset = noiseType * 25 + pz * 5 + px
 *   totalCache2DFloats = 16 * (7+N) * 25
 *   surfaceHeightOffset = totalCache2DFloats * 4 + chunkIdx * 16 + qz * 4 + qx
 *
 * =============================================================================
 */

#pragma once

#include <string>
#include <sstream>
#include <cstdint>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Region 常量 (与 Cache2DGrid 保持一致)
    // ============================================================================

    constexpr uint32_t GLSL_REGION_SIZE = 4;
    constexpr uint32_t GLSL_CHUNKS_PER_REGION = 16;
    constexpr uint32_t GLSL_STANDARD_NOISE_COUNT = 7;                                               ///< 标准噪声 (0-6)
    constexpr uint32_t GLSL_LARGE_NOISE_COUNT = 4;                                                  ///< Large Biomes 噪声 (7-10)
    constexpr uint32_t GLSL_TOTAL_NOISE_COUNT = GLSL_STANDARD_NOISE_COUNT + GLSL_LARGE_NOISE_COUNT; // 11
    constexpr uint32_t GLSL_POINTS_PER_NOISE = 25;
    constexpr uint32_t GLSL_SURFACE_HEIGHTS_PER_CHUNK = 16; // 4×4 QuartPos
    constexpr uint32_t GLSL_SKIP_SAMPLING_Y_PER_CHUNK = 1;  // 每 Chunk 一个 skipSamplingAboveY

    // ============================================================================
    // Region 配置
    // ============================================================================

    struct RegionCache2DConfig
    {
      /// 自定义噪声数量 (除标准 11 个之外)
      uint32_t customNoiseCount = 0;

      /// Region Pool SSBO binding
      uint32_t regionPoolBinding = 6;

      /// 计算每 Chunk 的 Cache2D float 数量 (标准 11 + 自定义)
      uint32_t floatsPerChunk() const
      {
        return (GLSL_TOTAL_NOISE_COUNT + customNoiseCount) * GLSL_POINTS_PER_NOISE;
      }

      /// 计算每 Region 的 Cache2D float 数量
      uint32_t floatsPerRegion() const
      {
        return GLSL_CHUNKS_PER_REGION * floatsPerChunk();
      }

      /// 计算 Slot 大小 (bytes)
      size_t slotSizeBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = GLSL_CHUNKS_PER_REGION * GLSL_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        size_t skipSamplingYBytes = GLSL_CHUNKS_PER_REGION * GLSL_SKIP_SAMPLING_Y_PER_CHUNK * sizeof(int32_t);
        // 对齐到 4 bytes
        return ((cache2dBytes + surfaceBytes + skipSamplingYBytes + 3) / 4) * 4;
      }

      /// 计算 skipSamplingAboveY 在 Slot 内的偏移 (bytes)
      size_t skipSamplingYOffsetBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = GLSL_CHUNKS_PER_REGION * GLSL_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        // 对齐到 4 bytes (因为 skipSamplingAboveY 是 int32_t)
        return ((cache2dBytes + surfaceBytes + 3) / 4) * 4;
      }
    };

    // ============================================================================
    // GLSL 常量生成
    // ============================================================================

    /**
     * @brief 生成 Region 访问所需的 GLSL 常量
     */
    inline std::string getRegionConstantsGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D 常量\n";
      ss << "// ============================================================================\n\n";

      ss << "const uint REGION_SIZE = " << GLSL_REGION_SIZE << "u;\n";
      ss << "const uint CHUNKS_PER_REGION = " << GLSL_CHUNKS_PER_REGION << "u;\n";
      ss << "const uint REGION_STANDARD_NOISE_COUNT = " << GLSL_STANDARD_NOISE_COUNT << "u;  // 标准噪声 (0-6)\n";
      ss << "const uint REGION_LARGE_NOISE_COUNT = " << GLSL_LARGE_NOISE_COUNT << "u;  // Large Biomes (7-10)\n";
      ss << "const uint REGION_BUILTIN_NOISE_COUNT = " << GLSL_TOTAL_NOISE_COUNT << "u;  // 总内置噪声数\n";
      ss << "const uint REGION_CUSTOM_NOISE_COUNT = " << config.customNoiseCount << "u;\n";
      ss << "const uint REGION_TOTAL_NOISE_COUNT = " << (GLSL_TOTAL_NOISE_COUNT + config.customNoiseCount) << "u;\n";
      ss << "const uint REGION_POINTS_PER_NOISE = " << GLSL_POINTS_PER_NOISE << "u;\n";
      ss << "const uint REGION_FLOATS_PER_CHUNK = " << config.floatsPerChunk() << "u;\n";
      ss << "const uint REGION_FLOATS_PER_REGION = " << config.floatsPerRegion() << "u;\n";
      ss << "const uint REGION_SURFACE_HEIGHTS_PER_CHUNK = " << GLSL_SURFACE_HEIGHTS_PER_CHUNK << "u;\n";
      ss << "const uint REGION_SKIP_SAMPLING_Y_PER_CHUNK = " << GLSL_SKIP_SAMPLING_Y_PER_CHUNK << "u;\n";
      ss << "const int SKIP_SAMPLING_Y_UNCOMPUTED = " << INT32_MIN << ";  // INT32_MIN 表示未计算\n";
      ss << "\n";
      ss << "// 噪声类型索引\n";
      ss << "const uint NOISE_IDX_TEMPERATURE = 0u;\n";
      ss << "const uint NOISE_IDX_HUMIDITY = 1u;\n";
      ss << "const uint NOISE_IDX_CONTINENTALNESS = 2u;\n";
      ss << "const uint NOISE_IDX_EROSION = 3u;\n";
      ss << "const uint NOISE_IDX_RIDGES = 4u;\n";
      ss << "const uint NOISE_IDX_SHIFT_X = 5u;\n";
      ss << "const uint NOISE_IDX_SHIFT_Z = 6u;\n";
      ss << "const uint NOISE_IDX_TEMPERATURE_LARGE = 7u;\n";
      ss << "const uint NOISE_IDX_HUMIDITY_LARGE = 8u;\n";
      ss << "const uint NOISE_IDX_CONTINENTALNESS_LARGE = 9u;\n";
      ss << "const uint NOISE_IDX_EROSION_LARGE = 10u;\n\n";

      return ss.str();
    }

    // ============================================================================
    // GLSL SSBO 布局
    // ============================================================================

    /**
     * @brief 生成 Region Pool SSBO 布局
     * 注意: 使用 coherent 限定符支持跨 workgroup 的原子操作
     */
    inline std::string getRegionSSBOLayoutGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      // 计算偏移量
      uint32_t skipSamplingYOffsetUints = static_cast<uint32_t>(config.skipSamplingYOffsetBytes() / sizeof(uint32_t));

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D Pool SSBO\n";
      ss << "// ============================================================================\n\n";

      ss << "// skipSamplingAboveY 在 slot 内的偏移 (以 uint 为单位)\n";
      ss << "const uint REGION_SKIP_SAMPLING_Y_OFFSET_UINTS = " << skipSamplingYOffsetUints << "u;\n\n";

      // 使用 coherent 限定符支持跨 workgroup 的原子操作
      ss << "layout(set = 0, binding = " << config.regionPoolBinding << ") coherent buffer RegionCache2DPool {\n";
      ss << "    // 布局: [slotIdx][chunkIdx][noiseType][pointIdx] + surfaceHeights + skipSamplingAboveY\n";
      ss << "    // slotOffset = slotIdx * SLOT_SIZE_UINTS\n";
      ss << "    // cache2dOffset = slotOffset + chunkIdx * REGION_FLOATS_PER_CHUNK\n";
      ss << "    // surfaceOffset = slotOffset + REGION_FLOATS_PER_REGION (as int16 array)\n";
      ss << "    // skipSamplingYOffset = slotOffset + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS\n";
      ss << "    uint data[];  // 混合 float, int16 和 int32 数据\n";
      ss << "} uRegionPool;\n\n";

      return ss.str();
    }

    // ============================================================================
    // GLSL UBO 结构 (Section 参数携带 Region Slots)
    // ============================================================================

    /**
     * @brief 生成 Section 参数的 GLSL 结构
     *
     * 设计说明:
     * - SectionRegionParams 包含完整的 Region 访问参数
     * - 同一 Chunk Column 的所有 Sections 共享相同的 Region 字段
     * - C++ 端填充 UBO 时，为每个 Section 复制 Chunk 级别的 Region 数据
     * - 这样 Shader 访问简单，不需要额外的间接寻址
     */
    inline std::string getRegionSectionUBOGLSL()
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Section 参数 (包含复制的 Chunk 级别 Region 数据)\n";
      ss << "// 同一 Chunk Column 的所有 Sections 共享相同的 Region 字段值\n";
      ss << "// ============================================================================\n\n";

      ss << "struct SectionRegionParams {\n";
      ss << "    // Section 世界坐标 (16 bytes)\n";
      ss << "    int sectionWorldX;      // Section 世界坐标 (方块)\n";
      ss << "    int sectionWorldY;\n";
      ss << "    int sectionWorldZ;\n";
      ss << "    int taskType;           // SectionTaskType 枚举值\n";
      ss << "    \n";
      ss << "    // 世界参数 (16 bytes)\n";
      ss << "    int seaLevel;           // 海平面高度\n";
      ss << "    int minWorldY;          // 世界最小 Y\n";
      ss << "    int maxWorldY;          // 世界最大 Y\n";
      ss << "    int coarseSurfaceY;     // 粗粒度表面 Y (从 VE 获取, Chunk 共享)\n";
      ss << "    \n";
      ss << "    // Chunk 坐标 (同一 Column 的所有 Sections 相同) (16 bytes)\n";
      ss << "    int currentChunkX;      // 当前 Chunk X 坐标\n";
      ss << "    int currentChunkZ;      // 当前 Chunk Z 坐标\n";
      ss << "    uint sectionIndex;      // 批处理中的 Section 索引\n";
      ss << "    uint columnSlotIdx;     // Column 在批次中的槽位索引 (用於 Interp Cache 讀取)\n";
      ss << "    \n";
      ss << "    // Region Pool 访问参数 (同一 Column 的所有 Sections 相同)\n";
      ss << "    // 使用 ivec4 避免 std140 数组对齐问题 (每个 int 被填充到 16 bytes)\n";
      ss << "    ivec4 regionSlots;      // 4 个 Slot 索引 (.x/.y/.z/.w), -1 表示无效\n";
      ss << "    ivec4 regionBaseChunks0; // Region 0,1 基准 Chunk: (.xy)=Region0, (.zw)=Region1\n";
      ss << "    ivec4 regionBaseChunks1; // Region 2,3 基准 Chunk: (.xy)=Region2, (.zw)=Region3\n";
      ss << "};\n\n";

      ss << "// UBO 布局 (96 bytes per SectionRegionParams)\n";
      ss << "layout(set = 0, binding = 0) uniform SectionParams {\n";
      ss << "    SectionRegionParams params[64];  // 最多 64 Sections/batch\n";
      ss << "} uSectionParams;\n\n";

      return ss.str();
    }

    // ============================================================================
    // GLSL 访问函数
    // ============================================================================

    /**
     * @brief 生成 Region 访问辅助函数
     */
    inline std::string getRegionAccessFunctionsGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      // 计算 slot 大小 (以 uint 为单位)
      uint32_t slotSizeUints = static_cast<uint32_t>(config.slotSizeBytes() / sizeof(uint32_t));

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D 访问函数\n";
      ss << "// ============================================================================\n\n";

      ss << "const uint REGION_SLOT_SIZE_UINTS = " << slotSizeUints << "u;\n\n";

      // floorDiv / floorMod
      ss << "// 向下取整除法 (正确处理负数)\n";
      ss << "int floorDivInt(int a, int b) {\n";
      ss << "    return (a >= 0) ? (a / b) : ((a - b + 1) / b);\n";
      ss << "}\n\n";

      ss << "// 向下取整取模 (结果始终非负)\n";
      ss << "int floorModInt(int a, int b) {\n";
      ss << "    return ((a % b) + b) % b;\n";
      ss << "}\n\n";

      // 輔助函數: 從 ivec4 按索引讀取
      ss << "// 輔助函數: 從 ivec4 按索引讀取 (避免動態索引問題)\n";
      ss << "int ivec4Get(ivec4 v, int idx) {\n";
      ss << "    if (idx == 0) return v.x;\n";
      ss << "    if (idx == 1) return v.y;\n";
      ss << "    if (idx == 2) return v.z;\n";
      ss << "    return v.w;\n";
      ss << "}\n\n";

      // 查找 Chunk 所属的 Region Slot
      ss << "// 查找 Chunk 所属的 Region Slot 索引 (在 UBO 的 regionSlots 中)\n";
      ss << "// 返回 -1 表示未找到\n";
      ss << "int findRegionSlotIndex(int chunkX, int chunkZ, SectionRegionParams p) {\n";
      ss << "    int regionX = floorDivInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int regionZ = floorDivInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    int baseChunkX = regionX * int(REGION_SIZE);\n";
      ss << "    int baseChunkZ = regionZ * int(REGION_SIZE);\n";
      ss << "    \n";
      ss << "    // 從 ivec4 regionSlots 讀取: .x=slot0, .y=slot1, .z=slot2, .w=slot3\n";
      ss << "    // 從 ivec4 regionBaseChunks0/1 讀取基準坐標:\n";
      ss << "    //   regionBaseChunks0.xy = Region0(baseX,baseZ), regionBaseChunks0.zw = Region1(baseX,baseZ)\n";
      ss << "    //   regionBaseChunks1.xy = Region2(baseX,baseZ), regionBaseChunks1.zw = Region3(baseX,baseZ)\n";
      ss << "    \n";
      ss << "    // Region 0\n";
      ss << "    if (p.regionSlots.x >= 0 &&\n";
      ss << "        p.regionBaseChunks0.x == baseChunkX &&\n";
      ss << "        p.regionBaseChunks0.y == baseChunkZ) {\n";
      ss << "        return 0;\n";
      ss << "    }\n";
      ss << "    // Region 1\n";
      ss << "    if (p.regionSlots.y >= 0 &&\n";
      ss << "        p.regionBaseChunks0.z == baseChunkX &&\n";
      ss << "        p.regionBaseChunks0.w == baseChunkZ) {\n";
      ss << "        return 1;\n";
      ss << "    }\n";
      ss << "    // Region 2\n";
      ss << "    if (p.regionSlots.z >= 0 &&\n";
      ss << "        p.regionBaseChunks1.x == baseChunkX &&\n";
      ss << "        p.regionBaseChunks1.y == baseChunkZ) {\n";
      ss << "        return 2;\n";
      ss << "    }\n";
      ss << "    // Region 3\n";
      ss << "    if (p.regionSlots.w >= 0 &&\n";
      ss << "        p.regionBaseChunks1.z == baseChunkX &&\n";
      ss << "        p.regionBaseChunks1.w == baseChunkZ) {\n";
      ss << "        return 3;\n";
      ss << "    }\n";
      ss << "    return -1;\n";
      ss << "}\n\n";

      // 读取 Cache2D 噪声
      ss << "// 从 Region Pool 读取 Cache2D 噪声值\n";
      ss << "// chunkX, chunkZ: 绝对 Chunk 坐标\n";
      ss << "// noiseType: 噪声类型索引 (0-6 标准, 7-10 Large Biomes)\n";
      ss << "// px, pz: 5×5 网格内的采样点 (0-4)\n";
      ss << "float readRegionCache2D(int chunkX, int chunkZ, uint noiseType, uint px, uint pz, SectionRegionParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotIndex(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    int slotIdx = ivec4Get(p.regionSlots, slotArrayIdx);\n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    \n";
      ss << "    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * REGION_FLOATS_PER_CHUNK;\n";
      ss << "    uint noiseOffset = noiseType * REGION_POINTS_PER_NOISE + pz * 5u + px;\n";
      ss << "    uint globalOffset = uint(slotIdx) * REGION_SLOT_SIZE_UINTS + chunkOffset + noiseOffset;\n";
      ss << "    \n";
      ss << "    return uintBitsToFloat(uRegionPool.data[globalOffset]);\n";
      ss << "}\n\n";

      // 读取表面高度
      ss << "// 从 Region Pool 读取表面高度 (int16)\n";
      ss << "// chunkX, chunkZ: 绝对 Chunk 坐标\n";
      ss << "// qx, qz: QuartPos 索引 (0-3)\n";
      ss << "int readRegionSurfaceHeight(int chunkX, int chunkZ, uint qx, uint qz, SectionRegionParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotIndex(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 64;  // 默认海平面\n";
      ss << "    \n";
      ss << "    int slotIdx = ivec4Get(p.regionSlots, slotArrayIdx);\n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    \n";
      ss << "    // 表面高度在 Cache2D 数据之后，使用 int16 存储\n";
      ss << "    uint cache2dUints = REGION_FLOATS_PER_REGION;  // float 和 uint 大小相同\n";
      ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
      ss << "    uint quartIdx = qz * 4u + qx;\n";
      ss << "    uint surfaceIdx = chunkIdx * REGION_SURFACE_HEIGHTS_PER_CHUNK + quartIdx;\n";
      ss << "    \n";
      ss << "    // 每个 uint 包含 2 个 int16\n";
      ss << "    uint globalUintOffset = uint(slotIdx) * REGION_SLOT_SIZE_UINTS + cache2dUints + surfaceIdx / 2u;\n";
      ss << "    uint packed = uRegionPool.data[globalUintOffset];\n";
      ss << "    \n";
      ss << "    // 提取 int16 (低 16 位或高 16 位), 手动符号扩展\n";
      ss << "    uint raw16;\n";
      ss << "    if ((surfaceIdx & 1u) == 0u) {\n";
      ss << "        raw16 = packed & 0xFFFFu;\n";
      ss << "    } else {\n";
      ss << "        raw16 = packed >> 16u;\n";
      ss << "    }\n";
      ss << "    // 符号扩展: 如果 bit 15 为 1, 则为负数\n";
      ss << "    if ((raw16 & 0x8000u) != 0u) {\n";
      ss << "        return int(raw16 | 0xFFFF0000u);  // 负数: 高位填充 1\n";
      ss << "    } else {\n";
      ss << "        return int(raw16);  // 正数: 直接转换\n";
      ss << "    }\n";
      ss << "}\n\n";

      // Aquifer 专用的邻居表面高度查询
      ss << "// Aquifer 用: 根据相对偏移查询邻居 Chunk 的表面高度\n";
      ss << "// dx, dz: 相对于当前 Chunk 的偏移 (Aquifer 需要 dx∈[-3,+1], dz∈[-1,+1])\n";
      ss << "// qx, qz: QuartPos 索引\n";
      ss << "int getNeighborSurfaceHeight(int dx, int dz, uint qx, uint qz, SectionRegionParams p) {\n";
      ss << "    int targetChunkX = p.currentChunkX + dx;\n";
      ss << "    int targetChunkZ = p.currentChunkZ + dz;\n";
      ss << "    return readRegionSurfaceHeight(targetChunkX, targetChunkZ, qx, qz, p);\n";
      ss << "}\n\n";

      // Aquifer 专用的邻居 Cache2D 查询
      ss << "// Aquifer 用: 根据相对偏移查询邻居 Chunk 的 Cache2D 噪声\n";
      ss << "float getNeighborCache2D(int dx, int dz, uint noiseType, uint px, uint pz, SectionRegionParams p) {\n";
      ss << "    int targetChunkX = p.currentChunkX + dx;\n";
      ss << "    int targetChunkZ = p.currentChunkZ + dz;\n";
      ss << "    return readRegionCache2D(targetChunkX, targetChunkZ, noiseType, px, pz, p);\n";
      ss << "}\n\n";

      // ========================================================================
      // skipSamplingAboveY 读写函数
      // ========================================================================

      ss << "// ============================================================================\n";
      ss << "// skipSamplingAboveY 访问函数 (懒惰计算, 原子同步)\n";
      ss << "// ============================================================================\n\n";

      // 读取 skipSamplingAboveY (原子读取)
      ss << "// 原子读取 skipSamplingAboveY\n";
      ss << "int readSkipSamplingAboveY(int chunkX, int chunkZ, SectionRegionParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotIndex(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 64;  // 默认值\n";
      ss << "    \n";
      ss << "    int slotIdx = p.regionSlots[slotArrayIdx];\n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
      ss << "    \n";
      ss << "    uint globalOffset = uint(slotIdx) * REGION_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;\n";
      ss << "    return int(atomicOr(uRegionPool.data[globalOffset], 0u));\n";
      ss << "}\n\n";

      // 写入 skipSamplingAboveY (原子 CompareExchange)
      ss << "// 原子写入 skipSamplingAboveY (仅当当前值为 UNCOMPUTED 时写入)\n";
      ss << "// 返回实际存储的值 (可能是自己写入的，也可能是其他线程先写入的)\n";
      ss << "int writeSkipSamplingAboveYIfUncomputed(int chunkX, int chunkZ, int value, SectionRegionParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotIndex(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return value;\n";
      ss << "    \n";
      ss << "    int slotIdx = p.regionSlots[slotArrayIdx];\n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
      ss << "    \n";
      ss << "    uint globalOffset = uint(slotIdx) * REGION_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;\n";
      ss << "    \n";
      ss << "    // atomicCompSwap: 如果当前值 == UNCOMPUTED, 则写入 value, 返回旧值\n";
      ss << "    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));\n";
      ss << "    \n";
      ss << "    // 如果旧值是 UNCOMPUTED，说明我们成功写入了 value\n";
      ss << "    // 否则返回已存在的值\n";
      ss << "    if (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) {\n";
      ss << "        return value;\n";
      ss << "    } else {\n";
      ss << "        return int(oldVal);\n";
      ss << "    }\n";
      ss << "}\n\n";

      // 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel
      // Java 原版: noiseChunk.maxPreliminarySurfaceLevel(fromGridX(minGridX, 0), fromGridZ(minGridZ, 0), fromGridX(maxGridX, 9), fromGridZ(maxGridZ, 9))
      // 范围约为当前 Chunk 周围 ±1.5 个 Chunk
      ss << "// 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel\n";
      ss << "// Java 原版的范围是 Aquifer Grid 边界对应的 QuartPos 范围\n";
      ss << "// 对于单个 Chunk, 范围约为 [-1, +1] 个 Chunk 偏移的 QuartPos\n";
      ss << "int computeMaxPreliminarySurfaceLevelForAquifer(int chunkX, int chunkZ, SectionRegionParams p) {\n";
      ss << "    // Aquifer 网格边界计算 (与 Java Aquifer.java line 134-143 一致)\n";
      ss << "    // minGridX = floorDiv(chunkX*16 - 5, 16)\n";
      ss << "    // maxGridX = floorDiv(chunkX*16 + 15 - 5, 16) + 1 = floorDiv(chunkX*16 + 10, 16) + 1\n";
      ss << "    int minBlockX = chunkX * 16;\n";
      ss << "    int minBlockZ = chunkZ * 16;\n";
      ss << "    int minGridX = floorDivInt(minBlockX - 5, 16);\n";
      ss << "    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;\n";
      ss << "    int minGridZ = floorDivInt(minBlockZ - 5, 16);\n";
      ss << "    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;\n";
      ss << "    \n";
      ss << "    // 转换为方块坐标范围\n";
      ss << "    // fromGridX(gridX, offset) = gridX * 16 + offset\n";
      ss << "    int sampleMinX = minGridX * 16;        // fromGridX(minGridX, 0)\n";
      ss << "    int sampleMaxX = maxGridX * 16 + 9;    // fromGridX(maxGridX, 9)\n";
      ss << "    int sampleMinZ = minGridZ * 16;        // fromGridZ(minGridZ, 0)\n";
      ss << "    int sampleMaxZ = maxGridZ * 16 + 9;    // fromGridZ(maxGridZ, 9)\n";
      ss << "    \n";
      ss << "    // 遍历范围内的所有 QuartPos (步长 4 对应 QuartPos 间距)\n";
      ss << "    int maxSurface = -2147483648;  // INT_MIN\n";
      ss << "    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {\n";
      ss << "        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {\n";
      ss << "            // 将方块坐标转换为 Chunk + QuartPos\n";
      ss << "            int targetChunkX = floorDivInt(x, 16);\n";
      ss << "            int targetChunkZ = floorDivInt(z, 16);\n";
      ss << "            int localBlockX = ((x % 16) + 16) % 16;  // 0-15\n";
      ss << "            int localBlockZ = ((z % 16) + 16) % 16;  // 0-15\n";
      ss << "            uint qx = uint(localBlockX / 4);  // QuartPos index 0-3\n";
      ss << "            uint qz = uint(localBlockZ / 4);  // QuartPos index 0-3\n";
      ss << "            \n";
      ss << "            int surfaceY = readRegionSurfaceHeight(targetChunkX, targetChunkZ, qx, qz, p);\n";
      ss << "            maxSurface = max(maxSurface, surfaceY);\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "    return maxSurface;\n";
      ss << "}\n\n";

      // 计算 skipSamplingAboveY
      ss << "// 计算 skipSamplingAboveY 值\n";
      ss << "// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1\n";
      ss << "// 其中 adjustSurfaceLevel(y) = max(min(y, 64), seaLevel)\n";
      ss << "//      gridY(y) = floorDiv(y, 12)\n";
      ss << "//      fromGridY(gy, offset) = gy * 12 + offset\n";
      ss << "// 简化: ((floorDiv(max(min(maxSurface, 64), seaLevel) + 12, 12) + 1) * 12 + 11) - 1\n";
      ss << "//     = (floorDiv(adjustedSurface + 12, 12) + 1) * 12 + 10\n";
      ss << "int computeSkipSamplingAboveYValue(int maxSurface, int seaLevel) {\n";
      ss << "    // adjustSurfaceLevel: clamp to [seaLevel, 64]\n";
      ss << "    int adjustedSurface = max(min(maxSurface, 64), seaLevel);\n";
      ss << "    // gridY of (adjustedSurface + 12)\n";
      ss << "    int gridY = floorDivInt(adjustedSurface + 12, 12);\n";
      ss << "    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10\n";
      ss << "    return (gridY + 1) * 12 + 10;\n";
      ss << "}\n\n";

      // 获取或计算 skipSamplingAboveY (懒惰计算)
      ss << "// 获取或计算 skipSamplingAboveY (懒惰计算, 线程安全)\n";
      ss << "// 如果 Region Pool 中已有计算结果，直接返回\n";
      ss << "// 否则计算并原子写入，返回最终值\n";
      ss << "int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, SectionRegionParams p) {\n";
      ss << "    // 1. 尝试读取已计算的值\n";
      ss << "    int cached = readSkipSamplingAboveY(chunkX, chunkZ, p);\n";
      ss << "    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {\n";
      ss << "        return cached;\n";
      ss << "    }\n";
      ss << "    \n";
      ss << "    // 2. 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel\n";
      ss << "    int maxSurface = computeMaxPreliminarySurfaceLevelForAquifer(chunkX, chunkZ, p);\n";
      ss << "    \n";
      ss << "    // 3. 计算 skipSamplingAboveY\n";
      ss << "    int skipY = computeSkipSamplingAboveYValue(maxSurface, p.seaLevel);\n";
      ss << "    \n";
      ss << "    // 4. 原子写入 (如果其他线程已写入，返回其值)\n";
      ss << "    return writeSkipSamplingAboveYIfUncomputed(chunkX, chunkZ, skipY, p);\n";
      ss << "}\n\n";

      return ss.str();
    }

    // ============================================================================
    // 完整 GLSL 生成
    // ============================================================================

    /**
     * @brief 生成完整的 Region Cache2D 访问 GLSL 代码
     */
    inline std::string getFullRegionCache2DGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      ss << getRegionConstantsGLSL(config);
      ss << getRegionSSBOLayoutGLSL(config);
      ss << getRegionSectionUBOGLSL();
      ss << getRegionAccessFunctionsGLSL(config);

      return ss.str();
    }

  } // namespace gpu
} // namespace crust
