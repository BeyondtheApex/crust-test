/**
 * LightEngine - 光照传播引擎
 * 
 * 实现方块光 (Block Light) 和天空光 (Sky Light) 的 BFS 传播算法
 * 
 * 核心机制:
 * 1. 增加队列 (Increase Queue): 光源添加，BFS 向外传播直到强度为 0
 * 2. 减少队列 (Decrease Queue): 光源移除，BFS 清除旧光照并重新传播边界
 * 
 * 性能优化:
 * - 批处理: 累积多次 setBlock 后一次性传播光照
 * - 天空光列优化: 利用 heightmap 跳过上方全亮 Section
 * - 分片锁: 使用 World 的 16 分片锁支持并发
 * 
 * 内存布局:
 * - 每个方块 4 位 (半字节 Nibble)
 * - BlockLight: 4096 blocks → 2048 bytes per Section
 * - SkyLight: 4096 blocks → 2048 bytes per Section
 */

#ifndef CRUST_LIGHT_ENGINE_H
#define CRUST_LIGHT_ENGINE_H

#include "crust_core.h"
#include "BlockStateRegistry.h"  // 用于inline LUT访问
#include <queue>
#include <vector>
#include <cstdint>
#include <mutex>
#include <array>
#include <unordered_set>

namespace crust {

// 前向声明
class World;
class ChunkColumn;
class Section;
class SectionDataPool;

namespace scheduler { class ServiceScheduler; }

/// 区块坐标对
struct ChunkCoord { int x, z; };

// ============================================================================
// Nibble 访问辅助 (半字节存储)
// ============================================================================

/**
 * 从半字节数组读取光照等级 (0-15)
 * @param array 半字节数组 (每字节存储 2 个值)
 * @param index 方块索引 (0-4095)
 * @return 光照等级 (0-15)
 */
// 无分支位运算版本 - 避免 CPU 分支预测失败
FORCE_INLINE uint8_t getNibble(const uint8_t* array, int index) {
    uint8_t byte = array[index >> 1];
    // shift = (index & 1) * 4 = (index & 1) << 2
    int shift = (index & 1) << 2;  // 0 或 4
    return (byte >> shift) & 0x0F;
}

/**
 * 向半字节数组写入光照等级 (无分支版本)
 * @param array 半字节数组
 * @param index 方块索引 (0-4095)
 * @param val 光照等级 (0-15)
 */
FORCE_INLINE void setNibble(uint8_t* array, int index, uint8_t val) {
    int byteIdx = index >> 1;
    int shift = (index & 1) << 2;  // 0 或 4
    uint8_t mask = static_cast<uint8_t>(0x0F << shift);
    array[byteIdx] = (array[byteIdx] & ~mask) | ((val & 0x0F) << shift);
}

// ============================================================================
// 光照节点标志位
// ============================================================================

// 方向位掩码 (6方向)
constexpr uint8_t DIR_NEG_X = 1 << 0;  // -X
constexpr uint8_t DIR_POS_X = 1 << 1;  // +X
constexpr uint8_t DIR_NEG_Y = 1 << 2;  // -Y
constexpr uint8_t DIR_POS_Y = 1 << 3;  // +Y
constexpr uint8_t DIR_NEG_Z = 1 << 4;  // -Z
constexpr uint8_t DIR_POS_Z = 1 << 5;  // +Z
constexpr uint8_t ALL_DIRECTIONS = 0x3F;  // 全部6方向

// 相反方向查找表
constexpr uint8_t OPPOSITE_DIR[] = {
    DIR_POS_X,  // NEG_X 的反向是 POS_X
    DIR_NEG_X,  // POS_X 的反向是 NEG_X
    DIR_POS_Y,  // NEG_Y 的反向是 POS_Y
    DIR_NEG_Y,  // POS_Y 的反向是 NEG_Y
    DIR_POS_Z,  // NEG_Z 的反向是 POS_Z
    DIR_NEG_Z   // POS_Z 的反向是 NEG_Z
};

// 节点标志位
constexpr uint8_t FLAG_RECHECK_LEVEL = 1 << 0;  // 需要重新检查光照等级
constexpr uint8_t FLAG_WRITE_LEVEL   = 1 << 1;  // 强制写入光照等级 (光源恢复)
constexpr uint8_t FLAG_HAS_SIDED_TRANSPARENT = 1 << 2;  // 有面向透明方块

// ============================================================================
// 光照节点
// ============================================================================

/**
 * 光照传播节点 (优化版)
 * 
 * 内存布局 (16 字节对齐，缓存友好)：
 * [0x00-0x07] packedPos   - BlockPos 打包坐标 (8 bytes)
 * [0x08]      level       - 光照等级 0-15 (1 byte)
 * [0x09]      directions  - 方向位掩码 (1 byte)
 * [0x0A]      flags       - 标志位 (1 byte)
 * [0x0B-0x0F] padding     - 对齐填充 (5 bytes)
 */
struct alignas(16) LightNode {
    int64_t packedPos;      // [0x00] BlockPos 打包坐标
    uint8_t level;          // [0x08] 光照等级 (0-15)
    uint8_t directions;     // [0x09] 需要检查的方向位掩码 (跳过来源方向优化)
    uint8_t flags;          // [0x0A] 标志位 (RECHECK/WRITE/SIDED_TRANSPARENT)
    uint8_t _padding[5];    // [0x0B-0x0F] 对齐填充
    
    LightNode() : packedPos(0), level(0), directions(ALL_DIRECTIONS), flags(0), _padding{} {}
    LightNode(int64_t pos, uint8_t lv) 
        : packedPos(pos), level(lv), directions(ALL_DIRECTIONS), flags(0), _padding{} {}
    LightNode(int64_t pos, uint8_t lv, uint8_t dirs) 
        : packedPos(pos), level(lv), directions(dirs), flags(0), _padding{} {}
    LightNode(int64_t pos, uint8_t lv, uint8_t dirs, uint8_t f) 
        : packedPos(pos), level(lv), directions(dirs), flags(f), _padding{} {}
};

// ============================================================================
// 光照引擎
// ============================================================================

class LightEngine {
public:
    LightEngine();
    ~LightEngine();
    
    // ========================================================================
    // 天空光初始化（基于高度图优化）
    // ========================================================================
    
    // ========================================================================
    // 区块光照完整初始化 API（装饰后调用）
    // ========================================================================
    
    /**
     * 完整初始化区块光照（装饰生成后调用）
     * 
     * 执行顺序（关键，避免洞穴错误打光）：
     * 1. 扫描并收集所有光源方块（熔岩、发光方块等）加入 BFS 队列
     * 2. 使用高度图 + bitmask 快速初始化天空光（仅表面以上）
     * 
     * 调用时机：ChunkStatus.INITIALIZE_LIGHT
     * 
     * @param world 世界对象
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void initializeChunkLight(World* world, int chunkX, int chunkZ);
    
    /**
     * 传播区块光照（初始化之后调用）
     * 
     * 执行顺序：
     * 1. 运行所有待处理的光照 BFS 传播
     * 2. 检查区块边界与邻居的光照一致性
     * 3. 再次传播处理边界差异（洞穴入口光照）
     * 
     * 调用时机：ChunkStatus.LIGHT
     * 
     * @param world 世界对象
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void propagateChunkLight(World* world, int chunkX, int chunkZ);
    
    /**
     * 完整的区块光照初始化（ScalableLux方式）
     * 
     * 流程：
     * 1. 清零该区块所有 Section 的光照数据
     * 2. 扫描所有光源方块加入 BFS 队列
     * 3. 初始化天空光
     * 4. 传播光照 (BFS)
     * 5. 检查边界一致性并再次传播
     * 
     * 调用时机：ChunkStatus.LIGHT (当区块未点亮时)
     * 
     * @param world 世界对象
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void lightChunk(World* world, int chunkX, int chunkZ);
    
    /**
     * 扫描区块内所有光源方块并加入 BFS 队列
     * 
     * 包括：熔岩、海晶灯、萤石、火把等发光方块
     * 使用 bitmask 快速跳过空 Section
     * 
     * @param world 世界对象
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void initializeChunkLightSources(World* world, int chunkX, int chunkZ);
    
    /**
     * 初始化区块的天空光（利用高度图 + Bitmask 优化）
     * 
     * 算法流程：
     * 1. 遍历 16×16 列，通过高度图获取每列最高不透明方块
     * 2. 从世界顶部到最高方块之间，所有方块设置天空光=15
     * 3. 利用 Uniform Section 批量处理空气柱（O(1) 跳过整个 Section）
     * 4. 利用 nonEmptyMask 快速跳过空 Section
     * 5. 【关键】表面以下不设置天空光，等待边界传播处理洞穴
     * 
     * 性能：相比逐方块扫描，加速约 200 倍
     * 
     * @param world 世界对象
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void initializeSkyLight(World* world, int chunkX, int chunkZ);
    
    /**
     * 向空section的边界传播天空光到邻居 (ScalableLux方式)
     */
    void propagateSkyLightToNeighbourBoundary(World* world, int chunkX, int sectionY, int chunkZ);
    
    /**
     * 从指定位置向下传播天空光 (ScalableLux: tryPropagateSkylight)
     */
    void tryPropagateSkylight(World* world, int worldX, int startY, int worldZ);
    
    // ========================================================================
    // Uniform Section 边界传播
    // ========================================================================
    
    /**
     * 传播 Uniform Section 光照
     * 当 Uniform Section 光照变化时，将边界方块加入队列
     */
    void propagateUniformLight(World* world, int sx, int sy, int sz, uint8_t level, bool isSky);

    // ========================================================================
    // 增量更新 API
    // ========================================================================
    
    /**
     * 检查方块变化并加入光照更新队列
     * 调用时机: World::setBlock() 之后
     * 
     * @param world 世界指针
     * @param x, y, z 方块坐标
     * @param oldBlockId 旧方块 ID
     * @param newBlockId 新方块 ID
     */
    void checkBlock(World* world, int x, int y, int z, 
                   uint16_t oldBlockId, uint16_t newBlockId);
    
    /**
     * 批量执行光照更新
     * 返回本次更新的方块数量
     * 
     * @param maxUpdates 最大更新数量 (防止单帧卡顿，0 = 无限制)
     * @return 实际更新的方块数量
     */
    int runLightUpdates(World* world, int maxUpdates = 0);
    
    /**
     * 清空所有待处理队列
     */
    void clearQueues();
    
    /**
     * 检查是否有待处理的光照更新
     * @return true = 有待处理更新
     */
    bool hasWork() const;
    
    /**
     * 更新 Section 的空状态（用于 emptinessMap 优化）
     * 当 Section 变空或变非空时调用，可选择性地传播边界光照
     * 
     * @param sx, sy, sz Section 坐标
     * @param isEmpty true = 空, false = 非空
     */
    void updateSectionStatus(int sx, int sy, int sz, bool isEmpty);
    
    // ========================================================================
    // 全量计算 API (用于世界加载/生成)
    // ========================================================================
    
    /**
     * 重新计算整个 ChunkColumn 的天空光
     * 利用高度图优化: 高度以上全部 15，高度以下正常传播
     * 
     * @param world 世界指针
     * @param column ChunkColumn 指针
     */
    void recalculateSkyLightColumn(World* world, ChunkColumn* column);
    
    /**
     * 重新计算整个 Section 的方块光
     * 扫描所有发光方块并传播
     * 
     * @param world 世界指针
     * @param sx, sy, sz Section 坐标
     */
    void recalculateBlockLightSection(World* world, int sx, int sy, int sz);
    
    // ========================================================================
    // 边界检查 API (区块加载时调用)
    // ========================================================================
    
    /**
     * 检查区块边界光照一致性
     * 当一个区块加载后，检查其边界与相邻区块的光照是否一致
     * 如果不一致，加入更新队列
     * 
     * @param world 世界指针
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    void checkChunkEdges(World* world, int chunkX, int chunkZ);
    
    /**
     * 检查区块边界光照一致性 (指定 Section 范围)
     * 
     * @param world 世界指针
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     * @param fromSection 起始 Section Y 索引
     * @param toSection 结束 Section Y 索引
     */
    void checkChunkEdges(World* world, int chunkX, int chunkZ, int fromSection, int toSection);
    
    /**
     * 从邻居区块边界拉取光照到当前区块 (ScalableLux: propagateNeighbourLevels)
     */
    void propagateNeighbourLevels(World* world, int chunkX, int chunkZ, int fromSection, int toSection);
    
    // ========================================================================
    // 批量并行光照初始化 (9色棋盘格分批)
    // ========================================================================
    
    /**
     * 批量并行初始化多个区块的光照
     * 
     * 使用 3×3 = 9色棋盘格分批，同批次区块间隔 ≥ 3，
     * 确保 BFS 写区域（chunk ± 1）不重叠，无数据竞争。
     * 每轮内通过 ServiceScheduler 并行执行。
     * 
     * @param world 世界指针
     * @param chunks 区块坐标数组
     * @param count 区块数量
     * @param scheduler 调度器（nullptr = 串行执行）
     */
    void lightChunkBatch(World* world, const ChunkCoord* chunks, int count,
                         scheduler::ServiceScheduler* scheduler = nullptr);
    
    // ========================================================================
    // 光照更新通知（已统一到 World::TypedDirtyTracker）
    // ========================================================================
    
    // consumeAffectedSections() 和 getAffectedSectionCount() 已移至 World 类
    // 请使用 World::getLightAffectedSections() 和 World::getLightAffectedSectionCount()
    
private:
    // ========================================================================
    // 光照更新影响追踪 - 已统一到 World::TypedDirtyTracker (LIGHT_AFFECTED)
    // ========================================================================
    
    // 以下已移除，改用 World::markSectionLightAffected()
    // std::unordered_set<int64_t> affectedSections_;
    // mutable std::mutex affectedSectionsMutex_;
    
    /**
     * 标记 Section 受到光照更新影响（内部辅助）
     * @param world World 指针，用于访问 TypedDirtyTracker
     * @param sx, sy, sz Section 坐标
     */
    void markSectionAffected(World* world, int sx, int sy, int sz);
    
    /**
     * 标记方块周围的 Section 受影响（类似原版 aroundAndAtBlockPos）
     * @param world World 指针
     * @param x, y, z 方块坐标
     */
    void markBlockAffected(World* world, int x, int y, int z);
    
    // ========================================================================
    // 并行光照内部 (per-chunk 本地队列, 无锁 BFS)
    // ========================================================================
    
    /// per-chunk 本地 BFS 队列（无锁，仅单线程访问）
    struct LocalLightQueues {
        std::vector<LightNode> blockIncrease;
        std::vector<LightNode> blockDecrease;
        std::vector<LightNode> skyIncrease;
        std::vector<LightNode> skyDecrease;
        std::vector<int64_t> dirtySections;
        
        void clear() {
            blockIncrease.clear(); blockDecrease.clear();
            skyIncrease.clear();   skyDecrease.clear();
            dirtySections.clear();
        }
        bool hasWork() const {
            return !blockIncrease.empty() || !blockDecrease.empty() ||
                   !skyIncrease.empty()   || !skyDecrease.empty();
        }
    };
    
    /// 独立区块光照初始化（使用本地队列，线程安全）
    void lightChunkIsolated(World* world, int chunkX, int chunkZ);
    
    /// 扫描光源到本地队列
    void initializeChunkLightSourcesLocal(World* world, int chunkX, int chunkZ, LocalLightQueues& queues);
    
    /// 初始化天空光到本地队列
    void initializeSkyLightLocal(World* world, int chunkX, int chunkZ, LocalLightQueues& queues);
    
    /// 从邻居拉取光照到本地队列
    void propagateNeighbourLevelsLocal(World* world, int chunkX, int chunkZ,
                                       int fromSection, int toSection, LocalLightQueues& queues);
    
    /// 检查边界一致性到本地队列
    void checkChunkEdgesLocal(World* world, int chunkX, int chunkZ,
                              int fromSection, int toSection, LocalLightQueues& queues);
    
    /// 本地 BFS 光照传播（无 shard、无锁、无 thread_local）
    /// queue 既是输入也是输出（BFS 在处理过程中追加新节点）
    template<bool IsSkyLight, bool IsDecrease>
    int propagateLightLocal(World* world,
                            std::vector<LightNode>& queue,
                            std::vector<LightNode>* otherQueue,
                            std::vector<int64_t>& dirtySections);
    
    /// 处理本地队列的全部 BFS（减少优先）
    int runLightUpdatesLocal(World* world, LocalLightQueues& queues);
    
    // ========================================================================
    // BFS 传播队列 (分片设计，与 World 的 16 分片锁对齐)
    // ========================================================================
    
    static constexpr size_t QUEUE_SHARD_COUNT = 16;
    
    struct QueueShard {
        std::queue<LightNode> blockIncrease;   // 方块光增加队列
        std::queue<LightNode> blockDecrease;   // 方块光减少队列
        std::queue<LightNode> skyIncrease;     // 天空光增加队列
        std::queue<LightNode> skyDecrease;     // 天空光减少队列
        std::mutex mutex;                      // 分片锁
        
        // 快速检查是否所有队列都为空 (无锁)
        inline bool isEmpty() const {
            // 注意: 这是非原子操作，但只用于优化跳过，不影响正确性
            return blockIncrease.empty() && blockDecrease.empty() && 
                   skyIncrease.empty() && skyDecrease.empty();
        }
    };
    
    std::array<QueueShard, QUEUE_SHARD_COUNT> queueShards_;
    
    // ========================================================================
    // 内部传播算法 - 模板化统一实现
    // ========================================================================
    
    /**
     * 统一的 BFS 光照传播函数（模板化）
     * 
     * 使用编译时常量参数区分不同类型的光照传播，利用 if constexpr 
     * 在编译时展开分支，避免运行时分支预测开销
     * 
     * @tparam IsSkyLight true = 天空光, false = 方块光
     * @tparam IsDecrease true = 减少队列, false = 增加队列
     * @param world 世界指针
     * @param maxUpdates 最大更新数量
     * @param shardIndex 队列分片索引
     * @return 更新的方块数量
     */
    template<bool IsSkyLight, bool IsDecrease>
    int propagateLight(World* world, int maxUpdates, size_t shardIndex);
    
    /**
     * 从 UNIFORM Section 向边界传播光照
     * 
     * 当一个未膨胀的 Section 收到光照时，需要向其边界传播，
     * 以便光照能跨 Section 继续传播。
     * 
     * @tparam IsSkyLight true = 天空光, false = 方块光
     * @param world 世界指针
     * @param sx, sy, sz Section 坐标
     * @param level 光照等级
     * @param pendingVec 待处理节点向量（分片）
     */
    template<bool IsSkyLight>
    void propagateUniformSectionLight(
        World* world, 
        int sx, int sy, int sz, 
        uint8_t level,
        std::array<std::vector<LightNode>, QUEUE_SHARD_COUNT>& pendingVec);
    
    /**
     * BFS 传播方块光 (增加) - 调用模板化实现
     * @param shardIndex 队列分片索引
     * @return 更新的方块数量
     */
    inline int propagateBlockLightIncrease(World* world, int maxUpdates, size_t shardIndex) {
        return propagateLight<false, false>(world, maxUpdates, shardIndex);
    }
    
    /**
     * BFS 传播方块光 (减少) - 调用模板化实现
     * @param shardIndex 队列分片索引
     * @return 更新的方块数量
     */
    inline int propagateBlockLightDecrease(World* world, int maxUpdates, size_t shardIndex) {
        return propagateLight<false, true>(world, maxUpdates, shardIndex);
    }
    
    /**
     * BFS 传播天空光 (增加) - 调用模板化实现
     * @param shardIndex 队列分片索引
     * @return 更新的方块数量
     */
    inline int propagateSkyLightIncrease(World* world, int maxUpdates, size_t shardIndex) {
        return propagateLight<true, false>(world, maxUpdates, shardIndex);
    }
    
    /**
     * BFS 传播天空光 (减少) - 调用模板化实现
     * @param shardIndex 队列分片索引
     * @return 更新的方块数量
     */
    inline int propagateSkyLightDecrease(World* world, int maxUpdates, size_t shardIndex) {
        return propagateLight<true, true>(world, maxUpdates, shardIndex);
    }
    
    /**
     * 填充单列天空光（内部辅助函数）
     * 利用 Uniform Section 批量处理和 bitmask 跳跃优化
     * 
     * @param world 世界对象
     * @param worldX 世界 X 坐标
     * @param worldZ 世界 Z 坐标
     * @param fromY 起始 Y（从上往下）
     * @param toY 结束 Y（最高不透明方块位置）
     */
    void fillSkyLightColumn(World* world, int worldX, int worldZ, int fromY, int toY);
    
    /**
     * 检查边界单个方块的光照一致性
     * @param section1 第一个方块所在的Section
     * @param section2 第二个方块所在的Section
     * @param pool SectionDataPool 引用
     */
    void checkEdgeBlock(SectionDataPool& pool, Section* section1, Section* section2,
                        int x1, int y1, int z1, 
                        int x2, int y2, int z2, int direction);
    
    /**
     * 检查边界光照一致性并加入队列 (合并BlockLight和SkyLight)
     * @param blockId1, blockId2 方块ID
     * @param blockLight1, blockLight2 方块光照等级
     * @param skyLight1, skyLight2 天空光等级
     * @param faceDir 面朝向索引
     */
    void checkEdgeLightConsistency(World* world, 
                                    int x1, int y1, int z1,
                                    int x2, int y2, int z2,
                                    uint16_t blockId1, uint16_t blockId2,
                                    uint8_t blockLight1, uint8_t blockLight2,
                                    uint8_t skyLight1, uint8_t skyLight2,
                                    int faceDir);
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 获取方块的发光等级 (inline O(1) LUT查询)
     * @return 0-15
     */
    FORCE_INLINE uint8_t getBlockEmission(uint16_t blockId) const {
        return BlockStateRegistry::instance().getEmission(blockId);
    }
    
    /**
     * 获取方块的光照阻挡等级 (inline O(1) LUT查询)
     * @return 0 = 透明, 1-15 = 部分透明, 15 = 完全不透明
     */
    FORCE_INLINE uint8_t getBlockOpacity(uint16_t blockId) const {
        return BlockStateRegistry::instance().getOpacity(blockId);
    }
    
    /**
     * 检查方块是否可以传播光照
     * @return true = 可以传播 (透明或部分透明)
     */
    bool canLightPass(uint16_t blockId) const {
        return getBlockOpacity(blockId) < 15;
    }
    
    /**
     * 检查光照是否可以从指定方向穿过方块
     * 考虑 VoxelShape 面遮挡 (楼梯、台阶等)
     * 
     * @param sourceBlockId 光源侧方块 ID
     * @param targetBlockId 目标侧方块 ID
     * @param direction 方向索引 (0=-Y, 1=+Y, 2=-Z, 3=+Z, 4=-X, 5=+X)
     * @return true = 光照可以穿过
     */
    bool canLightPassDirection(uint16_t sourceBlockId, uint16_t targetBlockId, int direction) const {
        const auto& registry = BlockStateRegistry::instance();
        
        // 快速路径：目标方块完全不透明
        if (registry.getOpacity(targetBlockId) >= 15) {
            return false;
        }
        
        // 快速路径：两个方块都不是条件性不透明
        if (!registry.isConditionallyOpaque(sourceBlockId) && 
            !registry.isConditionallyOpaque(targetBlockId)) {
            return true;
        }
        
        // 获取相反方向 (用于检查目标方块入口面)
        static const int oppositeDir[] = {1, 0, 3, 2, 5, 4};
        int oppositeDirection = oppositeDir[direction];
        
        // 检查光源方块出口面是否被遮挡
        uint8_t sourceFaceOcclusion = registry.getFaceOcclusion(sourceBlockId);
        if (sourceFaceOcclusion & (1 << direction)) {
            return false;  // 光源侧出口被遮挡
        }
        
        // 检查目标方块入口面是否被遮挡
        uint8_t targetFaceOcclusion = registry.getFaceOcclusion(targetBlockId);
        if (targetFaceOcclusion & (1 << oppositeDirection)) {
            return false;  // 目标侧入口被遮挡
        }
        
        return true;
    }
    
    /**
     * 根据世界坐标计算队列分片索引
     * 与 World::getShardIndex 保持一致
     * 优化：使用位运算替代取模（QUEUE_SHARD_COUNT = 16 = 2^4）
     */
    static FORCE_INLINE size_t getQueueShardIndex(int x, int z) {
        int cx = x >> 4;  // 转换为 Chunk 坐标
        int cz = z >> 4;
        // Knuth 乘法哈希 + 位与运算（比取模快得多）
        uint64_t hash = static_cast<uint64_t>(cx) * 0x9E3779B97F4A7C15ULL + 
                       static_cast<uint64_t>(cz) * 0x517CC1B727220A95ULL;
        return static_cast<size_t>(hash & (QUEUE_SHARD_COUNT - 1));  // hash % 16 -> hash & 15
    }
};

} // namespace crust

#endif // CRUST_LIGHT_ENGINE_H
