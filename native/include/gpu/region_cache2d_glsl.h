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
 * │  (7+N)×16 floats   │            │            │     │            │ 256×int16│
 * └─────────────────────────────────────────────────────────────────────────┘
 *
 * 索引计算:
 *   chunkOffset = (localZ * 4 + localX) * FLOATS_PER_CHUNK
 *   noiseOffset = noiseType * 16 + pz * 4 + px
 *   totalCache2DFloats = 16 * (7+N) * 16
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
    constexpr uint32_t GLSL_POINTS_PER_NOISE = 16;                                                  ///< 4×4 = 16 采样点/噪声
    constexpr uint32_t GLSL_SURFACE_HEIGHTS_PER_CHUNK = 16;                                         // 4×4 QuartPos
    constexpr uint32_t GLSL_SKIP_SAMPLING_Y_PER_CHUNK = 1;                                          // 每 Chunk 一个 skipSamplingAboveY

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
      // 添加 slot 大小和 skipSamplingY 偏移量常量 (访问函数需要)
      uint32_t slotSizeUints = static_cast<uint32_t>(config.slotSizeBytes() / sizeof(uint32_t));
      uint32_t skipSamplingYOffsetUints = static_cast<uint32_t>(config.skipSamplingYOffsetBytes() / sizeof(uint32_t));
      ss << "const uint CACHE2D_SLOT_SIZE_UINTS = " << slotSizeUints << "u;\n";
      ss << "const uint REGION_SKIP_SAMPLING_Y_OFFSET_UINTS = " << skipSamplingYOffsetUints << "u;\n";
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
    // 通用 Region Slot 参数结构 (Phase 1/2/3 共用)
    // ============================================================================

    /**
     * @brief 生成通用的 RegionSlotParams 结构 (与 FlatTaskStructures.h 一致)
     *
     * 这个结构包含访问 Region Cache2D 所需的所有参数：
     * - currentChunkX/Z: 当前 Chunk 坐标
     * - zOffsetBase: Z 方向偏移基准 (-1 或 0)，用于动态选择 Region 行
     * - regionSlots: 6 个 Region Slot 索引 (3×2 动态布局) + 2 padding
     * - regionBaseChunks: 6 个 Region 的基准 Chunk 坐标 + padding
     *
     * 3×2 Region 动态布局 (基于 zOffsetBase):
     *
     * 当 zOffsetBase = -1 (localZ < 2):
     *   [0] [1] [2]    (rX-1,rZ-1) (rX,rZ-1) (rX+1,rZ-1)
     *   [3] [4] [5]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)    ← 当前 Region 在 [4]
     *
     * 当 zOffsetBase = 0 (localZ >= 2):
     *   [0] [1] [2]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)    ← 当前 Region 在 [1]
     *   [3] [4] [5]    (rX-1,rZ+1) (rX,rZ+1) (rX+1,rZ+1)
     *
     * Phase 1/2/3 需要右下 2×2: 索引 [1,2,4,5] (当 zOffsetBase=0) 或 [4,5] + 下一行
     * Phase 2.5 的 13 个采样点都在 3×2 动态范围内
     *
     * C++ 布局 (112 bytes):
     * - ivec4: currentChunkX, currentChunkZ, zOffsetBase, _pad0 (16 bytes)
     * - ivec4[2]: regionSlots[8] (32 bytes) - 只用前 6 个
     * - ivec4[4]: regionBaseChunks[16] (64 bytes) - 只用前 12 个
     */
    inline std::string getRegionSlotParamsStructGLSL()
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// 通用 RegionSlotParams 结构 (所有 Phase 共用, 6 Slot 版本)\n";
      ss << "// 与 C++ FlatTaskStructures.h::RegionSlotParams 一致 (112 bytes)\n";
      ss << "// ============================================================================\n\n";

      ss << "struct RegionSlotParams {\n";
      ss << "    int currentChunkX;        // 当前 Chunk X 坐标\n";
      ss << "    int currentChunkZ;        // 当前 Chunk Z 坐标\n";
      ss << "    int zOffsetBase;          // Z 方向偏移基准 (-1 或 0)\n";
      ss << "    int _pad0;                // padding\n";
      ss << "    ivec4 regionSlots0;       // Slot 0-3: 第一行 + 第二行第一个\n";
      ss << "    ivec4 regionSlots1;       // Slot 4-7: 第二行剩余 + padding\n";
      ss << "    ivec4 regionBaseChunks0;  // Region 0,1 基准 Chunk: .xy=R0(X,Z), .zw=R1(X,Z)\n";
      ss << "    ivec4 regionBaseChunks1;  // Region 2,3 基准 Chunk: .xy=R2(X,Z), .zw=R3(X,Z)\n";
      ss << "    ivec4 regionBaseChunks2;  // Region 4,5 基准 Chunk: .xy=R4(X,Z), .zw=R5(X,Z)\n";
      ss << "    ivec4 regionBaseChunks3;  // padding\n";
      ss << "};\n\n";

      return ss.str();
    }

    // 保持向后兼容的别名
    inline std::string getRegionAccessParamsStructGLSL()
    {
      return getRegionSlotParamsStructGLSL();
    }

    /**
     * @brief 生成通用的 Region Cache2D 访问函数 (使用 RegionSlotParams)
     * @param config Region 配置
     * @param includeSkipSamplingY 是否包含 skipSamplingAboveY 相关函数 (需要可写 buffer)
     */
    inline std::string getRegionAccessFunctionsWithParamsGLSL(const RegionCache2DConfig &config, bool includeSkipSamplingY = true)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D 通用访问函数 (基于 RegionSlotParams)\n";
      ss << "// ============================================================================\n\n";

      // 注意: CACHE2D_SLOT_SIZE_UINTS 和 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS
      // 已在 getRegionConstantsGLSL() 中定义，这里只定义额外的常量
      ss << "const uint CACHE2D_FLOATS_PER_CHUNK = " << config.floatsPerChunk() << "u;\n";
      ss << "const uint CACHE2D_POINTS_PER_NOISE = " << GLSL_POINTS_PER_NOISE << "u;\n\n";

      // 注意: floorDivInt / floorModInt 現在由調用方（如 generateAquiferGridShader）
      // 通過 glsl::getMathUtilsGLSL() 提供，這裡不再定義

      // ivec4 動態索引讀取輔助函數
      ss << "int ivec4GetRP(ivec4 v, int idx) {\n";
      ss << "    if (idx == 0) return v.x;\n";
      ss << "    if (idx == 1) return v.y;\n";
      ss << "    if (idx == 2) return v.z;\n";
      ss << "    return v.w;\n";
      ss << "}\n\n";

      // ivec4 读取辅助 (支持 2 个 ivec4, 6 个有效 slot)
      ss << "int getRegionSlot(RegionSlotParams p, int idx) {\n";
      ss << "    if (idx < 4)  return ivec4GetRP(p.regionSlots0, idx);\n";
      ss << "    if (idx < 8)  return ivec4GetRP(p.regionSlots1, idx - 4);\n";
      ss << "    return -1;\n";
      ss << "}\n\n";

      ss << "ivec2 getRegionBaseChunk(RegionSlotParams p, int idx) {\n";
      ss << "    // 每个 ivec4 存储 2 个 Region 的坐标 (共 6 个有效)\n";
      ss << "    if (idx == 0) return p.regionBaseChunks0.xy;\n";
      ss << "    if (idx == 1) return p.regionBaseChunks0.zw;\n";
      ss << "    if (idx == 2) return p.regionBaseChunks1.xy;\n";
      ss << "    if (idx == 3) return p.regionBaseChunks1.zw;\n";
      ss << "    if (idx == 4) return p.regionBaseChunks2.xy;\n";
      ss << "    if (idx == 5) return p.regionBaseChunks2.zw;\n";
      ss << "    return ivec2(0, 0);\n";
      ss << "}\n\n";

      // 查找 Region Slot (支持 6 个 Slot)
      ss << "// 查找目标 Chunk 所属的 Region Slot 数组索引 (0-5)\n";
      ss << "// 返回 -1 表示未找到\n";
      ss << "int findRegionSlotArrayIdx(int chunkX, int chunkZ, RegionSlotParams p) {\n";
      ss << "    int regionX = floorDivInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int regionZ = floorDivInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    int baseChunkX = regionX * int(REGION_SIZE);\n";
      ss << "    int baseChunkZ = regionZ * int(REGION_SIZE);\n";
      ss << "    \n";
      ss << "    // 遍历 6 个 Slot 查找匹配的 Region\n";
      ss << "    for (int i = 0; i < 6; i++) {\n";
      ss << "        int slot = getRegionSlot(p, i);\n";
      ss << "        if (slot >= 0) {\n";
      ss << "            ivec2 base = getRegionBaseChunk(p, i);\n";
      ss << "            if (base.x == baseChunkX && base.y == baseChunkZ) return i;\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "    return -1;\n";
      ss << "}\n\n";

      // 根据采样网格坐标读取 Cache2D (核心函数)
      ss << "// 根据采样网格坐标 (0-4) 读取 Cache2D 噪声值\n";
      ss << "// gridX, gridZ: 采样网格坐标 (0-4), 当 =4 时读取相邻 Chunk 的 point 0\n";
      ss << "// noiseType: 噪声类型索引 (0-10 内置, 11+ 自定义)\n";
      ss << "// p: RegionSlotParams 参数\n";
      ss << "float readCache2DByGrid(uint gridX, uint gridZ, uint noiseType, RegionSlotParams p) {\n";
      ss << "    // 计算目标 Chunk 坐标 (gridX/Z=4 时需要相邻 Chunk)\n";
      ss << "    int targetChunkX = p.currentChunkX + int(gridX / 4u);\n";
      ss << "    int targetChunkZ = p.currentChunkZ + int(gridZ / 4u);\n";
      ss << "    uint px = gridX & 3u;  // 4×4 网格内坐标 (0-3)\n";
      ss << "    uint pz = gridZ & 3u;\n";
      ss << "    \n";
      ss << "    // 查找 Region Slot\n";
      ss << "    int slotArrayIdx = findRegionSlotArrayIdx(targetChunkX, targetChunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
      ss << "    if (slotIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    // 计算 Chunk 在 Region 内的位置\n";
      ss << "    int localX = floorModInt(targetChunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(targetChunkZ, int(REGION_SIZE));\n";
      ss << "    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * CACHE2D_FLOATS_PER_CHUNK;\n";
      ss << "    \n";
      ss << "    // 计算最终偏移并读取\n";
      ss << "    uint pointIdx = pz * 4u + px;\n";
      ss << "    uint offset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + chunkOffset + noiseType * CACHE2D_POINTS_PER_NOISE + pointIdx;\n";
      ss << "    return uintBitsToFloat(uRegionPool.data[offset]);\n";
      ss << "}\n\n";

      // 便捷函数: 从 quart 坐标读取 (用于 Climate 参数)
      ss << "// 便捷函数: 从 quart 坐标读取 Cache2D (用于 Climate 参数)\n";
      ss << "// quartX, quartZ: quart 坐标 (0-4), 每 quart = 4 blocks\n";
      ss << "float readCache2DByQuart(uint quartX, uint quartZ, uint noiseType, RegionSlotParams p) {\n";
      ss << "    return readCache2DByGrid(quartX, quartZ, noiseType, p);\n";
      ss << "}\n\n";

      // 便捷函数: 从绝对 Chunk 坐标读取
      ss << "// 便捷函数: 从绝对 Chunk 坐标读取 Cache2D\n";
      ss << "float readCache2DByChunk(int chunkX, int chunkZ, uint noiseType, uint px, uint pz, RegionSlotParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
      ss << "    if (slotIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * CACHE2D_FLOATS_PER_CHUNK;\n";
      ss << "    uint pointIdx = pz * 4u + px;\n";
      ss << "    uint offset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + chunkOffset + noiseType * CACHE2D_POINTS_PER_NOISE + pointIdx;\n";
      ss << "    return uintBitsToFloat(uRegionPool.data[offset]);\n";
      ss << "}\n\n";

      // ========================================================================
      // skipSamplingAboveY 读写函数 (使用 RegionSlotParams)
      // 只在 includeSkipSamplingY=true 时生成 (需要可写 buffer 支持原子操作)
      // ========================================================================
      if (includeSkipSamplingY)
      {
        ss << "// ============================================================================\n";
        ss << "// skipSamplingAboveY 访问函数 (使用 RegionSlotParams)\n";
        ss << "// ============================================================================\n\n";

        // 读取表面高度 (使用 RegionSlotParams)
        ss << "// 从 Region Pool 读取表面高度 (VE 使用偏移编码: value + 32768)\n";
        ss << "int readRegionSurfaceHeightWithParams(int chunkX, int chunkZ, uint qx, uint qz, RegionSlotParams p) {\n";
        ss << "    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);\n";
        ss << "    if (slotArrayIdx < 0) return 64;  // 默认海平面\n";
        ss << "    \n";
        ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
        ss << "    if (slotIdx < 0) return 64;\n";
        ss << "    \n";
        ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
        ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
        ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
        ss << "    uint quartIdx = qz * 4u + qx;\n";
        ss << "    uint surfaceIdx = chunkIdx * 16u + quartIdx;\n"; // 16 = 4x4 QuartPos per chunk
        ss << "    \n";
        ss << "    uint globalUintOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + CACHE2D_FLOATS_PER_CHUNK * 16u + surfaceIdx / 2u;\n";
        ss << "    uint packed = floatBitsToUint(uRegionPool.data[globalUintOffset]);\n";
        ss << "    \n";
        ss << "    uint raw16 = ((surfaceIdx & 1u) == 0u) ? (packed & 0xFFFFu) : (packed >> 16u);\n";
        ss << "    // VE 写入时加了 32768 偏移，读取时需要减去\n";
        ss << "    return int(raw16) - 32768;\n";
        ss << "}\n\n";

        // 读取 skipSamplingAboveY (使用 RegionSlotParams)
        ss << "// 原子读取 skipSamplingAboveY (使用 RegionSlotParams)\n";
        ss << "int readSkipSamplingAboveYWithParams(int chunkX, int chunkZ, RegionSlotParams p) {\n";
        ss << "    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);\n";
        ss << "    if (slotArrayIdx < 0) return 64;  // 默认值\n";
        ss << "    \n";
        ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
        ss << "    if (slotIdx < 0) return 64;\n";
        ss << "    \n";
        ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
        ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
        ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
        ss << "    \n";
        ss << "    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;\n";
        ss << "    return int(atomicOr(uRegionPool.data[globalOffset], 0u));\n";
        ss << "}\n\n";

        // 写入 skipSamplingAboveY (使用 RegionSlotParams)
        ss << "// 原子写入 skipSamplingAboveY (使用 RegionSlotParams)\n";
        ss << "int writeSkipSamplingAboveYIfUncomputedWithParams(int chunkX, int chunkZ, int value, RegionSlotParams p) {\n";
        ss << "    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);\n";
        ss << "    if (slotArrayIdx < 0) return value;\n";
        ss << "    \n";
        ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
        ss << "    if (slotIdx < 0) return value;\n";
        ss << "    \n";
        ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
        ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
        ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
        ss << "    \n";
        ss << "    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;\n";
        ss << "    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));\n";
        ss << "    return (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) ? value : int(oldVal);\n";
        ss << "}\n\n";

        // 计算 maxPreliminarySurfaceLevel (使用 RegionSlotParams)
        ss << "// 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel (使用 RegionSlotParams)\n";
        ss << "int computeMaxPreliminarySurfaceLevelForAquiferWithParams(int chunkX, int chunkZ, RegionSlotParams p) {\n";
        ss << "    int minBlockX = chunkX * 16;\n";
        ss << "    int minBlockZ = chunkZ * 16;\n";
        ss << "    int minGridX = floorDivInt(minBlockX - 5, 16);\n";
        ss << "    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;\n";
        ss << "    int minGridZ = floorDivInt(minBlockZ - 5, 16);\n";
        ss << "    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;\n";
        ss << "    \n";
        ss << "    int sampleMinX = minGridX * 16;\n";
        ss << "    int sampleMaxX = maxGridX * 16 + 9;\n";
        ss << "    int sampleMinZ = minGridZ * 16;\n";
        ss << "    int sampleMaxZ = maxGridZ * 16 + 9;\n";
        ss << "    \n";
        ss << "    int maxSurface = -2147483648;\n";
        ss << "    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {\n";
        ss << "        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {\n";
        ss << "            int targetChunkX = floorDivInt(x, 16);\n";
        ss << "            int targetChunkZ = floorDivInt(z, 16);\n";
        ss << "            int localBlockX = ((x % 16) + 16) % 16;\n";
        ss << "            int localBlockZ = ((z % 16) + 16) % 16;\n";
        ss << "            uint qx = uint(localBlockX / 4);\n";
        ss << "            uint qz = uint(localBlockZ / 4);\n";
        ss << "            int surfaceY = readRegionSurfaceHeightWithParams(targetChunkX, targetChunkZ, qx, qz, p);\n";
        ss << "            maxSurface = max(maxSurface, surfaceY);\n";
        ss << "        }\n";
        ss << "    }\n";
        ss << "    return maxSurface;\n";
        ss << "}\n\n";

        // 计算 skipSamplingAboveY 值
        ss << "// 计算 skipSamplingAboveY 值\n";
        ss << "// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1\n";
        ss << "// 原版 Java Aquifer.java: adjustSurfaceLevel(level) = level + 8 (无 clamp)\n";
        ss << "//      gridY(y) = floorDiv(y, 12)\n";
        ss << "//      fromGridY(gy, offset) = gy * 12 + offset\n";
        ss << "// 简化: (floorDiv(maxSurface + 8 + 12, 12) + 1) * 12 + 10\n";
        ss << "int computeSkipSamplingAboveYValue(int maxSurface) {\n";
        ss << "    // adjustSurfaceLevel: 只是 +8 (原版 Java)\n";
        ss << "    int adjustedSurface = maxSurface + 8;\n";
        ss << "    // gridY of (adjustedSurface + 12)\n";
        ss << "    int gridY = floorDivInt(adjustedSurface + 12, 12);\n";
        ss << "    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10\n";
        ss << "    return (gridY + 1) * 12 + 10;\n";
        ss << "}\n\n";

        // 获取或计算 skipSamplingAboveY (懒惰计算) - 使用 RegionSlotParams
        ss << "// 获取或计算 skipSamplingAboveY (懒惰计算, 线程安全)\n";
        ss << "// 使用统一的 RegionSlotParams 结构\n";
        ss << "int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {\n";
        ss << "    // 1. 尝试读取已计算的值\n";
        ss << "    int cached = readSkipSamplingAboveYWithParams(chunkX, chunkZ, p);\n";
        ss << "    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {\n";
        ss << "        return cached;\n";
        ss << "    }\n";
        ss << "    \n";
        ss << "    // 2. 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel\n";
        ss << "    int maxSurface = computeMaxPreliminarySurfaceLevelForAquiferWithParams(chunkX, chunkZ, p);\n";
        ss << "    \n";
        ss << "    // 3. 计算 skipSamplingAboveY (不需要 seaLevel)\n";
        ss << "    int skipY = computeSkipSamplingAboveYValue(maxSurface);\n";
        ss << "    \n";
        ss << "    // 4. 原子写入 (如果其他线程已写入，返回其值)\n";
        ss << "    return writeSkipSamplingAboveYIfUncomputedWithParams(chunkX, chunkZ, skipY, p);\n";
        ss << "}\n\n";
      } // end if (includeSkipSamplingY)

      return ss.str();
      ;
    }

    // ============================================================================
    // GLSL SSBO 布局
    // ============================================================================

    /**
     * @brief 生成 Region Pool SSBO 布局 (可读写版本)
     * 使用 coherent 限定符支持跨 workgroup 的原子操作
     * 适用于: Aquifer Grid, Phase 2.5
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

    /**
     * @brief 生成 Region Pool SSBO 布局 (只读版本)
     * 使用 readonly buffer，不支持原子操作
     * 适用于: Phase 3 Block Generation (只读取已计算的 skipSamplingAboveY)
     * 注意: 常量由 getRegionConstantsGLSL() 定义，这里只定义 buffer
     */
    inline std::string getRegionSSBOLayoutReadonlyGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D Pool SSBO (只读)\n";
      ss << "// ============================================================================\n\n";

      // 使用 readonly buffer，适用于 Phase 3
      ss << "layout(set = 0, binding = " << config.regionPoolBinding << ") readonly buffer RegionCache2DPool {\n";
      ss << "    // 布局: [slotIdx][chunkIdx][noiseType][pointIdx] + surfaceHeights + skipSamplingAboveY\n";
      ss << "    uint data[];  // 混合 float, int16 和 int32 数据\n";
      ss << "} uRegionPool;\n\n";

      return ss.str();
    }

    /**
     * @brief 生成只读版本的 skipSamplingAboveY 读取函数
     * 不使用原子操作，假设值已被其他阶段计算好
     * 适用于: Phase 3 Block Generation
     */
    inline std::string getSkipSamplingYReadOnlyFunctionsGLSL()
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// skipSamplingAboveY 只读访问函数\n";
      ss << "// 假设值已被 Aquifer Grid (Phase 2.5) 计算并写入\n";
      ss << "// ============================================================================\n\n";

      // 只读版本: 读取 skipSamplingAboveY (使用 RegionSlotParams)
      ss << "// 读取 skipSamplingAboveY (只读版本, 不使用原子操作)\n";
      ss << "int readSkipSamplingAboveYReadonly(int chunkX, int chunkZ, RegionSlotParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 64;  // 默认值 (海平面)\n";
      ss << "    \n";
      ss << "    int slotIdx = getRegionSlot(p, slotArrayIdx);\n";
      ss << "    if (slotIdx < 0) return 64;\n";
      ss << "    \n";
      ss << "    int localX = floorModInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int localZ = floorModInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);\n";
      ss << "    \n";
      ss << "    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;\n";
      ss << "    int value = int(uRegionPool.data[globalOffset]);\n";
      ss << "    \n";
      ss << "    // 如果值是 UNCOMPUTED，返回默认值\n";
      ss << "    if (value == SKIP_SAMPLING_Y_UNCOMPUTED) return 64;\n";
      ss << "    return value;\n";
      ss << "}\n\n";

      // 为保持兼容性，提供同名函数
      ss << "// 兼容函数名: 用于 Phase 3\n";
      ss << "int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {\n";
      ss << "    return readSkipSamplingAboveYReadonly(chunkX, chunkZ, p);\n";
      ss << "}\n\n";

      return ss.str();
    }

    // ============================================================================
    // 完整 GLSL 生成 (統一使用 RegionSlotParams)
    // ============================================================================

    /**
     * @brief 生成通用的 Region Cache2D 访问 GLSL 代码 (所有 Phase 共用)
     *
     * 包含:
     * - Region 常量
     * - Region Pool SSBO 布局
     * - RegionSlotParams / RegionAccessParams 结构
     * - 通用访问函数 (使用 RegionSlotParams)
     *
     * 适用于所有需要读取 Cache2D 的阶段:
     * - Phase 1 Interp: 计算 Interpolated 角点时可能需要 Cache2D
     * - Phase 2 Density: 计算密度时需要 Climate 参数 (从 Cache2D 读取)
     * - Phase 2.5 Aquifer Grid: 预计算 Aquifer 网格数据
     * - Phase 3 Block: Aquifer 等需要邻居 Chunk 的 Cache2D
     */
    inline std::string getUnifiedCache2DGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      ss << getRegionConstantsGLSL(config);
      ss << getRegionSSBOLayoutGLSL(config);
      ss << getRegionAccessParamsStructGLSL();
      ss << getRegionAccessFunctionsWithParamsGLSL(config);

      return ss.str();
    }

  } // namespace gpu
} // namespace crust
