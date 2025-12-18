/**
 * World - 世界管理器
 * 
 * 顶层入口，管理一个世界的所有子系统:
 * - Section 存储 (std::unordered_map)
 * - 脏区块追踪 (DirtyTracker) [服务端]
 */

#ifndef CRUST_WORLD_H
#define CRUST_WORLD_H

#include "crust_core.h"
#include "section/Section.h"
#include "sync/DirtyTracker.h"
#include <memory>
#include <unordered_map>
#include <mutex>

namespace crust {

// 前向声明
class DirtyTracker;

/**
 * 世界实例
 */
class World {
public:
    /**
     * 构造函数
     * @param worldId 世界 ID (用于多维度)
     * @param isClient 是否为客户端实例
     */
    World(int worldId, bool isClient);
    ~World();
    
    // 禁止拷贝
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    
    // ========================================================================
    // 属性
    // ========================================================================
    
    int getWorldId() const { return worldId_; }
    bool isClient() const { return isClient_; }
    
    // ========================================================================
    // 方块操作
    // ========================================================================
    
    /**
     * 获取方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @return BlockState ID
     */
    uint16_t getBlock(int x, int y, int z) const;
    
    /**
     * 设置方块
     * @param x 世界 X 坐标
     * @param y 世界 Y 坐标
     * @param z 世界 Z 坐标
     * @param blockId BlockState ID
     */
    void setBlock(int x, int y, int z, uint16_t blockId);
    
    /**
     * 批量获取方块
     * @param positions 坐标数组 (每个 int64_t 包含 x, y, z)
     * @param count 数量
     * @param outBlocks 输出数组
     */
    void getBlocksBulk(const int64_t* positions, int count, uint16_t* outBlocks) const;
    
    /**
     * 批量设置方块
     * @param positions 坐标数组
     * @param blockIds 方块 ID 数组
     * @param count 数量
     */
    void setBlocksBulk(const int64_t* positions, const uint16_t* blockIds, int count);
    
    // ========================================================================
    // Section 操作
    // ========================================================================
    
    /**
     * 获取 Section
     */
    Section* getSection(int sx, int sy, int sz);
    const Section* getSection(int sx, int sy, int sz) const;
    
    /**
     * 获取或创建 Section
     */
    Section* getOrCreateSection(int sx, int sy, int sz);
    
    /**
     * 获取 SectionData 指针（用于 FFM 直接访问）
     * 会自动 inflate Section 到 INFLATED 状态
     * @return 指向完整 SectionData (12KB)，不存在返回 nullptr
     */
    SectionData* getSectionDataPtr(int sx, int sy, int sz);
    
    /**
     * 加载 Section
     */
    void loadSection(int sx, int sy, int sz);
    
    /**
     * 卸载 Section
     */
    void unloadSection(int sx, int sy, int sz);
    
    /**
     * 填充整个 Section
     * 如果 Section 不存在会先创建
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param blockId 填充的方块 ID
     */
    void fillSection(int sx, int sy, int sz, uint16_t blockId);
    
    /**
     * 检查 Section 是否存在
     */
    bool hasSection(int sx, int sy, int sz) const;
    
    // ========================================================================
    // 高度图
    // ========================================================================
    
    /**
     * 获取指定位置的地表高度
     * @param x 世界 X 坐标
     * @param z 世界 Z 坐标
     * @param type 高度图类型 (0=地表, 1=阻挡移动, 2=海底)
     * @return Y 坐标
     */
    int getHeight(int x, int z, int type = 0) const;
    
    // ========================================================================
    // 同步 (服务端)
    // ========================================================================
    
    /**
     * 获取脏 Section 列表
     * @param outPositions 输出位置数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int getDirtySections(int64_t* outPositions, int maxCount);
    
    /**
     * 标记 Section 为干净
     */
    void markSectionClean(int sx, int sy, int sz);
    
    /**
     * 标记 Section 为脏
     */
    void markSectionDirty(int sx, int sy, int sz);
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    /**
     * 获取 Section 数量
     */
    size_t getSectionCount() const;
    
    /**
     * 获取内存使用估算 (字节)
     */
    size_t getEstimatedMemoryUsage() const;
    
private:
    int worldId_;
    bool isClient_;
    
    // Section 存储: key = packSectionPos(sx,sy,sz)
    std::unordered_map<int64_t, Section*> sections_;
    mutable std::mutex sectionsMutex_;
    
    // 脏区块追踪 (仅服务端)
    std::unique_ptr<DirtyTracker> dirtyTracker_;
    
    // 坐标打包/解包辅助
    static void packBlockPos(int x, int y, int z, int64_t& packed);
    static void unpackBlockPos(int64_t packed, int& x, int& y, int& z);
    
    // Section 位置打包 (21位X + 22位Y + 21位Z)
    static int64_t packSectionPos(int sx, int sy, int sz);
    
    // 世界坐标转 Section 坐标
    static void worldToSection(int x, int y, int z, int& sx, int& sy, int& sz);
};

/**
 * 世界管理器
 * 
 * 管理所有世界实例的创建和销毁
 */
class WorldManager {
public:
    static WorldManager& getInstance();
    
    /**
     * 创建世界
     * @param worldId 世界 ID
     * @param isClient 是否为客户端
     * @return 世界指针
     */
    World* createWorld(int worldId, bool isClient);
    
    /**
     * 获取世界
     * @param worldId 世界 ID
     * @return 世界指针，不存在返回 nullptr
     */
    World* getWorld(int worldId);
    
    /**
     * 销毁世界
     * @param worldId 世界 ID
     */
    void destroyWorld(int worldId);
    
    /**
     * 销毁所有世界
     */
    void destroyAll();
    
    /**
     * 获取世界数量
     */
    size_t getWorldCount() const;
    
private:
    WorldManager() = default;
    ~WorldManager();
    
    std::unordered_map<int, std::unique_ptr<World>> worlds_;
    mutable std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_WORLD_H
