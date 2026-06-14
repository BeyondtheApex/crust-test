#include "gpu/SectionPipelineResources.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/VulkanCore.h"

#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "gpu/ir_compiler.h"

namespace crust
{
  namespace gpu
  {
    using namespace generator;

    // ---- SectionPipelineResourceView accessor implementations ----

    VkDescriptorSetLayout& SectionPipelineResourceView::set1Layout() const { return *set1LayoutPtr; }
    VkDescriptorSetLayout& SectionPipelineResourceView::phase1InterpSetLayout() const { return *phase1InterpSetLayoutPtr; }
    VkDescriptorSetLayout& SectionPipelineResourceView::phase2SetLayout() const { return *phase2SetLayoutPtr; }
    VkDescriptorSetLayout& SectionPipelineResourceView::phase3SetLayout() const { return *phase3SetLayoutPtr; }
    VkDescriptorSetLayout& SectionPipelineResourceView::beardifierSetLayout() const { return *beardifierSetLayoutPtr; }
    VkPipelineLayout& SectionPipelineResourceView::phase1InterpPipelineLayout() const { return *phase1InterpPipelineLayoutPtr; }
    VkPipelineLayout& SectionPipelineResourceView::phase2PipelineLayout() const { return *phase2PipelineLayoutPtr; }
    VkPipelineLayout& SectionPipelineResourceView::phase2BeardifierPipelineLayout() const { return *phase2BeardifierPipelineLayoutPtr; }
    VkPipelineLayout& SectionPipelineResourceView::phase3PipelineLayout() const { return *phase3PipelineLayoutPtr; }
    VkPipeline& SectionPipelineResourceView::phase1InterpPipeline() const { return *phase1InterpPipelinePtr; }
    VkPipeline& SectionPipelineResourceView::phase2Pipeline() const { return *phase2PipelinePtr; }
    VkPipeline& SectionPipelineResourceView::phase2BeardifierPipeline() const { return *phase2BeardifierPipelinePtr; }
    VkPipeline& SectionPipelineResourceView::phase3Pipeline() const { return *phase3PipelinePtr; }
    VkShaderModule& SectionPipelineResourceView::phase1InterpShaderModule() const { return *phase1InterpShaderModulePtr; }
    VkShaderModule& SectionPipelineResourceView::phase2ShaderModule() const { return *phase2ShaderModulePtr; }
    VkShaderModule& SectionPipelineResourceView::phase2BeardifierShaderModule() const { return *phase2BeardifierShaderModulePtr; }
    VkShaderModule& SectionPipelineResourceView::phase3ShaderModule() const { return *phase3ShaderModulePtr; }
    VkCommandPool& SectionPipelineResourceView::commandPool() const { return *commandPoolPtr; }
    VkDescriptorPool& SectionPipelineResourceView::descriptorPool() const { return *descriptorPoolPtr; }
    VkDescriptorSet& SectionPipelineResourceView::set1Descriptor() const { return *set1DescriptorPtr; }
    MutableGpuResources& SectionPipelineResourceView::res() const { return *resPtr; }
    GpuBuffer& SectionPipelineResourceView::noiseDataSSBO() const { return *noiseDataSSBOPtr; }
    GpuBuffer& SectionPipelineResourceView::splineDataSSBO() const { return *splineDataSSBOPtr; }
    GpuBuffer& SectionPipelineResourceView::blendedNoiseSSBO() const { return *blendedNoiseSSBOPtr; }
    GpuBuffer& SectionPipelineResourceView::endIslandSSBO() const { return *endIslandSSBOPtr; }
    GpuBuffer& SectionPipelineResourceView::perlinSimplexSSBO() const { return *perlinSimplexSSBOPtr; }
    WorldgenBufferLayout& SectionPipelineResourceView::layout() const { return *layoutPtr; }
    SectionGpuExecutorConfig& SectionPipelineResourceView::config() const { return *configPtr; }
    const IRCacheAnalyzer*& SectionPipelineResourceView::cacheAnalyzer() const { return *cacheAnalyzerSlot; }
    GpuRegionCache2DPool*& SectionPipelineResourceView::regionCache2dPool() const { return *regionCache2dPoolSlot; }
    GpuRegionCache2DPool*& SectionPipelineResourceView::regionPool() const { return *regionPoolSlot; }
    std::unique_ptr<AquiferGridGpuExecutor>& SectionPipelineResourceView::aquiferGridExecutor() const { return *aquiferGridExecutorSlot; }
    std::unique_ptr<BiomeGpuExecutor>& SectionPipelineResourceView::biomeGpuExecutor() const { return *biomeGpuExecutorSlot; }
    generator::BiomeSearchTree& SectionPipelineResourceView::biomeSearchTree() const { return *biomeSearchTreePtr; }
    InterpCacheInfo& SectionPipelineResourceView::interpCacheInfo() const { return *interpCacheInfoPtr; }
    bool& SectionPipelineResourceView::hasBeardifier() const { return *hasBeardifierPtr; }
    bool& SectionPipelineResourceView::enableBlockGenerationFlag() const { return *enableBlockGenerationFlagPtr; }
    bool& SectionPipelineResourceView::initializedFlag() const { return *initializedFlagPtr; }
    bool& SectionPipelineResourceView::phase15Initialized() const { return *phase15InitializedPtr; }
    bool& SectionPipelineResourceView::phase25Initialized() const { return *phase25InitializedPtr; }
    uint32_t& SectionPipelineResourceView::densityOutputChannelCount() const { return *densityOutputChannelCountPtr; }
    BlockGenConfig& SectionPipelineResourceView::blockGenConfig() const { return *blockGenConfigPtr; }
    BlockGenBlockIds& SectionPipelineResourceView::blockIds() const { return *blockIdsPtr; }

    // ---- SectionPipelineResources ----

    SectionPipelineResources::SectionPipelineResources(SectionPipelineResourceView view)
        : m_view(view) {}

    static void updateSet1DescriptorsImpl(VkDevice device, VkDescriptorSet set1,
                                          const GpuBuffer &noise, const GpuBuffer &spline,
                                          const GpuBuffer &blended, const GpuBuffer &endIsland,
                                          const GpuBuffer &perlin)
    {
      VkDescriptorBufferInfo bufferInfos[5] = {};
      VkWriteDescriptorSet writes[5] = {};
      int writeCount = 0;

      auto addWrite = [&](uint32_t binding, const GpuBuffer &buf)
      {
        if (buf.isValid())
        {
          bufferInfos[writeCount] = {buf.buffer, 0, buf.size};
          writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          writes[writeCount].dstSet = set1;
          writes[writeCount].dstBinding = binding;
          writes[writeCount].descriptorCount = 1;
          writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          writes[writeCount].pBufferInfo = &bufferInfos[writeCount];
          writeCount++;
        }
      };

      addWrite(0, noise);
      addWrite(1, spline);
      addWrite(2, blended);
      addWrite(3, endIsland);
      addWrite(4, perlin);

      if (writeCount > 0)
      {
        vkUpdateDescriptorSets(device, writeCount, writes, 0, nullptr);
      }
    }

    GpuResult SectionPipelineResources::createDescriptorSetLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // Set 0: 每帧变化的数据 (Phase 2 Shader bindings)
      // 与 worldgen/common/phase2/bindings.glsl.in 中的 Shader 绑定一致:
      // binding 0: DensityConfig (UBO) - 采样配置
      // Set 1: 静态噪声数据 + BVH 数据
      // binding 0-4: 噪声数据 (与 VEGpuExecutor 共享)
      // binding 5: BiomeBVH SSBO (如果启用群系输出)
      std::vector<VkDescriptorSetLayoutBinding> set1Bindings = {
          {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 5: BiomeBVH SSBO
          {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};

      VkDescriptorSetLayoutCreateInfo set1Info = {};
      set1Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set1Info.bindingCount = static_cast<uint32_t>(set1Bindings.size());
      set1Info.pBindings = set1Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set1Info, nullptr, &m_view.set1Layout()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Set 1 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // Phase 1 Interp 专用 Descriptor Set Layout (扁平化架构)
      // ========================================================================

      // ========================================================================
      // Phase 1 Interp 专用 Descriptor Set Layout (扁平化架构)
      // 与 worldgen/common/phase1/bindings.glsl.in 中的 Shader 绑定一致:
      //   binding 0: TaskBuffer SSBO (ColumnInterpTask[])
      //   binding 1: PrefixSumBuffer SSBO (uint32_t[])
      //   binding 2: InterpOutput SSBO (float[] 角点输出)
      //   binding 3: Cache2DPool SSBO (来自 VE 阶段预计算)
      //   binding 4: GlobalConfig UBO (NoiseSettings 等)
      //   binding 5: ColumnInfoBuffer SSBO (用于访问 regionParams)
      // ========================================================================
      std::vector<VkDescriptorSetLayoutBinding> phase1InterpBindings = {
          // binding 0: TaskBuffer SSBO (ColumnInterpTask[])
          {WorldgenDescriptorBindings::Phase1::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 1: PrefixSumBuffer SSBO (uint32_t[])
          {WorldgenDescriptorBindings::Phase1::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: InterpOutput SSBO (float[] 输出)
          {WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: Cache2DPool SSBO (VE 阶段预计算的 Cache2D 数据)
          {WorldgenDescriptorBindings::Phase1::REGION_POOL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 4: GlobalConfig UBO
          {WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 5: ColumnInfoBuffer SSBO (用于访问 regionParams)
          {WorldgenDescriptorBindings::Phase1::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};

      VkDescriptorSetLayoutCreateInfo phase1InterpInfo = {};
      phase1InterpInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      phase1InterpInfo.bindingCount = static_cast<uint32_t>(phase1InterpBindings.size());
      phase1InterpInfo.pBindings = phase1InterpBindings.data();

      if (vkCreateDescriptorSetLayout(device, &phase1InterpInfo, nullptr, &m_view.phase1InterpSetLayout()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 1 Interp set layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("Descriptor set layouts created (Set0, Set1, Phase1Interp)");
      return GpuResult::Success;
    }


    GpuResult SectionPipelineResources::createPipelineLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // ========================================================================
      // Phase 1 Interp 专用 Pipeline Layout (Set 0: Phase 1 Interp 专用, Set 1: 共享噪声数据)
      // ========================================================================
      VkDescriptorSetLayout phase1InterpLayouts[] = {m_view.phase1InterpSetLayout(), m_view.set1Layout()};
      VkPipelineLayoutCreateInfo phase1InterpLayoutInfo = {};
      phase1InterpLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      phase1InterpLayoutInfo.setLayoutCount = 2; // 两个 Set
      phase1InterpLayoutInfo.pSetLayouts = phase1InterpLayouts;
      phase1InterpLayoutInfo.pushConstantRangeCount = 0;
      phase1InterpLayoutInfo.pPushConstantRanges = nullptr;

      if (vkCreatePipelineLayout(device, &phase1InterpLayoutInfo, nullptr, &m_view.phase1InterpPipelineLayout()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 1 Interp pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("Pipeline layout created (Phase1Interp)");
      return GpuResult::Success;
    }


    GpuResult SectionPipelineResources::createBuffers()
    {
      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      // 创建 Command Pool
      VkCommandPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value();

      if (vkCreateCommandPool(device, &poolInfo, nullptr, &m_view.commandPool()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create command pool");
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 分配 Command Buffer
      VkCommandBufferAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_view.commandPool();
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(device, &allocInfo, &m_view.res().commandBuffer) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate command buffer");
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 创建 Fence
      VkFenceCreateInfo fenceInfo = {};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (vkCreateFence(device, &fenceInfo, nullptr, &m_view.res().fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create fence");
        return GpuResult::ErrorFenceSignalFailed;
      }

#if !CRUST_GPU_DEBUG_READBACK
      // 創建 VkEvent 用於 Phase 並行控制
      // 三條並行鏈路: [Phase 1 → Phase 2] | [Phase 1.5] | [Phase 2.5]
      VkEventCreateInfo eventInfo = {};
      eventInfo.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
      eventInfo.flags = 0;

      if (vkCreateEvent(device, &eventInfo, nullptr, &m_view.res().phase1CompleteEvent) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 1 complete event");
        return GpuResult::ErrorFenceSignalFailed;
      }

      if (vkCreateEvent(device, &eventInfo, nullptr, &m_view.res().phase2CompleteEvent) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 2 complete event");
        return GpuResult::ErrorFenceSignalFailed;
      }

      if (vkCreateEvent(device, &eventInfo, nullptr, &m_view.res().phase25CompleteEvent) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 2.5 complete event");
        return GpuResult::ErrorFenceSignalFailed;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] VkEvent created for Phase parallel control (3 events)");
#endif

      // 创建 Descriptor Pool (容量随 layout 的 maxColumnsPerBatch 自动缩放)
      const uint32_t dpScale = std::max<uint32_t>(64u, m_view.layout().maxColumnsPerBatch);
      VkDescriptorPoolSize poolSizes[] = {
          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, dpScale},
          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, dpScale * 4}};

      VkDescriptorPoolCreateInfo dpInfo = {};
      dpInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      dpInfo.maxSets = dpScale;
      dpInfo.poolSizeCount = 2;
      dpInfo.pPoolSizes = poolSizes;

      if (vkCreateDescriptorPool(device, &dpInfo, nullptr, &m_view.descriptorPool()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create descriptor pool");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // NOTE: Phase 1 Cache2D Descriptor Set 已移除（VE 阶段处理）

      // 分配 Phase 1 Interp Descriptor Set
      VkDescriptorSetAllocateInfo phase1InterpAllocInfo = {};
      phase1InterpAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      phase1InterpAllocInfo.descriptorPool = m_view.descriptorPool();
      phase1InterpAllocInfo.descriptorSetCount = 1;
      phase1InterpAllocInfo.pSetLayouts = &m_view.phase1InterpSetLayout();

      if (vkAllocateDescriptorSets(device, &phase1InterpAllocInfo, &m_view.res().phase1InterpDescriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate Phase 1 Interp descriptor");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      GPU_LOG_DEBUG("Buffers and command resources created");
      return GpuResult::Success;
    }


    GpuResult SectionPipelineResources::uploadNoiseData(const DensityIR &ir)
    {
      auto &resources = ResourceSystem::instance();
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 使用 GpuDataPacker 打包噪声数据 (静态方法)
      auto noiseData = GpuDataPacker::packNoiseData(ir);
      auto splineData = GpuDataPacker::packSplineData(ir);
      auto blendedData = GpuDataPacker::packBlendedNoiseData(ir);
      auto endIslandData = GpuDataPacker::packEndIslandNoiseData(ir);
      auto perlinData = GpuDataPacker::packPerlinSimplexNoiseData(ir);

      // 创建所有需要的 SSBO
      if (!noiseData.empty())
      {
        GpuResult result = resources.createStorageBuffer(noiseData.size(), &m_view.noiseDataSSBO());
        if (result != GpuResult::Success)
          return result;
      }

      if (!splineData.empty())
      {
        GpuResult result = resources.createStorageBuffer(splineData.size(), &m_view.splineDataSSBO());
        if (result != GpuResult::Success)
          return result;
      }

      if (!blendedData.empty())
      {
        GpuResult result = resources.createStorageBuffer(blendedData.size(), &m_view.blendedNoiseSSBO());
        if (result != GpuResult::Success)
          return result;
      }

      if (!endIslandData.empty())
      {
        GpuResult result = resources.createStorageBuffer(endIslandData.size(), &m_view.endIslandSSBO());
        if (result != GpuResult::Success)
          return result;
      }

      if (!perlinData.empty())
      {
        GpuResult result = resources.createStorageBuffer(perlinData.size(), &m_view.perlinSimplexSSBO());
        if (result != GpuResult::Success)
          return result;
      }

      // ==========================================================================
      // 使用 Staging Buffer 上传数据
      // ==========================================================================

      // 计算总上传数据量
      size_t totalUploadSize = noiseData.size() + splineData.size() + blendedData.size() + endIslandData.size() + perlinData.size();

      if (totalUploadSize > 0)
      {
        // 开始录制 command buffer
        vkResetCommandBuffer(m_view.res().commandBuffer, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        if (vkBeginCommandBuffer(m_view.res().commandBuffer, &beginInfo) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("Failed to begin command buffer for noise data upload");
          return GpuResult::ErrorCommandBufferFailed;
        }

        // 上传每种噪声数据
        GpuResult uploadResult = GpuResult::Success;

        if (!noiseData.empty() && m_view.noiseDataSSBO().isValid())
        {
          uploadResult = resources.uploadToBuffer(m_view.res().commandBuffer,
                                                  noiseData.data(), noiseData.size(), m_view.noiseDataSSBO().buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload noise data");
            return uploadResult;
          }
        }

        if (!splineData.empty() && m_view.splineDataSSBO().isValid())
        {
          uploadResult = resources.uploadToBuffer(m_view.res().commandBuffer,
                                                  splineData.data(), splineData.size(), m_view.splineDataSSBO().buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload spline data");
            return uploadResult;
          }
        }

        if (!blendedData.empty() && m_view.blendedNoiseSSBO().isValid())
        {
          uploadResult = resources.uploadToBuffer(m_view.res().commandBuffer,
                                                  blendedData.data(), blendedData.size(), m_view.blendedNoiseSSBO().buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload blended noise data");
            return uploadResult;
          }
        }

        if (!endIslandData.empty() && m_view.endIslandSSBO().isValid())
        {
          uploadResult = resources.uploadToBuffer(m_view.res().commandBuffer,
                                                  endIslandData.data(), endIslandData.size(), m_view.endIslandSSBO().buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload end island data");
            return uploadResult;
          }
        }

        if (!perlinData.empty() && m_view.perlinSimplexSSBO().isValid())
        {
          uploadResult = resources.uploadToBuffer(m_view.res().commandBuffer,
                                                  perlinData.data(), perlinData.size(), m_view.perlinSimplexSSBO().buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload perlin/simplex data");
            return uploadResult;
          }
        }

        // 结束 command buffer
        vkEndCommandBuffer(m_view.res().commandBuffer);

        // 提交并等待完成
        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &m_view.res().commandBuffer;

        vkResetFences(device, 1, &m_view.res().fence);
        if (vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_view.res().fence) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("Failed to submit noise data upload command");
          return GpuResult::ErrorSubmitFailed;
        }

        vkWaitForFences(device, 1, &m_view.res().fence, VK_TRUE, UINT64_MAX);

        GPU_LOG_INFO("[SectionGpuExecutor] Noise data uploaded: {} KB total "
                     "(noise={} KB, spline={} KB, blended={} KB, endIsland={} KB, perlin={} KB)",
                     totalUploadSize / 1024,
                     noiseData.size() / 1024, splineData.size() / 1024,
                     blendedData.size() / 1024, endIslandData.size() / 1024,
                     perlinData.size() / 1024);
      }

      // 分配 Set 1 Descriptor
      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_view.descriptorPool();
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_view.set1Layout();

      if (vkAllocateDescriptorSets(core.getDevice(), &allocInfo, &m_view.set1Descriptor()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate Set 1 descriptor");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // 更新 Set 1 Descriptor (绑定噪声数据)
      updateSet1DescriptorsImpl(core.getDevice(), m_view.set1Descriptor(),
                                m_view.noiseDataSSBO(), m_view.splineDataSSBO(), m_view.blendedNoiseSSBO(),
                                m_view.endIslandSSBO(), m_view.perlinSimplexSSBO());

      // ==========================================================================
      // Biome 初始化已移至 initialize() 函数，使用原始 ir 参数
      // ==========================================================================

      GPU_LOG_DEBUG("Noise data uploaded");
      return GpuResult::Success;
    }




    GpuResult SectionPipelineResources::createTwoPhaseResources(const generator::DensityIR &ir)
    {
      GPU_LOG_INFO("[SectionGpuExecutor] Creating two-phase dispatch resources...");

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 编译 IR 获取 Phase 1 Shader 代码
      DensityIRCompiler compiler;
      IRCompilerConfig compilerConfig;

      // 设置 NoiseSettings 配置
      compilerConfig.noiseSettings.noiseSizeHorizontal = m_view.config().noiseSizeHorizontal;
      compilerConfig.noiseSettings.noiseSizeVertical = m_view.config().noiseSizeVertical;
      compilerConfig.noiseSettings.height = m_view.config().worldHeight;
      compilerConfig.noiseSettings.minY = m_view.config().minWorldY;
      compilerConfig.maxSectionsPerBatch = m_view.layout().maxSectionsPerBatch;

      // DEBUG: InterpCache 原始值调试输出 (已禁用)
      compilerConfig.debugOutputInterpCacheRaw = false;
      // GPU_LOG_INFO("[SectionGpuExecutor] DEBUG: debugOutputInterpCacheRaw = true");

      // 检查是否有 Aquifer/OreVein/Climate IR，启用对应的噪声输出
      bool hasAquiferIR = false;
      bool hasOreVeinIR = false;
      bool hasClimateIR = false;
      for (int i = 0; i < 4; i++)
      {
        if (m_view.aquiferNoiseIRs()[i])
          hasAquiferIR = true;
      }
      for (int i = 0; i < 3; i++)
      {
        if (m_view.oreVeinNoiseIRs()[i])
          hasOreVeinIR = true;
      }
      for (int i = 0; i < 6; i++)
      {
        if (m_view.climateIRs()[i])
          hasClimateIR = true;
      }
      compilerConfig.enableAquiferNoiseOutput = hasAquiferIR;
      compilerConfig.enableOreVeinNoiseOutput = hasOreVeinIR;

      // ========================================================================
      // Phase 2 多通道輸出配置 (veinToggle/veinRidged)
      // 當 veinToggle 或 veinRidged IR 存在時，Phase 2 會同時輸出這些 per-block 值
      // Phase 3 直接讀取 per-block 值
      // ========================================================================
      bool hasVeinToggleIR = (m_view.oreVeinNoiseIRs()[0] != nullptr);
      bool hasVeinRidgedIR = (m_view.oreVeinNoiseIRs()[1] != nullptr);
      if (hasVeinToggleIR || hasVeinRidgedIR)
      {
        compilerConfig.enableVeinOutputChannels = true;
        compilerConfig.veinToggleIR = m_view.oreVeinNoiseIRs()[0]; // veinToggle
        compilerConfig.veinRidgedIR = m_view.oreVeinNoiseIRs()[1]; // veinRidged
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 vein output enabled: veinToggle={}, veinRidged={}",
                     hasVeinToggleIR, hasVeinRidgedIR);
      }

      // 注意: Biome 計算已移至獨立的 Phase 1.5 BiomeGpuExecutor
      // Phase 2 不再處理群系
      compilerConfig.enableBiomeOutput = false;

      compiler.setConfig(compilerConfig);

      // 设置 Aquifer/OreVein IR (如果有)
      if (hasAquiferIR || hasOreVeinIR)
      {
        compiler.setAquiferOreVeinIRs(m_view.aquiferNoiseIRs(), m_view.oreVeinNoiseIRs());
        GPU_LOG_INFO("[SectionGpuExecutor] Aquifer/OreVein noise enabled: Aquifer={}, OreVein={}",
                     hasAquiferIR, hasOreVeinIR);
      }

      // 设置 Climate IR 和噪声偏移量 (如果有)
      if (hasClimateIR)
      {
        compiler.setClimateIRs(m_view.climateIRs());
        compiler.setClimateNoiseOffsets(m_view.climateIRNoiseOffsets());
        GPU_LOG_INFO("[SectionGpuExecutor] Climate IR enabled (depth nodes={})",
                     m_view.climateIRs()[4] ? m_view.climateIRs()[4]->nodes.size() : 0);
      }

      // 设置全局缓存分析 (如果有)
      if (m_view.cacheAnalyzer())
      {
        compiler.setCacheAnalysis(&m_view.cacheAnalyzer()->getCache2DResult(),
                                  &m_view.cacheAnalyzer()->getCache3DResult(),
                                  &m_view.cacheAnalyzer()->getIRSet(),
                                  IRType::FinalDensity);
        GPU_LOG_INFO("[SectionGpuExecutor] Cache analysis enabled: %u custom Cache2D, %zu interp, %zu cacheAll",
                     m_view.cacheAnalyzer()->getCustomCache2DCount(),
                     m_view.cacheAnalyzer()->getCache3DResult().interpEntries.size(),
                     m_view.cacheAnalyzer()->getCache3DResult().cacheAllEntries.size());
      }

      auto compileResult = compiler.compile(ir);
      if (!compileResult.success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile IR: {}",
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 更新配置
      m_view.config().customCache2dCount = compileResult.cache2dLayout.customNoiseCount;
      m_view.config().interpolatedNodeCount = compileResult.interpLayout.interpNodeCount;
      m_view.config().cacheAllInCellNodeCount = compileResult.cacheAllLayout.cacheAllNodeCount;

      GPU_LOG_INFO("[SectionGpuExecutor] Cache analysis: 2D custom={}, Interp={}, CacheAll={}",
                   m_view.config().customCache2dCount, m_view.config().interpolatedNodeCount,
                   m_view.config().cacheAllInCellNodeCount);

      // ========================================================================
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段 (VerticalExistenceGpuExecutor)
      //       Cache2D 数据直接从 GpuCache2DPool 读取
      // ========================================================================

      // ========================================================================
      // Phase 1 Interpolated Shader (如果有 Interpolated 节点)
      // ========================================================================

      if (!compileResult.phase1InterpGlslCode.empty() && compileResult.hasInterpolatedCache)
      {
        if (compileResult.phase1InterpSpirvCode.empty())
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1 (Interp) SPIR-V missing from IR compiler result");
          return GpuResult::ErrorShaderCompileFailed;
        }

        VkShaderModuleCreateInfo moduleInfo = {};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = compileResult.phase1InterpSpirvCode.size() * sizeof(uint32_t);
        moduleInfo.pCode = compileResult.phase1InterpSpirvCode.data();

        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_view.phase1InterpShaderModule()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 (Interp) shader module");
          return GpuResult::ErrorShaderCompileFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp shader ready: glslHash={}, spirvHash={}, spirvBytes={}",
                     compileResult.phase1InterpGlslHash.c_str(),
                     compileResult.phase1InterpSpirvHash.c_str(),
                     compileResult.phase1InterpSpirvCode.size() * sizeof(uint32_t));

        VkComputePipelineCreateInfo pipelineInfo = {};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = m_view.phase1InterpShaderModule();
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = m_view.phase1InterpPipelineLayout(); // 使用 Phase 1 Interp 独立的 Pipeline Layout

        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                     nullptr, &m_view.phase1InterpPipeline()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 (Interp) pipeline");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // 创建 Interpolated SSBO (扁平化架构)
        // 大小: 估算最大角点数 * interpNodeCount * sizeof(float)
        // 最大角点数 = MAX_COLUMNS_PER_BATCH * (cellCountXZ+1)^2 * (maxCellCountY+1)
        const auto &interpLayout = compileResult.interpLayout;
        size_t interpFloatsPerNode = interpLayout.getFloatsPerNode();

        // 估算最大角点数 (单节点)
        // cellCountXZ = 16 / cellWidth = 4 (默认)
        // maxCellCountY = worldHeight / cellHeight = 384 / 8 = 48 (默认)
        // 每 Column 最大角点数 = (4+1)^2 * (48+1) = 25 * 49 = 1225
        uint32_t maxCornersPerColumn = (interpLayout.cellCountXZ + 1) *
                                       (interpLayout.cellCountXZ + 1) *
                                       (interpLayout.activeCellCountY + 1);
        size_t maxTotalCorners = maxCornersPerColumn * m_view.layout().maxColumnsPerBatch;
        size_t interpSsboSize = m_view.layout().phase1InterpBytes(
            interpLayout.cellCountXZ,
            interpLayout.activeCellCountY,
            interpLayout.interpNodeCount);

        if (interpSsboSize > 0)
        {
          // 中間數據 SSBO: Debug 模式使用 HostCached (可讀回)，Production 使用 DeviceLocal (性能最優)
#if CRUST_GPU_DEBUG_READBACK
          BufferUsage interpCacheUsage = BufferUsage::StorageBuffer | BufferUsage::HostCached;
#else
          BufferUsage interpCacheUsage = BufferUsage::StorageBuffer | BufferUsage::DeviceLocal;
#endif
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              interpSsboSize,
              interpCacheUsage,
              &m_view.res().interpCacheSSBO);

          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Interpolated SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] Interpolated SSBO (flat): {} KB ({} max corners × {} nodes)",
                       interpSsboSize / 1024, maxTotalCorners, interpLayout.interpNodeCount);

          // 保存布局信息供調試讀回使用
          m_view.interpCacheInfo().cellCountXZ = interpLayout.cellCountXZ;
          m_view.interpCacheInfo().cellWidth = interpLayout.cellWidth;
          m_view.interpCacheInfo().cellHeight = interpLayout.cellHeight;
          m_view.interpCacheInfo().minCellY = interpLayout.minCellY;
          m_view.interpCacheInfo().activeCellCountY = interpLayout.activeCellCountY;
          m_view.interpCacheInfo().totalSlices = interpLayout.totalSlices;
          m_view.interpCacheInfo().sliceSize = interpLayout.sliceSize;
          m_view.interpCacheInfo().floatsPerNode = static_cast<uint32_t>(interpFloatsPerNode);
          m_view.interpCacheInfo().interpNodeCount = interpLayout.interpNodeCount;
          m_view.interpCacheInfo().ssboSize = interpSsboSize;
          m_view.interpCacheInfo().maxColumns = m_view.layout().maxColumnsPerBatch;
        }

        // ====================================================================
        // 创建扁平化架构所需的 SSBO 和 UBO
        // ====================================================================

        // Task SSBO: 存储 ColumnInterpTask[]
        // 每个任务 80 字节 (COLUMN_INTERP_TASK_SIZE)
        {
          size_t taskSsboSize = m_view.layout().phase1TaskBytes;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              taskSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().phase1TaskSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 Task SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Task SSBO: {} KB", taskSsboSize / 1024);
        }

        // PrefixSum SSBO: { uint taskCount; uint totalItems; uint prefixSum[taskCount + 1]; }
        {
          // Header (2 uints) + prefixSum array (MAX_COLUMNS + 1 uints)
          size_t prefixSumSize = m_view.layout().phase1PrefixSumBytes;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              prefixSumSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().phase1PrefixSumSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 PrefixSum SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 PrefixSum SSBO: {} bytes (header + array)", prefixSumSize);
        }

        // Indirect Dispatch 缓冲: VkDispatchIndirectCommand (12 bytes)
        {
          size_t indirectSize = sizeof(uint32_t) * 3; // groupCountX, groupCountY, groupCountZ
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              indirectSize,
              BufferUsage::IndirectBuffer | BufferUsage::HostVisible,
              &m_view.res().phase1IndirectBuffer);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 Indirect buffer");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Indirect buffer: {} bytes", indirectSize);
        }

        // GlobalConfig UBO: 存储 cellWidth, cellHeight, cellCountXZ, interpNodeCount, ...
        {
          // 結構: { cellWidth, cellHeight, cellCountXZ, interpNodeCount, totalFloatsPerSlot, fixedNoiseCount, pad0, pad1 }
          size_t configSize = 64; // 足够存储配置数据 (std140 對齊)
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              configSize,
              BufferUsage::UniformBuffer | BufferUsage::HostVisible,
              &m_view.res().phase1GlobalConfigUBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 GlobalConfig UBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 GlobalConfig UBO: {} bytes", configSize);
        }

        // ColumnInfo SSBO: 供 Phase 2 查找 Interp 数据
        {
          size_t columnInfoSize = m_view.layout().columnInfoBytes;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              columnInfoSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().columnInfoSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create ColumnInfo SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] ColumnInfo SSBO: {} bytes", columnInfoSize);
        }
      }

      // ========================================================================
      // CacheAllInCell SSBO (如果有 CacheAllInCell 节点)
      // ========================================================================

      if (compileResult.hasCacheAllInCell)
      {
        const auto &cacheAllLayout = compileResult.cacheAllLayout;
        size_t cacheAllFloatsPerNode = cacheAllLayout.getFloatsPerNode();
        size_t cacheAllSsboSize = m_view.layout().cacheAllInCellBytes(
            cacheAllLayout.cacheAllNodeCount,
            cacheAllFloatsPerNode);

        if (cacheAllSsboSize > 0)
        {
          // 中間緩存 SSBO: 使用 DeviceLocal (純 GPU 內部數據)
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              cacheAllSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::DeviceLocal,
              &m_view.res().cacheAllInCellSSBO);

          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create CacheAllInCell SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] CacheAllInCell SSBO: {} KB ({} nodes × {} floats/node)",
                       cacheAllSsboSize / 1024, cacheAllLayout.cacheAllNodeCount, cacheAllFloatsPerNode);
        }
      }

      // ========================================================================
      // Phase 3 直接讀取 Phase 2 的 per-block 輸出，不再需要三線性插值
      // ========================================================================

      // Phase 2 per-block 模式: 每個 Section 輸出 4096 個值
      uint32_t totalPoints = m_view.layout().blocksPerSection; // 16×16×16 per-block evaluation

      // ========================================================================
      // Density 输出 SSBO (Phase 2 → Phase 3)
      // ========================================================================

      // Density SSBO: 4096 × maxSections × channels × sizeof(float)
      // Phase 2 输出 per-block 密度值，Phase 3 直接读取
      // 通道布局: [density...][veinToggle...][veinRidged...] (如果啟用多通道)
      {
        // 計算通道數: 基本 density + 可選的 veinToggle + veinRidged
        uint32_t channelCount = 1; // density
        if (compilerConfig.enableVeinOutputChannels)
        {
          channelCount = 3; // density + veinToggle + veinRidged
        }

        size_t densitySsboSize = m_view.layout().densityOutputBytesFor(channelCount);

        // 中間數據 SSBO: Debug 模式使用 ReadbackBuffer (可讀回)，Production 使用 DeviceLocal (性能最優)
#if CRUST_GPU_DEBUG_READBACK
        GpuResult bufferResult = ResourceSystem::instance().createReadbackBuffer(
            densitySsboSize,
            &m_view.res().densityOutputSSBO);
#else
        GpuResult bufferResult = ResourceSystem::instance().createBuffer(
            densitySsboSize,
            BufferUsage::StorageBuffer | BufferUsage::DeviceLocal,
            &m_view.res().densityOutputSSBO);
#endif

        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Density output SSBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Density output SSBO: {} KB ({} points × {} sections × {} channels)",
                     densitySsboSize / 1024, totalPoints, m_view.layout().maxSectionsPerBatch, channelCount);

        // 記錄多通道配置供 Phase 3 使用
        m_view.densityOutputChannelCount() = channelCount;
      }

      // ========================================================================
      // Phase 2: Density Shader (使用 Cache2D 计算密度)
      // ========================================================================

      if (!compileResult.glslCode.empty())
      {
        if (compileResult.spirvCode.empty())
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2 SPIR-V missing from IR compiler result");
          return GpuResult::ErrorShaderCompileFailed;
        }

        VkShaderModuleCreateInfo moduleInfo = {};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = compileResult.spirvCode.size() * sizeof(uint32_t);
        moduleInfo.pCode = compileResult.spirvCode.data();

        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_view.phase2ShaderModule()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 shader module");
          return GpuResult::ErrorShaderCompileFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 shader ready: glslHash={}, spirvHash={}, spirvBytes={}",
                     compileResult.glslHash.c_str(),
                     compileResult.spirvHash.c_str(),
                     compileResult.spirvCode.size() * sizeof(uint32_t));

        // ====================================================================
        // Phase 2 扁平化架构 Descriptor Set Layout
        // 与 worldgen/common/phase2/bindings.glsl.in 中的 Shader 绑定一致:
        //   binding 0: SectionTaskBuffer SSBO (SectionDensityTask[])
        //   binding 1: PrefixSumBuffer SSBO ({taskCount, totalItems, prefixSum[]})
        //   binding 2: ColumnInfoBuffer SSBO (ColumnInfo[])
        //   binding 3: InterpCache SSBO (来自 Phase 1)
        //   binding 4: Cache2DData SSBO (来自 VE 预计算)
        //   binding 5: DensityOutput SSBO
        //   binding 6: GlobalConfig UBO
        //   binding 7: CacheAllInCell SSBO (可选)
        //   binding 8: BiomeOutput SSBO (可选, 启用群系输出时)
        // ====================================================================
        std::vector<VkDescriptorSetLayoutBinding> phase2Bindings = {
            // binding 0: SectionTaskBuffer SSBO
            {WorldgenDescriptorBindings::Phase2::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 1: PrefixSumBuffer SSBO
            {WorldgenDescriptorBindings::Phase2::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 2: ColumnInfoBuffer SSBO
            {WorldgenDescriptorBindings::Phase2::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 3: InterpCache SSBO
            {WorldgenDescriptorBindings::Phase2::INTERP_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 4: Cache2DData SSBO
            {WorldgenDescriptorBindings::Phase2::REGION_POOL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 5: DensityOutput SSBO
            {WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 6: GlobalConfig UBO
            {WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };

        // 可选: CacheAllInCell (binding 7)
        if (m_view.res().cacheAllInCellSSBO.isValid())
        {
          phase2Bindings.push_back({WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }

        // 注意: BiomeOutput 已移至 Phase 1.5 BiomeGpuExecutor

        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<uint32_t>(phase2Bindings.size());
        layoutInfo.pBindings = phase2Bindings.data();

        if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_view.phase2SetLayout()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 descriptor set layout");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // Phase 2 扁平化 Pipeline Layout (不需要 Push Constants)
        // - Set 0: Phase 2 扁平化任务资源
        // - Set 1: 静态噪声数据
        VkDescriptorSetLayout phase2Layouts[] = {m_view.phase2SetLayout(), m_view.set1Layout()};

        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 2; // Set 0 + Set 1
        pipelineLayoutInfo.pSetLayouts = phase2Layouts;
        pipelineLayoutInfo.pushConstantRangeCount = 0; // 扁平化架构不需要 Push Constants
        pipelineLayoutInfo.pPushConstantRanges = nullptr;

        if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_view.phase2PipelineLayout()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 pipeline layout");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // 创建 Phase 2 Pipeline
        VkComputePipelineCreateInfo pipelineInfo = {};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = m_view.phase2ShaderModule();
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = m_view.phase2PipelineLayout();

        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                     nullptr, &m_view.phase2Pipeline()) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 pipeline");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Pipeline created (bindings: {})", phase2Bindings.size());

        // ====================================================================
        // Beardifier 变体 (Phase 2 + Set 2 结构数据)
        // ====================================================================
        m_view.hasBeardifier() = compileResult.hasBeardifier;

        if (m_view.hasBeardifier() && !compileResult.phase2BeardifierCode.empty())
        {
          if (compileResult.phase2BeardifierSpirvCode.empty())
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Beardifier SPIR-V missing from IR compiler result");
            return GpuResult::ErrorShaderCompileFailed;
          }

          VkShaderModuleCreateInfo beardModuleInfo = {};
          beardModuleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
          beardModuleInfo.codeSize = compileResult.phase2BeardifierSpirvCode.size() * sizeof(uint32_t);
          beardModuleInfo.pCode = compileResult.phase2BeardifierSpirvCode.data();

          if (vkCreateShaderModule(device, &beardModuleInfo, nullptr, &m_view.phase2BeardifierShaderModule()) != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Beardifier shader module");
            return GpuResult::ErrorShaderCompileFailed;
          }

          // Set 2 Layout: binding 0 = Beardifier SSBO
          VkDescriptorSetLayoutBinding beardBinding = {};
          beardBinding.binding = 0;
          beardBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          beardBinding.descriptorCount = 1;
          beardBinding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

          VkDescriptorSetLayoutCreateInfo beardLayoutInfo = {};
          beardLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
          beardLayoutInfo.bindingCount = 1;
          beardLayoutInfo.pBindings = &beardBinding;

          if (vkCreateDescriptorSetLayout(device, &beardLayoutInfo, nullptr, &m_view.beardifierSetLayout()) != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Beardifier set layout");
            return GpuResult::ErrorPipelineCreateFailed;
          }

          // Beardifier Pipeline Layout: Set 0 (phase2) + Set 1 (noise) + Set 2 (beardifier)
          VkDescriptorSetLayout beardPipelineLayouts[] = {m_view.phase2SetLayout(), m_view.set1Layout(), m_view.beardifierSetLayout()};

          VkPipelineLayoutCreateInfo beardPLInfo = {};
          beardPLInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
          beardPLInfo.setLayoutCount = 3;
          beardPLInfo.pSetLayouts = beardPipelineLayouts;

          if (vkCreatePipelineLayout(device, &beardPLInfo, nullptr, &m_view.phase2BeardifierPipelineLayout()) != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Beardifier pipeline layout");
            return GpuResult::ErrorPipelineCreateFailed;
          }

          // Beardifier Pipeline
          VkComputePipelineCreateInfo beardPipelineInfo = {};
          beardPipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
          beardPipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
          beardPipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
          beardPipelineInfo.stage.module = m_view.phase2BeardifierShaderModule();
          beardPipelineInfo.stage.pName = "main";
          beardPipelineInfo.layout = m_view.phase2BeardifierPipelineLayout();

          if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &beardPipelineInfo,
                                       nullptr, &m_view.phase2BeardifierPipeline()) != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Beardifier pipeline");
            return GpuResult::ErrorPipelineCreateFailed;
          }

          // 分配 Beardifier SSBO (最大容量: header + MAX_RIGIDS * 32 + MAX_JUNCTIONS * 12)
          constexpr size_t BEARD_HEADER_SIZE = 16; // 4 × uint32
          constexpr size_t BEARD_SSBO_MAX_SIZE = BEARD_HEADER_SIZE
              + SectionBatchLimits::MAX_RIGIDS_PER_BATCH * sizeof(BeardifierRigid)
              + SectionBatchLimits::MAX_JUNCTIONS_PER_BATCH * sizeof(BeardifierJunction);

          GpuResult bufResult = ResourceSystem::instance().createBuffer(
              BEARD_SSBO_MAX_SIZE,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().beardifierSSBO);
          if (bufResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Beardifier SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] Beardifier variant created: glslHash={}, spirvHash={}, spirvBytes={}, SSBO {} bytes",
                       compileResult.phase2BeardifierGlslHash.c_str(),
                       compileResult.phase2BeardifierSpirvHash.c_str(),
                       compileResult.phase2BeardifierSpirvCode.size() * sizeof(uint32_t),
                       BEARD_SSBO_MAX_SIZE);
        }

        // ====================================================================
        // 创建 Phase 2 扁平化架构所需的 SSBO 和 UBO
        // ====================================================================

        // Task SSBO: 存储 SectionDensityTask[]
        // 每个任务 32 字节 (SECTION_DENSITY_TASK_SIZE)
        {
          size_t taskSsboSize = m_view.layout().phase2TaskBytes;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              taskSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().phase2TaskSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 Task SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Task SSBO: {} KB ({} tasks × {} bytes)",
                       taskSsboSize / 1024, m_view.layout().maxSectionsPerBatch, SECTION_DENSITY_TASK_SIZE);
        }

        // PrefixSum SSBO: { uint taskCount; uint totalItems; uint prefixSum[taskCount + 1]; }
        {
          // Header (2 uints) + prefixSum array (MAX_SECTIONS + 1 uints)
          size_t prefixSumSize = m_view.layout().phase2PrefixSumBytes;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              prefixSumSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_view.res().phase2PrefixSumSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 PrefixSum SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 PrefixSum SSBO: {} bytes (header + array)", prefixSumSize);
        }

        // Indirect Dispatch 缓冲: VkDispatchIndirectCommand (12 bytes)
        {
          size_t indirectSize = sizeof(uint32_t) * 3; // groupCountX, groupCountY, groupCountZ
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              indirectSize,
              BufferUsage::IndirectBuffer | BufferUsage::HostVisible,
              &m_view.res().phase2IndirectBuffer);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 Indirect buffer");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Indirect buffer: {} bytes", indirectSize);
        }

        // GlobalConfig UBO: 存储 Phase 2 全局配置
        {
          // 結構与 worldgen/common/phase2/bindings.glsl.in 中的 GlobalConfig 定義一致:
          // layout(std140, set = 0, binding = 6) uniform GlobalConfig {
          //     uint cellWidth;          // Cell 宽度 (4, 8, 12, 16)
          //     uint cellHeight;         // Cell 高度 (4, 8, 12, 16)
          //     uint cellCountXZ;        // 16 / cellWidth
          //     uint interpNodeCount;    // Interpolated 节点数量
          //     uint pointsX;            // 16 (per-block 模式, 保留用於佈局對齊)
          //     uint pointsY;            // 16
          //     uint pointsZ;            // 16
          //     uint totalPoints;        // 4096
          //     uint totalFloatsPerSlot; // Cache2D: (fixedCount + customCount) * 16
          //     uint fixedNoiseCount;    // Cache2D 固定噪声数量 (11)
          //     uint _pad0, _pad1;
          // } uGlobalConfig;
          size_t configSize = 64; // 足够存储配置数据 (std140 對齊)
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              configSize,
              BufferUsage::UniformBuffer | BufferUsage::HostVisible,
              &m_view.res().phase2GlobalConfigUBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 GlobalConfig UBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 GlobalConfig UBO: {} bytes", configSize);
        }
      }

      // ========================================================================
      // Phase 2 扁平化架构 Descriptor Set 分配和更新
      // 与 worldgen/common/phase2/bindings.glsl.in 中的 Shader 绑定一致:
      //   binding 0: SectionTaskBuffer SSBO (SectionDensityTask[])
      //   binding 1: PrefixSumBuffer SSBO ({taskCount, totalItems, prefixSum[]})
      //   binding 2: ColumnInfoBuffer SSBO (ColumnInfo[])
      //   binding 3: InterpCache SSBO (来自 Phase 1)
      //   binding 4: Cache2DData SSBO (来自 VE 预计算)
      //   binding 5: DensityOutput SSBO
      //   binding 6: GlobalConfig UBO
      //   binding 7: CacheAllInCell SSBO (可选)
      //   binding 8: BiomeOutput SSBO (可选, 启用群系输出时)
      // ========================================================================

      if (m_view.phase2SetLayout() != VK_NULL_HANDLE)
      {
        // 分配 Phase 2 Descriptor Set
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_view.descriptorPool();
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_view.phase2SetLayout();

        if (vkAllocateDescriptorSets(device, &allocInfo, &m_view.res().phase2Descriptor) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to allocate Phase 2 descriptor set");
          return GpuResult::ErrorDescriptorPoolExhausted;
        }

        // 更新 Phase 2 扁平化 Descriptor Set 绑定
        std::vector<VkWriteDescriptorSet> writes;
        std::vector<VkDescriptorBufferInfo> bufferInfos;
        bufferInfos.reserve(12); // 预分配空间

        // binding 0: SectionTaskBuffer SSBO
        if (m_view.res().phase2TaskSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase2TaskSSBO.buffer, 0, m_view.res().phase2TaskSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::TASKS;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 1: PrefixSumBuffer SSBO
        if (m_view.res().phase2PrefixSumSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase2PrefixSumSSBO.buffer, 0, m_view.res().phase2PrefixSumSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::PREFIX_SUM;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 2: ColumnInfoBuffer SSBO (来自 Phase 1 构建)
        if (m_view.res().columnInfoSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().columnInfoSSBO.buffer, 0, m_view.res().columnInfoSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::COLUMN_INFO;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 3: InterpCache SSBO (来自 Phase 1)
        if (m_view.res().interpCacheSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().interpCacheSSBO.buffer, 0, m_view.res().interpCacheSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::INTERP_INPUT;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 4: Cache2DData SSBO (来自 VE 阶段预计算的 RegionCache2DPool)
        if (m_view.regionCache2dPool() && m_view.regionCache2dPool()->isInitialized())
        {
          VkDescriptorBufferInfo info = {m_view.regionCache2dPool()->getBuffer(), 0,
                                         static_cast<VkDeviceSize>(m_view.regionCache2dPool()->getBufferSize())};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::REGION_POOL;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 5: DensityOutput SSBO
        if (m_view.res().densityOutputSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().densityOutputSSBO.buffer, 0, m_view.res().densityOutputSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 6: GlobalConfig UBO
        if (m_view.res().phase2GlobalConfigUBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase2GlobalConfigUBO.buffer, 0, m_view.res().phase2GlobalConfigUBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 7: CacheAllInCell SSBO (可选)
        if (m_view.res().cacheAllInCellSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().cacheAllInCellSSBO.buffer, 0, m_view.res().cacheAllInCellSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase2Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // 注意: BiomeOutput 已移至 Phase 1.5 BiomeGpuExecutor

        if (!writes.empty())
        {
          vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                                 writes.data(), 0, nullptr);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 扁平化 Descriptor Set 更新 ({} bindings)", writes.size());
      }

      // ========================================================================
      // Phase 1 Interp 扁平化架构 Descriptor Set 更新
      // ========================================================================

      if (m_view.phase1InterpPipeline() != VK_NULL_HANDLE && m_view.res().interpCacheSSBO.isValid())
      {
        VkDevice device = VulkanCore::instance().getDevice();

        std::vector<VkDescriptorBufferInfo> bufferInfos;
        std::vector<VkWriteDescriptorSet> writes;
        bufferInfos.reserve(6); // 6 bindings: Task, PrefixSum, InterpOutput, Cache2D, GlobalConfig, ColumnInfo
        writes.reserve(6);

        // binding 0: TaskBuffer SSBO (ColumnInterpTask[])
        if (m_view.res().phase1TaskSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase1TaskSSBO.buffer, 0, m_view.res().phase1TaskSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::TASKS;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 1: PrefixSumBuffer SSBO (uint32_t[])
        if (m_view.res().phase1PrefixSumSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase1PrefixSumSSBO.buffer, 0, m_view.res().phase1PrefixSumSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::PREFIX_SUM;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 2: InterpOutput SSBO (float[] 输出)
        if (m_view.res().interpCacheSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().interpCacheSSBO.buffer, 0, m_view.res().interpCacheSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 3: Cache2D Pool SSBO (来自 VE 阶段预计算)
        if (m_view.regionCache2dPool() && m_view.regionCache2dPool()->isInitialized())
        {
          VkDescriptorBufferInfo info = {m_view.regionCache2dPool()->getBuffer(), 0,
                                         static_cast<VkDeviceSize>(m_view.regionCache2dPool()->getBufferSize())};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::REGION_POOL;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_INFO("[Phase1Interp] Cache2D binding: RegionCache2DPool (size={})",
                       m_view.regionCache2dPool()->getBufferSize());
        }
        else
        {
          GPU_LOG_ERROR("[Phase1Interp] WARNING: No Cache2D Pool available!");
        }

        // binding 4: GlobalConfig UBO
        if (m_view.res().phase1GlobalConfigUBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().phase1GlobalConfigUBO.buffer, 0, m_view.res().phase1GlobalConfigUBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 5: ColumnInfoBuffer SSBO (用于访问 regionParams)
        if (m_view.res().columnInfoSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_view.res().columnInfoSSBO.buffer, 0, m_view.res().columnInfoSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase1InterpDescriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase1::COLUMN_INFO;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_INFO("[Phase1Interp] ColumnInfo binding: size={}", m_view.res().columnInfoSSBO.size);
        }

        if (!writes.empty())
        {
          vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                                 writes.data(), 0, nullptr);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp Descriptor Set (flat) updated ({} bindings)", writes.size());
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Two-phase resources created successfully");
      return GpuResult::Success;
    }



    GpuResult SectionPipelineResources::enableBlockGeneration()
    {
      if (!m_view.initializedFlag())
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Cannot enable block generation: not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 配置 Phase 3
      m_view.blockGenConfig().cellWidth = m_view.config().densityCellWidth;
      m_view.blockGenConfig().cellHeight = m_view.config().densityCellHeight;
      m_view.blockGenConfig().enableAquifer = m_view.config().enableAquifer;
      m_view.blockGenConfig().enableOreVein = m_view.config().enableOreVein;
      m_view.blockGenConfig().maxSections = m_view.layout().maxSectionsPerBatch;
      m_view.blockGenConfig().blocksPerSection = m_view.layout().blocksPerSection;
      m_view.blockGenConfig().densityInputBinding = WorldgenDescriptorBindings::Phase3::DENSITY_INPUT;
      m_view.blockGenConfig().blockOutputBinding = WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT;
      m_view.blockGenConfig().regionPoolBinding = WorldgenDescriptorBindings::Phase3::REGION_POOL;
      m_view.blockGenConfig().taskBinding = WorldgenDescriptorBindings::Phase3::TASKS;
      m_view.blockGenConfig().prefixSumBinding = WorldgenDescriptorBindings::Phase3::PREFIX_SUM;
      m_view.blockGenConfig().aquiferGridBinding = WorldgenDescriptorBindings::Phase3::AQUIFER_GRID;
      m_view.blockGenConfig().columnInfoBinding = WorldgenDescriptorBindings::Phase3::COLUMN_INFO;

      // Region Pool 是必需的 (Phase 3 只有 Region Cache 模式)
      if (m_view.regionPool() == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Region Pool not set, Phase 3 requires Region Pool");
        return GpuResult::ErrorInvalidParameter;
      }
      m_view.blockGenConfig().useAquiferRegionCache = true;
      // 关键修复: 从 Region Pool 获取自定义噪声数量
      m_view.blockGenConfig().regionCustomNoiseCount = m_view.regionPool()->getCustomNoiseCount();

      // ========================================================================
      // 验证 IR 存在性
      // ========================================================================

      // 如果启用 Aquifer，验证 Aquifer IR 存在
      if (m_view.config().enableAquifer)
      {
        const char *aquiferNames[4] = {"barrier", "floodedness", "fluidSpread", "lava"};

        for (int i = 0; i < 4; i++)
        {
          bool hasIR = (m_view.aquiferNoiseIRs()[i] != nullptr);
          if (!hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] Aquifer noise '%s' has no IR, noise will return 0",
                         aquiferNames[i]);
          }
        }
      }

      // 如果启用 OreVein，验证 OreVein IR 存在
      if (m_view.config().enableOreVein)
      {
        const char *oreVeinNames[3] = {"veinToggle", "veinRidged", "veinGap"};

        for (int i = 0; i < 3; i++)
        {
          bool hasIR = (m_view.oreVeinNoiseIRs()[i] != nullptr);
          if (!hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] OreVein noise '%s' has no IR, noise will return 0",
                         oreVeinNames[i]);
          }
        }
      }

      // ========================================================================
      // 配置 Phase 3 噪聲索引
      // Phase3 (Aquifer/OreVein) 直接從 NoiseData 計算噪聲，不使用 Interpolated Cache
      // 因為 Phase3 IR 的網格與 Phase1/2 的插值網格不匹配
      // ========================================================================

      if (m_view.cacheAnalyzer())
      {
        const auto &cache2dResult = m_view.cacheAnalyzer()->getCache2DResult();

        // --- 編譯 BarrierNoise IR ---
        // 使用 IRCacheAnalyzer 分析得到的 IR 和噪聲偏移量
        // IR 中已包含正確的 yScale=0.5，無需手動套用
        // 含水層 IR 不使用緩存 (m_inPhase2=false，跳過 Cache2D)
        if (m_view.config().enableAquifer)
        {
          const auto &irSet = m_view.cacheAnalyzer()->getIRSet();
          const generator::DensityIR *barrierIR = irSet.get(IRType::BarrierNoise);
          uint32_t barrierNoiseOffset = cache2dResult.getNoiseOffset(IRType::BarrierNoise);

          if (barrierIR && !barrierIR->nodes.empty())
          {
            DensityIRCompiler barrierCompiler;
            IRCompileResult barrierResult = barrierCompiler.compileDensityFunctionBody(*barrierIR, barrierNoiseOffset);

            if (barrierResult.success)
            {
              // 重命名: computeDensity -> computeBarrierNoise
              std::string code = barrierResult.glslCode;
              size_t pos = code.find("float computeDensity(");
              if (pos != std::string::npos)
              {
                code.replace(pos, 21, "float computeBarrierNoise(");
              }
              m_view.blockGenConfig().compiledBarrierNoiseIR = code;

              GPU_LOG_INFO("[SectionGpuExecutor] Compiled BarrierNoise IR for Phase 3: %u nodes, offset=%u",
                           barrierResult.nodeCount, barrierNoiseOffset);
            }
            else
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile BarrierNoise IR: %s",
                            barrierResult.errorMessage.c_str());
              return GpuResult::ErrorShaderCompileFailed;
            }
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] BarrierNoise IR not available from analyzer");
            return GpuResult::ErrorInvalidParameter;
          }
        }

        // --- OreVein 配置 ---
        // veinToggle 和 veinRidged 使用 Phase 2 多通道輸出
        // Phase 2 已計算完整 IR 樹 (per-block 精度)
        // Phase 3 直接讀取 per-block 值
        // veinGap 由 IR 編譯生成
        if (m_view.config().enableOreVein)
        {
          // 啟用 Phase 2 多通道輸出模式
          m_view.blockGenConfig().usePhase2VeinChannels = (m_view.densityOutputChannelCount() >= 3);
          m_view.blockGenConfig().densityChannelCount = m_view.densityOutputChannelCount();

          // --- 編譯 VeinGap IR ---
          const auto &irSet = m_view.cacheAnalyzer()->getIRSet();
          const generator::DensityIR *veinGapIR = irSet.get(IRType::VeinGap);
          uint32_t veinGapNoiseOffset = cache2dResult.getNoiseOffset(IRType::VeinGap);

          if (veinGapIR && !veinGapIR->nodes.empty())
          {
            DensityIRCompiler veinGapCompiler;
            IRCompileResult veinGapResult = veinGapCompiler.compileDensityFunctionBody(*veinGapIR, veinGapNoiseOffset);

            if (veinGapResult.success)
            {
              // 重命名: computeDensity -> computeVeinGap
              std::string code = veinGapResult.glslCode;
              size_t pos = code.find("float computeDensity(");
              if (pos != std::string::npos)
              {
                code.replace(pos, 21, "float computeVeinGap(");
              }
              m_view.blockGenConfig().compiledVeinGapIR = code;

              GPU_LOG_INFO("[SectionGpuExecutor] Compiled VeinGap IR for Phase 3: %u nodes, offset=%u",
                           veinGapResult.nodeCount, veinGapNoiseOffset);
            }
            else
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile VeinGap IR: %s",
                            veinGapResult.errorMessage.c_str());
              return GpuResult::ErrorShaderCompileFailed;
            }
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] VeinGap IR not available from analyzer");
            return GpuResult::ErrorInvalidParameter;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] OreVein config:");
          GPU_LOG_INFO("  usePhase2VeinChannels: %s (channelCount=%u)",
                       m_view.blockGenConfig().usePhase2VeinChannels ? "true" : "false",
                       m_view.blockGenConfig().densityChannelCount);
          GPU_LOG_INFO("  veinGap: compiled from IR (offset=%u)", veinGapNoiseOffset);
        }

        // Note: Interpolated Cache 布局参数已移除
        // 當前架構中 Phase 3 不再使用 Phase 1 的 Interpolated Cache:
        // - Density 從 Phase 2 SSBO 讀取
        // - veinToggle/veinRidged 從 Phase 2 多通道輸出讀取
        // - BarrierNoise/VeinGap 由 IR 編譯生成
        // - 其他 Aquifer 噪聲已在 Phase 2.5 計算並存入 AquiferGridPoint
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No cache analyzer, using default noise indices");
      }

      // 更新方块 ID 配置
      m_view.blockIds().seaLevel = m_view.config().seaLevel;
      m_view.blockIds().lavaLevel = m_view.config().lavaLevel;
      m_view.blockIds().minWorldY = m_view.config().minWorldY;
      m_view.blockIds().worldSeed = m_view.config().worldSeed;

      // ========================================================================
      // Phase 2.5: 初始化 Aquifer Grid 執行器
      // ========================================================================
      if (m_view.config().enableAquifer && m_view.cacheAnalyzer() && !m_view.phase25Initialized())
      {
        m_view.aquiferGridExecutor() = std::make_unique<AquiferGridGpuExecutor>();

        AquiferGridConfig aquiferConfig;
        aquiferConfig.minWorldY = m_view.config().minWorldY;
        aquiferConfig.maxWorldY = m_view.config().maxWorldY;
        aquiferConfig.seaLevel = m_view.config().seaLevel;
        aquiferConfig.lavaLevel = m_view.config().lavaLevel;
        aquiferConfig.maxColumnsPerBatch = m_view.layout().maxColumnsPerBatch;
        aquiferConfig.maxSectionsPerBatch = m_view.layout().maxSectionsPerBatch;
        aquiferConfig.taskSSBOBinding = WorldgenDescriptorBindings::Aquifer::TASKS;
        aquiferConfig.prefixSumSSBOBinding = WorldgenDescriptorBindings::Aquifer::PREFIX_SUM;
        aquiferConfig.outputSSBOBinding = WorldgenDescriptorBindings::Aquifer::OUTPUT;
        aquiferConfig.regionPoolBinding = WorldgenDescriptorBindings::Aquifer::REGION_POOL;
        aquiferConfig.noiseDataBinding = WorldgenDescriptorBindings::Aquifer::NOISE_DATA;
        aquiferConfig.columnInfoBinding = WorldgenDescriptorBindings::Aquifer::COLUMN_INFO;

        // 从 BlockGenBlockIds 获取 Aquifer positionalRandomFactory 种子
        aquiferConfig.factorySeedLoX = m_view.blockIds().factorySeedLoX;
        aquiferConfig.factorySeedLoY = m_view.blockIds().factorySeedLoY;
        aquiferConfig.factorySeedHiX = m_view.blockIds().factorySeedHiX;
        aquiferConfig.factorySeedHiY = m_view.blockIds().factorySeedHiY;

        GpuResult phase25Result = m_view.aquiferGridExecutor()->initialize(
            aquiferConfig, *m_view.cacheAnalyzer(), m_view.noiseDataSSBO(), m_view.res().columnInfoSSBO, m_view.endIslandSSBO(), m_view.regionPool());

        if (phase25Result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to initialize Phase 2.5 Aquifer Grid Executor");
          m_view.aquiferGridExecutor().reset();
        }
        else
        {
          m_view.phase25Initialized() = true;
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2.5 Aquifer Grid Executor initialized");
        }
      }

      // ========================================================================
      // Phase 1.5: 初始化 Biome 執行器
      // ========================================================================
      if (m_view.config().enableBiomeOutput && m_view.cacheAnalyzer() && !m_view.phase15Initialized())
      {
        const Cache2DAnalysisResult &cache2dResult = m_view.cacheAnalyzer()->getCache2DResult();

        m_view.biomeGpuExecutor() = std::make_unique<BiomeGpuExecutor>();

        BiomeGpuExecutorConfig biomeConfig;
        biomeConfig.minWorldY = m_view.config().minWorldY;
        biomeConfig.maxWorldY = m_view.config().maxWorldY;
        biomeConfig.seaLevel = m_view.config().seaLevel;
        biomeConfig.customNoiseCount = m_view.config().customCache2dCount;
        biomeConfig.bvhStackSize = 32;
        biomeConfig.bufferLayout = m_view.layout();

        // 獲取 Depth IR
        const DensityIR *depthIR = m_view.climateIRs()[4]; // Depth IR index

        GpuResult phase15Result = m_view.biomeGpuExecutor()->initialize(
            biomeConfig, depthIR, cache2dResult, m_view.biomeSearchTree());

        if (phase15Result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to initialize Phase 1.5 Biome Executor");
          m_view.biomeGpuExecutor().reset();
        }
        else
        {
          m_view.biomeGpuExecutor()->setRegionCache2DPool(m_view.regionCache2dPool());
          m_view.phase15Initialized() = true;
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1.5 Biome Executor initialized");
        }
      }

      // 创建 Phase 3 资源
      GpuResult result = createPhase3Resources();
      if (result != GpuResult::Success)
      {
        return result;
      }

      m_view.enableBlockGenerationFlag() = true;
      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 Block Generation enabled");
      return GpuResult::Success;
    }

    GpuResult SectionPipelineResources::createPhase3Resources()
    {
      VkDevice device = VulkanCore::instance().getDevice();

      // Region Pool 检查 (Phase 3 必须使用 Region Cache)
      const bool useRegionCache = (m_view.regionPool() != nullptr);
      if (!useRegionCache)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 requires Region Pool but it's not set");
        return GpuResult::ErrorInvalidParameter;
      }

      // Phase 3 需要完整的噪声计算能力，包括：
      // - Set 0: Phase 3 专用资源 (Density, Block输出, 缓存访问)
      // - Set 1: 与 Phase 1/2 共享的噪声数据 (NoiseData, SplineData 等)

      // ========================================================================
      // 创建 Phase 3 Set 0 Descriptor Set Layout (扁平化架構)
      // ========================================================================
      // Phase 3 Set 0 bindings:
      // binding 1: DensityBuffer (Phase 2 输出的 density 数据)
      // binding 2: BlockOutputBuffer (输出)
      // binding 3: RegionPool SSBO (Cache2D 数据)
      // binding 6: TaskBuffer SSBO (扁平化任務列表)
      // binding 7: PrefixSumBuffer SSBO (方塊數量前綴和)
      // binding 8: AquiferGridBuffer SSBO (Phase 2.5 Aquifer Grid)
      // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)

      std::vector<VkDescriptorSetLayoutBinding> phase3Set0Bindings = {
          // binding 1: DensityBuffer
          {WorldgenDescriptorBindings::Phase3::DENSITY_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: BlockOutputBuffer
          {WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: RegionPool SSBO
          {WorldgenDescriptorBindings::Phase3::REGION_POOL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 6: TaskBuffer SSBO (扁平化任務)
          {WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 7: PrefixSumBuffer SSBO (前綴和)
          {WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 8: AquiferGridBuffer SSBO (Phase 2.5)
          {WorldgenDescriptorBindings::Phase3::AQUIFER_GRID, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)
          {WorldgenDescriptorBindings::Phase3::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      };

      VkDescriptorSetLayoutCreateInfo set0LayoutInfo = {};
      set0LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set0LayoutInfo.bindingCount = static_cast<uint32_t>(phase3Set0Bindings.size());
      set0LayoutInfo.pBindings = phase3Set0Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set0LayoutInfo, nullptr, &m_view.phase3SetLayout()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Set 0 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline Layout (使用两个 Set: Set0 + Set1)
      // ========================================================================
      // Set 1 使用与 Phase 1/2 相同的 m_view.set1Layout()
      // 扁平化架構: 無 Push Constants, taskCount 從 PrefixSum SSBO 讀取

      VkDescriptorSetLayout phase3Layouts[] = {m_view.phase3SetLayout(), m_view.set1Layout()};

      VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
      pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      pipelineLayoutInfo.setLayoutCount = 2; // Set 0 + Set 1
      pipelineLayoutInfo.pSetLayouts = phase3Layouts;
      pipelineLayoutInfo.pushConstantRangeCount = 0; // 無 Push Constants
      pipelineLayoutInfo.pPushConstantRanges = nullptr;

      if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_view.phase3PipelineLayout()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 配置 Phase 3 Shader 构建 (使用模板 + define 注入)
      // ========================================================================

      WorldgenShaderBuildDescriptor phase3Desc;
      phase3Desc.shaderName = "worldgen.phase3.block";
      phase3Desc.rootSourceName = "worldgen/phase3_block.comp.glsl.in";
      phase3Desc.shaderType = ShaderType::Compute;
      phase3Desc.entryPoint = "main";
      phase3Desc.dumpGlsl = true;
      phase3Desc.dumpGlslPath = "phase3_block_gen_shader.glsl";
      phase3Desc.preprocessOptions.emitLineMarkers = false;

      // 注册 BarrierNoise IR (动态编译)
      if (m_view.blockGenConfig().enableAquifer && !m_view.blockGenConfig().compiledBarrierNoiseIR.empty())
      {
        phase3Desc.virtualSource(
            "worldgen/generated/barrier_noise.glsl",
            m_view.blockGenConfig().compiledBarrierNoiseIR,
            "generated:barrier_noise_ir");
      }
      else
      {
        phase3Desc.virtualSource(
            "worldgen/generated/barrier_noise.glsl", "", "generated:barrier_noise_empty");
      }

      // 注册 VeinGap IR (动态编译)
      if (m_view.blockGenConfig().enableOreVein && !m_view.blockGenConfig().compiledVeinGapIR.empty())
      {
        phase3Desc.virtualSource(
            "worldgen/generated/vein_gap.glsl",
            m_view.blockGenConfig().compiledVeinGapIR,
            "generated:vein_gap_ir");
      }
      else
      {
        phase3Desc.virtualSource(
            "worldgen/generated/vein_gap.glsl", "", "generated:vein_gap_empty");
      }

      // 设置模板参数 (通过 ${VAR} 注入)
      auto &defs = phase3Desc.preprocessOptions.defines;
      // Block IDs
      defs["BLOCK_ID_AIR"] = std::to_string(m_view.blockIds().air) + "u";
      defs["BLOCK_ID_STONE"] = std::to_string(m_view.blockIds().stone) + "u";
      defs["BLOCK_ID_BEDROCK"] = std::to_string(m_view.blockIds().bedrock) + "u";
      defs["BLOCK_ID_WATER"] = std::to_string(m_view.blockIds().water) + "u";
      defs["BLOCK_ID_LAVA"] = std::to_string(m_view.blockIds().lava) + "u";
      defs["BLOCK_ID_COPPER_ORE"] = std::to_string(m_view.blockIds().copperOre) + "u";
      defs["BLOCK_ID_RAW_COPPER"] = std::to_string(m_view.blockIds().rawCopperBlock) + "u";
      defs["BLOCK_ID_GRANITE"] = std::to_string(m_view.blockIds().granite) + "u";
      defs["BLOCK_ID_DEEPSLATE_IRON_ORE"] = std::to_string(m_view.blockIds().deepslateIronOre) + "u";
      defs["BLOCK_ID_RAW_IRON"] = std::to_string(m_view.blockIds().rawIronBlock) + "u";
      defs["BLOCK_ID_TUFF"] = std::to_string(m_view.blockIds().tuff) + "u";
      // Sea/Lava/MinY/WorldSeed
      defs["BLOCK_GEN_SEA_LEVEL"] = std::to_string(m_view.blockIds().seaLevel);
      defs["BLOCK_GEN_LAVA_LEVEL"] = std::to_string(m_view.blockIds().lavaLevel);
      defs["BLOCK_GEN_MIN_WORLD_Y"] = std::to_string(m_view.blockIds().minWorldY);
      defs["BLOCK_GEN_WORLD_SEED"] = std::to_string(m_view.blockIds().worldSeed) + "u";
      // Aquifer factory seeds
      defs["AQUIFER_FACTORY_SEED_LO_X"] = std::to_string(m_view.blockIds().factorySeedLoX) + "u";
      defs["AQUIFER_FACTORY_SEED_LO_Y"] = std::to_string(m_view.blockIds().factorySeedLoY) + "u";
      defs["AQUIFER_FACTORY_SEED_HI_X"] = std::to_string(m_view.blockIds().factorySeedHiX) + "u";
      defs["AQUIFER_FACTORY_SEED_HI_Y"] = std::to_string(m_view.blockIds().factorySeedHiY) + "u";
      // OreVein factory seeds
      defs["ORE_VEIN_FACTORY_SEED_LO_X"] = std::to_string(m_view.blockIds().oreFactorySeedLoX) + "u";
      defs["ORE_VEIN_FACTORY_SEED_LO_Y"] = std::to_string(m_view.blockIds().oreFactorySeedLoY) + "u";
      defs["ORE_VEIN_FACTORY_SEED_HI_X"] = std::to_string(m_view.blockIds().oreFactorySeedHiX) + "u";
      defs["ORE_VEIN_FACTORY_SEED_HI_Y"] = std::to_string(m_view.blockIds().oreFactorySeedHiY) + "u";
      // Config constants
      defs["CELL_WIDTH"] = std::to_string(m_view.blockGenConfig().cellWidth) + "u";
      defs["CELL_HEIGHT"] = std::to_string(m_view.blockGenConfig().cellHeight) + "u";
      defs["BLOCKS_PER_SECTION"] = std::to_string(m_view.blockGenConfig().blocksPerSection) + "u";
      defs["NOISE_MIN_Y"] = std::to_string(m_view.blockGenConfig().minWorldY);
      defs["NOISE_HEIGHT"] = std::to_string(m_view.blockGenConfig().worldHeight);
      defs["NOISE_CELL_HEIGHT"] = std::to_string(m_view.blockGenConfig().cellHeight);
      // Region cache
      {
        RegionCache2DConfig rc = m_view.blockGenConfig().toRegionConfig();
        defs["CUSTOM_NOISE_COUNT"] = std::to_string(rc.customNoiseCount);
        defs["CACHE2D_SLOT_SIZE_UINTS"] = std::to_string(rc.slotSizeBytes() / sizeof(uint32_t));
        defs["REGION_SKIP_SAMPLING_Y_OFFSET_UINTS"] = std::to_string(rc.skipSamplingYOffsetBytes() / sizeof(uint32_t));
        defs["REGION_POOL_BINDING"] = std::to_string(rc.regionPoolBinding);
      }
      // Bindings
      defs["DENSITY_INPUT_BINDING"] = std::to_string(m_view.blockGenConfig().densityInputBinding);
      defs["BLOCK_OUTPUT_BINDING"] = std::to_string(m_view.blockGenConfig().blockOutputBinding);
      defs["TASK_BINDING"] = std::to_string(m_view.blockGenConfig().taskBinding);
      defs["PREFIX_SUM_BINDING"] = std::to_string(m_view.blockGenConfig().prefixSumBinding);
      defs["COLUMN_INFO_BINDING"] = std::to_string(m_view.blockGenConfig().columnInfoBinding);
      defs["AQUIFER_GRID_BINDING"] = std::to_string(m_view.blockGenConfig().aquiferGridBinding);
      // Flags
      defs["ENABLE_AQUIFER"] = m_view.blockGenConfig().enableAquifer ? "1" : "0";
      defs["ENABLE_ORE_VEIN"] = m_view.blockGenConfig().enableOreVein ? "1" : "0";
      defs["MAX_SECTIONS"] = std::to_string(m_view.blockGenConfig().maxSections) + "u";
      // Task size
      {
        uint32_t pts = m_view.blockGenConfig().blocksPerSection;
        uint32_t shift = 0;
        while (pts > 1) { pts >>= 1; shift++; }
        defs["POINTS_PER_TASK"] = std::to_string(m_view.blockGenConfig().blocksPerSection) + "u";
        defs["POINTS_PER_TASK_SHIFT"] = std::to_string(shift) + "u";
      }

      ShaderBuilder shaderBuilder;
      ShaderBuildResult phase3Build = shaderBuilder.build(makeWorldgenShaderBuildRequest(phase3Desc));
      if (!phase3Build.success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 shader build failed: {}",
                      phase3Build.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 shader code (%zu bytes):\n%s",
                    phase3Build.glslCode.size(), phase3Build.glslCode.substr(0, 500).c_str());
      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 shader built: glslHash={}, spirvHash={}, spirvBytes={}",
                   phase3Build.glslHash.c_str(),
                   phase3Build.spirvHash.c_str(),
                   phase3Build.spirvCode.size() * sizeof(uint32_t));

      // 创建 Shader Module
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = phase3Build.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = phase3Build.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_view.phase3ShaderModule()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline (使用 Phase 3 专用 Layout)
      // ========================================================================

      VkComputePipelineCreateInfo pipelineInfo = {};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipelineInfo.stage.module = m_view.phase3ShaderModule();
      pipelineInfo.stage.pName = "main";
      pipelineInfo.layout = m_view.phase3PipelineLayout(); // 使用 Phase 3 专用 Layout

      if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                   nullptr, &m_view.phase3Pipeline()) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Block 输出 SSBO (可读回，用于复制到 outputBuffer)
      // ========================================================================

      // 打包布局: 每个 uint32 存储 2 个 block ID
      //   - 低 16 位: blockId[2n]
      //   - 高 16 位: blockId[2n+1]
      // 每个 section 有 4096 blocks，打包后需要 2048 个 uint32
      size_t blockSsboSize = m_view.layout().blockOutputBytes;

      // 使用 Readback Buffer (Host Visible + Host Cached)
      GpuResult bufferResult = ResourceSystem::instance().createReadbackBuffer(
          blockSsboSize,
          &m_view.res().blockOutputSSBO);

      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Block output SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // ========================================================================
      // 创建 Phase 3 扁平化架構 SSBO
      // ========================================================================

      // Task SSBO: SectionBlockTask[maxSections]
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t taskSsboSize = m_view.layout().phase3TaskBytes;
      bufferResult = ResourceSystem::instance().createBuffer(
          taskSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_view.res().phase3TaskSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Task SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // PrefixSum SSBO: { taskCount, totalBlocks, prefixSum[maxSections + 1] }
      // 頭部 2 個 uint32 + 前綴和數組
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t prefixSumSsboSize = m_view.layout().phase3PrefixSumBytes;
      bufferResult = ResourceSystem::instance().createBuffer(
          prefixSumSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_view.res().phase3PrefixSumSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 PrefixSum SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // Indirect Dispatch Buffer: VkDispatchIndirectCommand (12 bytes)
      size_t indirectBufferSize = sizeof(VkDispatchIndirectCommand);
      bufferResult = ResourceSystem::instance().createIndirectBuffer(
          indirectBufferSize, &m_view.res().phase3IndirectBuffer);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Indirect Buffer");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 扁平化 SSBO 創建: Task={}KB, PrefixSum={}KB, Indirect={}B",
                   taskSsboSize / 1024, prefixSumSsboSize / 1024, indirectBufferSize);

      // 注意: 舊的 Region Params UBO (SectionRegionParamsGPU[]) 已移除
      // Phase 3 現在使用扁平化 Task 結構 (SectionBlockTask)，其中包含 RegionSlotParams

      // ========================================================================
      // 分配 Phase 3 Descriptor Set (只有 Set 0，Set 1 与 Phase 1/2 共享)
      // ========================================================================

      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_view.descriptorPool();
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_view.phase3SetLayout();

      if (vkAllocateDescriptorSets(device, &allocInfo, &m_view.res().phase3Descriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to allocate Phase 3 descriptor set");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // ========================================================================
      // 更新 Phase 3 Set 0 Descriptor 绑定
      // ========================================================================
      // Set 0 bindings:
      // binding 0: SectionParams UBO
      // binding 1: DensityBuffer
      // binding 2: BlockOutputBuffer
      // binding 3: RegionPool SSBO
      // binding 4: (已移除 - Interpolated Cache SSBO)
      // binding 5: (已移除 - CacheAllInCell SSBO)
      // binding 8: AquiferGridBuffer SSBO (Phase 2.5)

      std::vector<VkWriteDescriptorSet> writes;
      std::vector<VkDescriptorBufferInfo> bufferInfos;
      bufferInfos.reserve(9); // bindings 0-8

      // 注意: binding 0 (舊的 Region Params UBO) 已移除
      // Phase 3 現在使用 binding 6 的 Task SSBO (SectionBlockTask)，其中包含 RegionSlotParams

      // binding 1: DensityBuffer (来自 Phase 2 的 DensityOutput SSBO)
      if (m_view.res().densityOutputSSBO.isValid())
      {
        bufferInfos.push_back({m_view.res().densityOutputSSBO.buffer, 0, m_view.res().densityOutputSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_view.res().phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::DENSITY_INPUT;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Density output SSBO not available for Phase 3");
      }

      // binding 2: BlockOutputBuffer
      bufferInfos.push_back({m_view.res().blockOutputSSBO.buffer, 0, m_view.res().blockOutputSSBO.size});
      {
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_view.res().phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 3: RegionPool SSBO
      if (m_view.regionPool() != nullptr)
      {
        VkBuffer regionPoolBuffer = m_view.regionPool()->getBuffer();
        VkDeviceSize regionPoolSize = m_view.regionPool()->getBufferSize();

        if (regionPoolBuffer != VK_NULL_HANDLE)
        {
          bufferInfos.push_back({regionPoolBuffer, 0, regionPoolSize});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase3Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase3::REGION_POOL;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }
        else
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Region Pool buffer not available");
        }
      }

      // Note: binding 4 (Interpolated Cache) 和 binding 5 (CacheAllInCell) 已移除
      // 當前架構中 Phase 3 不再使用 Phase 1 的 Interpolated Cache:
      // - Density 從 Phase 2 SSBO (binding 1) 讀取
      // - veinToggle/veinRidged 從 Phase 2 多通道輸出讀取
      // - Aquifer 噪聲直接計算
      // 保留 binding 4/5 的描述符佈局定義以維持向後兼容性，但不再綁定實際緩衝區

      // binding 6: TaskBuffer SSBO (扁平化任務)
      if (m_view.res().phase3TaskSSBO.isValid())
      {
        bufferInfos.push_back({m_view.res().phase3TaskSSBO.buffer, 0, m_view.res().phase3TaskSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_view.res().phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::TASKS;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 7: PrefixSumBuffer SSBO (前綴和)
      if (m_view.res().phase3PrefixSumSSBO.isValid())
      {
        bufferInfos.push_back({m_view.res().phase3PrefixSumSSBO.buffer, 0, m_view.res().phase3PrefixSumSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_view.res().phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::PREFIX_SUM;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 8: AquiferGridBuffer SSBO (Phase 2.5 Aquifer Grid)
      if (m_view.phase25Initialized() && m_view.aquiferGridExecutor() && m_view.aquiferGridExecutor()->isInitialized())
      {
        const GpuBuffer &aquiferGridSSBO = m_view.aquiferGridExecutor()->getOutputSSBO();

        if (aquiferGridSSBO.isValid())
        {
          bufferInfos.push_back({aquiferGridSSBO.buffer, 0, aquiferGridSSBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_view.res().phase3Descriptor;
          write.dstBinding = WorldgenDescriptorBindings::Phase3::AQUIFER_GRID;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 binding 8: AquiferGridBuffer ({} KB)",
                        aquiferGridSSBO.size / 1024);
        }
        else
        {
          GPU_LOG_WARN("[SectionGpuExecutor] AquiferGrid SSBO not available for Phase 3 binding 8");
        }
      }
      else
      {
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2.5 not initialized, skipping AquiferGrid binding");
      }

      // binding 9: ColumnInfoBuffer SSBO (共享 RegionSlotParams)
      if (m_view.res().columnInfoSSBO.isValid())
      {
        bufferInfos.push_back({m_view.res().columnInfoSSBO.buffer, 0, m_view.res().columnInfoSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_view.res().phase3Descriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase3::COLUMN_INFO;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 binding 9: ColumnInfoBuffer ({} KB)",
                      m_view.res().columnInfoSSBO.size / 1024);
      }

      if (!writes.empty())
      {
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                               writes.data(), 0, nullptr);
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 resources created (扁平化架構):");
      GPU_LOG_INFO("  - Block output SSBO: {} KB ({} sections × {} × uint16)",
                   blockSsboSize / 1024, m_view.blockGenConfig().maxSections, m_view.layout().blocksPerSection);
      GPU_LOG_INFO("  - Task SSBO: {} KB, PrefixSum SSBO: {} KB",
                   m_view.res().phase3TaskSSBO.size / 1024, m_view.res().phase3PrefixSumSSBO.size / 1024);
      // Note: Interpolated Cache 和 CacheAllInCell 已不再使用

      return GpuResult::Success;
    }

    // ============================================================================
    // 三重緩衝 (Triple Buffering) 實現
    // ============================================================================


  } // namespace gpu
} // namespace crust
