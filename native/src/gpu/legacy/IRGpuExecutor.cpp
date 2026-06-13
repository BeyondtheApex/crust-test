/**
 * @file IRGpuExecutor.cpp
 * @brief GPU 端 DensityIR 执行器实现
 */

#include "gpu/legacy/IRGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "generator/density_ir.h"
#include "gpu/sampling_config.h"
#include <cstring>
#include <iostream>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 构造/析构
    // ============================================================================

    IRGpuExecutor::~IRGpuExecutor()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult IRGpuExecutor::initialize(const DensityIR &ir, const IRGpuExecutorConfig &config)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[IRGpuExecutor] 已初始化，请先调用 shutdown()");
        return GpuResult::Success;
      }

      m_config = config;

      GPU_LOG_INFO("[IRGpuExecutor] 开始初始化...");

      GpuResult result;

      // 1. 创建 DescriptorSetLayout
      result = createDescriptorSetLayouts();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 创建 DescriptorSetLayout 失败");
        shutdown();
        return result;
      }

      // 2. 创建 PipelineLayout
      result = createPipelineLayout();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 创建 PipelineLayout 失败");
        shutdown();
        return result;
      }

      // 3. 编译 IR 并创建 Pipeline
      result = compileAndCreatePipeline(ir);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 编译 Pipeline 失败");
        shutdown();
        return result;
      }

      // 4. 创建 Buffers
      result = createBuffers(ir);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 创建 Buffers 失败");
        shutdown();
        return result;
      }

      // 5. 上传静态数据 (噪声、样条)
      result = uploadStaticData(ir);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 上传静态数据失败");
        shutdown();
        return result;
      }

      // 6. 分配描述符集
      result = allocateDescriptorSets();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 分配描述符集失败");
        shutdown();
        return result;
      }

      // 7. 更新描述符集 (绑定 buffers)
      result = updateDescriptorSets();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 更新描述符集失败");
        shutdown();
        return result;
      }

      // 8. 创建命令缓冲区和同步原语
      auto &core = VulkanCore::instance();

      result = core.createComputeCommandPool(
          VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
          &m_commandPool);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 创建命令池失败");
        shutdown();
        return result;
      }

      VkCommandBufferAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_commandPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &m_commandBuffer) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 分配命令缓冲区失败");
        shutdown();
        return GpuResult::ErrorCommandBufferFailed;
      }

      VkFenceCreateInfo fenceInfo{};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT; // 初始已触发

      if (vkCreateFence(core.getDevice(), &fenceInfo, nullptr, &m_fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] 创建 Fence 失败");
        shutdown();
        return GpuResult::ErrorFenceSignalFailed;
      }

      m_initialized = true;
      GPU_LOG_INFO("[IRGpuExecutor] 初始化完成");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 DescriptorSetLayouts
    // ============================================================================

    GpuResult IRGpuExecutor::createDescriptorSetLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // --- Set 0: Phase 2 布局 (匹配 worldgen/common/phase2/bindings.glsl.in) ---
      // Binding 0: DensityConfig (UBO)
      // Binding 2: DensityOutput (SSBO)
      // Binding 3: Cache2D (SSBO) - 空占位
      // Binding 4: Cache2DLayout (UBO)
      // Binding 5: CoordLUT (UBO)
      // 注: Binding 1 保留给 InterpLayout (可选)
      VkDescriptorSetLayoutBinding set0Bindings[6] = {};

      // Binding 0: DensityConfig (UBO)
      set0Bindings[0].binding = 0;
      set0Bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      set0Bindings[0].descriptorCount = 1;
      set0Bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 1: InterpLayout (UBO) - 预留，目前为空
      set0Bindings[1].binding = 1;
      set0Bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      set0Bindings[1].descriptorCount = 1;
      set0Bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 2: DensityOutput (SSBO)
      set0Bindings[2].binding = 2;
      set0Bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set0Bindings[2].descriptorCount = 1;
      set0Bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 3: Cache2D (SSBO) - 空占位
      set0Bindings[3].binding = 3;
      set0Bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set0Bindings[3].descriptorCount = 1;
      set0Bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 4: Cache2DLayout (UBO)
      set0Bindings[4].binding = 4;
      set0Bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      set0Bindings[4].descriptorCount = 1;
      set0Bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 5: CoordLUT (UBO)
      set0Bindings[5].binding = 5;
      set0Bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      set0Bindings[5].descriptorCount = 1;
      set0Bindings[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      VkDescriptorSetLayoutCreateInfo set0Info{};
      set0Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set0Info.bindingCount = 6;
      set0Info.pBindings = set0Bindings;

      if (vkCreateDescriptorSetLayout(device, &set0Info, nullptr, &m_set0Layout) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      // --- Set 1: 静态数据 ---
      // Binding 0: NoiseData (SSBO)
      // Binding 1: SplineData (SSBO)
      // Binding 2: BlendedNoiseData (SSBO)
      // Binding 3: EndIslandData (SSBO)
      // Binding 4: PerlinSimplexData (SSBO)
      VkDescriptorSetLayoutBinding set1Bindings[5] = {};

      set1Bindings[0].binding = 0;
      set1Bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set1Bindings[0].descriptorCount = 1;
      set1Bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      set1Bindings[1].binding = 1;
      set1Bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set1Bindings[1].descriptorCount = 1;
      set1Bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      set1Bindings[2].binding = 2;
      set1Bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set1Bindings[2].descriptorCount = 1;
      set1Bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      set1Bindings[3].binding = 3;
      set1Bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set1Bindings[3].descriptorCount = 1;
      set1Bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      set1Bindings[4].binding = 4;
      set1Bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      set1Bindings[4].descriptorCount = 1;
      set1Bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      VkDescriptorSetLayoutCreateInfo set1Info{};
      set1Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set1Info.bindingCount = 5;
      set1Info.pBindings = set1Bindings;

      if (vkCreateDescriptorSetLayout(device, &set1Info, nullptr, &m_set1Layout) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_DEBUG("[IRGpuExecutor] DescriptorSetLayouts 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 PipelineLayout
    // ============================================================================

    GpuResult IRGpuExecutor::createPipelineLayout()
    {
      auto &core = VulkanCore::instance();

      VkDescriptorSetLayout layouts[] = {m_set0Layout, m_set1Layout};

      // Push Constants: 坐标数据 (64 bytes)
      // ivec4 sectionWorldPos + ivec4 absInt + vec4 absFrac + uvec4 outputInfo
      VkPushConstantRange pushRange{};
      pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
      pushRange.offset = 0;
      pushRange.size = 64; // 4 * sizeof(ivec4/vec4)

      VkPipelineLayoutCreateInfo layoutInfo{};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = 2;
      layoutInfo.pSetLayouts = layouts;
      layoutInfo.pushConstantRangeCount = 1;
      layoutInfo.pPushConstantRanges = &pushRange;

      if (vkCreatePipelineLayout(core.getDevice(), &layoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS)
      {
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("[IRGpuExecutor] PipelineLayout 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 编译 IR 并创建 Pipeline
    // ============================================================================

    GpuResult IRGpuExecutor::compileAndCreatePipeline(const DensityIR &ir)
    {
      // 1. 编译 IR → GLSL
      DensityIRCompiler compiler;

      // 配置编译器：禁用缓存优化，因为 IRGpuExecutor 是简单测试执行器
      // 不执行 Phase 1，所以 Cache2D 和 Interpolated 缓存都需要禁用
      IRCompilerConfig compilerConfig;
      compilerConfig.enableAquiferNoiseOutput = false;
      compilerConfig.enableOreVeinNoiseOutput = false;
      compilerConfig.enableBiomeOutput = false;
      compilerConfig.disableCache2D = true;           // 禁用 Cache2D，直接计算噪声
      compilerConfig.disableInterpolatedCache = true; // 禁用 Interpolated 缓存，直接计算
      compiler.setConfig(compilerConfig);

      m_compileResult = compiler.compile(ir);

      if (!m_compileResult.success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] IR 编译失败: %s", m_compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      m_generatedGLSL = m_compileResult.glslCode;
      GPU_LOG_INFO("[IRGpuExecutor] IR 编译成功: %u 节点, %u 临时变量",
                   m_compileResult.nodeCount, m_compileResult.tempVarCount);

      // 2. 编译 GLSL → SPIR-V
      auto &pipelineSystem = PipelineSystem::instance();
      ShaderCompiler &shaderCompiler = pipelineSystem.getShaderCompiler();

      ShaderCompileResult shaderResult = shaderCompiler.compile(
          m_generatedGLSL, ShaderType::Compute, "main");

      if (!shaderResult.success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] GLSL 编译失败: %s", shaderResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_DEBUG("[IRGpuExecutor] SPIR-V 生成成功: %zu 字节",
                    shaderResult.spirvCode.size() * sizeof(uint32_t));

      // 3. 创建 ShaderModule
      GpuResult result = shaderCompiler.createShaderModule(shaderResult.spirvCode, &m_shaderModule);
      if (result != GpuResult::Success)
      {
        return result;
      }

      // 4. 创建 ComputePipeline
      ComputePipelineConfig pipelineConfig;
      pipelineConfig.shaderModule = m_shaderModule;
      pipelineConfig.layout = m_pipelineLayout;
      pipelineConfig.entryPoint = "main";

      result = pipelineSystem.createComputePipeline(pipelineConfig, &m_pipeline);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[IRGpuExecutor] Pipeline 创建失败");
        return result;
      }

      GPU_LOG_DEBUG("[IRGpuExecutor] ComputePipeline 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 Buffers
    // ============================================================================

    GpuResult IRGpuExecutor::createBuffers(const DensityIR &ir)
    {
      auto &resourceSystem = ResourceSystem::instance();
      GpuResult result;

      // 获取默认采样配置
      m_samplingConfig = DensitySamplingConfig{}; // 默认 5x3x5

      // === Set 0 Buffers (匹配 worldgen/common/phase2/bindings.glsl.in 布局) ===

      // Binding 0: DensityConfig UBO (32 bytes, 对齐到 64 bytes)
      result = resourceSystem.createBuffer(
          sizeof(GpuDensityConfigUBO),
          BufferUsage::UniformBuffer | BufferUsage::HostVisible,
          &m_densityConfigUBO);
      if (result != GpuResult::Success)
        return result;

      // Binding 1: InterpLayout UBO (32 bytes, 预留)
      result = resourceSystem.createBuffer(
          64, // 预留空间
          BufferUsage::UniformBuffer | BufferUsage::HostVisible,
          &m_interpLayoutUBO);
      if (result != GpuResult::Success)
        return result;

      // Binding 2: Output SSBO (动态大小: totalPoints * sizeof(float))
      size_t outputSize = m_samplingConfig.totalPoints * sizeof(float);
      result = resourceSystem.createBuffer(
          outputSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferSrc,
          &m_outputSSBO);
      if (result != GpuResult::Success)
        return result;

      // Binding 3: Cache2D SSBO (空占位, 最小 16 bytes)
      result = resourceSystem.createBuffer(
          16, // 最小占位
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_cache2DSSBO);
      if (result != GpuResult::Success)
        return result;

      // Binding 4: Cache2DLayout UBO (16 bytes)
      result = resourceSystem.createBuffer(
          16, // fixedNoiseCount + customNoiseCount + totalFloatsPerSlot + pad
          BufferUsage::UniformBuffer | BufferUsage::HostVisible,
          &m_cache2DLayoutUBO);
      if (result != GpuResult::Success)
        return result;

      // Binding 5: CoordLUT UBO (totalPoints * 16 bytes, 最大 125 * 16 = 2000 bytes)
      // 使用 UBO 因为 shader 声明为 layout(std140, binding = 5) uniform CoordLUT
      auto coordLUT = SamplingConfigHelper::generateCoordLUT(m_samplingConfig);
      size_t lutSize = coordLUT.size() * sizeof(CoordLUTEntry);
      result = resourceSystem.createBuffer(
          lutSize,
          BufferUsage::UniformBuffer | BufferUsage::HostVisible,
          &m_coordLUTUBO);
      if (result != GpuResult::Success)
        return result;

      // Staging Buffer (用于结果回读)
      result = resourceSystem.createBuffer(
          outputSize,
          BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::HostCached,
          &m_stagingBuffer);
      if (result != GpuResult::Success)
        return result;

      // === Set 1 Buffers ===

      // NoiseData SSBO
      auto noiseData = GpuDataPacker::packNoiseData(ir);
      size_t noiseSize = noiseData.empty() ? 16 : noiseData.size(); // 至少 16 bytes
      result = resourceSystem.createBuffer(
          noiseSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_noiseDataSSBO);
      if (result != GpuResult::Success)
        return result;

      // SplineData SSBO
      auto splineData = GpuDataPacker::packSplineData(ir);
      size_t splineSize = splineData.empty() ? 16 : splineData.size();
      result = resourceSystem.createBuffer(
          splineSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_splineDataSSBO);
      if (result != GpuResult::Success)
        return result;

      // BlendedNoise SSBO
      auto blendedData = GpuDataPacker::packBlendedNoiseData(ir);
      size_t blendedSize = blendedData.empty() ? 16 : blendedData.size();
      result = resourceSystem.createBuffer(
          blendedSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_blendedNoiseSSBO);
      if (result != GpuResult::Success)
        return result;

      // EndIsland SSBO (Set 1, Binding 3)
      auto endIslandData = GpuDataPacker::packEndIslandNoiseData(ir);
      size_t endIslandSize = endIslandData.empty() ? 16 : endIslandData.size();
      result = resourceSystem.createBuffer(
          endIslandSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_endIslandSSBO);
      if (result != GpuResult::Success)
        return result;

      // PerlinSimplex SSBO (Set 1, Binding 4)
      auto perlinSimplexData = GpuDataPacker::packPerlinSimplexNoiseData(ir);
      size_t perlinSimplexSize = perlinSimplexData.empty() ? 16 : perlinSimplexData.size();
      result = resourceSystem.createBuffer(
          perlinSimplexSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_perlinSimplexSSBO);
      if (result != GpuResult::Success)
        return result;

      GPU_LOG_DEBUG("[IRGpuExecutor] Buffers 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 上传静态数据
    // ============================================================================

    GpuResult IRGpuExecutor::uploadStaticData(const DensityIR &ir)
    {
      auto &core = VulkanCore::instance();
      auto &resourceSystem = ResourceSystem::instance();

      // 打包数据
      auto noiseData = GpuDataPacker::packNoiseData(ir);
      auto splineData = GpuDataPacker::packSplineData(ir);
      auto blendedData = GpuDataPacker::packBlendedNoiseData(ir);
      auto endIslandData = GpuDataPacker::packEndIslandNoiseData(ir);
      auto perlinSimplexData = GpuDataPacker::packPerlinSimplexNoiseData(ir);

      // 如果没有数据，填充空头部
      if (noiseData.empty())
      {
        noiseData.resize(16, 0); // 空头部
      }
      if (splineData.empty())
      {
        splineData.resize(16, 0);
      }
      if (blendedData.empty())
      {
        blendedData.resize(16, 0);
      }
      if (endIslandData.empty())
      {
        endIslandData.resize(16, 0);
      }
      if (perlinSimplexData.empty())
      {
        perlinSimplexData.resize(16, 0);
      }

      // 生成 DensityConfig 和 CoordLUT
      GpuDensityConfigUBO densityConfig = SamplingConfigHelper::createConfigUBO(m_samplingConfig);
      auto coordLUT = SamplingConfigHelper::generateCoordLUT(m_samplingConfig);

      // 上传 DensityConfig UBO (Host Visible，直接 map)
      void *mappedConfig = resourceSystem.mapBuffer(m_densityConfigUBO);
      if (mappedConfig)
      {
        memcpy(mappedConfig, &densityConfig, sizeof(GpuDensityConfigUBO));
        resourceSystem.unmapBuffer(m_densityConfigUBO);
      }

      // 上传 InterpLayout UBO (预留空间，填充零)
      void *mappedInterp = resourceSystem.mapBuffer(m_interpLayoutUBO);
      if (mappedInterp)
      {
        memset(mappedInterp, 0, 64);
        resourceSystem.unmapBuffer(m_interpLayoutUBO);
      }

      // 上传 Cache2DLayout UBO (Host Visible)
      // 使用 11 个内置噪声 (7 标准 + 4 Large Biomes) 与 Region Pool 布局匹配
      // 每噪声 16 个采样点 (4×4 网格), 边界点从相邻 Chunk 读取
      uint32_t cache2dLayout[4] = {11, 0, 176, 0}; // fixedNoiseCount=11, customNoiseCount=0, totalFloatsPerSlot=176 (11*16), pad
      void *mappedCache2DLayout = resourceSystem.mapBuffer(m_cache2DLayoutUBO);
      if (mappedCache2DLayout)
      {
        memcpy(mappedCache2DLayout, cache2dLayout, sizeof(cache2dLayout));
        resourceSystem.unmapBuffer(m_cache2DLayoutUBO);
      }

      // 上传 CoordLUT UBO (Host Visible)
      void *mappedLUT = resourceSystem.mapBuffer(m_coordLUTUBO);
      if (mappedLUT)
      {
        memcpy(mappedLUT, coordLUT.data(), coordLUT.size() * sizeof(CoordLUTEntry));
        resourceSystem.unmapBuffer(m_coordLUTUBO);
      }

      // 使用 staging 上传 Set 1 数据 (Device Local buffers)
      // 创建临时命令缓冲区用于上传
      VkCommandPool tempPool = VK_NULL_HANDLE;
      GpuResult result = core.createComputeCommandPool(
          VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, &tempPool);
      if (result != GpuResult::Success)
        return result;

      VkCommandBuffer cmdBuffer;
      VkCommandBufferAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = tempPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &cmdBuffer);

      VkCommandBufferBeginInfo beginInfo{};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(cmdBuffer, &beginInfo);

      // 上传 Cache2D SSBO (空占位)
      uint8_t emptyCache[16] = {0};
      result = resourceSystem.uploadToBuffer(cmdBuffer, emptyCache, 16,
                                             m_cache2DSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 上传噪声数据
      result = resourceSystem.uploadToBuffer(cmdBuffer, noiseData.data(), noiseData.size(),
                                             m_noiseDataSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 上传样条数据
      result = resourceSystem.uploadToBuffer(cmdBuffer, splineData.data(), splineData.size(),
                                             m_splineDataSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 上传 BlendedNoise 数据
      result = resourceSystem.uploadToBuffer(cmdBuffer, blendedData.data(), blendedData.size(),
                                             m_blendedNoiseSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 上传 EndIsland 数据
      result = resourceSystem.uploadToBuffer(cmdBuffer, endIslandData.data(), endIslandData.size(),
                                             m_endIslandSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 上传 PerlinSimplex 数据
      result = resourceSystem.uploadToBuffer(cmdBuffer, perlinSimplexData.data(), perlinSimplexData.size(),
                                             m_perlinSimplexSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      vkEndCommandBuffer(cmdBuffer);

      // 提交并等待
      VkSubmitInfo submitInfo{};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &cmdBuffer;

      vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
      vkQueueWaitIdle(core.getComputeQueue());

      vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);

      GPU_LOG_DEBUG("[IRGpuExecutor] 静态数据上传成功 (noise=%zu, spline=%zu, blended=%zu, endIsland=%zu, perlinSimplex=%zu, lut=%zu bytes)",
                    noiseData.size(), splineData.size(), blendedData.size(),
                    endIslandData.size(), perlinSimplexData.size(),
                    coordLUT.size() * sizeof(CoordLUTEntry));
      return GpuResult::Success;
    }

    // ============================================================================
    // 分配描述符集
    // ============================================================================

    GpuResult IRGpuExecutor::allocateDescriptorSets()
    {
      auto &resourceSystem = ResourceSystem::instance();
      auto &descriptorAllocator = resourceSystem.getDescriptorAllocator();

      GpuResult result = descriptorAllocator.allocate(m_set0Layout, &m_set0);
      if (result != GpuResult::Success)
        return result;

      result = descriptorAllocator.allocate(m_set1Layout, &m_set1);
      if (result != GpuResult::Success)
        return result;

      GPU_LOG_DEBUG("[IRGpuExecutor] 描述符集分配成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 更新描述符集
    // ============================================================================

    GpuResult IRGpuExecutor::updateDescriptorSets()
    {
      VkDescriptorBufferInfo bufferInfos[11] = {};
      VkWriteDescriptorSet writes[11] = {};

      // === Set 0 (匹配 worldgen/common/phase2/bindings.glsl.in 布局) ===

      // Set 0, Binding 0: DensityConfig UBO
      bufferInfos[0].buffer = m_densityConfigUBO.buffer;
      bufferInfos[0].offset = 0;
      bufferInfos[0].range = VK_WHOLE_SIZE;

      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = m_set0;
      writes[0].dstBinding = 0;
      writes[0].dstArrayElement = 0;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[0].pBufferInfo = &bufferInfos[0];

      // Set 0, Binding 1: InterpLayout UBO (预留)
      bufferInfos[1].buffer = m_interpLayoutUBO.buffer;
      bufferInfos[1].offset = 0;
      bufferInfos[1].range = VK_WHOLE_SIZE;

      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = m_set0;
      writes[1].dstBinding = 1;
      writes[1].dstArrayElement = 0;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[1].pBufferInfo = &bufferInfos[1];

      // Set 0, Binding 2: DensityOutput SSBO
      bufferInfos[2].buffer = m_outputSSBO.buffer;
      bufferInfos[2].offset = 0;
      bufferInfos[2].range = VK_WHOLE_SIZE;

      writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[2].dstSet = m_set0;
      writes[2].dstBinding = 2;
      writes[2].dstArrayElement = 0;
      writes[2].descriptorCount = 1;
      writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[2].pBufferInfo = &bufferInfos[2];

      // Set 0, Binding 3: Cache2D SSBO
      bufferInfos[3].buffer = m_cache2DSSBO.buffer;
      bufferInfos[3].offset = 0;
      bufferInfos[3].range = VK_WHOLE_SIZE;

      writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[3].dstSet = m_set0;
      writes[3].dstBinding = 3;
      writes[3].dstArrayElement = 0;
      writes[3].descriptorCount = 1;
      writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[3].pBufferInfo = &bufferInfos[3];

      // Set 0, Binding 4: Cache2DLayout UBO
      bufferInfos[4].buffer = m_cache2DLayoutUBO.buffer;
      bufferInfos[4].offset = 0;
      bufferInfos[4].range = VK_WHOLE_SIZE;

      writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[4].dstSet = m_set0;
      writes[4].dstBinding = 4;
      writes[4].dstArrayElement = 0;
      writes[4].descriptorCount = 1;
      writes[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[4].pBufferInfo = &bufferInfos[4];

      // Set 0, Binding 5: CoordLUT UBO
      bufferInfos[5].buffer = m_coordLUTUBO.buffer;
      bufferInfos[5].offset = 0;
      bufferInfos[5].range = VK_WHOLE_SIZE;

      writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[5].dstSet = m_set0;
      writes[5].dstBinding = 5;
      writes[5].dstArrayElement = 0;
      writes[5].descriptorCount = 1;
      writes[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[5].pBufferInfo = &bufferInfos[5];

      // === Set 1 ===

      // Set 1, Binding 0: NoiseData SSBO
      bufferInfos[6].buffer = m_noiseDataSSBO.buffer;
      bufferInfos[6].offset = 0;
      bufferInfos[6].range = VK_WHOLE_SIZE;

      writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[6].dstSet = m_set1;
      writes[6].dstBinding = 0;
      writes[6].dstArrayElement = 0;
      writes[6].descriptorCount = 1;
      writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[6].pBufferInfo = &bufferInfos[6];

      // Set 1, Binding 1: SplineData SSBO
      bufferInfos[7].buffer = m_splineDataSSBO.buffer;
      bufferInfos[7].offset = 0;
      bufferInfos[7].range = VK_WHOLE_SIZE;

      writes[7].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[7].dstSet = m_set1;
      writes[7].dstBinding = 1;
      writes[7].dstArrayElement = 0;
      writes[7].descriptorCount = 1;
      writes[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[7].pBufferInfo = &bufferInfos[7];

      // Set 1, Binding 2: BlendedNoise SSBO
      bufferInfos[8].buffer = m_blendedNoiseSSBO.buffer;
      bufferInfos[8].offset = 0;
      bufferInfos[8].range = VK_WHOLE_SIZE;

      writes[8].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[8].dstSet = m_set1;
      writes[8].dstBinding = 2;
      writes[8].dstArrayElement = 0;
      writes[8].descriptorCount = 1;
      writes[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[8].pBufferInfo = &bufferInfos[8];

      // Set 1, Binding 3: EndIsland SSBO
      bufferInfos[9].buffer = m_endIslandSSBO.buffer;
      bufferInfos[9].offset = 0;
      bufferInfos[9].range = VK_WHOLE_SIZE;

      writes[9].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[9].dstSet = m_set1;
      writes[9].dstBinding = 3;
      writes[9].dstArrayElement = 0;
      writes[9].descriptorCount = 1;
      writes[9].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[9].pBufferInfo = &bufferInfos[9];

      // Set 1, Binding 4: PerlinSimplex SSBO
      bufferInfos[10].buffer = m_perlinSimplexSSBO.buffer;
      bufferInfos[10].offset = 0;
      bufferInfos[10].range = VK_WHOLE_SIZE;

      writes[10].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[10].dstSet = m_set1;
      writes[10].dstBinding = 4;
      writes[10].dstArrayElement = 0;
      writes[10].descriptorCount = 1;
      writes[10].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[10].pBufferInfo = &bufferInfos[10];

      auto &resourceSystem = ResourceSystem::instance();
      resourceSystem.updateDescriptorSets(writes, 11);

      GPU_LOG_DEBUG("[IRGpuExecutor] 描述符集更新成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 执行
    // ============================================================================

    GpuResult IRGpuExecutor::execute(int x, int y, int z, float *outResult)
    {
      if (!m_initialized)
      {
        return GpuResult::ErrorNotInitialized;
      }

      // 1. 更新坐标参数
      GpuResult result = updateCoordParams(x, y, z);
      if (result != GpuResult::Success)
        return result;

      // 2. 执行 dispatch
      result = dispatchAndWait();
      if (result != GpuResult::Success)
        return result;

      // 3. 回读结果
      result = readbackResults(outResult, 64);
      return result;
    }

    GpuResult IRGpuExecutor::executePoint(int x, int y, int z, float *outDensity)
    {
      float results[64];
      GpuResult result = execute(x, y, z, results);
      if (result == GpuResult::Success)
      {
        *outDensity = results[0]; // 返回第一个密度值
      }
      return result;
    }

    GpuResult IRGpuExecutor::executeBatch(const int *coords, size_t count, float *outResults)
    {
      if (!m_initialized)
      {
        return GpuResult::ErrorNotInitialized;
      }

      for (size_t i = 0; i < count; i++)
      {
        int x = coords[i * 3 + 0];
        int y = coords[i * 3 + 1];
        int z = coords[i * 3 + 2];

        GpuResult result = executePoint(x, y, z, &outResults[i]);
        if (result != GpuResult::Success)
        {
          return result;
        }
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // 更新坐标参数
    // ============================================================================

    GpuResult IRGpuExecutor::updateCoordParams(int x, int y, int z)
    {
      // 使用 Push Constants 代替 UBO
      // 结构: ivec4 sectionWorldPos + ivec4 absInt + vec4 absFrac + uvec4 outputInfo
      m_pushConstants.sectionWorldPosX = x;
      m_pushConstants.sectionWorldPosY = y;
      m_pushConstants.sectionWorldPosZ = z;
      m_pushConstants.sectionIndex = 0;

      // 模拟双精度: 对于简单测试，整数部分就是坐标本身，小数部分为 0
      m_pushConstants.absIntX = x;
      m_pushConstants.absIntY = y;
      m_pushConstants.absIntZ = z;
      m_pushConstants.regionSlotIndex = 0; // Region Pool 槽位索引

      m_pushConstants.absFracX = 0.0f;
      m_pushConstants.absFracY = 0.0f;
      m_pushConstants.absFracZ = 0.0f;
      m_pushConstants.chunkLocalIdx = 0.0f; // Region 内 Chunk 索引 (0-15)

      // 输出信息
      m_pushConstants.outputSectionIndex = 0; // 单点测试时总是输出到索引 0
      m_pushConstants.pad1 = 0;
      m_pushConstants.pad2 = 0;
      m_pushConstants.pad3 = 0;

      return GpuResult::Success;
    }

    // ============================================================================
    // Dispatch 和等待
    // ============================================================================

    GpuResult IRGpuExecutor::dispatchAndWait()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待上一次执行完成
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
      vkResetFences(device, 1, &m_fence);

      // 重置命令缓冲区
      vkResetCommandBuffer(m_commandBuffer, 0);

      // 开始录制
      VkCommandBufferBeginInfo beginInfo{};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

      // 绑定 Pipeline
      vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);

      // 绑定描述符集
      VkDescriptorSet sets[] = {m_set0, m_set1};
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 0, 2, sets, 0, nullptr);

      // 推送 Push Constants (坐标数据)
      vkCmdPushConstants(m_commandBuffer, m_pipelineLayout,
                         VK_SHADER_STAGE_COMPUTE_BIT, 0,
                         sizeof(m_pushConstants), &m_pushConstants);

      // Dispatch
      // 注意：shader 中 local_size 是动态的 (来自配置)
      // 对于简单测试，使用 1 个 workgroup
      vkCmdDispatch(m_commandBuffer, 1, 1, 1);

      // 内存屏障 (计算 → 传输)
      VkMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      vkCmdPipelineBarrier(m_commandBuffer,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 1, &barrier, 0, nullptr, 0, nullptr);

      // 拷贝结果到 staging buffer
      VkBufferCopy copyRegion{};
      copyRegion.srcOffset = 0;
      copyRegion.dstOffset = 0;
      copyRegion.size = 64 * sizeof(float);
      vkCmdCopyBuffer(m_commandBuffer, m_outputSSBO.buffer, m_stagingBuffer.buffer, 1, &copyRegion);

      // 结束录制
      vkEndCommandBuffer(m_commandBuffer);

      // 提交
      VkSubmitInfo submitInfo{};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      VkResult vkResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);
      if (vkResult != VK_SUCCESS)
      {
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 等待完成
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      return GpuResult::Success;
    }

    // ============================================================================
    // 结果回读
    // ============================================================================

    GpuResult IRGpuExecutor::readbackResults(float *outResult, size_t count)
    {
      auto &resourceSystem = ResourceSystem::instance();

      void *mapped = resourceSystem.mapBuffer(m_stagingBuffer);
      if (!mapped)
      {
        return GpuResult::ErrorBufferAllocationFailed;
      }

      memcpy(outResult, mapped, count * sizeof(float));

      resourceSystem.unmapBuffer(m_stagingBuffer);
      return GpuResult::Success;
    }

    // ============================================================================
    // 关闭
    // ============================================================================

    void IRGpuExecutor::shutdown()
    {
      if (!m_initialized &&
          m_set0Layout == VK_NULL_HANDLE &&
          m_pipeline == VK_NULL_HANDLE)
      {
        return;
      }

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      if (device == VK_NULL_HANDLE)
      {
        m_initialized = false;
        return;
      }

      // 等待 GPU 空闲
      vkDeviceWaitIdle(device);

      // 销毁 Fence
      if (m_fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(device, m_fence, nullptr);
        m_fence = VK_NULL_HANDLE;
      }

      // 销毁命令池 (会自动释放命令缓冲区)
      if (m_commandPool != VK_NULL_HANDLE)
      {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
        m_commandBuffer = VK_NULL_HANDLE;
      }

      // 销毁 Buffers (匹配 worldgen/common/phase2/bindings.glsl.in 布局)
      auto &resourceSystem = ResourceSystem::instance();
      // Set 0 buffers
      resourceSystem.destroyBuffer(m_densityConfigUBO);
      resourceSystem.destroyBuffer(m_interpLayoutUBO);
      resourceSystem.destroyBuffer(m_outputSSBO);
      resourceSystem.destroyBuffer(m_cache2DSSBO);
      resourceSystem.destroyBuffer(m_cache2DLayoutUBO);
      resourceSystem.destroyBuffer(m_coordLUTUBO);
      resourceSystem.destroyBuffer(m_stagingBuffer);
      // Set 1 buffers
      resourceSystem.destroyBuffer(m_noiseDataSSBO);
      resourceSystem.destroyBuffer(m_splineDataSSBO);
      resourceSystem.destroyBuffer(m_blendedNoiseSSBO);
      resourceSystem.destroyBuffer(m_endIslandSSBO);
      resourceSystem.destroyBuffer(m_perlinSimplexSSBO);

      // 销毁 Pipeline
      if (m_pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
      }

      // 销毁 ShaderModule
      if (m_shaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_shaderModule, nullptr);
        m_shaderModule = VK_NULL_HANDLE;
      }

      // 销毁 PipelineLayout
      if (m_pipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
      }

      // 销毁 DescriptorSetLayouts
      if (m_set0Layout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_set0Layout, nullptr);
        m_set0Layout = VK_NULL_HANDLE;
      }
      if (m_set1Layout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_set1Layout, nullptr);
        m_set1Layout = VK_NULL_HANDLE;
      }

      // 描述符集由 DescriptorAllocator 管理，不需要手动释放
      m_set0 = VK_NULL_HANDLE;
      m_set1 = VK_NULL_HANDLE;

      m_initialized = false;
      GPU_LOG_INFO("[IRGpuExecutor] 已关闭");
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
