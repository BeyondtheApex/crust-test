/**
 * @file VulkanCore.cpp
 * @brief Vulkan 核心实现 - 第一部分：初始化与设备选择
 */

#include "gpu/VulkanCore.h"
#ifdef CRUST_USE_VULKAN

#include <algorithm>
#include <cstring>
#include <set>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 单例实现
    // ============================================================================

    VulkanCore &VulkanCore::instance()
    {
      static VulkanCore s_instance;
      return s_instance;
    }

    VulkanCore::~VulkanCore()
    {
      if (m_initialized.load(std::memory_order_acquire))
      {
        shutdown();
      }
    }

    // ============================================================================
    // 初始化与关闭
    // ============================================================================

    GpuResult VulkanCore::initialize(const GpuConfig &config)
    {
      // 防止重复初始化
      if (m_initialized.load(std::memory_order_acquire))
      {
        GPU_LOG_WARN("[VulkanCore] 已经初始化，跳过");
        return GpuResult::Success;
      }

      m_config = config;

      GPU_LOG_INFO("[VulkanCore] 开始初始化 Vulkan...");

      // 1. 初始化 VOLK 函数加载器
      GpuResult result = initializeVolk();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VulkanCore] VOLK 初始化失败");
        return result;
      }

      // 2. 创建 Vulkan 实例
      result = createInstance(config.enableValidation);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VulkanCore] Vulkan 实例创建失败");
        shutdown();
        return result;
      }

      // 3. 设置调试回调 (如果启用验证层)
      if (config.enableValidation)
      {
        result = setupDebugMessenger();
        if (result != GpuResult::Success)
        {
          GPU_LOG_WARN("[VulkanCore] 调试回调设置失败，继续执行");
          // 这不是致命错误，继续
        }
      }

      // 4. 选择物理设备
      result = selectPhysicalDevice(config.preferDiscreteGpu);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VulkanCore] 物理设备选择失败");
        shutdown();
        return result;
      }

      // 5. 创建逻辑设备
      result = createLogicalDevice();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VulkanCore] 逻辑设备创建失败");
        shutdown();
        return result;
      }

      // 6. 创建 VMA 分配器
      result = createVmaAllocator();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VulkanCore] VMA 分配器创建失败");
        shutdown();
        return result;
      }

      // 7. 查询设备能力
      queryDeviceCapabilities();

      m_initialized.store(true, std::memory_order_release);

      GPU_LOG_INFO("[VulkanCore] Vulkan 初始化成功");
      GPU_LOG_INFO("[VulkanCore] 设备: %s", m_capabilities.deviceName.c_str());
      GPU_LOG_INFO("[VulkanCore] 显存: %zu MB", m_capabilities.totalDeviceMemory / (1024 * 1024));
      GPU_LOG_INFO("[VulkanCore] Subgroup 大小: %zu", m_capabilities.subgroupSize);
      GPU_LOG_INFO("[VulkanCore] Timeline Semaphore: %s",
                   m_capabilities.supportsTimelineSemaphores ? "支持" : "不支持");

      return GpuResult::Success;
    }

    void VulkanCore::shutdown()
    {
      GPU_LOG_INFO("[VulkanCore] 开始关闭 Vulkan...");

      // 等待设备空闲
      if (m_device != VK_NULL_HANDLE)
      {
        vkDeviceWaitIdle(m_device);
      }

      // 销毁 VMA 分配器
      if (m_vmaAllocator != VK_NULL_HANDLE)
      {
        vmaDestroyAllocator(m_vmaAllocator);
        m_vmaAllocator = VK_NULL_HANDLE;
      }

      // 销毁逻辑设备
      if (m_device != VK_NULL_HANDLE)
      {
        vkDestroyDevice(m_device, nullptr);
        m_device = VK_NULL_HANDLE;
      }

      // 销毁调试回调
      if (m_debugMessenger != VK_NULL_HANDLE)
      {
        vkDestroyDebugUtilsMessengerEXT(m_instance, m_debugMessenger, nullptr);
        m_debugMessenger = VK_NULL_HANDLE;
      }

      // 销毁实例
      if (m_instance != VK_NULL_HANDLE)
      {
        vkDestroyInstance(m_instance, nullptr);
        m_instance = VK_NULL_HANDLE;
      }

      m_physicalDevice = VK_NULL_HANDLE;
      m_computeQueue = VK_NULL_HANDLE;
      m_computeQueue2 = VK_NULL_HANDLE;
      m_transferQueue = VK_NULL_HANDLE;

      m_initialized.store(false, std::memory_order_release);

      GPU_LOG_INFO("[VulkanCore] Vulkan 已关闭");
    }

    // ============================================================================
    // VOLK 初始化
    // ============================================================================

    GpuResult VulkanCore::initializeVolk()
    {
      VkResult result = volkInitialize();
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VulkanCore] volkInitialize 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorVulkanNotAvailable;
      }
      GPU_LOG_DEBUG("[VulkanCore] VOLK 初始化成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // Vulkan 实例创建
    // ============================================================================

    GpuResult VulkanCore::createInstance(bool enableValidation)
    {
      // 应用信息
      VkApplicationInfo appInfo{};
      appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
      appInfo.pApplicationName = "Crust";
      appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
      appInfo.pEngineName = "Crust Native";
      appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
      appInfo.apiVersion = VK_API_VERSION_1_2; // 使用 Vulkan 1.2 获取 Timeline Semaphore

      // 需要的扩展
      std::vector<const char *> extensions;

      // 枚举可用扩展
      uint32_t extensionCount = 0;
      vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
      std::vector<VkExtensionProperties> availableExtensions(extensionCount);
      vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, availableExtensions.data());

      // 检查调试扩展是否可用
      bool debugUtilsAvailable = false;
      bool portabilityEnumerationAvailable = false;
      for (const auto &ext : availableExtensions)
      {
        if (strcmp(ext.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0)
        {
          debugUtilsAvailable = true;
        }
        if (strcmp(ext.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
        {
          portabilityEnumerationAvailable = true;
        }
      }

      if (enableValidation && debugUtilsAvailable)
      {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
      }

      // macOS MoltenVK 需要 portability 扩展
      if (portabilityEnumerationAvailable)
      {
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        GPU_LOG_DEBUG("[VulkanCore] 启用 portability enumeration 扩展（macOS MoltenVK 支持）");
      }

      // 验证层
      std::vector<const char *> validationLayers;
      if (enableValidation)
      {
        // 检查验证层是否可用
        uint32_t layerCount = 0;
        vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
        std::vector<VkLayerProperties> availableLayers(layerCount);
        vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());

        const char *standardValidation = "VK_LAYER_KHRONOS_validation";
        for (const auto &layer : availableLayers)
        {
          if (strcmp(layer.layerName, standardValidation) == 0)
          {
            validationLayers.push_back(standardValidation);
            GPU_LOG_DEBUG("[VulkanCore] 启用验证层: %s", standardValidation);
            break;
          }
        }

        if (validationLayers.empty())
        {
          GPU_LOG_WARN("[VulkanCore] 验证层不可用，跳过");
        }
      }

      // 创建实例
      VkInstanceCreateInfo createInfo{};
      createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
      createInfo.pApplicationInfo = &appInfo;
      createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
      createInfo.ppEnabledExtensionNames = extensions.data();
      createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
      createInfo.ppEnabledLayerNames = validationLayers.data();

      // macOS MoltenVK 需要设置 portability enumeration 标志
      if (portabilityEnumerationAvailable)
      {
        createInfo.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
      }

      VkResult result = vkCreateInstance(&createInfo, nullptr, &m_instance);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VulkanCore] vkCreateInstance 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorVulkanNotAvailable;
      }

      // 加载实例级函数
      volkLoadInstance(m_instance);

      GPU_LOG_DEBUG("[VulkanCore] Vulkan 实例创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 调试回调设置
    // ============================================================================

    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanCore::debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT messageType,
        const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData,
        void *pUserData)
    {
      VulkanCore *core = static_cast<VulkanCore *>(pUserData);

      DebugLevel level = DebugLevel::Info;
      if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
      {
        level = DebugLevel::Error;
      }
      else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
      {
        level = DebugLevel::Warning;
      }
      else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT)
      {
        level = DebugLevel::Verbose;
      }

      // 调用用户回调
      if (core)
      {
        std::lock_guard<std::mutex> lock(core->m_debugCallbackMutex);
        if (core->m_debugCallback)
        {
          core->m_debugCallback(level, pCallbackData->pMessage);
        }
      }

      // 同时输出到日志
      switch (level)
      {
      case DebugLevel::Error:
        GPU_LOG_ERROR("[Vulkan] %s", pCallbackData->pMessage);
        break;
      case DebugLevel::Warning:
        GPU_LOG_WARN("[Vulkan] %s", pCallbackData->pMessage);
        break;
      case DebugLevel::Verbose:
        GPU_LOG_DEBUG("[Vulkan] %s", pCallbackData->pMessage);
        break;
      default:
        GPU_LOG_INFO("[Vulkan] %s", pCallbackData->pMessage);
        break;
      }

      return VK_FALSE; // 不中断调用
    }

    GpuResult VulkanCore::setupDebugMessenger()
    {
      VkDebugUtilsMessengerCreateInfoEXT createInfo{};
      createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
      createInfo.messageSeverity =
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      createInfo.messageType =
          VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
      createInfo.pfnUserCallback = debugCallback;
      createInfo.pUserData = this;

      VkResult result = vkCreateDebugUtilsMessengerEXT(
          m_instance, &createInfo, nullptr, &m_debugMessenger);

      if (result != VK_SUCCESS)
      {
        GPU_LOG_WARN("[VulkanCore] 调试消息回调创建失败: %d", static_cast<int>(result));
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_DEBUG("[VulkanCore] 调试消息回调已设置");
      return GpuResult::Success;
    }

    // ============================================================================
    // 物理设备选择
    // ============================================================================

    QueueFamilyIndices VulkanCore::findQueueFamilies(VkPhysicalDevice device)
    {
      QueueFamilyIndices indices;

      uint32_t queueFamilyCount = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, nullptr);
      std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
      vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, queueFamilies.data());

      for (uint32_t i = 0; i < queueFamilyCount; ++i)
      {
        const auto &queueFamily = queueFamilies[i];

        // 查找 Compute 队列
        if (!indices.computeFamily.has_value() && (queueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT))
        {
          indices.computeFamily = i;
        }

        // 查找专用 Transfer 队列（不支持 Graphics 和 Compute）
        if (!indices.transferFamily.has_value() &&
            (queueFamily.queueFlags & VK_QUEUE_TRANSFER_BIT) &&
            !(queueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            !(queueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT))
        {
          indices.transferFamily = i;
        }
      }

      return indices;
    }

    int32_t VulkanCore::rateDevice(VkPhysicalDevice device, bool preferDiscrete)
    {
      VkPhysicalDeviceProperties properties;
      VkPhysicalDeviceFeatures features;
      vkGetPhysicalDeviceProperties(device, &properties);
      vkGetPhysicalDeviceFeatures(device, &features);

      int32_t score = 0;

      // 设备类型评分
      switch (properties.deviceType)
      {
      case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        score += preferDiscrete ? 10000 : 5000;
        break;
      case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        score += preferDiscrete ? 5000 : 10000;
        break;
      case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        score += 1000;
        break;
      case VK_PHYSICAL_DEVICE_TYPE_CPU:
        score += 100;
        break;
      default:
        break;
      }

      // 检查是否有 Compute 队列
      QueueFamilyIndices indices = findQueueFamilies(device);
      if (!indices.computeFamily.has_value())
      {
        return -1; // 必须有 Compute 队列
      }

      // 有专用 Transfer 队列加分
      if (indices.transferFamily.has_value())
      {
        score += 500;
      }

      // 检查 Timeline Semaphore 支持 (Vulkan 1.2 核心特性)
      VkPhysicalDeviceVulkan12Features features12{};
      features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;

      VkPhysicalDeviceFeatures2 features2{};
      features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
      features2.pNext = &features12;
      vkGetPhysicalDeviceFeatures2(device, &features2);

      if (features12.timelineSemaphore)
      {
        score += 1000; // Timeline Semaphore 是我们的关键特性
      }

      // 显存大小加分
      VkPhysicalDeviceMemoryProperties memProps;
      vkGetPhysicalDeviceMemoryProperties(device, &memProps);
      VkDeviceSize totalDeviceMemory = 0;
      for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i)
      {
        if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        {
          totalDeviceMemory += memProps.memoryHeaps[i].size;
        }
      }
      score += static_cast<int32_t>(totalDeviceMemory / (1024 * 1024 * 1024)); // 每 GB 加 1 分

      GPU_LOG_DEBUG("[VulkanCore] 设备 '%s' 评分: {}", properties.deviceName, score);
      return score;
    }

    GpuResult VulkanCore::selectPhysicalDevice(bool preferDiscrete)
    {
      uint32_t deviceCount = 0;
      vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr);

      if (deviceCount == 0)
      {
        GPU_LOG_ERROR("[VulkanCore] 没有找到支持 Vulkan 的 GPU");
        return GpuResult::ErrorNoSuitableDevice;
      }

      std::vector<VkPhysicalDevice> devices(deviceCount);
      vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data());

      GPU_LOG_INFO("[VulkanCore] 发现 %zu 个 GPU", deviceCount);

      // 评分并选择最佳设备
      VkPhysicalDevice bestDevice = VK_NULL_HANDLE;
      int32_t bestScore = -1;

      for (const auto &device : devices)
      {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(device, &props);
        GPU_LOG_DEBUG("[VulkanCore] 检查设备: %s", props.deviceName);

        int32_t score = rateDevice(device, preferDiscrete);
        if (score > bestScore)
        {
          bestScore = score;
          bestDevice = device;
        }
      }

      if (bestDevice == VK_NULL_HANDLE || bestScore < 0)
      {
        GPU_LOG_ERROR("[VulkanCore] 没有找到合适的 GPU");
        return GpuResult::ErrorNoSuitableDevice;
      }

      m_physicalDevice = bestDevice;
      m_queueFamilyIndices = findQueueFamilies(bestDevice);

      VkPhysicalDeviceProperties props;
      vkGetPhysicalDeviceProperties(m_physicalDevice, &props);
      GPU_LOG_INFO("[VulkanCore] 选择设备: %s", props.deviceName);

      return GpuResult::Success;
    }

    // ============================================================================
    // 逻辑设备创建
    // ============================================================================

    GpuResult VulkanCore::createLogicalDevice()
    {
      // 准备队列创建信息
      std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
      std::set<uint32_t> uniqueQueueFamilies = {m_queueFamilyIndices.computeFamily.value()};

      if (m_queueFamilyIndices.transferFamily.has_value())
      {
        uniqueQueueFamilies.insert(m_queueFamilyIndices.transferFamily.value());
      }

      // 查询 compute family 的支持队列数量
      uint32_t computeQueueCount = 1;
      {
        uint32_t qfCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfProps(qfCount);
        vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &qfCount, qfProps.data());
        uint32_t cf = m_queueFamilyIndices.computeFamily.value();
        if (cf < qfCount && qfProps[cf].queueCount >= 2)
        {
          computeQueueCount = 2;
          GPU_LOG_INFO("[VulkanCore] Compute 队列家族支持 %u 个队列, 请求 2 个", qfProps[cf].queueCount);
        }
        else
        {
          GPU_LOG_INFO("[VulkanCore] Compute 队列家族仅支持 1 个队列, 并行 dispatch 不可用");
        }
      }

      float queuePriority = 1.0f;
      std::vector<float> computePriorities(computeQueueCount, 1.0f);
      for (uint32_t queueFamily : uniqueQueueFamilies)
      {
        VkDeviceQueueCreateInfo queueCreateInfo{};
        queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueCreateInfo.queueFamilyIndex = queueFamily;
        if (queueFamily == m_queueFamilyIndices.computeFamily.value())
        {
          queueCreateInfo.queueCount = computeQueueCount;
          queueCreateInfo.pQueuePriorities = computePriorities.data();
        }
        else
        {
          queueCreateInfo.queueCount = 1;
          queueCreateInfo.pQueuePriorities = &queuePriority;
        }
        queueCreateInfos.push_back(queueCreateInfo);
      }

      // 启用 Vulkan 1.2 特性
      VkPhysicalDeviceVulkan12Features features12{};
      features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
      features12.timelineSemaphore = VK_TRUE; // 必须启用
      features12.hostQueryReset = VK_TRUE;

      VkPhysicalDeviceFeatures2 features2{};
      features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
      features2.pNext = &features12;

      // macOS MoltenVK 需要 portability subset 扩展
      std::vector<const char *> deviceExtensions;

      // 检查是否需要 portability subset
      uint32_t deviceExtCount = 0;
      vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &deviceExtCount, nullptr);
      std::vector<VkExtensionProperties> availableDeviceExts(deviceExtCount);
      vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &deviceExtCount, availableDeviceExts.data());

      for (const auto &ext : availableDeviceExts)
      {
        if (strcmp(ext.extensionName, "VK_KHR_portability_subset") == 0)
        {
          deviceExtensions.push_back("VK_KHR_portability_subset");
          GPU_LOG_DEBUG("[VulkanCore] 启用设备扩展: VK_KHR_portability_subset");
          break;
        }
      }

      // 创建逻辑设备
      VkDeviceCreateInfo createInfo{};
      createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
      createInfo.pNext = &features2;
      createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
      createInfo.pQueueCreateInfos = queueCreateInfos.data();
      createInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
      createInfo.ppEnabledExtensionNames = deviceExtensions.empty() ? nullptr : deviceExtensions.data();

      VkResult result = vkCreateDevice(m_physicalDevice, &createInfo, nullptr, &m_device);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VulkanCore] vkCreateDevice 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorNoSuitableDevice;
      }

      // 加载设备级函数
      volkLoadDevice(m_device);

      // 获取队列句柄
      vkGetDeviceQueue(m_device, m_queueFamilyIndices.computeFamily.value(), 0, &m_computeQueue);

      if (computeQueueCount >= 2)
      {
        vkGetDeviceQueue(m_device, m_queueFamilyIndices.computeFamily.value(), 1, &m_computeQueue2);
        GPU_LOG_INFO("[VulkanCore] 已获取 Compute Queue 2 (并行 dispatch 可用)");
      }

      if (m_queueFamilyIndices.transferFamily.has_value())
      {
        vkGetDeviceQueue(m_device, m_queueFamilyIndices.transferFamily.value(), 0, &m_transferQueue);
      }

      GPU_LOG_DEBUG("[VulkanCore] 逻辑设备创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // VMA 分配器创建
    // ============================================================================

    GpuResult VulkanCore::createVmaAllocator()
    {
      // 配置 VMA 使用 VOLK 函数
      VmaVulkanFunctions vulkanFunctions{};
      vulkanFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
      vulkanFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
      vulkanFunctions.vkGetPhysicalDeviceProperties = vkGetPhysicalDeviceProperties;
      vulkanFunctions.vkGetPhysicalDeviceMemoryProperties = vkGetPhysicalDeviceMemoryProperties;
      vulkanFunctions.vkAllocateMemory = vkAllocateMemory;
      vulkanFunctions.vkFreeMemory = vkFreeMemory;
      vulkanFunctions.vkMapMemory = vkMapMemory;
      vulkanFunctions.vkUnmapMemory = vkUnmapMemory;
      vulkanFunctions.vkFlushMappedMemoryRanges = vkFlushMappedMemoryRanges;
      vulkanFunctions.vkInvalidateMappedMemoryRanges = vkInvalidateMappedMemoryRanges;
      vulkanFunctions.vkBindBufferMemory = vkBindBufferMemory;
      vulkanFunctions.vkBindImageMemory = vkBindImageMemory;
      vulkanFunctions.vkGetBufferMemoryRequirements = vkGetBufferMemoryRequirements;
      vulkanFunctions.vkGetImageMemoryRequirements = vkGetImageMemoryRequirements;
      vulkanFunctions.vkCreateBuffer = vkCreateBuffer;
      vulkanFunctions.vkDestroyBuffer = vkDestroyBuffer;
      vulkanFunctions.vkCreateImage = vkCreateImage;
      vulkanFunctions.vkDestroyImage = vkDestroyImage;
      vulkanFunctions.vkCmdCopyBuffer = vkCmdCopyBuffer;

      VmaAllocatorCreateInfo allocatorInfo{};
      allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_2;
      allocatorInfo.physicalDevice = m_physicalDevice;
      allocatorInfo.device = m_device;
      allocatorInfo.instance = m_instance;
      allocatorInfo.pVulkanFunctions = &vulkanFunctions;

      VkResult result = vmaCreateAllocator(&allocatorInfo, &m_vmaAllocator);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VulkanCore] vmaCreateAllocator 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorOutOfHostMemory;
      }

      GPU_LOG_DEBUG("[VulkanCore] VMA 分配器创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 设备能力查询
    // ============================================================================

    void VulkanCore::queryDeviceCapabilities()
    {
      VkPhysicalDeviceProperties properties;
      vkGetPhysicalDeviceProperties(m_physicalDevice, &properties);

      m_capabilities.deviceName = properties.deviceName;
      m_capabilities.vendorId = properties.vendorID;
      m_capabilities.deviceId = properties.deviceID;
      m_capabilities.deviceType = properties.deviceType;

      // Compute 能力
      m_capabilities.maxComputeWorkGroupCount[0] = properties.limits.maxComputeWorkGroupCount[0];
      m_capabilities.maxComputeWorkGroupCount[1] = properties.limits.maxComputeWorkGroupCount[1];
      m_capabilities.maxComputeWorkGroupCount[2] = properties.limits.maxComputeWorkGroupCount[2];
      m_capabilities.maxComputeWorkGroupSize[0] = properties.limits.maxComputeWorkGroupSize[0];
      m_capabilities.maxComputeWorkGroupSize[1] = properties.limits.maxComputeWorkGroupSize[1];
      m_capabilities.maxComputeWorkGroupSize[2] = properties.limits.maxComputeWorkGroupSize[2];
      m_capabilities.maxComputeWorkGroupInvocations = properties.limits.maxComputeWorkGroupInvocations;
      m_capabilities.maxComputeSharedMemorySize = properties.limits.maxComputeSharedMemorySize;

      // 显存信息
      VkPhysicalDeviceMemoryProperties memProps;
      vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memProps);

      m_capabilities.totalDeviceMemory = 0;
      m_capabilities.totalHostVisibleMemory = 0;

      for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i)
      {
        if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        {
          m_capabilities.totalDeviceMemory += memProps.memoryHeaps[i].size;
        }
        else
        {
          m_capabilities.totalHostVisibleMemory += memProps.memoryHeaps[i].size;
        }
      }

      // Vulkan 1.2 特性
      VkPhysicalDeviceVulkan12Features features12{};
      features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;

      VkPhysicalDeviceFeatures2 features2{};
      features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
      features2.pNext = &features12;
      vkGetPhysicalDeviceFeatures2(m_physicalDevice, &features2);

      m_capabilities.supportsTimelineSemaphores = features12.timelineSemaphore;
      m_capabilities.supportsDescriptorIndexing = features12.descriptorIndexing;

      // Subgroup 信息
      VkPhysicalDeviceSubgroupProperties subgroupProps{};
      subgroupProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;

      VkPhysicalDeviceProperties2 props2{};
      props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
      props2.pNext = &subgroupProps;
      vkGetPhysicalDeviceProperties2(m_physicalDevice, &props2);

      m_capabilities.subgroupSize = subgroupProps.subgroupSize;
      m_capabilities.subgroupFeatures = subgroupProps.supportedOperations;

      // Transfer Queue 检测
      m_capabilities.hasDedicatedTransferQueue = m_queueFamilyIndices.transferFamily.has_value();

      // ReBAR 检测: 查找同时具有 DEVICE_LOCAL + HOST_VISIBLE 的大块内存堆
      // 这在支持 Resizable BAR 的系统上可用 (如 NVIDIA RTX 30+/40+, AMD RX 6000+)
      // 以及集显/统一内存架构 (如 Apple M 系列, 移动端) 上天然支持
      m_capabilities.supportsReBAR = false;
      m_capabilities.isUMA = (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || 
                              properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU); // Mac 通常识别为集成

      for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
          VkMemoryPropertyFlags flags = memProps.memoryTypes[i].propertyFlags;
          if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && 
              (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
              
              uint32_t heapIdx = memProps.memoryTypes[i].heapIndex;
              VkDeviceSize heapSize = memProps.memoryHeaps[heapIdx].size;

              // 对独显：只要能直接访问的显存 > 256MB，就是 ReBAR
              // 对 Mac/集显：天然支持全量访问
              if (heapSize > 256ULL * 1024 * 1024 || m_capabilities.isUMA) {
                  m_capabilities.supportsReBAR = true;
                  m_capabilities.rebarBudget = std::max(m_capabilities.rebarBudget, heapSize);
              }
          }
      }

      GPU_LOG_INFO("[VulkanCore] Transfer Queue: %s",
                   m_capabilities.hasDedicatedTransferQueue ? "专用" : "无 (复用 Compute)");
      GPU_LOG_INFO("[VulkanCore] ReBAR: %s (budget: %.0f MB)",
                   m_capabilities.supportsReBAR ? "支持" : "不支持",
                   m_capabilities.rebarBudget / (1024.0 * 1024.0));
    }

    // ============================================================================
    // 调试功能
    // ============================================================================

    void VulkanCore::setDebugCallback(DebugCallback callback)
    {
      std::lock_guard<std::mutex> lock(m_debugCallbackMutex);
      m_debugCallback = std::move(callback);
    }

    void VulkanCore::setObjectName(VkObjectType objectType, uint64_t objectHandle, const char *name)
    {
      if (!m_config.enableDebugNames || m_device == VK_NULL_HANDLE)
      {
        return;
      }

      VkDebugUtilsObjectNameInfoEXT nameInfo{};
      nameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
      nameInfo.objectType = objectType;
      nameInfo.objectHandle = objectHandle;
      nameInfo.pObjectName = name;

      vkSetDebugUtilsObjectNameEXT(m_device, &nameInfo);
    }

    // ============================================================================
    // 命令池管理
    // ============================================================================

    GpuResult VulkanCore::createComputeCommandPool(VkCommandPoolCreateFlags flags, VkCommandPool *outPool)
    {
      if (!m_initialized.load(std::memory_order_acquire))
      {
        return GpuResult::ErrorNotInitialized;
      }

      VkCommandPoolCreateInfo poolInfo{};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.flags = flags;
      poolInfo.queueFamilyIndex = m_queueFamilyIndices.computeFamily.value();

      VkResult result = vkCreateCommandPool(m_device, &poolInfo, nullptr, outPool);
      if (result != VK_SUCCESS)
      {
        return fromVkResult(result);
      }

      return GpuResult::Success;
    }

    void VulkanCore::destroyCommandPool(VkCommandPool pool)
    {
      if (m_device != VK_NULL_HANDLE && pool != VK_NULL_HANDLE)
      {
        vkDestroyCommandPool(m_device, pool, nullptr);
      }
    }

    // ============================================================================
    // 同步原语
    // ============================================================================

    GpuResult VulkanCore::createTimelineSemaphore(uint64_t initialValue, VkSemaphore *outSemaphore)
    {
      if (!m_initialized.load(std::memory_order_acquire))
      {
        return GpuResult::ErrorNotInitialized;
      }

      VkSemaphoreTypeCreateInfo typeInfo{};
      typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
      typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
      typeInfo.initialValue = initialValue;

      VkSemaphoreCreateInfo semaphoreInfo{};
      semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
      semaphoreInfo.pNext = &typeInfo;

      VkResult result = vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, outSemaphore);
      return fromVkResult(result);
    }

    GpuResult VulkanCore::createFence(bool signaled, VkFence *outFence)
    {
      if (!m_initialized.load(std::memory_order_acquire))
      {
        return GpuResult::ErrorNotInitialized;
      }

      VkFenceCreateInfo fenceInfo{};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = signaled ? VK_FENCE_CREATE_SIGNALED_BIT : 0;

      VkResult result = vkCreateFence(m_device, &fenceInfo, nullptr, outFence);
      return fromVkResult(result);
    }

    GpuResult VulkanCore::waitForFence(VkFence fence, uint64_t timeoutNs)
    {
      VkResult result = vkWaitForFences(m_device, 1, &fence, VK_TRUE, timeoutNs);
      return fromVkResult(result);
    }

    GpuResult VulkanCore::resetFence(VkFence fence)
    {
      VkResult result = vkResetFences(m_device, 1, &fence);
      return fromVkResult(result);
    }

    GpuResult VulkanCore::waitSemaphoreValue(VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs)
    {
      VkSemaphoreWaitInfo waitInfo{};
      waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
      waitInfo.semaphoreCount = 1;
      waitInfo.pSemaphores = &semaphore;
      waitInfo.pValues = &value;

      VkResult result = vkWaitSemaphores(m_device, &waitInfo, timeoutNs);
      return fromVkResult(result);
    }

    GpuResult VulkanCore::signalSemaphoreValue(VkSemaphore semaphore, uint64_t value)
    {
      VkSemaphoreSignalInfo signalInfo{};
      signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
      signalInfo.semaphore = semaphore;
      signalInfo.value = value;

      VkResult result = vkSignalSemaphore(m_device, &signalInfo);
      return fromVkResult(result);
    }

    void VulkanCore::destroySemaphore(VkSemaphore semaphore)
    {
      if (m_device != VK_NULL_HANDLE && semaphore != VK_NULL_HANDLE)
      {
        vkDestroySemaphore(m_device, semaphore, nullptr);
      }
    }

    void VulkanCore::destroyFence(VkFence fence)
    {
      if (m_device != VK_NULL_HANDLE && fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(m_device, fence, nullptr);
      }
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
