/**
 * GlobalPools 实现
 *
 * 注意：对象池（SectionPool, SectionDataPool, ChunkColumnPool）
 * 现在由 WorldContext 管理，每个 World 有自己的池实例。
 * GlobalPools 只管理真正的全局资源：
 * - empty_air / uniform 缓存
 * - IPC 服务
 */

#include "memory/GlobalPools.h"
#include "memory/Allocator.h"
#include "world/World.h"
#include <cstring>
#include <new>
#include <cstdio>

#ifdef _WIN32
#include <windows.h>
#endif

namespace crust
{

  // ============================================================================
  // 辅助函数：生成带 PID 的 IPC 通道名称
  // ============================================================================
  static std::string makeIpcChannelName()
  {
#ifdef _WIN32
    DWORD pid = GetCurrentProcessId();
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "Local\\crust_ipc_%u", static_cast<unsigned>(pid));
#else
    pid_t pid = getpid();
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "/crust_ipc_%u", static_cast<unsigned>(pid));
#endif
    return std::string(buffer);
  }

  void GlobalPools::initialize()
  {
    std::lock_guard<std::mutex> lock(mutex_);

    if (initialized_)
    {
      return; // 已初始化
    }

    // 分配空气 Section (8KB, 全 0)
    empty_air_ = static_cast<uint16_t *>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!empty_air_)
    {
      throw std::bad_alloc();
    }
    std::memset(empty_air_, 0, SECTION_VOLUME * sizeof(uint16_t));

    // ========================================================================
    // 生成带 PID 的 IPC 通道名称（确保多进程隔离）
    // ========================================================================
    ipcChannelName_ = makeIpcChannelName();

    // ========================================================================
    // 初始化 IPC 服务（但不启动线程，等待世界加载后启动）
    // ========================================================================
    if (!ipcService_.isInitialized())
    {
      ipcService_.initialize(ipcChannelName_.c_str());
    }

    // ========================================================================
    // 注册进程到进程注册表
    // ========================================================================
    if (!processRegistry_.isInitialized())
    {
      // 使用带 PID 的 IPC 通道名注册
      processRegistry_.registerProcess(ipcChannelName_.c_str());
    }

    initialized_ = true;
  }

  void GlobalPools::cleanup()
  {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!initialized_)
    {
      return;
    }

    // 关闭 IPC 服务
    ipcService_.shutdown();

    // 注销进程
    processRegistry_.unregisterProcess();

    // 释放固定池
    if (empty_air_)
    {
      memory::deallocate(empty_air_);
      empty_air_ = nullptr;
    }

    // 释放 uniform 缓存
    for (auto &pair : uniform_cache_)
    {
      memory::deallocate(pair.second);
    }
    uniform_cache_.clear();

    initialized_ = false;
  }

  const uint16_t *GlobalPools::getUniformBlock(uint16_t blockId)
  {
    // 特殊情况: 空气直接返回
    if (blockId == 0)
    {
      return empty_air_;
    }

    std::lock_guard<std::mutex> lock(mutex_);

    // 查找缓存
    auto it = uniform_cache_.find(blockId);
    if (it != uniform_cache_.end())
    {
      return it->second;
    }

    // 首次访问,创建新的
    uint16_t *data = allocateUniform(blockId);
    uniform_cache_[blockId] = data;
    return data;
  }

  uint16_t *GlobalPools::allocateUniform(uint16_t blockId)
  {
    uint16_t *data = static_cast<uint16_t *>(memory::allocate(SECTION_VOLUME * sizeof(uint16_t)));
    if (!data)
    {
      throw std::bad_alloc();
    }

    // 填充
    for (int i = 0; i < SECTION_VOLUME; ++i)
    {
      data[i] = blockId;
    }

    return data;
  }

  void GlobalPools::pruneUnusedCache()
  {
    // TODO: 实现引用计数,清理未使用的缓存
    // 目前简化版本不实现自动清理
  }

  // ============================================================================
  // IPC 服务控制
  // ============================================================================

  bool GlobalPools::startIpcService()
  {
    if (!initialized_ || !ipcService_.isInitialized())
    {
      return false;
    }
    return ipcService_.startService();
  }

  void GlobalPools::stopIpcService()
  {
    ipcService_.stopService();
  }

  void GlobalPools::setIpcActiveWorld(World *world)
  {
    ipcService_.setActiveWorld(world);
  }

  // ============================================================================
  // 进程注册表世界管理
  // ============================================================================

  bool GlobalPools::registerWorld(int32_t worldId, const char *worldName,
                                  const char *sharedMemoryName)
  {
    return processRegistry_.registerWorld(worldId, worldName, sharedMemoryName);
  }

  void GlobalPools::unregisterWorld(int32_t worldId)
  {
    processRegistry_.unregisterWorld(worldId);
  }

  void GlobalPools::updateWorldStats(int32_t worldId, uint64_t memoryUsage,
                                     uint32_t sectionCount, uint32_t columnCount)
  {
    processRegistry_.updateWorldStats(worldId, memoryUsage, sectionCount, columnCount);
  }

} // namespace crust
