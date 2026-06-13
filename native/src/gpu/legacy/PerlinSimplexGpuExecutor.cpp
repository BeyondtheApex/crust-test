/**
 * @file PerlinSimplexGpuExecutor.cpp
 * @brief GPU 端 PerlinSimplexNoise 执行器实现
 */

#include "gpu/legacy/PerlinSimplexGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/GpuModule.h"
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include <cstring>
#include <sstream>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 参数结构 (与 shader 中的 layout 对应)
    // ============================================================================

    struct PerlinSimplexParams
    {
      uint32_t pointCount;      // 要计算的点数
      uint32_t useNoiseOffsets; // 是否使用偏移
      uint32_t _pad[2];
    };

    static_assert(sizeof(PerlinSimplexParams) == 16, "PerlinSimplexParams must be 16 bytes");

    // ============================================================================
    // 析构函数
    // ============================================================================

    PerlinSimplexGpuExecutor::~PerlinSimplexGpuExecutor()
    {
      shutdown();
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::initialize(
        const PerlinSimplexNoiseData &noiseData,
        const PerlinSimplexGpuConfig &config)
    {
      if (m_initialized)
      {
        shutdown();
      }

      m_config = config;

      // 1. 创建描述符集布局
      GpuResult result = createDescriptorSetLayout();
      if (result != GpuResult::Success)
        return result;

      // 2. 创建管线布局
      result = createPipelineLayout();
      if (result != GpuResult::Success)
        return result;

      // 3. 创建缓冲区
      result = createBuffers();
      if (result != GpuResult::Success)
        return result;

      // 4. 上传噪声数据
      result = uploadNoiseData(noiseData);
      if (result != GpuResult::Success)
        return result;

      // 5. 创建计算管线
      result = createComputePipeline();
      if (result != GpuResult::Success)
        return result;

      // 6. 分配描述符集
      result = allocateDescriptorSets();
      if (result != GpuResult::Success)
        return result;

      // 7. 更新描述符集
      result = updateDescriptorSets();
      if (result != GpuResult::Success)
        return result;

      // 8. 创建命令池和 fence
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkCommandPoolCreateInfo poolInfo{};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value_or(0);
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

      if (vkCreateCommandPool(device, &poolInfo, nullptr, &m_commandPool) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      VkCommandBufferAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_commandPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(device, &allocInfo, &m_commandBuffer) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      VkFenceCreateInfo fenceInfo{};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (vkCreateFence(device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      m_initialized = true;
      GPU_LOG_DEBUG("[PerlinSimplexGpuExecutor] 初始化成功");

      return GpuResult::Success;
    }

    // ============================================================================
    // 创建描述符集布局
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::createDescriptorSetLayout()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // Binding 0: ParamsUBO (参数)
      // Binding 1: OutputSSBO (输出结果)
      // Binding 2: NoiseDataSSBO (PerlinSimplex 数据)
      // Binding 3: CoordsSSBO (批量坐标)
      VkDescriptorSetLayoutBinding bindings[4] = {};

      bindings[0].binding = 0;
      bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      bindings[0].descriptorCount = 1;
      bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      bindings[1].binding = 1;
      bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[1].descriptorCount = 1;
      bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      bindings[2].binding = 2;
      bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[2].descriptorCount = 1;
      bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      bindings[3].binding = 3;
      bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[3].descriptorCount = 1;
      bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      VkDescriptorSetLayoutCreateInfo layoutInfo{};
      layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      layoutInfo.bindingCount = 4;
      layoutInfo.pBindings = bindings;

      if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_descriptorSetLayout) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // 创建管线布局
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::createPipelineLayout()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkPipelineLayoutCreateInfo layoutInfo{};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = 1;
      layoutInfo.pSetLayouts = &m_descriptorSetLayout;

      if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS)
      {
        return GpuResult::ErrorPipelineCreateFailed;
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // 创建缓冲区
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::createBuffers()
    {
      auto &resources = ResourceSystem::instance();
      GpuResult result;

      // 参数 UBO (16 bytes, 需要 Host Visible)
      result = resources.createBuffer(
          sizeof(PerlinSimplexParams),
          BufferUsage::UniformBuffer | BufferUsage::HostVisible,
          &m_paramsUBO);
      if (result != GpuResult::Success)
        return result;

      // 输出 SSBO (动态大小，先创建最大批量)
      size_t outputSize = m_config.maxBatchSize * sizeof(float);
      result = resources.createBuffer(
          outputSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferSrc,
          &m_outputSSBO);
      if (result != GpuResult::Success)
        return result;

      // 坐标 SSBO (每个点 2 个 float, Host Visible)
      size_t coordsSize = m_config.maxBatchSize * 2 * sizeof(float);
      result = resources.createBuffer(
          coordsSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_coordsSSBO);
      if (result != GpuResult::Success)
        return result;

      // Staging buffer (用于回读)
      result = resources.createBuffer(
          outputSize,
          BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::HostCached,
          &m_stagingBuffer);
      if (result != GpuResult::Success)
        return result;

      return GpuResult::Success;
    }

    // ============================================================================
    // 上传噪声数据
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::uploadNoiseData(const PerlinSimplexNoiseData &noiseData)
    {
      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      GpuResult result;

      // 创建一个临时的 DensityIR 来使用现有的打包函数
      generator::DensityIR tempIR;
      tempIR.perlinSimplexData.push_back(noiseData);

      auto packedData = GpuDataPacker::packPerlinSimplexNoiseData(tempIR);

      if (packedData.empty())
      {
        // 创建一个最小的空缓冲区
        packedData.resize(16, 0);
      }

      // 创建 SSBO
      result = resources.createBuffer(
          packedData.size(),
          BufferUsage::StorageBuffer | BufferUsage::TransferDst,
          &m_noiseDataSSBO);
      if (result != GpuResult::Success)
        return result;

      // 创建临时命令缓冲区用于上传
      VkCommandPool tempPool = VK_NULL_HANDLE;
      result = core.createComputeCommandPool(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, &tempPool);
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

      // 上传数据
      result = resources.uploadToBuffer(cmdBuffer, packedData.data(), packedData.size(),
                                        m_noiseDataSSBO.buffer, 0);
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

      GPU_LOG_DEBUG("[PerlinSimplexGpuExecutor] 上传 {} bytes 噪声数据", packedData.size());

      return GpuResult::Success;
    }

    // ============================================================================
    // 生成着色器代码
    // ============================================================================

    std::string PerlinSimplexGpuExecutor::generateShaderCode()
    {
      std::ostringstream ss;

      ss << "#version 450\n";
      ss << "\n";
      ss << "layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;\n";
      ss << "\n";

      // Binding 0: 参数
      ss << "// Binding 0: 参数 UBO\n";
      ss << "layout(set = 0, binding = 0) uniform Params {\n";
      ss << "    uint pointCount;\n";
      ss << "    uint useNoiseOffsets;\n";
      ss << "    uint _pad[2];\n";
      ss << "} uParams;\n";
      ss << "\n";

      // Binding 1: 输出
      ss << "// Binding 1: 输出 SSBO\n";
      ss << "layout(set = 0, binding = 1) buffer OutputBuffer {\n";
      ss << "    float results[];\n";
      ss << "} uOutput;\n";
      ss << "\n";

      // Binding 2: PerlinSimplex 数据 (复用 IR 编译器的结构)
      ss << "// Binding 2: PerlinSimplexNoise 数据\n";
      ss << "struct SimplexOctave {\n";
      ss << "    int perm[256];\n";
      ss << "    float xo, yo;\n";
      ss << "    float _pad[2];\n";
      ss << "};\n";
      ss << "\n";
      ss << "struct PerlinSimplexHeader {\n";
      ss << "    float highestFreqInputFactor;\n";
      ss << "    float highestFreqValueFactor;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint octaveValidMask;\n";
      ss << "    uint octaveArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "};\n";
      ss << "\n";
      ss << "layout(set = 0, binding = 2) buffer PerlinSimplexData {\n";
      ss << "    uint instanceCount;\n";
      ss << "    uint totalOctaveCount;\n";
      ss << "    uint headerArrayOffset;\n";
      ss << "    uint octaveArrayOffset;\n";
      ss << "    uint _pad[4];\n";
      ss << "    uint rawData[];\n";
      ss << "} uPerlinSimplex;\n";
      ss << "\n";

      // Binding 3: 坐标
      ss << "// Binding 3: 坐标 SSBO\n";
      ss << "layout(set = 0, binding = 3) buffer CoordsBuffer {\n";
      ss << "    vec2 coords[];\n";
      ss << "} uCoords;\n";
      ss << "\n";

      // 添加 PerlinSimplex 函数库
      ss << "#include \"worldgen/common/noise/perlin_simplex.glsl\"\n";
      ss << "\n";

      // main 函数
      ss << "void main() {\n";
      ss << "    uint idx = gl_GlobalInvocationID.x;\n";
      ss << "    if (idx >= uParams.pointCount) return;\n";
      ss << "    \n";
      ss << "    vec2 coord = uCoords.coords[idx];\n";
      ss << "    bool useOffsets = uParams.useNoiseOffsets != 0u;\n";
      ss << "    \n";
      ss << "    float result = computePerlinSimplexNoise(0u, coord.x, coord.y, useOffsets);\n";
      ss << "    uOutput.results[idx] = result;\n";
      ss << "}\n";

      return ss.str();
    }

    // ============================================================================
    // 创建计算管线
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::createComputePipeline()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      WorldgenShaderBuildDescriptor desc;
      desc.shaderName = "legacy.perlin_simplex";
      desc.rootSourceName = "legacy/perlin_simplex.comp.glsl";
      desc.rootSourceText = generateShaderCode();
      desc.shaderType = ShaderType::Compute;
      desc.entryPoint = "main";
      desc.preprocessOptions.emitLineMarkers = false;

      ShaderBuilder shaderBuilder;
      ShaderBuildResult buildResult = shaderBuilder.build(makeWorldgenShaderBuildRequest(desc));
      if (!buildResult.success)
      {
        GPU_LOG_ERROR("[PerlinSimplexGpuExecutor] Shader 编译失败: {}", buildResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      m_generatedGLSL = buildResult.glslCode;

      // 创建 shader module
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = buildResult.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = buildResult.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_shaderModule) != VK_SUCCESS)
      {
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 创建 pipeline
      VkPipelineShaderStageCreateInfo stageInfo{};
      stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      stageInfo.module = m_shaderModule;
      stageInfo.pName = "main";

      VkComputePipelineCreateInfo pipelineInfo{};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage = stageInfo;
      pipelineInfo.layout = m_pipelineLayout;

      if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline) != VK_SUCCESS)
      {
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("[PerlinSimplexGpuExecutor] Compute pipeline 创建成功");

      return GpuResult::Success;
    }

    // ============================================================================
    // 分配描述符集
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::allocateDescriptorSets()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkDescriptorPoolSize poolSizes[2] = {};
      poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      poolSizes[0].descriptorCount = 1;
      poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      poolSizes[1].descriptorCount = 3;

      VkDescriptorPoolCreateInfo poolInfo{};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.poolSizeCount = 2;
      poolInfo.pPoolSizes = poolSizes;
      poolInfo.maxSets = 1;

      VkDescriptorPool pool;
      if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      VkDescriptorSetAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = pool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_descriptorSetLayout;

      if (vkAllocateDescriptorSets(device, &allocInfo, &m_descriptorSet) != VK_SUCCESS)
      {
        return GpuResult::ErrorUnknown;
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // 更新描述符集
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::updateDescriptorSets()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkDescriptorBufferInfo paramsInfo{};
      paramsInfo.buffer = m_paramsUBO.buffer;
      paramsInfo.offset = 0;
      paramsInfo.range = sizeof(PerlinSimplexParams);

      VkDescriptorBufferInfo outputInfo{};
      outputInfo.buffer = m_outputSSBO.buffer;
      outputInfo.offset = 0;
      outputInfo.range = VK_WHOLE_SIZE;

      VkDescriptorBufferInfo noiseInfo{};
      noiseInfo.buffer = m_noiseDataSSBO.buffer;
      noiseInfo.offset = 0;
      noiseInfo.range = VK_WHOLE_SIZE;

      VkDescriptorBufferInfo coordsInfo{};
      coordsInfo.buffer = m_coordsSSBO.buffer;
      coordsInfo.offset = 0;
      coordsInfo.range = VK_WHOLE_SIZE;

      VkWriteDescriptorSet writes[4] = {};

      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = m_descriptorSet;
      writes[0].dstBinding = 0;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      writes[0].pBufferInfo = &paramsInfo;

      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = m_descriptorSet;
      writes[1].dstBinding = 1;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pBufferInfo = &outputInfo;

      writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[2].dstSet = m_descriptorSet;
      writes[2].dstBinding = 2;
      writes[2].descriptorCount = 1;
      writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[2].pBufferInfo = &noiseInfo;

      writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[3].dstSet = m_descriptorSet;
      writes[3].dstBinding = 3;
      writes[3].descriptorCount = 1;
      writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[3].pBufferInfo = &coordsInfo;

      vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);

      return GpuResult::Success;
    }

    // ============================================================================
    // 执行单点计算
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::executePoint(float x, float y, bool useNoiseOffsets, float *outResult)
    {
      float coords[2] = {x, y};
      return executeBatch(coords, useNoiseOffsets, 1, outResult);
    }

    // ============================================================================
    // 批量执行计算
    // ============================================================================

    GpuResult PerlinSimplexGpuExecutor::executeBatch(
        const float *coords, bool useNoiseOffsets, size_t count, float *outResults)
    {
      if (!m_initialized)
      {
        return GpuResult::ErrorNotInitialized;
      }

      if (count == 0)
      {
        return GpuResult::Success;
      }

      if (count > m_config.maxBatchSize)
      {
        GPU_LOG_ERROR("[PerlinSimplexGpuExecutor] 批量大小超过限制: {} > {}", count, m_config.maxBatchSize);
        return GpuResult::ErrorInvalidResource;
      }

      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      // 1. 上传参数
      PerlinSimplexParams params{};
      params.pointCount = static_cast<uint32_t>(count);
      params.useNoiseOffsets = useNoiseOffsets ? 1 : 0;

      void *mapped = resources.mapBuffer(m_paramsUBO);
      if (mapped)
      {
        memcpy(mapped, &params, sizeof(params));
        resources.unmapBuffer(m_paramsUBO);
      }

      // 2. 上传坐标
      mapped = resources.mapBuffer(m_coordsSSBO);
      if (mapped)
      {
        memcpy(mapped, coords, count * 2 * sizeof(float));
        resources.unmapBuffer(m_coordsSSBO);
      }

      // 3. 录制命令
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
      vkResetFences(device, 1, &m_fence);
      vkResetCommandBuffer(m_commandBuffer, 0);

      VkCommandBufferBeginInfo beginInfo{};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

      vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);

      uint32_t groupCount = (static_cast<uint32_t>(count) + 63) / 64;
      vkCmdDispatch(m_commandBuffer, groupCount, 1, 1);

      // 添加屏障
      VkBufferMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      barrier.buffer = m_outputSSBO.buffer;
      barrier.size = VK_WHOLE_SIZE;

      vkCmdPipelineBarrier(m_commandBuffer,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 0, nullptr, 1, &barrier, 0, nullptr);

      // 拷贝到 staging buffer
      VkBufferCopy copyRegion{};
      copyRegion.size = count * sizeof(float);
      vkCmdCopyBuffer(m_commandBuffer, m_outputSSBO.buffer, m_stagingBuffer.buffer, 1, &copyRegion);

      vkEndCommandBuffer(m_commandBuffer);

      // 4. 提交并等待
      VkSubmitInfo submitInfo{};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      // 5. 读取结果
      mapped = resources.mapBuffer(m_stagingBuffer);
      if (mapped)
      {
        memcpy(outResults, mapped, count * sizeof(float));
        resources.unmapBuffer(m_stagingBuffer);
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // 关闭执行器
    // ============================================================================

    void PerlinSimplexGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      vkDeviceWaitIdle(device);

      // 销毁 fence
      if (m_fence)
      {
        vkDestroyFence(device, m_fence, nullptr);
        m_fence = VK_NULL_HANDLE;
      }

      // 销毁命令池
      if (m_commandPool)
      {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
      }

      // 销毁管线
      if (m_pipeline)
      {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
      }

      // 销毁 shader module
      if (m_shaderModule)
      {
        vkDestroyShaderModule(device, m_shaderModule, nullptr);
        m_shaderModule = VK_NULL_HANDLE;
      }

      // 销毁管线布局
      if (m_pipelineLayout)
      {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
      }

      // 销毁描述符集布局
      if (m_descriptorSetLayout)
      {
        vkDestroyDescriptorSetLayout(device, m_descriptorSetLayout, nullptr);
        m_descriptorSetLayout = VK_NULL_HANDLE;
      }

      // 释放缓冲区
      resources.destroyBuffer(m_paramsUBO);
      resources.destroyBuffer(m_outputSSBO);
      resources.destroyBuffer(m_noiseDataSSBO);
      resources.destroyBuffer(m_coordsSSBO);
      resources.destroyBuffer(m_stagingBuffer);

      m_initialized = false;
      GPU_LOG_DEBUG("[PerlinSimplexGpuExecutor] 已关闭");
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
