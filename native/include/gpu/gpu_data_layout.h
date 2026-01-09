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

namespace crust {
namespace gpu {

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
struct alignas(16) GpuCoordParams {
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
struct alignas(16) GpuPerlinNoiseDef {
    uint32_t octaveOffset;          // 八度起始偏移（在八度数组中）
    uint32_t octaveCount;           // 八度数量
    int32_t firstOctave;            // 起始八度索引 (可为负)
    float lowestFreqInputFactor;    // pow(2, -firstOctave)
    float lowestFreqValueFactor;    // 预计算的归一化因子
    uint32_t _pad[3];
};

static_assert(sizeof(GpuPerlinNoiseDef) == 32, "GpuPerlinNoiseDef must be 32 bytes");

/**
 * @brief NormalNoise 定义 (64 bytes)
 * 
 * 对应 Java 的 NormalNoise，包含 first 和 second 两个 PerlinNoise。
 * 使用偏移量指向扁平存储的八度数组。
 */
struct alignas(16) GpuNormalNoiseDef {
    GpuPerlinNoiseDef first;        // first PerlinNoise 参数
    GpuPerlinNoiseDef second;       // second PerlinNoise 参数
    float valueFactor;              // 输出归一化因子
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
struct GpuPerlinOctaveMeta {
    float xo, yo, zo;       // 原点偏移 (从 double 转换)
    float amplitude;        // 该八度的振幅 (amplitudes[i])
};

static_assert(sizeof(GpuPerlinOctaveMeta) == 16, "GpuPerlinOctaveMeta must be 16 bytes");

/**
 * @brief PerlinNoise 八度 Permutation 表 (SoA 布局，1024 bytes)
 * 
 * 256 个 int32，shader 中使用 (permIdx & 0xFF) 访问
 * 不再需要 wrap-around 复制
 */
struct alignas(16) GpuOctavePermTable {
    int32_t perm[256];  // Permutation 表 (仅 256 项，shader 用 & 0xFF)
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
struct GpuNoiseDataHeader {
    uint32_t normalNoiseCount;  // NormalNoise 实例数量
    uint32_t octaveCount;       // 总八度数量 (所有 first + second 八度)
    uint32_t defArrayOffset;    // GpuNormalNoiseDef 数组偏移 (从 Header 开始)
    uint32_t metaArrayOffset;   // GpuPerlinOctaveMeta 数组偏移 (SoA)
    uint32_t permArrayOffset;   // GpuOctavePermTable 数组偏移 (SoA)
    uint32_t _pad[3];
};

static_assert(sizeof(GpuNoiseDataHeader) == 32, "GpuNoiseDataHeader must be 32 bytes");

// ============================================================================
// Set 1, Binding 1: 样条数据
// ============================================================================

/**
 * @brief 样条点 (GPU 格式, 16 bytes)
 */
struct alignas(16) GpuSplinePoint {
    float location;         // X 坐标 (输入值)
    float value;            // Y 值 (输出值) - 注意：对于嵌套样条需要特殊处理
    float derivative;       // 该点的导数
    uint32_t _pad;
};

static_assert(sizeof(GpuSplinePoint) == 16, "GpuSplinePoint must be 16 bytes");

/**
 * @brief 样条元数据 (8 bytes)
 */
struct GpuSplineEntry {
    uint32_t pointOffset;   // 在点数组中的起始偏移
    uint32_t pointCount;    // 点数量
};

static_assert(sizeof(GpuSplineEntry) == 8, "GpuSplineEntry must be 8 bytes");

/**
 * @brief 样条数据缓冲区头部
 */
struct GpuSplineDataHeader {
    uint32_t splineCount;   // 样条数量
    uint32_t pointCount;    // 总点数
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
struct alignas(16) GpuBlendedNoiseOctave {
    int32_t permutation[512];   // Permutation 表
    float xo, yo, zo;           // 原点偏移
    float amplitude;            // 该八度的振幅
};

/**
 * @brief BlendedNoise 实例元数据
 */
struct GpuBlendedNoiseHeader {
    float xzMultiplier;         // 684.412 * xzScale
    float yMultiplier;          // 684.412 * yScale
    float xzFactor;             // XZ factor for main noise
    float yFactor;              // Y factor for main noise
    float smearScaleMultiplier; // Smear scale
    float maxValue;             // 归一化因子
    uint32_t minLimitOctaveCount;   // 16
    uint32_t maxLimitOctaveCount;   // 16
    uint32_t mainOctaveCount;       // 8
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
struct alignas(16) GpuSimplexOctave {
    int32_t permutation[256];   // Permutation 表 (256 项, shader 用 & 0xFF)
    float xo, yo;               // 原点偏移 (从 double 转换)
    float _pad[2];              // 对齐到 16 字节
};

// 256 * 4 + 2 * 4 + 2 * 4 = 1024 + 8 + 8 = 1040
static_assert(sizeof(GpuSimplexOctave) == 1040, "GpuSimplexOctave size check");

/**
 * @brief PerlinSimplexNoise 实例头部 (32 bytes)
 * 
 * 多八度 simplex 噪声，用于装饰阶段的植被/温度采样
 */
struct alignas(16) GpuPerlinSimplexHeader {
    float highestFreqInputFactor;   // pow(2, lastOctave) - 频率缩放
    float highestFreqValueFactor;   // 1 / (pow(2, octaveCount) - 1) - 值归一化
    uint32_t octaveCount;           // 八度数量 (最大 16)
    uint32_t octaveValidMask;       // 每位表示对应八度是否有效
    uint32_t octaveArrayOffset;     // GpuSimplexOctave[] 偏移
    uint32_t _pad[3];
};

static_assert(sizeof(GpuPerlinSimplexHeader) == 32, "GpuPerlinSimplexHeader must be 32 bytes");

/**
 * @brief PerlinSimplexNoise 数据缓冲区头部
 */
struct GpuPerlinSimplexDataHeader {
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
namespace generator {
class DensityIR;
} // namespace generator

namespace gpu {

/**
 * @brief 从 DensityIR 打包噪声数据到 GPU 格式
 */
class GpuDataPacker {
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
    static std::vector<uint8_t> packNoiseData(const generator::DensityIR& ir);
    
    /**
     * @brief 打包所有样条数据
     * @param ir DensityIR 对象
     * @return 打包后的字节数据
     */
    static std::vector<uint8_t> packSplineData(const generator::DensityIR& ir);
    
    /**
     * @brief 打包 BlendedNoise 数据
     * @param ir DensityIR 对象
     * @return 打包后的字节数据
     */
    static std::vector<uint8_t> packBlendedNoiseData(const generator::DensityIR& ir);
    
    /**
     * @brief 打包 EndIslandNoise 数据 (末地岛屿噪声)
     * @param ir DensityIR 对象
     * @return 打包后的字节数据
     */
    static std::vector<uint8_t> packEndIslandNoiseData(const generator::DensityIR& ir);
    
    /**
     * @brief 打包 PerlinSimplexNoise 数据 (装饰阶段噪声)
     * @param ir DensityIR 对象
     * @return 打包后的字节数据
     */
    static std::vector<uint8_t> packPerlinSimplexNoiseData(const generator::DensityIR& ir);
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
