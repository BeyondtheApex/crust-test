/**
 * IVoxelSource.h - 数据源抽象接口
 *
 * 设计原则:
 * - 所有插件通过此接口访问数据，不直接依赖具体后端
 * - 支持两种访问模式:
 *   1. IPC 查询模式 (查询句柄、统计信息)
 *   2. 共享内存直接访问 (零拷贝读取数据)
 *
 * 复用主项目类型定义 (直接 include)
 */

#ifndef CRUST_GUI_IVOXELSOURCE_H
#define CRUST_GUI_IVOXELSOURCE_H

#include "Types.h"
#include <vector>

// 主项目类型前向声明
// 具体后端实现时 include 完整头文件
namespace crust {
    struct SharedBlockRegistry;
    class ChunkColumn;
    class Section;
    struct SectionData;
    enum class HeightmapType : uint8_t;
}

namespace crust {
namespace gui {

/**
 * IVoxelSource - 数据源抽象接口
 *
 * 所有插件通过此接口访问世界数据
 */
class IVoxelSource {
public:
    virtual ~IVoxelSource() = default;

    // ========================================================================
    // 连接管理
    // ========================================================================

    /**
     * 连接到数据源
     * @return true = 成功
     */
    virtual bool connect() = 0;

    /**
     * 断开连接
     */
    virtual void disconnect() = 0;

    /**
     * 检查是否已连接
     */
    virtual bool isConnected() const = 0;

    /**
     * 获取后端名称 (用于 UI 显示)
     */
    virtual const char* getBackendName() const = 0;

    /**
     * 连接到指定实例
     * 
     * @param instanceName 实例的共享内存名称 (例如 "Local\\crust_world_xxx")
     * @return true = 成功连接
     */
    virtual bool connectToInstance(const char* instanceName) {
        (void)instanceName;
        return false;  // 默认不支持
    }

    /**
     * 获取当前连接的实例名称
     */
    virtual const char* getConnectedInstanceName() const {
        return nullptr;
    }

    /**
     * 设置活动世界 (切换要查询的世界)
     * @param worldId 世界ID，-1表示无活动世界
     * @return 设置后的世界ID，-1表示失败
     */
    virtual int32_t setActiveWorld(int32_t worldId) {
        (void)worldId;
        return -1;  // 默认不支持
    }
    
    /**
     * 获取当前活动世界ID
     * @return 活动世界ID，-1表示无活动世界
     */
    virtual int32_t getActiveWorld() const {
        return -1;
    }

    // ========================================================================
    // IPC 查询方法 (请求-响应模式)
    // ========================================================================

    /**
     * 获取世界统计信息
     */
    virtual WorldStats getWorldStats() = 0;

    /**
     * 获取内存池统计
     */
    virtual std::vector<PoolStats> getPoolStats() = 0;

    /**
     * 批量查询区块句柄
     *
     * @param positions 坐标数组 [(cx0,cz0), (cx1,cz1), ...]
     * @param count 区块数量
     * @param outHandles 输出句柄数组 (INVALID_HANDLE = 未加载)
     */
    virtual void queryChunkHandles(const int32_t* positions,
                                    uint32_t count,
                                    uint32_t* outHandles) = 0;

    /**
     * 获取指定范围内已加载区块信息
     *
     * @param minCx, minCz 范围最小值 (包含)
     * @param maxCx, maxCz 范围最大值 (包含)
     * @return 区块信息列表
     */
    virtual std::vector<ChunkInfo> getLoadedChunks(
        int32_t minCx, int32_t minCz,
        int32_t maxCx, int32_t maxCz) = 0;

    /**
     * 获取所有已加载区块信息
     */
    virtual std::vector<ChunkInfo> getLoadedChunks() {
        return getLoadedChunks(-1000000, -1000000, 1000000, 1000000);
    }

    // ========================================================================
    // 共享内存直接访问 (零拷贝)
    // ========================================================================

    /**
     * 查询单个 Chunk 的句柄 (通过 RegionTable)
     * 
     * 这是直接访问共享内存中的 RegionTable，比 IPC 查询更快
     * 
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @return Chunk 句柄，未加载返回 INVALID_HANDLE (0xFFFFFFFF)
     */
    virtual uint32_t getChunkHandle(int cx, int cz) const {
        (void)cx; (void)cz;
        return INVALID_HANDLE;  // 默认不支持
    }
    
    /**
     * 检查 Chunk 是否已加载
     * 
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @return true = 已加载
     */
    virtual bool isChunkLoaded(int cx, int cz) const {
        return getChunkHandle(cx, cz) != INVALID_HANDLE;
    }

    /**
     * 获取 BlockStateRegistry (只读)
     *
     * @return 指向共享内存的指针, 后端未连接返回 nullptr
     *
     * 布局 (~258KB):
     *   SharedBlockRegistryHeader (64B)
     *   BlockStateData[65536] (256KB) - 每个 4 字节
     *   colorPalette[64] (256B) - RGBA
     */
    virtual const SharedBlockRegistry* getBlockRegistry() = 0;

    /**
     * 通过句柄获取 ChunkColumn (只读)
     *
     * @param handle 从 queryChunkHandles 获取的句柄
     * @return ChunkColumn 指针, 无效句柄返回 nullptr
     */
    virtual const ChunkColumn* getChunkColumn(uint32_t handle) = 0;

    /**
     * 通过句柄获取 Section (只读)
     *
     * @param handle Section 句柄 (从 ChunkColumn::sectionHandles_ 获取)
     * @return Section 指针, 无效句柄返回 nullptr
     */
    virtual const Section* getSection(uint32_t handle) = 0;

    /**
     * 通过句柄获取 SectionData (只读)
     *
     * @param handle SectionData 句柄 (从 Section::data_handle_ 获取)
     * @return SectionData 指针, 无效句柄返回 nullptr
     */
    virtual const SectionData* getSectionData(uint32_t handle) = 0;

    // ========================================================================
    // 原始内存访问 (调试用)
    // ========================================================================

    /**
     * 读取共享内存中的原始数据
     *
     * @param offset 偏移
     * @param size 大小
     * @param outBuffer 输出缓冲区
     * @return 实际读取的字节数
     */
    virtual uint32_t readRawMemory(uint64_t offset, 
                                    uint32_t size, 
                                    void* outBuffer) = 0;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_IVOXELSOURCE_H
