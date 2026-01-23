/**
 * @file gpu_data_layout.h
 * @brief GPU 计算着色器数据布局定义
 *
 * 定义 CPU 到 GPU 传输的数据结构，以及 Shader 中的 Buffer 布局。
 * 这些结构需要与 GLSL 中的定义保持一致。
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <cstdint>
#include <vector>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // GPU 内存对齐要求
    // ============================================================================
    // Vulkan std140/std430 布局规则:
    // - float: 4 bytes, align 4
    // - vec2: 8 bytes, align 8
    // - vec3: 12 bytes, align 16 (!)
    // - vec4: 16 bytes, align 16
    // - int: 4 bytes, align 4
    // - ivec3: 12 bytes, align 16 (!)
    // - ivec4: 16 bytes, align 16
    // - mat4: 64 bytes, align 16
    // - struct: 最大成员对齐，向上取整到 16 字节倍数

    // ============================================================================
    // Binding 分配策略
    // ============================================================================
    // Set 0: 每帧变化的数据
    //   Binding 0: CoordParams (UBO) - 坐标参数
    //   Binding 1: OutputBuffer (SSBO) - 密度输出
    //
    // Set 1: 每 DensityFunction 变化的数据 (可缓存)
    //   Binding 0: NoiseData (SSBO) - 所有噪声实例的 Permutation 表
    //   Binding 1: SplineData (SSBO) - 所有样条点数据
    //   Binding 2: BlendedNoiseData (SSBO) - BlendedNoise 多八度数据

    // ============================================================================
    // Set 0, Binding 0: 坐标参数 (每帧变化)
    // ============================================================================

    /**
     * @brief Section 坐标参数 (64 bytes, UBO)
     *
     * 使用模拟双精度策略：
     * - CPU 用 double 计算 section 起始坐标
     * - 拆分为 absInt (整数部分) + absFrac (小数部分)
     * - GPU 重组: coord = absInt * scale + absFrac * scale + localPos * scale
     */
    struct alignas(16) GpuCoordParams
    {
      // Section 世界坐标 (整数，用于 YClampedGradient 等)
      int32_t sectionWorldPosX;
      int32_t sectionWorldPosY;
      int32_t sectionWorldPosZ;
      uint32_t _pad0;

      // 模拟双精度 - 整数部分 (floor(sectionWorldPos))
      int32_t absIntX;
      int32_t absIntY;
      int32_t absIntZ;
      uint32_t _pad1;

      // 模拟双精度 - 小数部分 (fract(sectionWorldPos))
      float absFracX;
      float absFracY;
      float absFracZ;
      uint32_t _pad2;
    };

    static_assert(sizeof(GpuCoordParams) == 48, "GpuCoordParams must be 48 bytes");
    static_assert(alignof(GpuCoordParams) == 16, "GpuCoordParams must be 16-byte aligned");

    // ============================================================================
    // Set 0, Binding 1: 输出缓冲区
    // ============================================================================

    /**
     * @brief 密度输出 (SSBO)
     *
     * 每个 Section 输出 4x4x4 = 64 个 float 密度值。
     * 索引: outIdx = x + y * 4 + z * 16
     *
     * 对于批量处理多个 Section，使用 baseOffset:
     * outIdx = baseOffset + x + y * 4 + z * 16
     */
    // 输出是一个简单的 float 数组，不需要特殊结构

    // ============================================================================
    // Set 1, Binding 0: 噪声数据 - NormalNoise 支持
    // ============================================================================

    /**
     * @brief PerlinNoise 定义 (用于 NormalNoise 内部的 first/second)
     *
     * 包含多八度采样所需的频率/振幅参数
     */
    struct alignas(16) GpuPerlinNoiseDef
    {
      uint32_t octaveOffset;       // 八度起始偏移（在八度数组中）
      uint32_t octaveCount;        // 八度数量
      int32_t firstOctave;         // 起始八度索引 (可为负)
      float lowestFreqInputFactor; // pow(2, -firstOctave)
      float lowestFreqValueFactor; // 预计算的归一化因子
      uint32_t _pad[3];
    };

    static_assert(sizeof(GpuPerlinNoiseDef) == 32, "GpuPerlinNoiseDef must be 32 bytes");

    /**
     * @brief NormalNoise 定义 (64 bytes)
     *
     * 对应 Java 的 NormalNoise，包含 first 和 second 两个 PerlinNoise。
     * 使用偏移量指向扁平存储的八度数组。
     */
    struct alignas(16) GpuNormalNoiseDef
    {
      GpuPerlinNoiseDef first;  // first PerlinNoise 参数
      GpuPerlinNoiseDef second; // second PerlinNoise 参数
      float valueFactor;        // 输出归一化因子
      uint32_t _pad[3];
    };

    // 注意：NormalNoiseDef 现在是 32 + 32 + 16 = 80 bytes，但对齐到 96
    static_assert(sizeof(GpuNormalNoiseDef) == 80, "GpuNormalNoiseDef must be 80 bytes");

    /**
     * @brief PerlinNoise 八度元数据 (SoA 布局，16 bytes)
     *
     * SoA 布局优化：将元数据与 permutation 表分离存储
     * 元数据数组在 permutation 数组之前，提高缓存效率
     */
    struct alignas(16) GpuPerlinOctaveMeta
    {
      float xo, yo, zo; // 原点偏移 (从 double 转换)
      float amplitude;  // 该八度的振幅 (amplitudes[i])
    };

    static_assert(sizeof(GpuPerlinOctaveMeta) == 16, "GpuPerlinOctaveMeta must be 16 bytes");

    /**
     * @brief PerlinNoise 八度 Permutation 表 (SoA 布局，1024 bytes)
     *
     * 256 个 int32，shader 中使用 (permIdx & 0xFF) 访问
     * 不再需要 wrap-around 复制
     */
    struct alignas(16) GpuOctavePermTable
    {
      int32_t perm[256]; // Permutation 表 (仅 256 项，shader 用 & 0xFF)
    };

    static_assert(sizeof(GpuOctavePermTable) == 1024, "GpuOctavePermTable must be 1024 bytes");

    /**
     * @brief 噪声数据缓冲区头部 (32 bytes)
     *
     * SoA 布局:
     * Header (32 bytes)
     * └─ GpuNormalNoiseDef[normalNoiseCount]  // NormalNoise 定义数组
     * └─ GpuPerlinOctaveMeta[octaveCount]     // 元数据数组 (xo, yo, zo, amplitude)
     * └─ GpuOctavePermTable[octaveCount]      // Permutation 表数组
     */
    struct alignas(16) GpuNoiseDataHeader
    {
      uint32_t normalNoiseCount; // NormalNoise 实例数量
      uint32_t octaveCount;      // 总八度数量 (所有 first + second 八度)
      uint32_t defArrayOffset;   // GpuNormalNoiseDef 数组偏移 (从 Header 开始)
      uint32_t metaArrayOffset;  // GpuPerlinOctaveMeta 数组偏移 (SoA)
      uint32_t permArrayOffset;  // GpuOctavePermTable 数组偏移 (SoA)
      uint32_t _pad[3];
    };

    static_assert(sizeof(GpuNoiseDataHeader) == 32, "GpuNoiseDataHeader must be 32 bytes");

    // ============================================================================
    // Set 1, Binding 1: 样条数据
    // ============================================================================

    /**
     * @brief 样条点 (GPU 格式, 16 bytes)
     */
    struct alignas(16) GpuSplinePoint
    {
      float location;   // X 坐标 (输入值)
      float value;      // Y 值 (输出值) - 注意：对于嵌套样条需要特殊处理
      float derivative; // 该点的导数
      uint32_t _pad;
    };

    static_assert(sizeof(GpuSplinePoint) == 16, "GpuSplinePoint must be 16 bytes");

    /**
     * @brief 样条元数据 (8 bytes)
     */
    struct alignas(8) GpuSplineEntry
    {
      uint32_t pointOffset; // 在点数组中的起始偏移
      uint32_t pointCount;  // 点数量
    };

    static_assert(sizeof(GpuSplineEntry) == 8, "GpuSplineEntry must be 8 bytes");

    /**
     * @brief 样条数据缓冲区头部
     */
    struct alignas(16) GpuSplineDataHeader
    {
      uint32_t splineCount; // 样条数量
      uint32_t pointCount;  // 总点数
      uint32_t _pad[2];
      // 后跟:
      // - GpuSplineEntry[splineCount]
      // - GpuSplinePoint[pointCount]
    };

    // ============================================================================
    // Set 1, Binding 2: BlendedNoise 数据 (多八度)
    // ============================================================================

    /**
     * @brief BlendedNoise 单八度数据 (GPU 格式)
     *
     * 每个八度包含 permutation 表和偏移
     */
    struct alignas(16) GpuBlendedNoiseOctave
    {
      int32_t permutation[512]; // Permutation 表
      float xo, yo, zo;         // 原点偏移
      float amplitude;          // 该八度的振幅
    };

    /**
     * @brief BlendedNoise 实例元数据
     */
    struct alignas(16) GpuBlendedNoiseHeader
    {
      float xzMultiplier;           // 684.412 * xzScale
      float yMultiplier;            // 684.412 * yScale
      float xzFactor;               // XZ factor for main noise
      float yFactor;                // Y factor for main noise
      float smearScaleMultiplier;   // Smear scale
      float maxValue;               // 归一化因子
      uint32_t minLimitOctaveCount; // 16
      uint32_t maxLimitOctaveCount; // 16
      uint32_t mainOctaveCount;     // 8
      uint32_t _pad[3];
      // 后跟:
      // - GpuBlendedNoiseOctave[minLimitOctaveCount] (minLimit)
      // - GpuBlendedNoiseOctave[maxLimitOctaveCount] (maxLimit)
      // - GpuBlendedNoiseOctave[mainOctaveCount] (main)
    };

    // ============================================================================
    // Set 1, Binding 3: PerlinSimplexNoise 数据 (装饰阶段噪声)
    // ============================================================================

    /**
     * @brief SimplexNoise 八度数据 (GPU 格式)
     *
     * 用于 2D simplex noise 计算，每个八度包含:
     * - permutation 表 (256 int32)
     * - 原点偏移 (xo, yo)
     */
    struct alignas(16) GpuSimplexOctave
    {
      int32_t permutation[256]; // Permutation 表 (256 项, shader 用 & 0xFF)
      float xo, yo;             // 原点偏移 (从 double 转换)
      float _pad[2];            // 对齐到 16 字节
    };

    // 256 * 4 + 2 * 4 + 2 * 4 = 1024 + 8 + 8 = 1040
    static_assert(sizeof(GpuSimplexOctave) == 1040, "GpuSimplexOctave size check");

    /**
     * @brief PerlinSimplexNoise 实例头部 (32 bytes)
     *
     * 多八度 simplex 噪声，用于装饰阶段的植被/温度采样
     */
    struct alignas(16) GpuPerlinSimplexHeader
    {
      float highestFreqInputFactor; // pow(2, lastOctave) - 频率缩放
      float highestFreqValueFactor; // 1 / (pow(2, octaveCount) - 1) - 值归一化
      uint32_t octaveCount;         // 八度数量 (最大 16)
      uint32_t octaveValidMask;     // 每位表示对应八度是否有效
      uint32_t octaveArrayOffset;   // GpuSimplexOctave[] 偏移
      uint32_t _pad[3];
    };

    static_assert(sizeof(GpuPerlinSimplexHeader) == 32, "GpuPerlinSimplexHeader must be 32 bytes");

    /**
     * @brief PerlinSimplexNoise 数据缓冲区头部
     */
    struct alignas(16) GpuPerlinSimplexDataHeader
    {
      uint32_t instanceCount;     // PerlinSimplexNoise 实例数量
      uint32_t totalOctaveCount;  // 所有实例的八度总数
      uint32_t headerArrayOffset; // GpuPerlinSimplexHeader[] 偏移
      uint32_t octaveArrayOffset; // GpuSimplexOctave[] 偏移
      uint32_t _pad[4];
    };

    static_assert(sizeof(GpuPerlinSimplexDataHeader) == 32, "GpuPerlinSimplexDataHeader must be 32 bytes");

    // ============================================================================
    // 数据打包工具
    // ============================================================================

  } // namespace gpu

  // 前向声明 DensityIR (在 generator 命名空间中)
  namespace generator
  {
    class DensityIR;
  } // namespace generator

  namespace gpu
  {

    /**
     * @brief 从 DensityIR 打包噪声数据到 GPU 格式
     */
    class GpuDataPacker
    {
    public:
      /**
       * @brief 打包坐标参数
       */
      static GpuCoordParams packCoordParams(int sectionX, int sectionY, int sectionZ);

      /**
       * @brief 打包所有噪声实例
       * @param ir DensityIR 对象
       * @return 打包后的字节数据
       */
      static std::vector<uint8_t> packNoiseData(const generator::DensityIR &ir);

      /**
       * @brief 打包所有样条数据
       * @param ir DensityIR 对象
       * @return 打包后的字节数据
       */
      static std::vector<uint8_t> packSplineData(const generator::DensityIR &ir);

      /**
       * @brief 打包 BlendedNoise 数据
       * @param ir DensityIR 对象
       * @return 打包后的字节数据
       */
      static std::vector<uint8_t> packBlendedNoiseData(const generator::DensityIR &ir);

      /**
       * @brief 打包 EndIslandNoise 数据 (末地岛屿噪声)
       * @param ir DensityIR 对象
       * @return 打包后的字节数据
       */
      static std::vector<uint8_t> packEndIslandNoiseData(const generator::DensityIR &ir);

      /**
       * @brief 打包 PerlinSimplexNoise 数据 (装饰阶段噪声)
       * @param ir DensityIR 对象
       * @return 打包后的字节数据
       */
      static std::vector<uint8_t> packPerlinSimplexNoiseData(const generator::DensityIR &ir);
    };

    // ============================================================================
    // Set 1, Binding 5-6: BiomeSearchTree KD-Tree 数据
    // ============================================================================

    /**
     * @brief GPU KD-Tree 节点 (8 bytes)
     *
     * 极致压缩设计:
     * - 4 bytes: 分割值 (int32, 量化×10000)
     * - 4 bytes: 配置位字段
     *   - bits [0:2]:  分割维度 (0-6, 7 个气候参数)
     *   - bit  [3]:    是否为叶子节点
     *   - bits [4:7]:  叶子桶大小-1 (0-15, 表示 1-16 个群系)
     *   - bits [8:31]: 右孩子索引 / 叶子起始索引 (24 bits, 最大 16M)
     *
     * 左孩子隐式化: 左孩子索引 = 当前索引 + 1 (先序排列)
     *
     * 内存布局优化:
     * - 8 字节对齐，16 个节点正好 128 字节 (GPU 缓存行)
     */
    struct alignas(8) GpuKDNode
    {
      int32_t splitValue; // 分割值 (量化后的气候参数值)
      uint32_t config;    // 配置位字段

      // 辅助方法 (仅 CPU 端使用)
      static constexpr uint32_t MASK_DIM = 0x7;          // bits 0-2
      static constexpr uint32_t MASK_LEAF = 0x8;         // bit 3
      static constexpr uint32_t MASK_BUCKET_SIZE = 0xF0; // bits 4-7
      static constexpr uint32_t MASK_INDEX = 0xFFFFFF00; // bits 8-31

      void setInternal(int dim, int32_t value, uint32_t rightChildIdx)
      {
        splitValue = value;
        config = (dim & 0x7) | ((rightChildIdx & 0xFFFFFF) << 8);
      }

      void setLeaf(uint32_t bucketStart, uint32_t bucketSize)
      {
        splitValue = 0;
        config = MASK_LEAF | (((bucketSize - 1) & 0xF) << 4) | ((bucketStart & 0xFFFFFF) << 8);
      }

      int getDim() const { return config & MASK_DIM; }
      bool isLeaf() const { return (config & MASK_LEAF) != 0; }
      int getBucketSize() const { return ((config >> 4) & 0xF) + 1; }
      uint32_t getRightChildOrBucketStart() const { return config >> 8; }
    };

    static_assert(sizeof(GpuKDNode) == 8, "GpuKDNode must be 8 bytes");

    /**
     * @brief GPU 群系条目 (32 bytes, 16 字节对齐)
     *
     * 存储群系的 7 个气候参数范围 (min/max 对) 和群系 ID。
     * 使用 int16 压缩范围值 (量化 ×10000 后截断到 int16)
     *
     * 布局:
     * - 7 × (min, max) = 14 × int16 = 28 bytes
     * - 1 × biomeId = uint16 = 2 bytes
     * - padding = 2 bytes
     * = 32 bytes (完美对齐)
     */
    struct alignas(16) GpuBiomeEntry
    {
      // 7 个参数的 min/max 对 (顺序: temp, humid, cont, eros, depth, weird, offset)
      int16_t paramMin[7]; // 14 bytes
      int16_t paramMax[7]; // 14 bytes
      uint16_t biomeId;    // 2 bytes
      uint16_t _pad;       // 2 bytes
    };

    static_assert(sizeof(GpuBiomeEntry) == 32, "GpuBiomeEntry must be 32 bytes");

    /**
     * @brief BiomeSearchTree KD-Tree 数据头部 (32 bytes)
     *
     * 缓冲区布局:
     * [Header: 32 bytes]
     * [GpuKDNode[nodeCount]: nodeCount × 8 bytes]
     * [GpuBiomeEntry[entryCount]: entryCount × 32 bytes]
     */
    struct alignas(16) GpuBiomeKDTreeHeader
    {
      uint32_t nodeCount;        // KD-Tree 节点数量
      uint32_t entryCount;       // 群系条目数量
      uint32_t nodeArrayOffset;  // GpuKDNode[] 偏移 (从 Header 开始)
      uint32_t entryArrayOffset; // GpuBiomeEntry[] 偏移 (从 Header 开始)
      uint32_t maxBucketSize;    // 叶子桶最大容量 (默认 8)
      uint32_t treeDepth;        // 树深度 (用于栈大小估算)
      uint32_t _pad[2];
    };

    static_assert(sizeof(GpuBiomeKDTreeHeader) == 32, "GpuBiomeKDTreeHeader must be 32 bytes");

    // ============================================================================
    // Quantized BVH for Biome Search (压缩 BVH)
    // ============================================================================

    /**
     * @brief GPU BVH 节点 (32 bytes, 2×uvec4)
     *
     * 量化边界框设计 - 用于 6D 气候参数空间的剪枝
     *
     * 布局 (32 bytes = 2×uvec4):
     * uvec4[0]: boxMin[0-2], boxMax[0-2] (uint16×6 = 12 bytes) + config (4 bytes)
     * uvec4[1]: boxMin[3-5], boxMax[3-5] (uint16×6 = 12 bytes) + childInfo (4 bytes)
     *
     * 量化公式:
     * - 原始范围: [-2.0, 2.0] (Minecraft 气候参数)
     * - 量化后: [0, 65535] (uint16)
     * - quantized = (value + 2.0) * 16383.75
     * - 精度: 4.0/65535 ≈ 0.00006 (优于 10^-4 要求)
     */
    struct alignas(16) GpuBVHNode
    {
      // 第一组: 前 3 维的边界框 + 配置
      uint16_t boxMin0, boxMax0; // 维度 0 (temperature)
      uint16_t boxMin1, boxMax1; // 维度 1 (humidity)
      uint16_t boxMin2, boxMax2; // 维度 2 (continentalness)
      uint32_t config;           // bits[0]: isLeaf, bits[1:31]: leftChild/bucketStart

      // 第二组: 后 3 维的边界框 + 第7维
      uint16_t boxMin3, boxMax3; // 维度 3 (erosion)
      uint16_t boxMin4, boxMax4; // 维度 4 (depth)
      uint16_t boxMin5, boxMax5; // 维度 5 (weirdness)
      uint16_t offsetMin;        // 维度 6 (offset) 最小值，用于剪枝下界
      uint16_t childOrSize;      // 内部节点: rightChildIdx (低16位), 叶子节点: bucketSize

      // 辅助方法 (仅 CPU 端使用)
      bool isLeaf() const { return (config & 1) != 0; }
      uint32_t getLeftChildOrBucketStart() const { return config >> 1; }
      uint32_t getRightChildOrBucketSize() const { return childOrSize; }

      void setInternal(uint32_t leftChildIdx, uint32_t rightChildIdx)
      {
        config = (leftChildIdx << 1); // isLeaf = 0
        childOrSize = static_cast<uint16_t>(rightChildIdx);
      }

      void setLeaf(uint32_t bucketStart, uint32_t bucketSize)
      {
        config = 1 | (bucketStart << 1); // isLeaf = 1
        childOrSize = static_cast<uint16_t>(bucketSize);
      }

      // 设置边界框
      void setBox(const uint16_t mins[7], const uint16_t maxs[6])
      {
        boxMin0 = mins[0];
        boxMax0 = maxs[0];
        boxMin1 = mins[1];
        boxMax1 = maxs[1];
        boxMin2 = mins[2];
        boxMax2 = maxs[2];
        boxMin3 = mins[3];
        boxMax3 = maxs[3];
        boxMin4 = mins[4];
        boxMax4 = maxs[4];
        boxMin5 = mins[5];
        boxMax5 = maxs[5];
        offsetMin = mins[6]; // 只需要最小值用于剪枝
      }

      // 获取边界框
      void getBox(uint16_t mins[7], uint16_t maxs[6]) const
      {
        mins[0] = boxMin0;
        maxs[0] = boxMax0;
        mins[1] = boxMin1;
        maxs[1] = boxMax1;
        mins[2] = boxMin2;
        maxs[2] = boxMax2;
        mins[3] = boxMin3;
        maxs[3] = boxMax3;
        mins[4] = boxMin4;
        maxs[4] = boxMax4;
        mins[5] = boxMin5;
        maxs[5] = boxMax5;
        mins[6] = offsetMin;
      }
    };

    static_assert(sizeof(GpuBVHNode) == 32, "GpuBVHNode must be 32 bytes");

    /**
     * @brief GPU BVH 叶子条目 (32 bytes, 与 GpuBiomeEntry 相同)
     *
     * 量化的 7 维边界框 + biomeId
     */
    struct alignas(16) GpuBVHLeafEntry
    {
      // 使用 int16 保持与原始 GpuBiomeEntry 兼容
      int16_t paramMin[7]; // 7 个参数的最小值
      int16_t paramMax[7]; // 7 个参数的最大值
      uint16_t biomeId;    // 群系 ID
      uint16_t _pad;       // 对齐填充
    };

    static_assert(sizeof(GpuBVHLeafEntry) == 32, "GpuBVHLeafEntry must be 32 bytes");

    /**
     * @brief BVH 数据头部 (32 bytes)
     */
    struct alignas(16) GpuBVHHeader
    {
      uint32_t nodeCount;        // BVH 节点数量
      uint32_t entryCount;       // 叶子条目数量
      uint32_t nodeArrayOffset;  // GpuBVHNode[] 偏移
      uint32_t entryArrayOffset; // GpuBVHLeafEntry[] 偏移
      uint32_t maxDepth;         // 树最大深度
      uint32_t rootNodeIdx;      // 根节点索引 (通常是 0)
      uint32_t _pad[2];
    };

    static_assert(sizeof(GpuBVHHeader) == 32, "GpuBVHHeader must be 32 bytes");

    // ============================================================================
    // Set 2: Beardifier 动态数据 (per-chunk)
    // ============================================================================

    /**
     * @brief 地形调整类型 (对应 TerrainAdjustment 枚举)
     */
    enum class GpuTerrainAdjustment : uint32_t
    {
      NONE = 0,       // 无调整
      BURY = 1,       // 掩埋 (负密度)
      BEARD_THIN = 2, // 薄胡须 (标准 Gaussian 衰减)
      BEARD_BOX = 3,  // 方形胡须 (Box 内部全衰减)
      ENCAPSULATE = 4 // 包裹 (类似 BURY 但有边界)
    };

    /**
     * @brief GPU 结构件数据 (32 bytes)
     *
     * 对应 Java 的 StructurePiece + PieceBeardifierModifier 数据
     * 包含 BoundingBox 和地形调整参数
     */
    struct alignas(16) GpuBeardifierPiece
    {
      // BoundingBox (6 个 int16 足够覆盖世界范围)
      int16_t minX, minY, minZ; // 最小坐标
      int16_t maxX, maxY, maxZ; // 最大坐标

      // 地形调整参数
      int16_t groundLevelDelta;   // 地面高度偏移
      uint16_t terrainAdjustment; // GpuTerrainAdjustment 枚举值

      // 填充到 32 字节
      uint32_t _pad[4];
    };

    static_assert(sizeof(GpuBeardifierPiece) == 32, "GpuBeardifierPiece must be 32 bytes");

    /**
     * @brief GPU Jigsaw Junction 数据 (16 bytes)
     *
     * 对应 Java 的 JigsawJunction
     * 用于结构间连接点的平滑
     */
    struct alignas(16) GpuJigsawJunction
    {
      int32_t sourceX, sourceY, sourceZ; // 连接点坐标
      int32_t groundLevelDelta;          // 地面高度偏移
    };

    static_assert(sizeof(GpuJigsawJunction) == 16, "GpuJigsawJunction must be 16 bytes");

    /**
     * @brief Beardifier 数据头部 (32 bytes)
     *
     * 每个区块独立的 Beardifier 数据
     */
    struct alignas(16) GpuBeardifierHeader
    {
      uint32_t pieceCount;          // 结构件数量
      uint32_t junctionCount;       // Jigsaw 连接点数量
      uint32_t pieceArrayOffset;    // GpuBeardifierPiece[] 偏移 (从 Header 开始)
      uint32_t junctionArrayOffset; // GpuJigsawJunction[] 偏移

      // 采样区块的世界坐标 (用于坐标变换)
      int32_t chunkMinBlockX; // chunk.minBlockX = chunkX * 16
      int32_t chunkMinBlockZ; // chunk.minBlockZ = chunkZ * 16

      uint32_t _pad[2];
    };

    static_assert(sizeof(GpuBeardifierHeader) == 32, "GpuBeardifierHeader must be 32 bytes");

    /**
     * @brief 打包 Beardifier 数据到 GPU 格式
     *
     * @param pieces 结构件数组
     * @param pieceCount 结构件数量
     * @param junctions Jigsaw 连接点数组
     * @param junctionCount 连接点数量
     * @param chunkMinBlockX 区块最小 X 坐标 (block)
     * @param chunkMinBlockZ 区块最小 Z 坐标 (block)
     * @return 打包后的字节数据
     */
    std::vector<uint8_t> packBeardifierData(
        const GpuBeardifierPiece *pieces, uint32_t pieceCount,
        const GpuJigsawJunction *junctions, uint32_t junctionCount,
        int32_t chunkMinBlockX, int32_t chunkMinBlockZ);

    /**
     * @brief 创建空的 Beardifier 数据 (无结构)
     *
     * 用于不需要 Beardifier 的区块
     */
    std::vector<uint8_t> createEmptyBeardifierData();

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
