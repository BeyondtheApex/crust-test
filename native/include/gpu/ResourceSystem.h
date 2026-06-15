/**
 * @file ResourceSystem.h
 * @brief 资源管理系统 - Buffer 分配与描述符管理
 *
 * ResourceSystem 负责：
 * 1. GPU Buffer 的分配与生命周期管理
 * 2. 描述符集的线性分配
 * 3. Staging Buffer 的环形管理
 * 4. 常驻资源 (Global Resources) 管理
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"

#ifdef CRUST_USE_VULKAN

#include <unordered_map>
#include <queue>
#include <mutex>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Buffer 类型与用途
    // ============================================================================

    /**
     * @brief Buffer 用途标志
     */
    enum class BufferUsage : uint32_t
    {
      // 存储类型
      StorageBuffer = 1 << 0,  // SSBO，Compute shader 读写
      UniformBuffer = 1 << 1,  // UBO，只读常量
      IndirectBuffer = 1 << 2, // Indirect dispatch/draw buffer

      // 传输相关
      TransferSrc = 1 << 3, // 传输源
      TransferDst = 1 << 4, // 传输目标

      // 常用组合
      DeviceLocal = 1 << 8, // 设备本地（高性能）
      HostVisible = 1 << 9, // CPU 可见（可映射）
      HostCached = 1 << 10, // CPU 缓存（回读优化）
      PersistentMapped = 1 << 11, // 创建时持久映射 (省去每帧 map/unmap)
    };

    inline BufferUsage operator|(BufferUsage a, BufferUsage b)
    {
      return static_cast<BufferUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    inline bool hasFlag(BufferUsage flags, BufferUsage flag)
    {
      return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(flag)) != 0;
    }

    // ============================================================================
    // Buffer 结构体
    // ============================================================================

    /**
     * @brief GPU Buffer 封装
     */
    struct GpuBuffer
    {
      VkBuffer buffer = VK_NULL_HANDLE;          // Vulkan Buffer 句柄
      VmaAllocation allocation = VK_NULL_HANDLE; // VMA 分配
      VkDeviceSize size = 0;                     // Buffer 大小
      BufferUsage usage = BufferUsage::StorageBuffer;
      void *mappedPtr = nullptr; // 映射指针（如果已映射）
      VkDeviceSize offset = 0;   // 在父 buffer 中的偏移（0 = 独立 buffer）

      bool isValid() const { return buffer != VK_NULL_HANDLE; }
      bool isMapped() const { return mappedPtr != nullptr; }
    };

    // ============================================================================
    // 噪声 SSBO 包
    // ============================================================================

    /**
     * @brief 只读噪声数据 SSBO 集合
     *
     * 将这 5 个 read-only SSBO 打包，一次传递代替 5 个参数。
     * 所有权由 SectionGpuExecutor 持有，子系统通过 const& 只读引用。
     */
    struct NoiseSSBOBundle
    {
      GpuBuffer noiseData;
      GpuBuffer splineData;
      GpuBuffer blendedNoise;
      GpuBuffer endIsland;
      GpuBuffer perlinSimplex;

      bool isValid() const
      {
        return noiseData.isValid() || splineData.isValid() ||
               blendedNoise.isValid() || endIsland.isValid() ||
               perlinSimplex.isValid();
      }
    };

    // ============================================================================
    // 描述符分配器
    // ============================================================================

    /**
     * @brief 描述符池配置
     */
    struct DescriptorPoolConfig
    {
      uint32_t maxSets = 1024;            // 最大 Set 数量
      uint32_t storageBufferCount = 2048; // Storage Buffer 描述符数量
      uint32_t uniformBufferCount = 512;  // Uniform Buffer 描述符数量
      uint32_t samplerCount = 256;        // Sampler 描述符数量
    };

    /**
     * @brief 线性描述符分配器
     *
     * 使用线性分配策略，每帧重置整个池。
     * 适合 Section 生成这种 "提交即忘" 的场景。
     */
    class DescriptorAllocator
    {
    public:
      DescriptorAllocator() = default;
      ~DescriptorAllocator();

      /**
       * @brief 初始化分配器
       * @param config 配置
       * @return 操作结果
       */
      GpuResult initialize(const DescriptorPoolConfig &config = DescriptorPoolConfig{});

      /**
       * @brief 分配描述符集
       * @param layout 描述符集布局
       * @param outSet 输出描述符集
       * @return 操作结果
       */
      GpuResult allocate(VkDescriptorSetLayout layout, VkDescriptorSet *outSet);

      /**
       * @brief 重置分配器（释放所有已分配的 Set）
       */
      void reset();

      /**
       * @brief 关闭分配器
       */
      void shutdown();

    private:
      VkDescriptorPool m_currentPool = VK_NULL_HANDLE;
      std::vector<VkDescriptorPool> m_usedPools; // 已用完的池
      std::vector<VkDescriptorPool> m_freePools; // 可重用的池
      DescriptorPoolConfig m_config;

      VkDescriptorPool grabPool();
      VkDescriptorPool createPool();
    };

    // ============================================================================
    // Staging Buffer 管理器
    // ============================================================================

    /**
     * @brief Staging Buffer 环形管理器
     *
     * 用于 CPU -> GPU 数据传输的临时缓冲区。
     * 使用环形缓冲区策略减少分配开销。
     */
    class StagingManager
    {
    public:
      StagingManager() = default;
      ~StagingManager();

      /**
       * @brief 初始化 Staging 管理器
       * @param totalSize 总缓冲区大小
       * @return 操作结果
       */
      GpuResult initialize(VkDeviceSize totalSize);

      /**
       * @brief 分配 Staging 空间
       * @param size 需要的大小
       * @param alignment 对齐要求
       * @param outOffset 输出偏移量
       * @param outMappedPtr 输出映射指针
       * @return 操作结果
       */
      GpuResult allocate(VkDeviceSize size, VkDeviceSize alignment,
                         VkDeviceSize *outOffset, void **outMappedPtr);

      /**
       * @brief 重置分配器（新帧开始时调用）
       */
      void reset();

      /**
       * @brief 获取 Staging Buffer
       */
      VkBuffer getBuffer() const { return m_buffer.buffer; }

      /**
       * @brief 关闭管理器
       */
      void shutdown();

    private:
      GpuBuffer m_buffer;
      VkDeviceSize m_offset = 0;    // 当前分配偏移
      VkDeviceSize m_totalSize = 0; // 总大小
    };

    // ============================================================================
    // 资源系统主类
    // ============================================================================

    /**
     * @brief 资源管理系统
     *
     * 提供统一的资源分配接口，管理：
     * - GPU Buffer 生命周期
     * - 描述符分配
     * - Staging 传输
     */
    class ResourceSystem
    {
    public:
      /**
       * @brief 获取单例实例
       */
      static ResourceSystem &instance();

      /**
       * @brief 初始化资源系统
       * @param stagingSize Staging Buffer 大小
       * @return 操作结果
       */
      GpuResult initialize(VkDeviceSize stagingSize = 64 * 1024 * 1024);

      /**
       * @brief 关闭资源系统
       */
      void shutdown();

      /**
       * @brief 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // ========================================================================
      // Buffer 管理
      // ========================================================================

      /**
       * @brief 创建 GPU Buffer
       * @param size Buffer 大小
       * @param usage 用途标志
       * @param outBuffer 输出 Buffer
       * @return 操作结果
       */
      GpuResult createBuffer(VkDeviceSize size, BufferUsage usage, GpuBuffer *outBuffer);

      /**
       * @brief 创建设备本地 Storage Buffer
       * @param size Buffer 大小
       * @param outBuffer 输出 Buffer
       * @return 操作结果
       */
      GpuResult createStorageBuffer(VkDeviceSize size, GpuBuffer *outBuffer)
      {
        return createBuffer(size,
                            BufferUsage::StorageBuffer | BufferUsage::TransferDst | BufferUsage::DeviceLocal,
                            outBuffer);
      }

      /**
       * @brief 创建可读回的 Storage Buffer
       * @param size Buffer 大小
       * @param outBuffer 输出 Buffer
       * @return 操作结果
       */
      GpuResult createReadbackBuffer(VkDeviceSize size, GpuBuffer *outBuffer)
      {
        return createBuffer(size,
                            BufferUsage::StorageBuffer | BufferUsage::TransferSrc | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::HostCached,
                            outBuffer);
      }

      /**
       * @brief 创建持久映射的可读回 Storage Buffer
       * 
       * 与 createReadbackBuffer 相同，但创建时即映射内存。
       * 省去每帧 vmaMapMemory/vmaUnmapMemory 调用。
       * 通过 GpuBuffer::mappedPtr 直接访问。
       */
      GpuResult createReadbackBufferPersistent(VkDeviceSize size, GpuBuffer *outBuffer)
      {
        return createBuffer(size,
                            BufferUsage::StorageBuffer | BufferUsage::TransferSrc | BufferUsage::TransferDst |
                                BufferUsage::HostVisible | BufferUsage::HostCached | BufferUsage::PersistentMapped,
                            outBuffer);
      }

      /**
       * @brief 创建 Uniform Buffer
       * @param size Buffer 大小
       * @param outBuffer 输出 Buffer
       * @return 操作结果
       */
      GpuResult createUniformBuffer(VkDeviceSize size, GpuBuffer *outBuffer)
      {
        return createBuffer(size,
                            BufferUsage::UniformBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible,
                            outBuffer);
      }

      /**
       * @brief 创建 Indirect Dispatch/Draw Buffer (可从 Host 更新)
       * @param size Buffer 大小
       * @param outBuffer 输出 Buffer
       * @return 操作结果
       */
      GpuResult createIndirectBuffer(VkDeviceSize size, GpuBuffer *outBuffer)
      {
        return createBuffer(size,
                            BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible,
                            outBuffer);
      }

      /**
       * @brief 销毁 Buffer
       * @param buffer 要销毁的 Buffer
       */
      void destroyBuffer(GpuBuffer &buffer);

      /**
       * @brief 映射 Buffer 内存
       * @param buffer Buffer
       * @return 映射后的指针，失败返回 nullptr
       */
      void *mapBuffer(GpuBuffer &buffer);

      /**
       * @brief 解除 Buffer 内存映射
       * @param buffer Buffer
       */
      void unmapBuffer(GpuBuffer &buffer);

      // ========================================================================
      // 描述符管理
      // ========================================================================

      /**
       * @brief 获取描述符分配器
       */
      DescriptorAllocator &getDescriptorAllocator() { return m_descriptorAllocator; }

      /**
       * @brief 创建描述符集布局
       * @param bindings 绑定描述
       * @param bindingCount 绑定数量
       * @param outLayout 输出布局
       * @return 操作结果
       */
      GpuResult createDescriptorSetLayout(
          const VkDescriptorSetLayoutBinding *bindings,
          uint32_t bindingCount,
          VkDescriptorSetLayout *outLayout);

      /**
       * @brief 销毁描述符集布局
       */
      void destroyDescriptorSetLayout(VkDescriptorSetLayout layout);

      /**
       * @brief 更新描述符集
       * @param writes 写入描述
       * @param writeCount 写入数量
       */
      void updateDescriptorSets(const VkWriteDescriptorSet *writes, uint32_t writeCount);

      // ========================================================================
      // Staging 管理
      // ========================================================================

      /**
       * @brief 获取 Staging 管理器
       */
      StagingManager &getStagingManager() { return m_stagingManager; }

      /**
       * @brief 上传数据到 GPU Buffer
       * @param cmdBuffer 命令缓冲区
       * @param data 源数据
       * @param size 数据大小
       * @param dstBuffer 目标 Buffer
       * @param dstOffset 目标偏移
       * @return 操作结果
       */
      GpuResult uploadToBuffer(VkCommandBuffer cmdBuffer,
                               const void *data, VkDeviceSize size,
                               VkBuffer dstBuffer, VkDeviceSize dstOffset = 0);

      /**
       * @brief 重置帧资源（每帧开始时调用）
       */
      void resetFrame();

    private:
      ResourceSystem() = default;
      ~ResourceSystem();

      ResourceSystem(const ResourceSystem &) = delete;
      ResourceSystem &operator=(const ResourceSystem &) = delete;

      bool m_initialized = false;

      DescriptorAllocator m_descriptorAllocator;
      StagingManager m_stagingManager;

      // 布局缓存
      std::unordered_map<size_t, VkDescriptorSetLayout> m_layoutCache;
      std::mutex m_layoutCacheMutex;
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
