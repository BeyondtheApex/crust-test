/**
 * @file PipelineSystem.cpp
 * @brief 管线系统实现 - Shader 编译与 Pipeline 管理
 */

#include "gpu/PipelineSystem.h"
#include "gpu/ResourceSystem.h"
#ifdef CRUST_USE_VULKAN

// Shaderc 头文件 (Vulkan SDK 提供)
#include <shaderc/shaderc.hpp>

#include <fstream>
#include <sstream>
#include <filesystem>
#include <cstdio>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // ShaderCompiler 实现
    // ============================================================================

    ShaderCompileResult ShaderCompiler::compile(
        const std::string &glslCode,
        ShaderType shaderType,
        const std::string &entryPoint)
    {
      ShaderCompileResult result;

      // 方案一: 使用命令行 glslc (更稳定)
      // 创建临时文件
      std::string tempDir = std::filesystem::temp_directory_path().string();
      std::string glslPath = tempDir + "/crust_temp_shader.glsl";
      std::string spirvPath = tempDir + "/crust_temp_shader.spv";

      // 写入 GLSL 代码到临时文件
      {
        std::ofstream glslFile(glslPath, std::ios::binary);
        if (!glslFile.is_open())
        {
          result.success = false;
          result.errorMessage = "无法创建临时 GLSL 文件";
          return result;
        }
        glslFile.write(glslCode.data(), glslCode.size());
        glslFile.close();
      }

      // 确定 shader stage
      std::string stageArg;
      switch (shaderType)
      {
      case ShaderType::Compute:
        stageArg = "compute";
        break;
      case ShaderType::Vertex:
        stageArg = "vertex";
        break;
      case ShaderType::Fragment:
        stageArg = "fragment";
        break;
      default:
        stageArg = "compute";
        break;
      }

      // 调用 glslc 编译
      // 注意: 需要确保 glslc 在 PATH 中或使用完整路径
      std::string command = "glslc -fshader-stage=" + stageArg +
                            " -o \"" + spirvPath + "\" \"" + glslPath + "\" 2>&1";

      // 执行命令
#ifdef _WIN32
      FILE *pipe = _popen(command.c_str(), "r");
#else
      FILE *pipe = popen(command.c_str(), "r");
#endif
      if (!pipe)
      {
        // 如果 glslc 不可用，回退到 shaderc
        GPU_LOG_WARN("[ShaderCompiler] glslc 不可用，回退到 shaderc 库");
        std::remove(glslPath.c_str());
        return compileWithShaderc(glslCode, shaderType, entryPoint);
      }

      // 读取错误输出
      std::string errorOutput;
      char buffer[256];
      while (fgets(buffer, sizeof(buffer), pipe) != nullptr)
      {
        errorOutput += buffer;
      }

#ifdef _WIN32
      int exitCode = _pclose(pipe);
#else
      int exitCode = pclose(pipe);
#endif

      if (exitCode != 0)
      {
        result.success = false;
        result.errorMessage = errorOutput.empty() ? "glslc 编译失败" : errorOutput;
        std::remove(glslPath.c_str());
        GPU_LOG_ERROR("[ShaderCompiler] glslc 编译失败: %s", result.errorMessage.c_str());
        return result;
      }

      // 读取 SPIR-V 输出
      {
        std::ifstream spirvFile(spirvPath, std::ios::binary | std::ios::ate);
        if (!spirvFile.is_open())
        {
          result.success = false;
          result.errorMessage = "无法读取 SPIR-V 输出文件";
          std::remove(glslPath.c_str());
          return result;
        }

        size_t fileSize = spirvFile.tellg();
        spirvFile.seekg(0, std::ios::beg);

        result.spirvCode.resize(fileSize / sizeof(uint32_t));
        spirvFile.read(reinterpret_cast<char *>(result.spirvCode.data()), fileSize);
        spirvFile.close();
      }

      // 清理临时文件
      std::remove(glslPath.c_str());
      std::remove(spirvPath.c_str());

      result.success = true;
      GPU_LOG_DEBUG("[ShaderCompiler] 编译成功，SPIR-V 大小: %zu 字节",
                    result.spirvCode.size() * sizeof(uint32_t));

      return result;
    }

    // 原始的 shaderc 编译方法
    ShaderCompileResult ShaderCompiler::compileWithShaderc(
        const std::string &glslCode,
        ShaderType shaderType,
        const std::string &entryPoint)
    {
      ShaderCompileResult result;

      try
      {
        // 创建编译器
        shaderc::Compiler compiler;
        shaderc::CompileOptions options;

        // 设置目标环境
        options.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        options.SetTargetSpirv(shaderc_spirv_version_1_5);

        // 使用零优化来避免潜在的编译器 bug
        options.SetOptimizationLevel(shaderc_optimization_level_zero);

        // 确定 Shader 类型
        shaderc_shader_kind kind;
        switch (shaderType)
        {
        case ShaderType::Compute:
          kind = shaderc_glsl_compute_shader;
          break;
        case ShaderType::Vertex:
          kind = shaderc_glsl_vertex_shader;
          break;
        case ShaderType::Fragment:
          kind = shaderc_glsl_fragment_shader;
          break;
        default:
          kind = shaderc_glsl_compute_shader;
        }

        // 编译
        shaderc::SpvCompilationResult module = compiler.CompileGlslToSpv(
            glslCode, kind, "shader", entryPoint.c_str(), options);

        if (module.GetCompilationStatus() != shaderc_compilation_status_success)
        {
          result.success = false;
          result.errorMessage = module.GetErrorMessage();
          GPU_LOG_ERROR("[ShaderCompiler] 编译失败: %s", result.errorMessage.c_str());
          return result;
        }

        // 拷贝 SPIR-V 代码
        result.spirvCode.assign(module.cbegin(), module.cend());
        result.success = true;

        GPU_LOG_DEBUG("[ShaderCompiler] 编译成功，SPIR-V 大小: %s 字节",
                      result.spirvCode.size() * sizeof(uint32_t));
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Exception during shader compilation: ") + e.what();
        GPU_LOG_ERROR("[ShaderCompiler] %s", result.errorMessage.c_str());
      }
      catch (...)
      {
        result.success = false;
        result.errorMessage = "Unknown exception during shader compilation";
        GPU_LOG_ERROR("[ShaderCompiler] %s", result.errorMessage.c_str());
      }

      return result;
    }

    ShaderCompileResult ShaderCompiler::compileFromFile(
        const std::string &filePath,
        ShaderType shaderType)
    {
      // 读取文件
      std::ifstream file(filePath);
      if (!file.is_open())
      {
        ShaderCompileResult result;
        result.success = false;
        result.errorMessage = "无法打开文件: " + filePath;
        GPU_LOG_ERROR("[ShaderCompiler] %s", result.errorMessage.c_str());
        return result;
      }

      std::stringstream buffer;
      buffer << file.rdbuf();

      return compile(buffer.str(), shaderType);
    }

    GpuResult ShaderCompiler::createShaderModule(
        const std::vector<uint32_t> &spirvCode,
        VkShaderModule *outModule)
    {
      auto &core = VulkanCore::instance();

      VkShaderModuleCreateInfo createInfo{};
      createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      createInfo.codeSize = spirvCode.size() * sizeof(uint32_t);
      createInfo.pCode = spirvCode.data();

      VkResult result = vkCreateShaderModule(core.getDevice(), &createInfo, nullptr, outModule);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[ShaderCompiler] 创建 Shader Module 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorShaderCompileFailed;
      }

      return GpuResult::Success;
    }

    void ShaderCompiler::destroyShaderModule(VkShaderModule module)
    {
      if (module == VK_NULL_HANDLE)
        return;
      auto &core = VulkanCore::instance();
      vkDestroyShaderModule(core.getDevice(), module, nullptr);
    }

    // ============================================================================
    // SpecConstantManager 实现
    // ============================================================================

    void SpecConstantManager::clear()
    {
      m_entries.clear();
      m_data.clear();
    }

    void SpecConstantManager::addInt32(uint32_t id, int32_t value)
    {
      SpecConstantEntry entry;
      entry.constantId = id;
      entry.offset = static_cast<uint32_t>(m_data.size());
      entry.size = sizeof(int32_t);
      m_entries.push_back(entry);

      const uint8_t *ptr = reinterpret_cast<const uint8_t *>(&value);
      m_data.insert(m_data.end(), ptr, ptr + sizeof(int32_t));
    }

    void SpecConstantManager::addUint32(uint32_t id, uint32_t value)
    {
      SpecConstantEntry entry;
      entry.constantId = id;
      entry.offset = static_cast<uint32_t>(m_data.size());
      entry.size = sizeof(uint32_t);
      m_entries.push_back(entry);

      const uint8_t *ptr = reinterpret_cast<const uint8_t *>(&value);
      m_data.insert(m_data.end(), ptr, ptr + sizeof(uint32_t));
    }

    void SpecConstantManager::addFloat(uint32_t id, float value)
    {
      SpecConstantEntry entry;
      entry.constantId = id;
      entry.offset = static_cast<uint32_t>(m_data.size());
      entry.size = sizeof(float);
      m_entries.push_back(entry);

      const uint8_t *ptr = reinterpret_cast<const uint8_t *>(&value);
      m_data.insert(m_data.end(), ptr, ptr + sizeof(float));
    }

    void SpecConstantManager::getSpecializationInfo(VkSpecializationInfo *outInfo) const
    {
      m_mapEntries.clear();
      m_mapEntries.reserve(m_entries.size());

      for (const auto &entry : m_entries)
      {
        VkSpecializationMapEntry mapEntry{};
        mapEntry.constantID = entry.constantId;
        mapEntry.offset = entry.offset;
        mapEntry.size = entry.size;
        m_mapEntries.push_back(mapEntry);
      }

      outInfo->mapEntryCount = static_cast<uint32_t>(m_mapEntries.size());
      outInfo->pMapEntries = m_mapEntries.data();
      outInfo->dataSize = m_data.size();
      outInfo->pData = m_data.data();
    }

    size_t SpecConstantManager::hash() const
    {
      size_t h = 0;
      for (size_t i = 0; i < m_data.size(); ++i)
      {
        h ^= std::hash<uint8_t>{}(m_data[i]) + 0x9e3779b9 + (h << 6) + (h >> 2);
      }
      for (const auto &entry : m_entries)
      {
        h ^= std::hash<uint32_t>{}(entry.constantId) + 0x9e3779b9 + (h << 6) + (h >> 2);
      }
      return h;
    }

    // ============================================================================
    // 配置哈希实现
    // ============================================================================

    size_t PipelineLayoutConfig::hash() const
    {
      size_t h = 0;
      for (auto layout : setLayouts)
      {
        h ^= std::hash<uint64_t>{}(reinterpret_cast<uint64_t>(layout)) + 0x9e3779b9 + (h << 6) + (h >> 2);
      }
      for (const auto &pc : pushConstants)
      {
        h ^= std::hash<uint32_t>{}(pc.stageFlags) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>{}(pc.offset) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>{}(pc.size) + 0x9e3779b9 + (h << 6) + (h >> 2);
      }
      return h;
    }

    size_t ComputePipelineConfig::hash() const
    {
      size_t h = 0;
      h ^= std::hash<uint64_t>{}(reinterpret_cast<uint64_t>(shaderModule));
      h ^= std::hash<uint64_t>{}(reinterpret_cast<uint64_t>(layout)) + 0x9e3779b9 + (h << 6) + (h >> 2);
      if (specConstants)
      {
        h ^= specConstants->hash() + 0x9e3779b9 + (h << 6) + (h >> 2);
      }
      return h;
    }

    // ============================================================================
    // PipelineSystem 实现
    // ============================================================================

    PipelineSystem &PipelineSystem::instance()
    {
      static PipelineSystem s_instance;
      return s_instance;
    }

    PipelineSystem::~PipelineSystem()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    GpuResult PipelineSystem::initialize()
    {
      if (m_initialized)
      {
        return GpuResult::Success;
      }

      GPU_LOG_INFO("[PipelineSystem] 开始初始化...");

      auto &core = VulkanCore::instance();

      // 创建 Pipeline 缓存
      VkPipelineCacheCreateInfo cacheInfo{};
      cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;

      VkResult result = vkCreatePipelineCache(core.getDevice(), &cacheInfo, nullptr, &m_pipelineCache);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_WARN("[PipelineSystem] Pipeline 缓存创建失败，继续执行");
        m_pipelineCache = VK_NULL_HANDLE;
      }

      m_initialized = true;
      GPU_LOG_INFO("[PipelineSystem] 初始化完成");
      return GpuResult::Success;
    }

    void PipelineSystem::shutdown()
    {
      GPU_LOG_INFO("[PipelineSystem] 开始关闭...");

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      if (device != VK_NULL_HANDLE)
      {
        // 销毁缓存的 Pipeline
        {
          std::lock_guard<std::mutex> lock(m_pipelineCacheMutex);
          for (auto &[hash, pipeline] : m_pipelineCache_map)
          {
            vkDestroyPipeline(device, pipeline, nullptr);
          }
          m_pipelineCache_map.clear();
        }

        // 销毁缓存的 Layout
        {
          std::lock_guard<std::mutex> lock(m_layoutCacheMutex);
          for (auto &[hash, layout] : m_layoutCache)
          {
            vkDestroyPipelineLayout(device, layout, nullptr);
          }
          m_layoutCache.clear();
        }

        // 销毁 Pipeline 缓存
        if (m_pipelineCache != VK_NULL_HANDLE)
        {
          vkDestroyPipelineCache(device, m_pipelineCache, nullptr);
          m_pipelineCache = VK_NULL_HANDLE;
        }
      }

      m_initialized = false;
      GPU_LOG_INFO("[PipelineSystem] 已关闭");
    }

    GpuResult PipelineSystem::createPipelineLayout(const PipelineLayoutConfig &config, VkPipelineLayout *outLayout)
    {
      auto &core = VulkanCore::instance();

      VkPipelineLayoutCreateInfo layoutInfo{};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = static_cast<uint32_t>(config.setLayouts.size());
      layoutInfo.pSetLayouts = config.setLayouts.data();
      layoutInfo.pushConstantRangeCount = static_cast<uint32_t>(config.pushConstants.size());
      layoutInfo.pPushConstantRanges = config.pushConstants.data();

      VkResult result = vkCreatePipelineLayout(core.getDevice(), &layoutInfo, nullptr, outLayout);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[PipelineSystem] 创建 Pipeline Layout 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorPipelineCreateFailed;
      }

      return GpuResult::Success;
    }

    GpuResult PipelineSystem::getOrCreatePipelineLayout(const PipelineLayoutConfig &config, VkPipelineLayout *outLayout)
    {
      size_t hash = config.hash();

      {
        std::lock_guard<std::mutex> lock(m_layoutCacheMutex);
        auto it = m_layoutCache.find(hash);
        if (it != m_layoutCache.end())
        {
          *outLayout = it->second;
          return GpuResult::Success;
        }
      }

      GpuResult result = createPipelineLayout(config, outLayout);
      if (result != GpuResult::Success)
      {
        return result;
      }

      {
        std::lock_guard<std::mutex> lock(m_layoutCacheMutex);
        m_layoutCache[hash] = *outLayout;
      }

      return GpuResult::Success;
    }

    void PipelineSystem::destroyPipelineLayout(VkPipelineLayout layout)
    {
      if (layout == VK_NULL_HANDLE)
        return;
      auto &core = VulkanCore::instance();
      vkDestroyPipelineLayout(core.getDevice(), layout, nullptr);
    }

    GpuResult PipelineSystem::createComputePipeline(const ComputePipelineConfig &config, VkPipeline *outPipeline)
    {
      auto &core = VulkanCore::instance();

      VkComputePipelineCreateInfo pipelineInfo{};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.layout = config.layout;

      // Shader Stage
      VkPipelineShaderStageCreateInfo stageInfo{};
      stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      stageInfo.module = config.shaderModule;
      stageInfo.pName = config.entryPoint;

      // 特化常量
      VkSpecializationInfo specInfo{};
      if (config.specConstants)
      {
        config.specConstants->getSpecializationInfo(&specInfo);
        stageInfo.pSpecializationInfo = &specInfo;
      }

      pipelineInfo.stage = stageInfo;

      VkResult result = vkCreateComputePipelines(
          core.getDevice(),
          m_pipelineCache,
          1,
          &pipelineInfo,
          nullptr,
          outPipeline);

      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[PipelineSystem] 创建 Compute Pipeline 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorPipelineCreateFailed;
      }

      return GpuResult::Success;
    }

    GpuResult PipelineSystem::getOrCreateComputePipeline(const ComputePipelineConfig &config, VkPipeline *outPipeline)
    {
      size_t hash = config.hash();

      {
        std::lock_guard<std::mutex> lock(m_pipelineCacheMutex);
        auto it = m_pipelineCache_map.find(hash);
        if (it != m_pipelineCache_map.end())
        {
          *outPipeline = it->second;
          return GpuResult::Success;
        }
      }

      GpuResult result = createComputePipeline(config, outPipeline);
      if (result != GpuResult::Success)
      {
        return result;
      }

      {
        std::lock_guard<std::mutex> lock(m_pipelineCacheMutex);
        m_pipelineCache_map[hash] = *outPipeline;
      }

      return GpuResult::Success;
    }

    void PipelineSystem::destroyPipeline(VkPipeline pipeline)
    {
      if (pipeline == VK_NULL_HANDLE)
        return;
      auto &core = VulkanCore::instance();
      vkDestroyPipeline(core.getDevice(), pipeline, nullptr);
    }

    GpuResult PipelineSystem::savePipelineCache(const std::string &filePath)
    {
      if (m_pipelineCache == VK_NULL_HANDLE)
      {
        return GpuResult::ErrorNotInitialized;
      }

      auto &core = VulkanCore::instance();

      // 获取缓存数据大小
      size_t dataSize = 0;
      VkResult result = vkGetPipelineCacheData(core.getDevice(), m_pipelineCache, &dataSize, nullptr);
      if (result != VK_SUCCESS || dataSize == 0)
      {
        GPU_LOG_WARN("[PipelineSystem] 获取 Pipeline 缓存数据失败");
        return GpuResult::ErrorUnknown;
      }

      // 获取缓存数据
      std::vector<uint8_t> data(dataSize);
      result = vkGetPipelineCacheData(core.getDevice(), m_pipelineCache, &dataSize, data.data());
      if (result != VK_SUCCESS)
      {
        GPU_LOG_WARN("[PipelineSystem] 读取 Pipeline 缓存数据失败");
        return GpuResult::ErrorUnknown;
      }

      // 写入文件
      std::ofstream file(filePath, std::ios::binary);
      if (!file.is_open())
      {
        GPU_LOG_WARN("[PipelineSystem] 无法创建缓存文件: %s", filePath.c_str());
        return GpuResult::ErrorUnknown;
      }

      file.write(reinterpret_cast<const char *>(data.data()), dataSize);

      GPU_LOG_INFO("[PipelineSystem] Pipeline 缓存已保存: %zu ({} KB)", filePath.c_str(), dataSize / 1024);
      return GpuResult::Success;
    }

    GpuResult PipelineSystem::loadPipelineCache(const std::string &filePath)
    {
      // 读取文件
      std::ifstream file(filePath, std::ios::binary | std::ios::ate);
      if (!file.is_open())
      {
        GPU_LOG_DEBUG("[PipelineSystem] 未找到缓存文件: %s", filePath.c_str());
        return GpuResult::ErrorUnknown;
      }

      size_t dataSize = static_cast<size_t>(file.tellg());
      file.seekg(0);

      std::vector<uint8_t> data(dataSize);
      file.read(reinterpret_cast<char *>(data.data()), dataSize);

      auto &core = VulkanCore::instance();

      // 销毁旧缓存
      if (m_pipelineCache != VK_NULL_HANDLE)
      {
        vkDestroyPipelineCache(core.getDevice(), m_pipelineCache, nullptr);
      }

      // 创建新缓存
      VkPipelineCacheCreateInfo cacheInfo{};
      cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
      cacheInfo.initialDataSize = dataSize;
      cacheInfo.pInitialData = data.data();

      VkResult result = vkCreatePipelineCache(core.getDevice(), &cacheInfo, nullptr, &m_pipelineCache);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_WARN("[PipelineSystem] 加载 Pipeline 缓存失败");
        // 创建空缓存
        cacheInfo.initialDataSize = 0;
        cacheInfo.pInitialData = nullptr;
        vkCreatePipelineCache(core.getDevice(), &cacheInfo, nullptr, &m_pipelineCache);
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[PipelineSystem] Pipeline 缓存已加载: %zu ({} KB)", filePath.c_str(), dataSize / 1024);
      return GpuResult::Success;
    }

    // ============================================================================
    // 便捷函数
    // ============================================================================

    GpuResult createStandardComputeLayout(
        uint32_t pushConstantSize,
        VkDescriptorSetLayout *outSetLayout,
        VkPipelineLayout *outPipelineLayout)
    {
      auto &resources = ResourceSystem::instance();
      auto &pipelines = PipelineSystem::instance();

      // 创建描述符布局：1个 Storage Buffer (output)
      VkDescriptorSetLayoutBinding binding{};
      binding.binding = 0;
      binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      binding.descriptorCount = 1;
      binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      GpuResult result = resources.createDescriptorSetLayout(&binding, 1, outSetLayout);
      if (result != GpuResult::Success)
      {
        return result;
      }

      // 创建 Pipeline Layout
      PipelineLayoutConfig layoutConfig;
      layoutConfig.setLayouts = {*outSetLayout};

      if (pushConstantSize > 0)
      {
        VkPushConstantRange pushConstant{};
        pushConstant.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pushConstant.offset = 0;
        pushConstant.size = pushConstantSize;
        layoutConfig.pushConstants = {pushConstant};
      }

      return pipelines.createPipelineLayout(layoutConfig, outPipelineLayout);
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
