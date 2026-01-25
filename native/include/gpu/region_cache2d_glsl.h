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
 * Region = 3×3 Chunks, Slot 内存布局:
 *
 * ┌─────────────────────────────────────────────────────────────────────────┐
 * │ Chunk[0,0] Cache2D │ Chunk[1,0] │ Chunk[2,0] │ ... │ Chunk[2,2] │ Surface │
 * │  (8+N)×25 floats   │            │            │     │            │ 144×int16│
 * └─────────────────────────────────────────────────────────────────────────┘
 *
 * 索引计算:
 *   chunkOffset = (localZ * 3 + localX) * FLOATS_PER_CHUNK
 *   noiseOffset = noiseType * 25 + pz * 5 + px
 *   totalCache2DFloats = 9 * (8+N) * 25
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

    constexpr uint32_t GLSL_REGION_SIZE = 3;
    constexpr uint32_t GLSL_CHUNKS_PER_REGION = 9;
    constexpr uint32_t GLSL_STANDARD_NOISE_COUNT = 8;                                               ///< 标准噪声 (0-7)
    constexpr uint32_t GLSL_LARGE_NOISE_COUNT = 4;                                                  ///< Large Biomes 噪声 (8-11)
    constexpr uint32_t GLSL_TOTAL_NOISE_COUNT = GLSL_STANDARD_NOISE_COUNT + GLSL_LARGE_NOISE_COUNT; // 12
    constexpr uint32_t GLSL_POINTS_PER_NOISE = 25;
    constexpr uint32_t GLSL_SURFACE_HEIGHTS_PER_CHUNK = 16; // 4×4 QuartPos

    // ============================================================================
    // Region 配置
    // ============================================================================

    struct RegionCache2DConfig
    {
      /// 自定义噪声数量 (除标准 12 个之外)
      uint32_t customNoiseCount = 0;

      /// Region Pool SSBO binding
      uint32_t regionPoolBinding = 6;

      /// 计算每 Chunk 的 Cache2D float 数量 (标准 12 + 自定义)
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
        // 对齐到 4 bytes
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
      ss << "const uint REGION_STANDARD_NOISE_COUNT = " << GLSL_STANDARD_NOISE_COUNT << "u;  // 标准噪声 (0-7)\n";
      ss << "const uint REGION_LARGE_NOISE_COUNT = " << GLSL_LARGE_NOISE_COUNT << "u;  // Large Biomes (8-11)\n";
      ss << "const uint REGION_BUILTIN_NOISE_COUNT = " << GLSL_TOTAL_NOISE_COUNT << "u;  // 总内置噪声数\n";
      ss << "const uint REGION_CUSTOM_NOISE_COUNT = " << config.customNoiseCount << "u;\n";
      ss << "const uint REGION_TOTAL_NOISE_COUNT = " << (GLSL_TOTAL_NOISE_COUNT + config.customNoiseCount) << "u;\n";
      ss << "const uint REGION_POINTS_PER_NOISE = " << GLSL_POINTS_PER_NOISE << "u;\n";
      ss << "const uint REGION_FLOATS_PER_CHUNK = " << config.floatsPerChunk() << "u;\n";
      ss << "const uint REGION_FLOATS_PER_REGION = " << config.floatsPerRegion() << "u;\n";
      ss << "const uint REGION_SURFACE_HEIGHTS_PER_CHUNK = " << GLSL_SURFACE_HEIGHTS_PER_CHUNK << "u;\n";
      ss << "\n";
      ss << "// 噪声类型索引\n";
      ss << "const uint NOISE_IDX_TEMPERATURE = 0u;\n";
      ss << "const uint NOISE_IDX_HUMIDITY = 1u;\n";
      ss << "const uint NOISE_IDX_CONTINENTALNESS = 2u;\n";
      ss << "const uint NOISE_IDX_EROSION = 3u;\n";
      ss << "const uint NOISE_IDX_RIDGES = 4u;\n";
      ss << "const uint NOISE_IDX_SHIFT_X = 5u;\n";
      ss << "const uint NOISE_IDX_SHIFT_Z = 6u;\n";
      ss << "const uint NOISE_IDX_OFFSET = 7u;\n";
      ss << "const uint NOISE_IDX_TEMPERATURE_LARGE = 8u;\n";
      ss << "const uint NOISE_IDX_HUMIDITY_LARGE = 9u;\n";
      ss << "const uint NOISE_IDX_CONTINENTALNESS_LARGE = 10u;\n";
      ss << "const uint NOISE_IDX_EROSION_LARGE = 11u;\n\n";

      return ss.str();
    }

    // ============================================================================
    // GLSL SSBO 布局
    // ============================================================================

    /**
     * @brief 生成 Region Pool SSBO 布局
     */
    inline std::string getRegionSSBOLayoutGLSL(const RegionCache2DConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Region Cache2D Pool SSBO\n";
      ss << "// ============================================================================\n\n";

      ss << "layout(set = 0, binding = " << config.regionPoolBinding << ") readonly buffer RegionCache2DPool {\n";
      ss << "    // 布局: [slotIdx][chunkIdx][noiseType][pointIdx] + surfaceHeights\n";
      ss << "    // slotOffset = slotIdx * SLOT_SIZE_UINTS\n";
      ss << "    // cache2dOffset = slotOffset + chunkIdx * REGION_FLOATS_PER_CHUNK\n";
      ss << "    // surfaceOffset = slotOffset + REGION_FLOATS_PER_REGION (as int16 array)\n";
      ss << "    uint data[];  // 混合 float 和 int16 数据\n";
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
      ss << "    uint _pad0;             // 对齐\n";
      ss << "    \n";
      ss << "    // Region Pool 访问参数 (同一 Column 的所有 Sections 相同)\n";
      ss << "    // 4 个 Region Slots (16 bytes)\n";
      ss << "    int regionSlots[4];     // Slot 索引, -1 表示无效\n";
      ss << "    \n";
      ss << "    // 4 个 Region 基准 Chunk 坐标 (32 bytes)\n";
      ss << "    int regionBaseChunks[8]; // [i*2]=baseX, [i*2+1]=baseZ\n";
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

      // 查找 Chunk 所属的 Region Slot
      ss << "// 查找 Chunk 所属的 Region Slot 索引 (在 UBO 的 regionSlots 数组中)\n";
      ss << "// 返回 -1 表示未找到\n";
      ss << "int findRegionSlotIndex(int chunkX, int chunkZ, SectionRegionParams p) {\n";
      ss << "    int regionX = floorDivInt(chunkX, int(REGION_SIZE));\n";
      ss << "    int regionZ = floorDivInt(chunkZ, int(REGION_SIZE));\n";
      ss << "    int baseChunkX = regionX * int(REGION_SIZE);\n";
      ss << "    int baseChunkZ = regionZ * int(REGION_SIZE);\n";
      ss << "    \n";
      ss << "    for (int i = 0; i < 4; i++) {\n";
      ss << "        // regionBaseChunks[i*2] = baseX, regionBaseChunks[i*2+1] = baseZ\n";
      ss << "        if (p.regionSlots[i] >= 0 &&\n";
      ss << "            p.regionBaseChunks[i * 2] == baseChunkX &&\n";
      ss << "            p.regionBaseChunks[i * 2 + 1] == baseChunkZ) {\n";
      ss << "            return i;\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "    return -1;\n";
      ss << "}\n\n";

      // 读取 Cache2D 噪声
      ss << "// 从 Region Pool 读取 Cache2D 噪声值\n";
      ss << "// chunkX, chunkZ: 绝对 Chunk 坐标\n";
      ss << "// noiseType: 噪声类型索引 (0-7 标准, 8+ 自定义)\n";
      ss << "// px, pz: 5×5 网格内的采样点 (0-4)\n";
      ss << "float readRegionCache2D(int chunkX, int chunkZ, uint noiseType, uint px, uint pz, SectionRegionParams p) {\n";
      ss << "    int slotArrayIdx = findRegionSlotIndex(chunkX, chunkZ, p);\n";
      ss << "    if (slotArrayIdx < 0) return 0.0;\n";
      ss << "    \n";
      ss << "    int slotIdx = p.regionSlots[slotArrayIdx];\n";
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
      ss << "    int slotIdx = p.regionSlots[slotArrayIdx];\n";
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
