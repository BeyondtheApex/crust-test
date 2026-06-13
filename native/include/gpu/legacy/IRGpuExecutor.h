/**
 * @file IRGpuExecutor.h
 * @brief GPU 端 DensityIR 执行器
 *
 * 封装完整的 GPU IR 执行流程，用于验证 GPU 计算结果与 CPU/Java 的一致性。
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "PipelineSystem.h"
#include "gpu/legacy/ComputeEngine.h"
#include "ir_compiler.h"
#include "gpu_data_layout.h"
#include "sampling_config.h"

#ifdef CRUST_USE_VULKAN

#include <memory>
#include <vector>

namespace crust
{

  // 前向声明
  namespace generator
  {
    class DensityIR;
  }

  namespace gpu
  {

    /**
     * @brief GPU IR 执行器配置
     */
    struct IRGpuExecutorConfig
    {
      bool enableValidation = true; // 启用 Vulkan 验证层
      bool useDeviceLocal = true;   // 输出使用 Device Local 内存
      uint32_t maxBatchSize = 4096; // 最大批量大小
    };

    /**
     * @brief GPU IR 执行器
     *
     * 用于在 GPU 上执行 DensityIR 并验证结果。
     *
     * 使用流程：
     * 1. 调用 initialize() 传入 DensityIR
     * 2. 调用 execute() 或 executeBatch() 执行计算
     * 3. 调用 shutdown() 释放资源
     */
    class IRGpuExecutor
    {
    public:
      IRGpuExecutor() = default;
      ~IRGpuExecutor();

      // 禁止拷贝
      IRGpuExecutor(const IRGpuExecutor &) = delete;
      IRGpuExecutor &operator=(const IRGpuExecutor &) = delete;

      /**
       * @brief 初始化执行器
       * @param ir DensityIR 对象
       * @param config 配置选项
       * @return 操作结果
       */
      GpuResult initialize(const generator::DensityIR &ir,
                           const IRGpuExecutorConfig &config = {});

      /**
       * @brief 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      /**
       * @brief 执行单点计算
       * @param x X 坐标
       * @param y Y 坐标
       * @param z Z 坐标
       * @param outResult 输出结果 (64 个 float，对应 4x4x4 体素)
       * @return 操作结果
       */
      GpuResult execute(int x, int y, int z, float *outResult);

      /**
       * @brief 执行单点计算，只返回第一个密度值
       * @param x X 坐标
       * @param y Y 坐标
       * @param z Z 坐标
       * @param outDensity 输出密度值
       * @return 操作结果
       */
      GpuResult executePoint(int x, int y, int z, float *outDensity);

      /**
       * @brief 批量执行计算
       * @param coords 坐标数组 (每个坐标 3 个 int: x, y, z)
       * @param count 坐标数量
       * @param outResults 输出结果数组 (每个坐标 1 个 float)
       * @return 操作结果
       */
      GpuResult executeBatch(const int *coords, size_t count, float *outResults);

      /**
       * @brief 获取生成的 GLSL 代码
       */
      const std::string &getGeneratedGLSL() const { return m_generatedGLSL; }

      /**
       * @brief 获取编译统计信息
       */
      const IRCompileResult &getCompileResult() const { return m_compileResult; }

      /**
       * @brief 关闭执行器，释放资源
       */
      void shutdown();

    private:
      // === 初始化辅助方法 ===
      GpuResult createDescriptorSetLayouts();
      GpuResult createPipelineLayout();
      GpuResult compileAndCreatePipeline(const generator::DensityIR &ir);
      GpuResult createBuffers(const generator::DensityIR &ir);
      GpuResult uploadStaticData(const generator::DensityIR &ir);
      GpuResult allocateDescriptorSets();
      GpuResult updateDescriptorSets();

      // === 执行辅助方法 ===
      GpuResult updateCoordParams(int x, int y, int z);
      GpuResult dispatchAndWait();
      GpuResult readbackResults(float *outResult, size_t count);

      // === 状态 ===
      bool m_initialized = false;
      IRGpuExecutorConfig m_config;

      // === 编译结果 ===
      std::string m_generatedGLSL;
      IRCompileResult m_compileResult;

      // === Vulkan 资源 ===
      VkDescriptorSetLayout m_set0Layout = VK_NULL_HANDLE; // CoordParams + Output
      VkDescriptorSetLayout m_set1Layout = VK_NULL_HANDLE; // NoiseData + SplineData
      VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
      VkPipeline m_pipeline = VK_NULL_HANDLE;
      VkShaderModule m_shaderModule = VK_NULL_HANDLE;

      // === Buffers (匹配 worldgen/common/phase2/bindings.glsl.in 布局) ===
      // Set 0 bindings:
      GpuBuffer m_densityConfigUBO; // Set 0, Binding 0 (UBO) - 采样配置
      GpuBuffer m_interpLayoutUBO;  // Set 0, Binding 1 (UBO) - InterpLayout (预留)
      GpuBuffer m_outputSSBO;       // Set 0, Binding 2 (SSBO) - 密度输出
      GpuBuffer m_cache2DSSBO;      // Set 0, Binding 3 (SSBO) - Cache2D 数据 (空占位)
      GpuBuffer m_cache2DLayoutUBO; // Set 0, Binding 4 (UBO) - Cache2D 布局
      GpuBuffer m_coordLUTUBO;      // Set 0, Binding 5 (UBO) - 坐标查找表
      GpuBuffer m_stagingBuffer;    // 用于结果回读
      // Set 1 bindings:
      GpuBuffer m_noiseDataSSBO;     // Set 1, Binding 0
      GpuBuffer m_splineDataSSBO;    // Set 1, Binding 1
      GpuBuffer m_blendedNoiseSSBO;  // Set 1, Binding 2
      GpuBuffer m_endIslandSSBO;     // Set 1, Binding 3
      GpuBuffer m_perlinSimplexSSBO; // Set 1, Binding 4

      // === Push Constants 数据 (64 bytes) ===
      // 结构: ivec4 sectionWorldPos + ivec4 absInt + vec4 absFrac + uvec4 outputInfo
      // Region Pool 布局: absInt.w = regionSlotIndex, absFrac.w = chunkLocalIdx
      struct PushConstantsData
      {
        int32_t sectionWorldPosX, sectionWorldPosY, sectionWorldPosZ, sectionIndex;
        int32_t absIntX, absIntY, absIntZ, regionSlotIndex;
        float absFracX, absFracY, absFracZ, chunkLocalIdx;
        uint32_t outputSectionIndex, pad1, pad2, pad3; // outputInfo
      };
      PushConstantsData m_pushConstants;

      // === 采样配置 ===
      DensitySamplingConfig m_samplingConfig;

      // === 描述符集 ===
      VkDescriptorSet m_set0 = VK_NULL_HANDLE;
      VkDescriptorSet m_set1 = VK_NULL_HANDLE;

      // === 命令缓冲区 ===
      VkCommandPool m_commandPool = VK_NULL_HANDLE;
      VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
      VkFence m_fence = VK_NULL_HANDLE;
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
