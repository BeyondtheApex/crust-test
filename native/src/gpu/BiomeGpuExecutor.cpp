/**
 * @file BiomeGpuExecutor.cpp
 * @brief Phase 1.5 Biome GPU 執行器實現
 *
 * 功能:
 * - 從 RegionCache2DPool 讀取 2D Climate 參數
 * - 編譯並執行 Depth IR (3D)
 * - BVH 搜索找到對應的 Biome ID
 * - 輸出每 Section 64 個 biome ID
 */

#include "gpu/BiomeGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "gpu/biome_bvh.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/SectionBatchSSBO.h"
#include "gpu/FlatTaskStructures.h"
#include "gpu/FlatTaskBuilder.h"
#include <cstring>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 常量
    // ============================================================================

    constexpr uint32_t BIOME_LOCAL_SIZE = 64; // 每個 Section 64 個 quarts
    constexpr uint32_t QUARTS_PER_SECTION = 64;

    // ============================================================================
    // 析構
    // ============================================================================

    BiomeGpuExecutor::~BiomeGpuExecutor()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult BiomeGpuExecutor::initialize(
        const BiomeGpuExecutorConfig &config,
        const DensityIR *depthIR,
        const Cache2DAnalysisResult &cache2dResult,
        const BiomeSearchTree &biomeSearchTree)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[BiomeGpuExecutor] Already initialized");
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      if (!core.isInitialized())
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] VulkanCore not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      m_config = config;
      m_layout = config.bufferLayout;
      if (m_layout.maxColumnsPerBatch == 0)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Missing WorldgenBufferLayout; initialize through SectionGpuExecutor");
        return GpuResult::ErrorInvalidParameter;
      }
      m_cache2dAnalysis = &cache2dResult; // 保存引用，用於 Depth IR 編譯
      m_depthNoiseOffset = cache2dResult.getNoiseOffset(IRType::Depth);

      GPU_LOG_INFO("[BiomeGpuExecutor] Initializing: depthNoiseOffset={}, bvhEntries={}",
                   m_depthNoiseOffset, biomeSearchTree.entries.size());

      // 編譯 Depth IR (強制使用 IR，不允許回退)
      if (!depthIR || depthIR->nodes.empty())
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Depth IR is mandatory but not provided");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileDepthIR(depthIR, m_depthNoiseOffset, m_compiledDepthCode))
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to compile Depth IR - IR compilation is mandatory");
        return GpuResult::ErrorShaderCompileFailed;
      }

      m_hasDepthIR = true;
      GPU_LOG_INFO("[BiomeGpuExecutor] Compiled Depth IR: {} nodes", depthIR->nodes.size());

      // 創建資源
      GpuResult result = createBuffers();
      if (result != GpuResult::Success)
        return result;

      result = createShader(biomeSearchTree);
      if (result != GpuResult::Success)
        return result;

      result = createPipeline();
      if (result != GpuResult::Success)
        return result;

      result = updateDescriptors();
      if (result != GpuResult::Success)
        return result;

      m_initialized = true;
      GPU_LOG_INFO("[BiomeGpuExecutor] Initialized successfully");
      return GpuResult::Success;
    }

    // ============================================================================
    // 關閉
    // ============================================================================

    void BiomeGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      vkDeviceWaitIdle(device);

      // 釋放 Vulkan 資源
      if (m_pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
      }
      if (m_pipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
      }
      if (m_shaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_shaderModule, nullptr);
        m_shaderModule = VK_NULL_HANDLE;
      }
      if (m_descriptorPool != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
      }
      if (m_setLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_setLayout, nullptr);
        m_setLayout = VK_NULL_HANDLE;
      }

      // 釋放 SSBO
      auto &resources = ResourceSystem::instance();
      resources.destroyBuffer(m_taskSSBO);
      resources.destroyBuffer(m_prefixSumSSBO);
      resources.destroyBuffer(m_columnInfoSSBO);
      resources.destroyBuffer(m_globalConfigUBO);
      resources.destroyBuffer(m_biomeOutputSSBO);
      resources.destroyBuffer(m_indirectBuffer);
      resources.destroyBuffer(m_biomeBVHSSBO);

      m_regionPool = nullptr;
      m_initialized = false;
      GPU_LOG_INFO("[BiomeGpuExecutor] Shutdown complete");
    }

    // ============================================================================
    // 編譯 Depth IR (使用 Biome Phase 模式)
    // ============================================================================

    bool BiomeGpuExecutor::compileDepthIR(
        const DensityIR *depthIR,
        uint32_t noiseOffset,
        std::string &outCode)
    {
      outCode.clear();

      if (!depthIR || depthIR->nodes.empty())
      {
        return false;
      }

      // 使用 compileDensityFunctionBodyForBiome (啟用 Biome Phase 模式)
      // Cache2D 子樹會使用 readCache2DFromPool() 讀取
      DensityIRCompiler compiler;

      // 設置 Cache 分析結果 (用於 Cache2D 查找)
      if (m_cache2dAnalysis)
      {
        compiler.setCacheAnalysis(m_cache2dAnalysis, nullptr, nullptr, IRType::Depth);
      }

      IRCompileResult result = compiler.compileDensityFunctionBodyForBiome(*depthIR, noiseOffset);

      if (!result.success)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to compile Depth IR: %s",
                      result.errorMessage.c_str());
        return false;
      }

      // 重命名函數: computeDepth -> getClimate_depth
      std::string code = result.glslCode;
      size_t pos = code.find("float computeDepth(int qx, int qy, int qz)");
      if (pos != std::string::npos)
      {
        code.replace(pos, 42, "float getClimate_depth(int qx, int qy, int qz)");
      }

      outCode = code;
      GPU_LOG_INFO("[BiomeGpuExecutor] Compiled Depth IR for Biome Phase: %u nodes, offset=%u",
                   result.nodeCount, noiseOffset);
      return true;
    }

    // ============================================================================
    // 創建緩衝區
    // ============================================================================

    GpuResult BiomeGpuExecutor::createBuffers()
    {
      auto &resources = ResourceSystem::instance();
      GpuResult result;

      // Task SSBO (BiomeSectionTask[])
      {
        size_t size = m_layout.biomeTaskBytes;
        result = resources.createReadbackBuffer(size, &m_taskSSBO);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create Task SSBO");
          return result;
        }
      }

      // PrefixSum SSBO
      {
        size_t size = m_layout.biomePrefixSumBytes;
        result = resources.createReadbackBuffer(size, &m_prefixSumSSBO);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create PrefixSum SSBO");
          return result;
        }
      }

      // ColumnInfo SSBO
      {
        size_t size = m_layout.columnInfoBytes;
        result = resources.createReadbackBuffer(size, &m_columnInfoSSBO);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create ColumnInfo SSBO");
          return result;
        }
      }

      // GlobalConfig UBO
      {
        result = resources.createUniformBuffer(64, &m_globalConfigUBO);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create GlobalConfig UBO");
          return result;
        }
      }

      // Biome Output SSBO
      {
        size_t size = static_cast<size_t>(m_layout.maxSectionsPerBatch) * m_layout.biomeSamplesPerSection * sizeof(uint32_t);
        result = resources.createReadbackBuffer(size, &m_biomeOutputSSBO);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create Biome Output SSBO");
          return result;
        }
      }

      // Indirect Dispatch Buffer
      {
        result = resources.createReadbackBuffer(12, &m_indirectBuffer); // 3 * uint32
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create Indirect Buffer");
          return result;
        }
      }

      GPU_LOG_INFO("[BiomeGpuExecutor] Buffers created successfully");
      return GpuResult::Success;
    }

    // ============================================================================
    // 創建 Shader
    // ============================================================================

    GpuResult BiomeGpuExecutor::createShader(const BiomeSearchTree &biomeSearchTree)
    {
      // ========================================================================
      // 配置 Biome Shader 构建 (使用模板 + define 注入)
      // ========================================================================

      WorldgenShaderBuildDescriptor desc;
      desc.shaderName = "worldgen.biome";
      desc.rootSourceName = "worldgen/biome.comp.glsl.in";
      desc.shaderType = ShaderType::Compute;
      desc.entryPoint = "main";
      desc.dumpGlsl = true;
      desc.dumpGlslPath = "biome_shader_phase15.glsl";
      desc.preprocessOptions.emitLineMarkers = false;

      desc.virtualSource(
          "worldgen/generated/biome_depth.glsl",
          m_compiledDepthCode,
          "generated:biome_depth_ir");

      // 设置模板参数 (通过 ${VAR} 注入)
      desc.define("MIN_WORLD_Y", std::to_string(m_config.minWorldY));
      desc.define("MAX_WORLD_Y", std::to_string(m_config.maxWorldY));
      desc.define("CUSTOM_NOISE_COUNT", std::to_string(m_config.customNoiseCount));
      desc.define("TASK_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::TASKS));
      desc.define("PREFIX_SUM_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::PREFIX_SUM));
      desc.define("COLUMN_INFO_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::COLUMN_INFO));
      desc.define("REGION_POOL_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::REGION_POOL));
      desc.define("OUTPUT_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::OUTPUT));
      desc.define("GLOBAL_CONFIG_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG));
      desc.define("BVH_BINDING", std::to_string(WorldgenDescriptorBindings::Biome::BVH));
      desc.define("BVH_MAX_STACK_SIZE", std::to_string(m_config.bvhStackSize));
      // Cache2D slot size
      {
        uint32_t floatsPerChunk = (11 + m_config.customNoiseCount) * 16;
        uint32_t floatsPerRegion = 16 * floatsPerChunk;
        uint32_t surfaceBytes = 256 * sizeof(int16_t);
        uint32_t skipYBytes = 16 * sizeof(int32_t);
        uint32_t cache2dBytes = floatsPerRegion * sizeof(float);
        uint32_t slotSizeBytes = ((cache2dBytes + surfaceBytes + skipYBytes + 3) / 4) * 4;
        uint32_t slotSizeUints = slotSizeBytes / sizeof(uint32_t);
        desc.define("CACHE2D_SLOT_SIZE_UINTS", std::to_string(slotSizeUints));
      }

      // 构建 Shader
      ShaderBuilder shaderBuilder;
      ShaderBuildResult buildResult = shaderBuilder.build(makeWorldgenShaderBuildRequest(desc));
      if (!buildResult.success)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Biome shader build failed: {}",
                      buildResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_INFO("[BiomeGpuExecutor] Biome shader built: glslHash={}, spirvHash={}, spirvBytes={}",
                   buildResult.glslHash.c_str(),
                   buildResult.spirvHash.c_str(),
                   buildResult.spirvCode.size() * sizeof(uint32_t));

      // 创建 Shader Module
      VkDevice device = VulkanCore::instance().getDevice();
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = buildResult.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = buildResult.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_shaderModule) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 创建 BVH SSBO
      auto &resources = ResourceSystem::instance();
      auto bvhData = packBiomeBVHData(biomeSearchTree, m_config.bvhStackSize);

      GpuResult result = resources.createReadbackBuffer(bvhData.size(), &m_biomeBVHSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create BVH SSBO");
        return result;
      }

      void *mapped = resources.mapBuffer(m_biomeBVHSSBO);
      if (mapped)
      {
        std::memcpy(mapped, bvhData.data(), bvhData.size());
        resources.unmapBuffer(m_biomeBVHSSBO);
      }

      GPU_LOG_INFO("[BiomeGpuExecutor] Shader created: {} bytes GLSL, {} entries BVH, {} bytes BVH data",
                   buildResult.glslCode.size(), biomeSearchTree.entries.size(), bvhData.size());
      return GpuResult::Success;
    }

    // ============================================================================
    // 創建 Pipeline
    // ============================================================================

    GpuResult BiomeGpuExecutor::createPipeline()
    {
      VkDevice device = VulkanCore::instance().getDevice();

      // Descriptor Set Layout
      std::vector<VkDescriptorSetLayoutBinding> bindings = {
          {WorldgenDescriptorBindings::Biome::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::REGION_POOL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {WorldgenDescriptorBindings::Biome::BVH, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      };

      VkDescriptorSetLayoutCreateInfo layoutInfo = {};
      layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
      layoutInfo.pBindings = bindings.data();

      if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_setLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create descriptor set layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // Pipeline Layout
      VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
      pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      pipelineLayoutInfo.setLayoutCount = 1;
      pipelineLayoutInfo.pSetLayouts = &m_setLayout;

      if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // Compute Pipeline
      VkComputePipelineCreateInfo pipelineInfo = {};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipelineInfo.stage.module = m_shaderModule;
      pipelineInfo.stage.pName = "main";
      pipelineInfo.layout = m_pipelineLayout;

      if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create compute pipeline");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // Descriptor Pool
      std::vector<VkDescriptorPoolSize> poolSizes = {
          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6},
          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
      };

      VkDescriptorPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.maxSets = 1;
      poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
      poolInfo.pPoolSizes = poolSizes.data();

      if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to create descriptor pool");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // Allocate Descriptor Set
      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_setLayout;

      if (vkAllocateDescriptorSets(device, &allocInfo, &m_descriptorSet) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Failed to allocate descriptor set");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      GPU_LOG_INFO("[BiomeGpuExecutor] Pipeline created successfully");
      return GpuResult::Success;
    }

    // ============================================================================
    // 更新 Descriptor Set
    // ============================================================================

    GpuResult BiomeGpuExecutor::updateDescriptors()
    {
      VkDevice device = VulkanCore::instance().getDevice();

      std::vector<VkDescriptorBufferInfo> bufferInfos = {
          {m_taskSSBO.buffer, 0, m_taskSSBO.size},
          {m_prefixSumSSBO.buffer, 0, m_prefixSumSSBO.size},
          {m_columnInfoSSBO.buffer, 0, m_columnInfoSSBO.size},
          {VK_NULL_HANDLE, 0, 0}, // RegionPool - 稍後填充
          {m_biomeOutputSSBO.buffer, 0, m_biomeOutputSSBO.size},
          {m_globalConfigUBO.buffer, 0, m_globalConfigUBO.size},
          {m_biomeBVHSSBO.buffer, 0, m_biomeBVHSSBO.size},
      };
      const uint32_t bindings[] = {
          WorldgenDescriptorBindings::Biome::TASKS,
          WorldgenDescriptorBindings::Biome::PREFIX_SUM,
          WorldgenDescriptorBindings::Biome::COLUMN_INFO,
          WorldgenDescriptorBindings::Biome::REGION_POOL,
          WorldgenDescriptorBindings::Biome::OUTPUT,
          WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG,
          WorldgenDescriptorBindings::Biome::BVH,
      };

      // RegionPool binding (可能尚未設置)
      if (m_regionPool && m_regionPool->isInitialized())
      {
        bufferInfos[3] = {m_regionPool->getBuffer(), 0,
                          static_cast<VkDeviceSize>(m_regionPool->getBufferSize())};
      }

      std::vector<VkWriteDescriptorSet> writes;
      for (uint32_t i = 0; i < 7; i++)
      {
        if (bufferInfos[i].buffer == VK_NULL_HANDLE)
          continue;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_descriptorSet;
        write.dstBinding = bindings[i];
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = (bindings[i] == WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                        : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos[i];
        writes.push_back(write);
      }

      if (!writes.empty())
      {
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                               writes.data(), 0, nullptr);
      }

      GPU_LOG_INFO("[BiomeGpuExecutor] Descriptors updated");
      return GpuResult::Success;
    }

    // ============================================================================
    // 設置 RegionPool 並更新 Descriptor Set
    // ============================================================================

    void BiomeGpuExecutor::setRegionCache2DPool(GpuRegionCache2DPool *pool)
    {
      m_regionPool = pool;

      // 立即更新 descriptor set 的 binding 3
      if (m_initialized && m_regionPool && m_regionPool->isInitialized())
      {
        VkDevice device = VulkanCore::instance().getDevice();
        VkDescriptorBufferInfo poolInfo = {
            m_regionPool->getBuffer(),
            0,
            static_cast<VkDeviceSize>(m_regionPool->getBufferSize())};
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_descriptorSet;
        write.dstBinding = WorldgenDescriptorBindings::Biome::REGION_POOL;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &poolInfo;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        GPU_LOG_INFO("[BiomeGpuExecutor] RegionPool descriptor updated, buffer size: {}",
                     m_regionPool->getBufferSize());
      }
    }

    // ============================================================================
    // 上傳任務數據 (從 FlatTaskBuildResult)
    // ============================================================================

    GpuResult BiomeGpuExecutor::uploadTasks(const FlatTaskBuildResult &buildResult)
    {
      return uploadTasksTo(buildResult, m_taskSSBO, m_prefixSumSSBO, m_columnInfoSSBO,
                           m_globalConfigUBO, m_indirectBuffer);
    }

    GpuResult BiomeGpuExecutor::uploadTasksTo(
        const FlatTaskBuildResult &buildResult,
        GpuBuffer &taskSSBO,
        GpuBuffer &prefixSumSSBO,
        GpuBuffer &columnInfoSSBO,
        GpuBuffer &globalConfigUBO,
        GpuBuffer &indirectBuffer)
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      if (buildResult.biomeTasks.empty())
      {
        GPU_LOG_DEBUG("[BiomeGpuExecutor] No biome tasks to upload");
        return GpuResult::Success;
      }

      auto &resources = ResourceSystem::instance();

      // 上傳任務數據
      {
        void *mapped = resources.mapBuffer(taskSSBO);
        if (mapped)
        {
          size_t size = buildResult.biomeTasks.size() * BIOME_SECTION_TASK_SIZE;
          std::memcpy(mapped, buildResult.biomeTasks.data(), size);
          resources.unmapBuffer(taskSSBO);
        }
      }

      // 上傳前綴和
      {
        void *mapped = resources.mapBuffer(prefixSumSSBO);
        if (mapped)
        {
          uint32_t *data = static_cast<uint32_t *>(mapped);
          data[0] = static_cast<uint32_t>(buildResult.biomeTasks.size());
          data[1] = buildResult.totalBiomeQuarts;
          std::memcpy(&data[2], buildResult.biomePrefixSum.data(),
                      buildResult.biomePrefixSum.size() * sizeof(uint32_t));
          resources.unmapBuffer(prefixSumSSBO);
        }
      }

      // 上傳 ColumnInfo (可選 - 如果與 Phase 2 共用 SSBO 則不需要)
      if (!buildResult.columnInfos.empty())
      {
        void *mapped = resources.mapBuffer(columnInfoSSBO);
        if (mapped)
        {
          std::memcpy(mapped, buildResult.columnInfos.data(),
                      buildResult.columnInfos.size() * sizeof(ColumnInfo));
          resources.unmapBuffer(columnInfoSSBO);
        }
      }

      // 上傳全局配置
      {
        void *mapped = resources.mapBuffer(globalConfigUBO);
        if (mapped)
        {
          struct GlobalConfigData
          {
            int32_t minWorldY;
            int32_t maxWorldY;
            int32_t seaLevel;
            uint32_t _pad;
          };
          auto *cfg = static_cast<GlobalConfigData *>(mapped);
          cfg->minWorldY = m_config.minWorldY;
          cfg->maxWorldY = m_config.maxWorldY;
          cfg->seaLevel = m_config.seaLevel;
          cfg->_pad = 0;
          resources.unmapBuffer(globalConfigUBO);
        }
      }

      // 上傳 Indirect Buffer
      {
        void *mapped = resources.mapBuffer(indirectBuffer);
        if (mapped)
        {
          uint32_t *cmd = static_cast<uint32_t *>(mapped);
          cmd[0] = buildResult.biomeDispatch.groupCountX;
          cmd[1] = buildResult.biomeDispatch.groupCountY;
          cmd[2] = buildResult.biomeDispatch.groupCountZ;
          resources.unmapBuffer(indirectBuffer);
        }
      }

      GPU_LOG_DEBUG("[BiomeGpuExecutor] Uploaded {} tasks, {} quarts",
                    buildResult.biomeTasks.size(), buildResult.totalBiomeQuarts);
      return GpuResult::Success;
    }

    // ============================================================================
    // 執行 (使用 FlatTaskBuildResult)
    // ============================================================================

    GpuResult BiomeGpuExecutor::execute(
        const FlatTaskBuildResult &buildResult,
        VkCommandBuffer commandBuffer,
        GpuRegionCache2DPool *regionPool)
    {
      return executeWithResources(buildResult, commandBuffer, regionPool, m_descriptorSet, m_indirectBuffer);
    }

    GpuResult BiomeGpuExecutor::executeWithResources(
        const FlatTaskBuildResult &buildResult,
        VkCommandBuffer commandBuffer,
        GpuRegionCache2DPool *regionPool,
        VkDescriptorSet descriptorSet,
        const GpuBuffer &indirectBuffer)
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      if (buildResult.biomeTasks.empty())
      {
        GPU_LOG_DEBUG("[BiomeGpuExecutor] No tasks to execute");
        return GpuResult::Success;
      }

      // 更新 RegionPool 引用
      if (regionPool != m_regionPool)
      {
        m_regionPool = regionPool;
        if (m_regionPool && m_regionPool->isInitialized())
        {
          VkDevice device = VulkanCore::instance().getDevice();
          VkDescriptorBufferInfo poolInfo = {m_regionPool->getBuffer(), 0,
                                             static_cast<VkDeviceSize>(m_regionPool->getBufferSize())};
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = descriptorSet;
          write.dstBinding = WorldgenDescriptorBindings::Biome::REGION_POOL;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &poolInfo;
          vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        }
      }

      // 綁定 Pipeline 和 Descriptor Set
      vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
      vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);

      // Indirect Dispatch
      vkCmdDispatchIndirect(commandBuffer, indirectBuffer.buffer, indirectBuffer.offset);

      GPU_LOG_DEBUG("[BiomeGpuExecutor] Dispatched: {} tasks, {} quarts",
                    buildResult.biomeTasks.size(), buildResult.totalBiomeQuarts);
      return GpuResult::Success;
    }

    // ============================================================================
    // Readback
    // ============================================================================

    GpuResult BiomeGpuExecutor::readbackResults(size_t sectionCount, uint32_t *outBiomes)
    {
      if (!m_initialized || !m_biomeOutputSSBO.isValid())
      {
        GPU_LOG_ERROR("[BiomeGpuExecutor] Not initialized or invalid SSBO");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0 || !outBiomes)
      {
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      void *mappedData = nullptr;
      vmaMapMemory(allocator, m_biomeOutputSSBO.allocation, &mappedData);

      size_t totalQuarts = sectionCount * QUARTS_PER_SECTION;
      std::memcpy(outBiomes, mappedData, totalQuarts * sizeof(uint32_t));

      vmaUnmapMemory(allocator, m_biomeOutputSSBO.allocation);

      GPU_LOG_DEBUG("[BiomeGpuExecutor] Readback {} sections ({} biomes)",
                    sectionCount, totalQuarts);
      return GpuResult::Success;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
