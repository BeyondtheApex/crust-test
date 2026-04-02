/**
 * LightEngine - 光照传播引擎实现
 */

#include "lighting/LightEngine.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "sync/DirtyTracker.h"
#include "BlockStateRegistry.h"
#include "Logger.h"
#include "scheduler/ServiceScheduler.h"
#include "scheduler/JobTypes.h"
#include <algorithm>
#include <unordered_set>
#include <immintrin.h>

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

LightEngine::LightEngine() {
    // 初始化队列为空
}

LightEngine::~LightEngine() {
    // 清空队列
    clearQueues();
}

void LightEngine::clearQueues() {
    // 清空所有分片的队列
    for (size_t i = 0; i < QUEUE_SHARD_COUNT; ++i) {
        std::lock_guard<std::mutex> lock(queueShards_[i].mutex);
        while (!queueShards_[i].blockIncrease.empty()) queueShards_[i].blockIncrease.pop();
        while (!queueShards_[i].blockDecrease.empty()) queueShards_[i].blockDecrease.pop();
        while (!queueShards_[i].skyIncrease.empty()) queueShards_[i].skyIncrease.pop();
        while (!queueShards_[i].skyDecrease.empty()) queueShards_[i].skyDecrease.pop();
    }
}

bool LightEngine::hasWork() const {
    // 快速检查任意分片是否有待处理任务
    for (size_t i = 0; i < QUEUE_SHARD_COUNT; ++i) {
        if (!queueShards_[i].isEmpty()) {
            return true;
        }
    }
    return false;
}

void LightEngine::updateSectionStatus(int sx, int sy, int sz, bool isEmpty) {
    // 记录 Section 空状态变化
    // 当前实现: emptinessMap 已在 Section 内部维护
    // 这里可以触发边界光照重计算（如果需要）
    // 目前为空实现，因为 Section::getState() 已经提供状态
    (void)sx; (void)sy; (void)sz; (void)isEmpty;
}

// ============================================================================
// 光照更新通知 (使用 per-world DirtyTracker)
// ============================================================================

void LightEngine::markSectionAffected(World* world, int sx, int sy, int sz) {
    if (!world) return;
    
    // 使用 per-world DirtyTracker
    world->getContext().getDirtyTracker().markDirty(
        DirtyType::LIGHT_AFFECTED, 
        sx, sy, sz
    );
}

void LightEngine::markBlockAffected(World* world, int x, int y, int z) {
    if (!world) return;
    
    auto& dirtyTracker = world->getContext().getDirtyTracker();
    
    // 类似原版的 SectionPos.aroundAndAtBlockPos
    // 标记方块所在的 Section 及其相邻 Section（跨边界时）
    int sx = x >> 4;
    int sy = y >> 4;
    int sz = z >> 4;
    
    // 方块在 Section 内的局部坐标
    int lx = x & 15;
    int ly = y & 15;
    int lz = z & 15;
    
    // 辅助 lambda - 使用 per-world DirtyTracker
    auto markSection = [&dirtyTracker](int sectionX, int sectionY, int sectionZ) {
        dirtyTracker.markDirty(
            DirtyType::LIGHT_AFFECTED, 
            sectionX, sectionY, sectionZ
        );
    };
    
    // 始终标记当前 Section
    markSection(sx, sy, sz);
    
    // 如果在边界，标记相邻 Section
    if (lx == 0)  markSection(sx - 1, sy, sz);
    if (lx == 15) markSection(sx + 1, sy, sz);
    if (ly == 0)  markSection(sx, sy - 1, sz);
    if (ly == 15) markSection(sx, sy + 1, sz);
    if (lz == 0)  markSection(sx, sy, sz - 1);
    if (lz == 15) markSection(sx, sy, sz + 1);
}

// consumeAffectedSections() 和 getAffectedSectionCount() 已移至 World 类
// 使用 World::getLightAffectedSections() 和 World::getLightAffectedSectionCount()

// ============================================================================
// 辅助方法 - 方块属性
// ============================================================================

// getBlockEmission() 和 getBlockOpacity() 已移至头文件inline实现

// ============================================================================
// 增量更新 - checkBlock
// ============================================================================

void LightEngine::checkBlock(World* world, int x, int y, int z,
                             uint16_t oldBlockId, uint16_t newBlockId) {
    // ========================================================================
    // 核心逻辑：
    // 1. 读取当前光照值
    // 2. 设置新的发光等级
    // 3. 总是加入减少队列（处理旧光照清除 + 传播方向变化）
    // 4. 如果新方块发光，加入增加队列
    // ========================================================================
    
    // 打包坐标
    int64_t packedPos;
    World::packBlockPos(x, y, z, packedPos);
    
    // 计算队列分片索引（与 World 的分片锁对齐）
    size_t shardIndex = getQueueShardIndex(x, z);
    QueueShard& shard = queueShards_[shardIndex];
    
    // 获取 Section 和当前光照值
    Section* section = world->getSection(x >> 4, y >> 4, z >> 4);
    if (!section) {
        return; // Section 不存在，跳过
    }
    
    // 注意：光照引擎不应该膨胀 Section！
    // - EMPTY/UNIFORM Section 使用 LOD 低精度处理（uniformSkyLight/uniformBlockLight）
    // - 只有 INFLATED Section 才有独立的光照数组
    // 如果 Section 是 EMPTY/UNIFORM，通过 LOD 更新整体亮度即可
    auto& pool = world->getContext().getSectionDataPool();
    SectionData* sectionData = section->getSectionData(pool);
    if (!sectionData) {
        // EMPTY/UNIFORM Section：更新 LOD 的统一光照值
        uint8_t newEmission = getBlockEmission(newBlockId);
        if (newEmission > 0) {
            section->getLODMutable().setUniformBlockLight(newEmission);
        } else {
            // 非发光方块，保持当前 LOD 亮度（可能是环境光）
        }
        return;
    }
    
    int localX = x & 15;
    int localY = y & 15;
    int localZ = z & 15;
    int index = (localY << 8) | (localZ << 4) | localX;
    
    // 特殊处理：当 oldBlockId == 0 && newBlockId == 0 时，
    // 这是"重新检查"模式 - 需要从世界中获取当前方块ID
    if (oldBlockId == 0 && newBlockId == 0) {
        newBlockId = sectionData->blocks[index];
        // oldBlockId 保持 0（表示未知）
    }
    
    // 1. 读取当前光照等级（在方块变化之前）
    uint8_t currentBlockLight = getNibble(sectionData->block_light, index);
    uint8_t currentSkyLight = getNibble(sectionData->sky_light, index);
    
    // 2. 设置新的发光等级（立即更新到数据中）
    //    注意：增加队列会使用 FLAG_RECHECK_LEVEL 避免冗余写入
    uint8_t newEmission = getBlockEmission(newBlockId);
    setNibble(sectionData->block_light, index, newEmission);
    
    // 3. 处理天空光
    //    如果当前天空光不是满级(15)，清零天空光
    //    这会强制天空光重新传播，正确处理不透明度变化
    if (currentSkyLight != 15) {
        setNibble(sectionData->sky_light, index, 0);
    }
    
    // 加锁保护分片队列访问（多线程安全，细粒度锁）
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    // 检测新方块是否是条件性不透明（楼梯、台阶等）
    const auto& registry = BlockStateRegistry::instance();
    uint8_t newBlockFlags = 0;
    if (registry.isConditionallyOpaque(newBlockId)) {
        newBlockFlags |= FLAG_HAS_SIDED_TRANSPARENT;
    }
    
    // 4. 如果新方块发光，加入方块光增加队列
    //    使用 FLAG_RECHECK_LEVEL：值已设置好，只需传播
    if (newEmission > 0) {
        shard.blockIncrease.push(LightNode(packedPos, newEmission, ALL_DIRECTIONS, newBlockFlags | FLAG_RECHECK_LEVEL));
    }
    
    // 5. 如果当前天空光是满级(15)，需要重新传播
    //    （可能被遮挡或解除遮挡）
    if (currentSkyLight == 15) {
        shard.skyIncrease.push(LightNode(packedPos, 15, ALL_DIRECTIONS, newBlockFlags));
    }
    
    // 6. 总是加入减少队列（使用旧的光照值）
    //    这处理：
    //    - 发光等级减少
    //    - 光源移除
    //    - 不透明度变化（阻光 → 透明 或 透明 → 阻光）
    //    - 邻居重新传播（即使当前光照为0，也会检查邻居）
    //
    shard.blockDecrease.push(LightNode(packedPos, currentBlockLight, ALL_DIRECTIONS, 0));
    
    // 5. 天空光处理（同样的逻辑，减少队列不设置标志）
    //    注意：天空光的发光值由上方天空决定，不是方块自身属性
    //    但不透明度变化会影响天空光传播
    shard.skyDecrease.push(LightNode(packedPos, currentSkyLight, ALL_DIRECTIONS, 0));
    
    // 如果方块透明且上方有天空光，需要重新传播天空光
    // 这会由减少队列自动处理（邻居重新传播）
}

// ============================================================================
// 批量更新
// ============================================================================

int LightEngine::runLightUpdates(World* world, int maxUpdates) {
    int totalUpdates = 0;
    int remaining = maxUpdates > 0 ? maxUpdates : INT32_MAX;
    
    // 优先级: 减少 > 增加 (避免光照泄漏)
    // 轮询所有分片，避免某个分片饥饿
    
    // 1. 处理方块光减少 (必须先处理减少)
    bool pending = true;
    while (pending && remaining > 0) {
        pending = false;
        for (size_t i = 0; i < QUEUE_SHARD_COUNT && remaining > 0; ++i) {
            if (queueShards_[i].blockDecrease.empty()) continue;
            int updates = propagateBlockLightDecrease(world, remaining, i);
            if (updates > 0) pending = true;
            totalUpdates += updates;
            remaining -= updates;
        }
    }
    if (remaining <= 0) return totalUpdates;
    
    // 2. 处理方块光增加
    pending = true;
    while (pending && remaining > 0) {
        pending = false;
        for (size_t i = 0; i < QUEUE_SHARD_COUNT && remaining > 0; ++i) {
            if (queueShards_[i].blockIncrease.empty()) continue;
            int updates = propagateBlockLightIncrease(world, remaining, i);
            if (updates > 0) pending = true;
            totalUpdates += updates;
            remaining -= updates;
        }
    }
    if (remaining <= 0) return totalUpdates;
    
    // 3. 处理天空光减少
    pending = true;
    while (pending && remaining > 0) {
        pending = false;
        for (size_t i = 0; i < QUEUE_SHARD_COUNT && remaining > 0; ++i) {
            if (queueShards_[i].skyDecrease.empty()) continue;
            int updates = propagateSkyLightDecrease(world, remaining, i);
            if (updates > 0) pending = true;
            totalUpdates += updates;
            remaining -= updates;
        }
    }
    if (remaining <= 0) return totalUpdates;
    
    // 4. 处理天空光增加
    pending = true;
    while (pending && remaining > 0) {
        pending = false;
        for (size_t i = 0; i < QUEUE_SHARD_COUNT && remaining > 0; ++i) {
            if (queueShards_[i].skyIncrease.empty()) continue;
            int updates = propagateSkyLightIncrease(world, remaining, i);
            if (updates > 0) pending = true;
            totalUpdates += updates;
            remaining -= updates;
        }
    }
    
    return totalUpdates;
}



// ============================================================================
// BFS 传播 - 模板化统一实现
// ============================================================================

/**
 * 统一的 BFS 光照传播函数（模板化）
 * 
 * @tparam IsSkyLight true = 天空光, false = 方块光
 * @tparam IsDecrease true = 减少队列, false = 增加队列
 */
template<bool IsSkyLight, bool IsDecrease>
int LightEngine::propagateLight(World* world, int maxUpdates, size_t shardIndex) {
    int updates = 0;
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // 统计变量 - 用于调试光照传播问题
    int totalAttempts = 0;          // 总尝试传播次数
    int sectionNotFound = 0;        // Section不存在
    int uniformSectionSkip = 0;     // UNIFORM Section跳过
    int neighborNotFound = 0;       // 邻居Section不存在
    int lightTooWeak = 0;           // 光照衰减到0
    int faceBlocked = 0;            // 面遮挡阻止传播
    int lightAlreadyBright = 0;     // 邻居已足够亮
    int uniformUpdated = 0;         // UNIFORM Section更新
    
    // 6方向偏移量
    static const int dx[] = {-1, 1, 0, 0, 0, 0};
    static const int dy[] = {0, 0, -1, 1, 0, 0};
    static const int dz[] = {0, 0, 0, 0, -1, 1};
    
    // Fast Path: 索引偏移量（对应6方向：-X, +X, -Y, +Y, -Z, +Z）
    // index = (localY << 8) | (localZ << 4) | localX
    // -X: localX-1 => index-1
    // +X: localX+1 => index+1
    // -Y: localY-1 => index-256
    // +Y: localY+1 => index+256
    // -Z: localZ-1 => index-16
    // +Z: localZ+1 => index+16
    static const int indexOffsets[] = {-1, 1, -256, 256, -16, 16};
    
    // 方向索引对应的位掩码（用于增加队列的方向跳过优化）
    static const uint8_t dirToBit[] = {DIR_NEG_X, DIR_POS_X, DIR_NEG_Y, DIR_POS_Y, DIR_NEG_Z, DIR_POS_Z};
    
    // dx/dy/dz 顺序转换为面遮挡索引（用于 VoxelShape 检测）
    static const int dirToFace[] = {4, 5, 0, 1, 2, 3};
    
    // 使用 thread_local 避免频繁分配
    // 为每个模板实例创建独立的 thread_local 变量
    // 使用 vector 替代 queue，利用预分配内存减少分配开销和提高缓存局部性
    thread_local static std::vector<LightNode> localQueue;
    thread_local static size_t localQueueReadPos = 0;  // 读取位置游标
    thread_local static std::array<std::vector<LightNode>, QUEUE_SHARD_COUNT> pendingVec1;
    thread_local static std::array<std::vector<LightNode>, QUEUE_SHARD_COUNT> pendingVec2;
    // 使用 vector 替代 unordered_set，最后用 sort + unique 去重（更缓存友好）
    thread_local static std::vector<int64_t> dirtySectionsVec;
    // 活跃分片追踪：避免遍历全部 16 个分片
    thread_local static std::vector<size_t> activeShards;
    
    // 1. 双缓冲：从分片队列提取任务到本地队列
    {
        std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
        
        // 根据模板参数选择对应的队列
        std::queue<LightNode>& targetQueue = [&]() -> std::queue<LightNode>& {
            if constexpr (IsSkyLight) {
                if constexpr (IsDecrease) {
                    return queueShards_[shardIndex].skyDecrease;
                } else {
                    return queueShards_[shardIndex].skyIncrease;
                }
            } else {
                if constexpr (IsDecrease) {
                    return queueShards_[shardIndex].blockDecrease;
                } else {
                    return queueShards_[shardIndex].blockIncrease;
                }
            }
        }();
        
        // 清空本地队列（保留 capacity）并重置读取位置
        localQueue.clear();
        localQueueReadPos = 0;
        
        // 预留空间避免重分配（初次或容量不足时）
        if (localQueue.capacity() < 4096) {
            localQueue.reserve(4096);
        }
        
        // 批量转移节点到 vector（限制单次处理数量避免饥饿）
        while (!targetQueue.empty() && localQueue.size() < 4096) {
            localQueue.push_back(targetQueue.front());
            targetQueue.pop();
        }
    } // 锁在这里释放
    
    if (localQueue.empty()) return 0;
    
    // 清空工作缓冲区
    for (auto& vec : pendingVec1) vec.clear();
    if constexpr (IsDecrease) {
        for (auto& vec : pendingVec2) vec.clear();
    }
    dirtySectionsVec.clear();
    activeShards.clear();
    
    // ========== Helper Lambda: 追踪活跃分片（添加到 pendingVec 前调用） ==========
    auto trackActiveShard = [](size_t shard, bool isPendingVec1) {
        // 只有当该分片的对应 vector 为空时才追踪
        // （因为 activeShards 最后会去重，所以这里允许少量重复）
        if (isPendingVec1) {
            if (pendingVec1[shard].empty()) activeShards.push_back(shard);
        } else {
            if (pendingVec2[shard].empty()) activeShards.push_back(shard);
        }
    };
    
    // ========== Helper Lambda: 脏Section标记（直接追加到vector，最后去重） ==========
    // 注意：必须使用 DirtyTracker::packSectionPos 格式，
    // 因为最终传给 DirtyTracker::markDirtyBulk → SharedDirtyTracker::unpackSectionPos 解码
    auto markSectionDirty = [](int sX, int sY, int sZ) {
        int64_t packed = DirtyTracker::packSectionPos(sX, sY, sZ);
        dirtySectionsVec.push_back(packed);
    };
    
    // ========== Helper Lambda: 标记Section及其6个邻居为脏 ==========
    auto markSectionAndNeighborsDirty = [&](int sX, int sY, int sZ) {
        markSectionDirty(sX, sY, sZ);
        markSectionDirty(sX - 1, sY, sZ);
        markSectionDirty(sX + 1, sY, sZ);
        markSectionDirty(sX, sY - 1, sZ);
        markSectionDirty(sX, sY + 1, sZ);
        markSectionDirty(sX, sY, sZ - 1);
        markSectionDirty(sX, sY, sZ + 1);
    };
    
    // ========== Helper Lambda: 标记边界邻居 (if-else if优化) ==========
    auto markBoundaryNeighbors = [&](int sX, int sY, int sZ, int localX, int localY, int localZ) {
        // X轴边界 (互斥)
        if (localX == 0)       markSectionDirty(sX - 1, sY, sZ);
        else if (localX == 15) markSectionDirty(sX + 1, sY, sZ);
        
        // Y轴边界 (互斥)
        if (localY == 0)       markSectionDirty(sX, sY - 1, sZ);
        else if (localY == 15) markSectionDirty(sX, sY + 1, sZ);
        
        // Z轴边界 (互斥)
        if (localZ == 0)       markSectionDirty(sX, sY, sZ - 1);
        else if (localZ == 15) markSectionDirty(sX, sY, sZ + 1);
    };
    
    // Section 缓存：减少 map 查找
    Section* cachedSection = nullptr;
    int cachedSx = -999999, cachedSy = -999999, cachedSz = -999999;
    
    // 2. BFS 主循环（使用游标遍历 vector，避免 pop 操作）
    while (localQueueReadPos < localQueue.size() && updates < maxUpdates) {
        const LightNode& node = localQueue[localQueueReadPos++];
        
        int x, y, z;
        World::unpackBlockPos(node.packedPos, x, y, z);
        
        int sx = x >> 4;
        int sy = y >> 4;
        int sz = z >> 4;
        
        // 检查 Section 缓存（BFS 局部性，缓存命中率极高）
        bool cacheHit = (cachedSection != nullptr) && 
                        (cachedSx == sx) && (cachedSy == sy) && (cachedSz == sz);
        
        Section* section = cacheHit ? cachedSection : world->getSection(sx, sy, sz);
        
        // Section 不存在是小概率事件
        if (!section) [[unlikely]] {
            cachedSection = nullptr;
            sectionNotFound++;
            continue;
        }
        
        // 特殊处理 UNIFORM Section（未膨胀，没有逐方块数据）
        if (!section->getSectionData(pool)) {
            uniformSectionSkip++;
            if constexpr (IsDecrease) {
                // 减少队列：直接将整个 UNIFORM Section 光照清零
                uint8_t currentUniform = IsSkyLight ? 
                    section->getLOD().getUniformSkyLight() : 
                    section->getLOD().getUniformBlockLight();
                
                if (currentUniform > 0) {
                    if constexpr (IsSkyLight) {
                        section->getLODMutable().setUniformSkyLight(0);
                    } else {
                        section->getLODMutable().setUniformBlockLight(0);
                    }
                    markSectionAndNeighborsDirty(sx, sy, sz);
                    updates++;
                }
            } else {
                // 增加队列：UNIFORM Section 使用 uniform 光照
                // 获取当前 uniform 光照值
                uint8_t currentUniform = IsSkyLight ? 
                    section->getLOD().getUniformSkyLight() : 
                    section->getLOD().getUniformBlockLight();
                
                // 如果传播的光照比当前 uniform 更亮，更新
                if (node.level > currentUniform) {
                    if constexpr (IsSkyLight) {
                        section->getLODMutable().setUniformSkyLight(node.level);
                        markSectionAndNeighborsDirty(sx, sy, sz);
                        updates++;
                        
                        // 天空光：只向下传播，不衰减
                        // 使用高度图优化：获取该区块的高度图，判断是否需要向下传播
                        int chunkX = sx;
                        int chunkZ = sz;
                        ChunkColumn* column = world->getColumn(chunkX, chunkZ);
                        
                        if (column) {
                            // 获取该区块的最小高度图值（最高地表）
                            const int16_t* heightmap = column->getHeightmapArray(HeightmapType::WORLD_SURFACE);
                            int16_t minSurfaceY = 319;  // MAX_WORLD_Y
                            for (int idx = 0; idx < 256; ++idx) {
                                if (heightmap[idx] < minSurfaceY) minSurfaceY = heightmap[idx];
                            }
                            
                            int sectionBottomY = sy << 4;  // 当前 Section 底部 Y
                            int belowSectionTopY = ((sy - 1) << 4) + 15;  // 下方 Section 顶部 Y
                            
                            // 如果下方 Section 完全在高度图以下，不需要传播
                            if (belowSectionTopY < minSurfaceY) {
                                int belowSy = sy - 1;
                                Section* belowSection = world->getSection(sx, belowSy, sz);
                                
                                if (belowSection && !belowSection->getSectionData(pool)) {
                                    // 下方 Section 也是 UNIFORM：向下传播一个节点
                                    int worldX = (sx << 4) + 8;
                                    int worldY = (belowSy << 4) + 8;
                                    int worldZ = (sz << 4) + 8;
                                    
                                    int64_t pos;
                                    World::packBlockPos(worldX, worldY, worldZ, pos);
                                    size_t shard = getQueueShardIndex(worldX, worldZ);
                                    trackActiveShard(shard, true);
                                    pendingVec1[shard].emplace_back(pos, node.level, DIR_NEG_Y);
                                } else if (belowSection && belowSection->getSectionData(pool)) {
                                    // 下方 Section 已膨胀：initializeSkyLight 已处理
                                    // 不需要再传播，因为天空光初始化时已经设置了
                                }
                            }
                            // 如果下方 Section 部分或完全在高度图内，不传播
                            // 因为 initializeSkyLight 已经处理了这些情况
                        }
                    } else {
                        // 方块光：不传播，只更新 uniform
                        section->getLODMutable().setUniformBlockLight(node.level);
                        markSectionDirty(sx, sy, sz);
                        updates++;
                    }
                }
            }
            cachedSection = nullptr;
            continue;
        }
        
        // 更新缓存（包括裸指针优化）
        cachedSection = section;
        cachedSx = sx; cachedSy = sy; cachedSz = sz;
        SectionData* sectionData = section->getSectionData(pool);
        
        // 根据模板参数选择光照数组
        uint8_t* lightArray = IsSkyLight ? sectionData->sky_light : sectionData->block_light;
        uint16_t* cachedBlocks = sectionData->blocks;
        
        int localX = x & 15;
        int localY = y & 15;
        int localZ = z & 15;
        int index = (localY << 8) | (localZ << 4) | localX;
        
        // Fast Path 检测：所有坐标都在内圈 [1-14]，邻居不会跨 Section
        bool isInnerBlock = (localX >= 1 && localX <= 14 && 
                            localY >= 1 && localY <= 14 && 
                            localZ >= 1 && localZ <= 14);
        
        // 获取当前方块ID（用于面遮挡检测）
        uint16_t sourceBlockId = cachedBlocks[index];
        
        // 3. 处理当前节点的光照
        // 定义实际传播使用的光照值（增加队列可能重新计算）
        uint8_t propagationLevel = node.level;
        
        // - 减少队列不修改当前节点的光照值
        // - 当前节点的光照在 checkBlock 中已经设置为新值（emittedLevel 或 0）
        // - 减少队列只负责处理邻居的传播
        
        if constexpr (IsDecrease) {
            // 减少队列：不清零当前节点！只标记脏区域用于渲染更新
            // 当前节点的光照已在 checkBlock 中正确设置
            markSectionDirty(sx, sy, sz);
            markBoundaryNeighbors(sx, sy, sz, localX, localY, localZ);
            updates++;  // 计入更新计数，确保循环继续处理
        } else {
            // 增加队列：设置光照（支持 FLAG_RECHECK_LEVEL 和 FLAG_WRITE_LEVEL）
            bool shouldWrite = false;
            
            if (node.flags & FLAG_RECHECK_LEVEL) {
                // 如果当前光照值已经改变（被其他节点处理），跳过此节点
                // 如果值未变，继续传播（不写入，因为值已经正确）
                uint8_t currentLight = getNibble(lightArray, index);
                if (currentLight != node.level) {
                    // 值已被其他节点修改（可能被 decrease 清零，或被其他 increase 更新）
                    // 跳过此节点，让自然传播处理
                    continue;
                }
                // 值未变化，说明此节点的光照仍然有效
                // 继续传播到邻居（不写入，因为值已经是正确的）
                // propagationLevel 保持为 node.level
                shouldWrite = false;
                // 计入更新计数确保循环继续处理
                // 注意：不需要标记脏，因为减少队列已经标记过了
                updates++;
            } else if (node.flags & FLAG_WRITE_LEVEL) {
                // 强制写入（光源方块）
                shouldWrite = true;
            } else {
                // 正常传播，写入
                shouldWrite = true;
            }
            
            if (shouldWrite) {
                setNibble(lightArray, index, propagationLevel);
                markSectionDirty(sx, sy, sz);
                markBoundaryNeighbors(sx, sy, sz, localX, localY, localZ);
                updates++;
            }
        }
        
        // 4. 传播到相邻方块
        for (int dir = 0; dir < 6; ++dir) {
            totalAttempts++;
            
            // 方向跳过优化（仅适用于增加队列）
            if constexpr (!IsDecrease) {
                if (!(node.directions & dirToBit[dir])) continue;
            } else {
                // 减少队列也使用方向跳过（如果节点携带了方向信息）
                if (node.directions != ALL_DIRECTIONS && !(node.directions & dirToBit[dir])) continue;
            }
            
            // ========== Fast Path: 内圈方块，邻居必定在同一 Section ==========
            int nIndex;
            int nLocalX, nLocalY, nLocalZ;
            int nSx, nSy, nSz;
            Section* nSection;
            uint16_t* nBlocks;
            uint8_t* nLightArray;
            bool isUniform = false;
            
            if (isInnerBlock) [[likely]] {
                // Fast Path：直接用索引偏移，跳过所有坐标计算和边界检查
                nIndex = index + indexOffsets[dir];
                nSection = section;
                nBlocks = cachedBlocks;
                nLightArray = lightArray;
                nSx = sx; nSy = sy; nSz = sz;
                
                // 计算 local 坐标（仅用于边界标记）
                nLocalX = localX + dx[dir];
                nLocalY = localY + dy[dir];
                nLocalZ = localZ + dz[dir];
            } else {
                // Slow Path：需要完整的坐标计算和边界检查
                int nx = x + dx[dir];
                int ny = y + dy[dir];
                int nz = z + dz[dir];
                
                nSx = nx >> 4;
                nSy = ny >> 4;
                nSz = nz >> 4;
                
                nLocalX = nx & 15;
                nLocalY = ny & 15;
                nLocalZ = nz & 15;
                nIndex = (nLocalY << 8) | (nLocalZ << 4) | nLocalX;
                
                // 检查是否跨 Section 边界
                nSection = section;
                nBlocks = cachedBlocks;
                nLightArray = lightArray;
                
                if (nSx != sx || nSy != sy || nSz != sz) [[unlikely]] {
                    // 跨Section访问
                    nSection = world->getSection(nSx, nSy, nSz);
                    if (!nSection) [[unlikely]] {
                        neighborNotFound++;
                        continue;
                    }
                    
                    if (nSection->getSectionData(pool)) {
                        SectionData* nSectionData = nSection->getSectionData(pool);
                        nBlocks = nSectionData->blocks;
                        nLightArray = IsSkyLight ? nSectionData->sky_light : nSectionData->block_light;
                    } else {
                        isUniform = true;
                    }
                }
            }
            
            // 获取邻居信息
            uint16_t neighborId;
            uint8_t neighborLight;
            
            if (isUniform) {
                neighborId = nSection->getLOD().dominant_block_id;
                neighborLight = IsSkyLight ? 
                    nSection->getLOD().getUniformSkyLight() : 
                    nSection->getLOD().getUniformBlockLight();
            } else {
                neighborId = nBlocks[nIndex];
                neighborLight = getNibble(nLightArray, nIndex);
            }
            
            // 增加队列：传播光照
            if constexpr (!IsDecrease) {
                // ======== VoxelShape 面遮挡检测 ========
                int faceDir = dirToFace[dir];
                const auto& registry = BlockStateRegistry::instance();
                
                // 如果源方块设置了 FLAG_HAS_SIDED_TRANSPARENT，需要检测源方块出口面
                if (node.flags & FLAG_HAS_SIDED_TRANSPARENT) {
                    uint8_t sourceFaceOcclusion = registry.getFaceOcclusion(sourceBlockId);
                    if (sourceFaceOcclusion & (1 << faceDir)) {
                        // 源方块出口面被遮挡，不传播
                        faceBlocked++;
                        continue;
                    }
                }
                
                // 检测邻居方块入口面
                if (registry.isConditionallyOpaque(neighborId)) {
                    static const int oppositeDir[] = {1, 0, 3, 2, 5, 4};
                    int oppositeFaceDir = oppositeDir[faceDir];
                    uint8_t neighborFaceOcclusion = registry.getFaceOcclusion(neighborId);
                    if (neighborFaceOcclusion & (1 << oppositeFaceDir)) {
                        // 邻居入口面被遮挡，不传播
                        faceBlocked++;
                        continue;
                    }
                }
                
                int opacity = getBlockOpacity(neighborId);
                int attenuation = std::max(1, opacity);
                int nextLevelInt = propagationLevel;
                
                // 天空光特殊规则：向下传播且透明时，不衰减
                if constexpr (IsSkyLight) {
                    if (dir != 2 || opacity > 0) {  // dir == 2 表示 -Y 方向（向下）
                        nextLevelInt -= attenuation;
                    }
                } else {
                    nextLevelInt -= attenuation;
                }
                
                // 早期退出：邻居光照已经足够亮
                // 注意：必须在计算 nextLevelInt 之后检查，因为天空光向下传播不衰减
                if (neighborLight >= nextLevelInt) [[unlikely]] {
                    lightAlreadyBright++;
                    continue;
                }
                
                // 光照衰减到 0 是边界情况
                if (nextLevelInt <= 0) [[unlikely]] {
                    lightTooWeak++;
                    continue;
                }
                uint8_t nextLevel = static_cast<uint8_t>(nextLevelInt);
                
                if (neighborLight < nextLevel) {
                    // 计算传播方向：排除来源反方向
                    uint8_t nextDirs = ALL_DIRECTIONS & ~OPPOSITE_DIR[dir];
                    
                    // 计算邻居的 FLAG_HAS_SIDED_TRANSPARENT 标志
                    uint8_t neighborFlags = 0;
                    if (registry.isConditionallyOpaque(neighborId)) {
                        neighborFlags |= FLAG_HAS_SIDED_TRANSPARENT;
                    }
                    
                    if (isUniform) {
                        // ======== UNIFORM Section 处理 ========
                        uniformUpdated++;
                        
                        if constexpr (IsSkyLight) {
                            // 天空光：只有向下传播时才处理 UNIFORM Section
                            // dir == 2 表示 -Y 方向（向下）
                            if (dir == 2) {
                                // 获取当前 uniform 光照
                                uint8_t currentUniform = nSection->getLOD().getUniformSkyLight();
                                
                                // 只有当新光照更亮时才更新
                                if (nextLevel > currentUniform) {
                                    nSection->getLODMutable().setUniformSkyLight(nextLevel);
                                    markSectionDirty(nSx, nSy, nSz);
                                    
                                    // 继续向下传播到下一个 UNIFORM Section
                                    int worldX = (nSx << 4) + 8;
                                    int worldY = (nSy << 4) + 8;
                                    int worldZ = (nSz << 4) + 8;
                                    
                                    int64_t pos;
                                    World::packBlockPos(worldX, worldY, worldZ, pos);
                                    size_t shard = getQueueShardIndex(worldX, worldZ);
                                    trackActiveShard(shard, true);
                                    pendingVec1[shard].emplace_back(pos, nextLevel, DIR_NEG_Y);
                                }
                            }
                            // 横向传播：不处理（规则要求不横向传播）
                        } else {
                            // 方块光：UNIFORM Section 不传播
                            // 根据规则：方块光在 UNIFORM Section 内不需要传播
                            // 什么都不做
                        }
                    } else {
                        // 立即更新邻居光照，防止重复加入队列
                        setNibble(nLightArray, nIndex, nextLevel);
                        markSectionDirty(nSx, nSy, nSz);
                        markBoundaryNeighbors(nSx, nSy, nSz, nLocalX, nLocalY, nLocalZ);
                        
                        // 从 Section 坐标和局部坐标重建世界坐标
                        int nx = (nSx << 4) | nLocalX;
                        int ny = (nSy << 4) | nLocalY;
                        int nz = (nSz << 4) | nLocalZ;
                        
                        int64_t neighborPos;
                        World::packBlockPos(nx, ny, nz, neighborPos);
                        
                        size_t targetShard = getQueueShardIndex(nx, nz);
                        trackActiveShard(targetShard, true);
                        pendingVec1[targetShard].emplace_back(neighborPos, nextLevel, nextDirs, neighborFlags);
                    }
                }
            }
            // 减少队列：传播光照移除
            else {
                // 1. 检测 VoxelShape 面遮挡
                // 2. 跳过已经为 0 的邻居
                // 3. 计算 targetLevel = propagatedLevel - max(1, opacity)
                // 4. 如果 lightLevel > targetLevel：加入增加队列 RECHECK，跳过清零
                // 5. 如果是光源 (emission > 0)：加入增加队列 WRITE_LEVEL
                // 6. 无条件清零当前邻居
                // 7. 如果 targetLevel > 0：加入减少队列继续传播
                
                // ======== VoxelShape 面遮挡检测 ========
                // 检测源方块和邻居的面遮挡
                int faceDir = dirToFace[dir];
                
                // 如果源方块有 FLAG_HAS_SIDED_TRANSPARENT，需要检测源方块出口面
                if (node.flags & FLAG_HAS_SIDED_TRANSPARENT) {
                    // 检测源方块出口面是否被遮挡
                    const auto& registry = BlockStateRegistry::instance();
                    uint8_t sourceFaceOcclusion = registry.getFaceOcclusion(sourceBlockId);
                    if (sourceFaceOcclusion & (1 << faceDir)) {
                        // 源方块出口面被遮挡，不传播
                        faceBlocked++;
                        continue;
                    }
                }
                
                // 检测邻居方块入口面
                const auto& registry = BlockStateRegistry::instance();
                if (registry.isConditionallyOpaque(neighborId)) {
                    static const int oppositeDir[] = {1, 0, 3, 2, 5, 4};
                    int oppositeFaceDir = oppositeDir[faceDir];
                    uint8_t neighborFaceOcclusion = registry.getFaceOcclusion(neighborId);
                    if (neighborFaceOcclusion & (1 << oppositeFaceDir)) {
                        // 邻居入口面被遮挡，不传播
                        faceBlocked++;
                        continue;
                    }
                }
                
                // 跳过已经为 0 的邻居（无需清除）
                if (neighborLight == 0) continue;
                
                // 从 Section 坐标和局部坐标重建世界坐标
                int nx = (nSx << 4) | nLocalX;
                int ny = (nSy << 4) | nLocalY;
                int nz = (nSz << 4) | nLocalZ;
                
                int64_t neighborPos;
                World::packBlockPos(nx, ny, nz, neighborPos);
                size_t targetShard = getQueueShardIndex(nx, nz);
                uint8_t nextDirs = ALL_DIRECTIONS & ~OPPOSITE_DIR[dir];
                
                // 计算期望的光照衰减
                int opacity = getBlockOpacity(neighborId);
                int attenuation = std::max(1, opacity);
                int targetLevel = std::max(0, static_cast<int>(node.level) - attenuation);
                
                // ======== 天空光特殊规则：向下传播 ========
                if constexpr (IsSkyLight) {
                    bool isDownward = (dir == 2);  // -Y direction
                    if (isDownward && opacity == 0) {
                        // 天空光向下传播且透明方块：不衰减
                        targetLevel = node.level;
                    }
                }
                
                // ======== 步骤1：判断是否需要重新传播 ========
                // 如果邻居光照 > 期望值，说明可能来自其他光源
                if (neighborLight > targetLevel) {
                    // 加入增加队列，使用 RECHECK_LEVEL 标志
                    // 增加队列会检查光照值是否仍然正确，然后重新传播
                    uint8_t recheckFlags = FLAG_RECHECK_LEVEL;
                    if (registry.isConditionallyOpaque(neighborId)) {
                        recheckFlags |= FLAG_HAS_SIDED_TRANSPARENT;
                    }
                    trackActiveShard(targetShard, false);
                    pendingVec2[targetShard].emplace_back(
                        neighborPos, neighborLight, ALL_DIRECTIONS, recheckFlags);
                    continue;  // ⚠️ 关键：不清零，直接跳过
                }
                
                // ======== 步骤2：检查是否是光源方块 ========
                if constexpr (!IsSkyLight) {
                    uint8_t neighborEmission = getBlockEmission(neighborId);
                    if (neighborEmission > 0) {
                        // 是光源方块：加入增加队列，强制写入发光值
                        // 使用 WRITE_LEVEL 标志，不检查当前值，直接覆盖
                        uint8_t writeFlags = FLAG_WRITE_LEVEL;
                        if (registry.isConditionallyOpaque(neighborId)) {
                            writeFlags |= FLAG_HAS_SIDED_TRANSPARENT;
                        }
                        trackActiveShard(targetShard, false);
                        pendingVec2[targetShard].emplace_back(
                            neighborPos, neighborEmission, ALL_DIRECTIONS, writeFlags);
                        // 注意：不 continue，继续执行清零和传播
                    }
                }
                
                // ======== 步骤3：无条件清零邻居光照 ========
                if (isUniform) {
                    // UNIFORM Section: 直接清零整个 Section
                    if constexpr (IsSkyLight) {
                        uint8_t currentUniform = nSection->getLOD().getUniformSkyLight();
                        if (currentUniform > 0) {
                            nSection->getLODMutable().setUniformSkyLight(0);
                            markSectionAndNeighborsDirty(nSx, nSy, nSz);
                        }
                    } else {
                        uint8_t currentUniform = nSection->getLOD().getUniformBlockLight();
                        if (currentUniform > 0) {
                            nSection->getLODMutable().setUniformBlockLight(0);
                            markSectionAndNeighborsDirty(nSx, nSy, nSz);
                        }
                    }
                    continue;
                }
                
                setNibble(nLightArray, nIndex, 0);
                markSectionDirty(nSx, nSy, nSz);
                markBoundaryNeighbors(nSx, nSy, nSz, nLocalX, nLocalY, nLocalZ);
                
                // ======== 步骤4：如果 targetLevel > 0，继续传播减少 ========
                if (targetLevel > 0) {
                    uint8_t propagateFlags = 0;
                    if (registry.isConditionallyOpaque(neighborId)) {
                        propagateFlags |= FLAG_HAS_SIDED_TRANSPARENT;
                    }
                    // 追踪活跃分片
                    trackActiveShard(targetShard, true);
                    pendingVec1[targetShard].emplace_back(neighborPos, static_cast<uint8_t>(targetLevel), nextDirs, propagateFlags);
                }
            }
        } // end for dir
    } // end while
    
    // 5. 批量推送到活跃分片（只遍历有数据的分片）
    // 对 activeShards 去重（可能有重复添加）
    std::sort(activeShards.begin(), activeShards.end());
    activeShards.erase(std::unique(activeShards.begin(), activeShards.end()), activeShards.end());
    
    for (size_t i : activeShards) {
        std::lock_guard<std::mutex> lock(queueShards_[i].mutex);
        
        // 推送到对应的队列
        if constexpr (IsDecrease) {
            // 减少队列：pendingVec1 = 继续减少, pendingVec2 = 重新传播
            for (const auto& node : pendingVec1[i]) {
                if constexpr (IsSkyLight) {
                    queueShards_[i].skyDecrease.push(node);
                } else {
                    queueShards_[i].blockDecrease.push(node);
                }
            }
            for (const auto& node : pendingVec2[i]) {
                if constexpr (IsSkyLight) {
                    queueShards_[i].skyIncrease.push(node);
                } else {
                    queueShards_[i].blockIncrease.push(node);
                }
            }
        } else {
            // 增加队列：pendingVec1 = 继续增加
            for (const auto& node : pendingVec1[i]) {
                if constexpr (IsSkyLight) {
                    queueShards_[i].skyIncrease.push(node);
                } else {
                    queueShards_[i].blockIncrease.push(node);
                }
            }
        }
    }
    
    // 6. 批量标记受光照更新影响的 Section（先排序去重）
    if (!dirtySectionsVec.empty()) {
        std::sort(dirtySectionsVec.begin(), dirtySectionsVec.end());
        dirtySectionsVec.erase(std::unique(dirtySectionsVec.begin(), dirtySectionsVec.end()), dirtySectionsVec.end());
        
        // 使用 per-world DirtyTracker 批量标记坐标
        if (world) {
            world->getContext().getDirtyTracker().markDirtyBulk(
                DirtyType::LIGHT_AFFECTED, 
                dirtySectionsVec.data(), 
                static_cast<int>(dirtySectionsVec.size())
            );
        }
    }
    
    return updates;
}

// 显式模板实例化（确保编译器生成所需的模板实例）
template int LightEngine::propagateLight<false, false>(World*, int, size_t);  // 方块光增加
template int LightEngine::propagateLight<false, true>(World*, int, size_t);   // 方块光减少
template int LightEngine::propagateLight<true, false>(World*, int, size_t);   // 天空光增加
template int LightEngine::propagateLight<true, true>(World*, int, size_t);    // 天空光减少

// ============================================================================
// 全量计算 - 天空光列
// ============================================================================

void LightEngine::recalculateSkyLightColumn(World* world, ChunkColumn* column) {
    int cx = column->getChunkX();
    int cz = column->getChunkZ();
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // 对每个 XZ 位置
    for (int localZ = 0; localZ < 16; ++localZ) {
        for (int localX = 0; localX < 16; ++localX) {
            int x = (cx << 4) | localX;
            int z = (cz << 4) | localZ;
            
            // 获取高度 (第一个不透明方块上方)
            int16_t height = column->getHeight(localX, localZ);
            
            // 高度以上: 天空光 = 15
            // 高度以下: 需要传播
            
            // 从世界顶部向下填充
            for (int y = ChunkColumn::MAX_WORLD_Y; y >= height; --y) {
                Section* section = world->getSection(x >> 4, y >> 4, z >> 4);
                if (section && section->getSectionData(pool)) {
                    int localY = y & 15;
                    int index = (localY << 8) | (localZ << 4) | localX;
                    setNibble(section->getSectionData(pool)->sky_light, index, 15);
                }
            }
            
            // 从高度开始向下传播
            if (height > ChunkColumn::MIN_WORLD_Y) {
                int64_t pos;
                World::packBlockPos(x, height, z, pos);
                
                // 根据坐标选择分片
                size_t shardIndex = getQueueShardIndex(x, z);
                std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                queueShards_[shardIndex].skyIncrease.push(LightNode(pos, 15));
            }
        }
    }
    
    // 执行传播 - 遍历所有分片
    for (size_t i = 0; i < QUEUE_SHARD_COUNT; ++i) {
        propagateSkyLightIncrease(world, INT32_MAX, i);
    }
}

// ============================================================================
// 全量计算 - 方块光 Section
// ============================================================================

void LightEngine::recalculateBlockLightSection(World* world, int sx, int sy, int sz) {
    auto& pool = world->getContext().getSectionDataPool();
    Section* section = world->getSection(sx, sy, sz);
    if (!section || !section->getSectionData(pool)) return;
    
    // 清空当前光照
    std::memset(section->getSectionData(pool)->block_light, 0, SECTION_BLOCK_LIGHT_SIZE);
    
    // 扫描所有发光方块
    for (int localY = 0; localY < 16; ++localY) {
        for (int localZ = 0; localZ < 16; ++localZ) {
            for (int localX = 0; localX < 16; ++localX) {
                int index = (localY << 8) | (localZ << 4) | localX;
                uint16_t blockId = section->getSectionData(pool)->blocks[index];
                
                uint8_t emission = getBlockEmission(blockId);
                if (emission > 0) {
                    // 发光方块 → 加入增加队列
                    int x = (sx << 4) | localX;
                    int y = (sy << 4) | localY;
                    int z = (sz << 4) | localZ;
                    
                    int64_t pos;
                    World::packBlockPos(x, y, z, pos);
                    
                    // 根据坐标选择分片
                    size_t shardIndex = getQueueShardIndex(x, z);
                    std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                    queueShards_[shardIndex].blockIncrease.push(LightNode(pos, emission));
                }
            }
        }
    }
    
    // 执行传播 - 遍历所有分片
    for (size_t i = 0; i < QUEUE_SHARD_COUNT; ++i) {
        propagateBlockLightIncrease(world, INT32_MAX, i);
    }
}

void LightEngine::propagateUniformLight(World* world, int sx, int sy, int sz, uint8_t level, bool isSky) {
    int baseX = sx << 4;
    int baseY = sy << 4;
    int baseZ = sz << 4;
    
    auto push = [&](int x, int y, int z) {
        int64_t pos;
        World::packBlockPos(x, y, z, pos);
        size_t shard = getQueueShardIndex(x, z);
        std::lock_guard<std::mutex> lock(queueShards_[shard].mutex);
        if (isSky) {
            queueShards_[shard].skyIncrease.push(LightNode(pos, level));
        } else {
            queueShards_[shard].blockIncrease.push(LightNode(pos, level));
        }
    };
    
    // X faces
    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            push(baseX + 0, baseY + y, baseZ + z);
            push(baseX + 15, baseY + y, baseZ + z);
        }
    }
    
    // Y faces
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            push(baseX + x, baseY + 0, baseZ + z);
            push(baseX + x, baseY + 15, baseZ + z);
        }
    }
    
    // Z faces
    for (int x = 0; x < 16; ++x) {
        for (int y = 0; y < 16; ++y) {
            push(baseX + x, baseY + y, baseZ + 0);
            push(baseX + x, baseY + y, baseZ + 15);
        }
    }
}

// ============================================================================
// 天空光初始化（ScalableLux方式）
// ============================================================================

void LightEngine::initializeSkyLight(World* world, int chunkX, int chunkZ) {
    constexpr int MIN_SECTION_Y = -4;
    constexpr int MAX_SECTION_Y = 19;
    constexpr int MAX_WORLD_Y = 319;
    constexpr int MIN_WORLD_Y = -64;
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    int worldXBase = chunkX << 4;
    int worldZBase = chunkZ << 4;
    
    // ========================================================================
    // 使用高度图直接设置天空光
    // 
    // 规则：
    // - 高度图值及以上的方块直接设为天空光15
    // - 高度图值-1（最高非空气方块）通过传播获得正确光照
    // - 传播阶段会处理透明/半透明方块（花草等）
    // ========================================================================
    
    const int16_t* heightmap = column->getHeightmapArray(HeightmapType::WORLD_SURFACE);
    
    // ========================================================================
    // 第一步：按 Section 粒度处理，优先使用 uniform 天空光
    // 对于未膨胀的 Section，如果整个 Section 都在所有列的高度图以上，
    // 直接设置 uniform 天空光 = 15，避免逐方块设置
    // ========================================================================
    
    // 找出该区块所有列的最小高度图值（最高的地表）
    int16_t minSurfaceY = MAX_WORLD_Y;
    for (int idx = 0; idx < 256; ++idx) {
        if (heightmap[idx] < minSurfaceY) {
            minSurfaceY = heightmap[idx];
        }
    }
    
    // 按 Section 处理天空光初始化
    for (int sy = MAX_SECTION_Y; sy >= MIN_SECTION_Y; --sy) {
        int sectionTopY = (sy << 4) + 15;  // Section 顶部 Y 坐标
        int sectionBottomY = sy << 4;       // Section 底部 Y 坐标
        
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section) continue;
        
        SectionData* data = section->getSectionData(pool);
        
        if (sectionBottomY >= minSurfaceY) {
            // 情况1：整个 Section 都在最低高度图以上，全部是天空
            if (data) {
                // INFLATED Section：填充所有天空光为 15
                std::memset(data->sky_light, 0xFF, SECTION_SKY_LIGHT_SIZE);
            } else {
                // 非 INFLATED Section：设置 uniform 天空光
                section->getLODMutable().setUniformSkyLight(15);
            }
        } else if (sectionTopY >= minSurfaceY) {
            // 情况2：Section 部分在高度图以上，需要逐方块处理
            // 如果没有 SectionData，需要先膨胀
            if (!data) {
                section->inflate(pool);
                data = section->getSectionData(pool);
            }
            
            if (data) {
                // 逐列处理这个 Section
                for (int localZ = 0; localZ < 16; ++localZ) {
                    for (int localX = 0; localX < 16; ++localX) {
                        int heightmapIndex = (localZ << 4) | localX;
                        int surfaceY = heightmap[heightmapIndex];
                        
                        // 计算此列在此 Section 内需要设置天空光的范围
                        int startY = std::max(sectionBottomY, surfaceY);
                        int endY = sectionTopY;
                        
                        for (int y = startY; y <= endY; ++y) {
                            int localY = y & 15;
                            int index = (localY << 8) | (localZ << 4) | localX;
                            setNibble(data->sky_light, index, 15);
                        }
                    }
                }
            }
        }
        // 情况3：整个 Section 在高度图以下，保持天空光为 0（阶段1已清零）
    }
    
    // ========================================================================
    // 第二步：将 surfaceY 位置加入传播队列
    // ========================================================================
    for (int localZ = 0; localZ < 16; ++localZ) {
        for (int localX = 0; localX < 16; ++localX) {
            int heightmapIndex = (localZ << 4) | localX;
            int surfaceY = heightmap[heightmapIndex];
            
            // 将 surfaceY 位置加入传播队列
            // 传播阶段会向下传播到透明方块（花草等）
            if (surfaceY > MIN_WORLD_Y) {
                int64_t packedPos;
                World::packBlockPos(worldXBase + localX, surfaceY, worldZBase + localZ, packedPos);
                
                size_t shardIndex = getQueueShardIndex(worldXBase + localX, worldZBase + localZ);
                std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                // 向下和水平方向传播（除了向上）
                uint8_t directions = DIR_NEG_X | DIR_POS_X | DIR_NEG_Z | DIR_POS_Z | DIR_NEG_Y;
                queueShards_[shardIndex].skyIncrease.push(
                    LightNode(packedPos, 15, directions));
            }
        }
    }
}

// ============================================================================
// 向空section的边界传播天空光到邻居 (ScalableLux方式)
// ============================================================================
void LightEngine::propagateSkyLightToNeighbourBoundary(World* world, int chunkX, int sectionY, int chunkZ) {
    // 4个水平方向: -X, +X, -Z, +Z
    static const int neighbourOffX[] = {-1, 1, 0, 0};
    static const int neighbourOffZ[] = {0, 0, -1, 1};
    
    for (int dir = 0; dir < 4; ++dir) {
        int nChunkX = chunkX + neighbourOffX[dir];
        int nChunkZ = chunkZ + neighbourOffZ[dir];
        
        // 检查邻居section是否存在
        Section* neighbourSection = world->getSection(nChunkX, sectionY, nChunkZ);
        if (!neighbourSection) continue;
        
        // 确定边界坐标和传播方向
        int startX, startZ;
        int incX, incZ;
        uint8_t propagateDir;  // 只向邻居方向传播
        
        if (neighbourOffX[dir] != 0) {
            // X方向边界
            incX = 0;
            incZ = 1;
            if (neighbourOffX[dir] < 0) {
                // 向-X方向传播，我们在自己区块的x=0边界
                startX = chunkX << 4;
                propagateDir = DIR_NEG_X;
            } else {
                // 向+X方向传播，我们在自己区块的x=15边界  
                startX = (chunkX << 4) | 15;
                propagateDir = DIR_POS_X;
            }
            startZ = chunkZ << 4;
        } else {
            // Z方向边界
            incX = 1;
            incZ = 0;
            if (neighbourOffZ[dir] < 0) {
                // 向-Z方向传播
                startZ = chunkZ << 4;
                propagateDir = DIR_NEG_Z;
            } else {
                // 向+Z方向传播
                startZ = (chunkZ << 4) | 15;
                propagateDir = DIR_POS_Z;
            }
            startX = chunkX << 4;
        }
        
        // 遍历section边界的256个方块(16×16)，加入增加队列
        int baseY = sectionY << 4;
        for (int localY = 0; localY < 16; ++localY) {
            int worldY = baseY + localY;
            for (int i = 0; i < 16; ++i) {
                int worldX = startX + incX * i;
                int worldZ = startZ + incZ * i;
                
                int64_t packedPos;
                World::packBlockPos(worldX, worldY, worldZ, packedPos);
                
                size_t shardIndex = getQueueShardIndex(worldX, worldZ);
                std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                // 只向邻居方向传播光照15（空section的边界一定是15）
                queueShards_[shardIndex].skyIncrease.push(
                    LightNode(packedPos, 15, propagateDir));
            }
        }
    }
}
// ============================================================================
// 从指定位置向下传播天空光 (ScalableLux: tryPropagateSkylight)
// ============================================================================
void LightEngine::tryPropagateSkylight(World* world, int worldX, int startY, int worldZ) {
    constexpr int MIN_LIGHT_Y = -64;  // 世界最低Y
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // 上方一格的光照必须是15才能继续
    // 对于空section上方，我们假设光照是15
    int aboveY = startY;
    int aboveSkyLight = 15;  // 假设上方是天空
    
    // 检查上方的实际光照
    Section* aboveSection = world->getSection(worldX >> 4, aboveY >> 4, worldZ >> 4);
    if (aboveSection) {
        SectionData* data = aboveSection->getSectionData(pool);
        if (data) {
            int idx = ((aboveY & 15) << 8) | ((worldZ & 15) << 4) | (worldX & 15);
            aboveSkyLight = getNibble(data->sky_light, idx);
        } else {
            // 非膨胀section，使用uniform天空光
            aboveSkyLight = aboveSection->getLOD().getUniformSkyLight();
        }
    }
    // 如果section不存在，保持默认值15（上方是天空）
    
    if (aboveSkyLight != 15) {
        return;  // 上方没有满天空光，不传播
    }
    
    // 从 startY 向下传播
    for (int y = startY - 1; y >= MIN_LIGHT_Y; --y) {
        int sx = worldX >> 4;
        int sy = y >> 4;
        int sz = worldZ >> 4;
        
        Section* section = world->getSection(sx, sy, sz);
        if (!section) {
            // Section 不存在，跳过整个 Section
            y = (sy << 4);  // 循环会再减1
            continue;
        }
        
        // 检查方块不透明度
        uint16_t blockId = 0;  // 默认空气
        SectionData* data = section->getSectionData(pool);
        if (data) {
            int localX = worldX & 15;
            int localY = y & 15;
            int localZ = worldZ & 15;
            int index = (localY << 8) | (localZ << 4) | localX;
            blockId = data->blocks[index];
            
            uint8_t opacity = getBlockOpacity(blockId);
            if (opacity > 0) {
                // 遇到不透明方块，停止传播
                return;
            }
            
            // 设置天空光=15
            setNibble(data->sky_light, index, 15);
        } else if (section->getState() != SectionState::INFLATED) {
            // 非膨胀section
            uint16_t dominantBlock = section->getLOD().dominant_block_id;
            if (getBlockOpacity(dominantBlock) > 0) {
                // 主导方块不透明，停止
                return;
            }
            // 整个section透明，设置uniform天空光
            section->getLODMutable().setUniformSkyLight(15);
            // 跳到section底部
            y = (sy << 4);
            continue;
        }
        
        // 将位置加入队列以便向水平方向传播
        int64_t packedPos;
        World::packBlockPos(worldX, y, worldZ, packedPos);
        
        size_t shardIndex = getQueueShardIndex(worldX, worldZ);
        std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
        // 向水平和下方传播（排除上方）
        uint8_t directions = DIR_NEG_X | DIR_POS_X | DIR_NEG_Z | DIR_POS_Z | DIR_NEG_Y;
        queueShards_[shardIndex].skyIncrease.push(
            LightNode(packedPos, 15, directions));
    }
}

void LightEngine::fillSkyLightColumn(World* world, int worldX, int worldZ, int fromY, int toY) {
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    int currentY = fromY;
    
    while (currentY >= toY) {
        int sx = worldX >> 4;
        int sy = currentY >> 4;
        int sz = worldZ >> 4;
        
        Section* section = world->getSection(sx, sy, sz);
        if (!section) {
            // Section 不存在，跳过整个 Section 高度（16 方块）
            currentY = (sy << 4) - 1;
            continue;
        }
        
        int sectionBottomY = sy << 4;  // Section 底部 Y
        
        // 🚀 LOD 低精度处理：根据主导方块判断光照传播
        if (section->getState() != SectionState::INFLATED) {
            // LOD_ONLY / UNIFORM / EMPTY 状态：使用主导方块进行低精度判断
            uint16_t dominantBlock = section->getLOD().dominant_block_id;
            uint8_t opacity = getBlockOpacity(dominantBlock);
            
            if (opacity == 0) {
                // 主导方块透明（空气/玻璃等）→ 需要检查是否还在有效填充范围内
                int sectionTopY = sectionBottomY + 15;  // Section 顶部 Y
                
                if (sectionTopY >= toY) {
                    // Section 部分或全部在有效范围内 → 设置天空光=15
                    section->getLODMutable().setUniformSkyLight(15);
                } else {
                    // Section 完全在高度图以下 → 不应该有天空光
                    // 保持默认值 0，不设置
                }
                
                // 跳过整个 Section（16 方块高度）
                currentY = sectionBottomY - 1;
                continue;
            } else {
                // 主导方块不透明 → 光照停止传播
                // 不设置 uniform_light（保持默认 0）
                return;  // 停止向下填充
            }
        }
        
        // INFLATED 状态：需要逐方块精确处理
        int localX = worldX & 15;
        int localZ = worldZ & 15;
        
        SectionData* data = section->getSectionData(pool);
        if (!data) {
            // 理论上不应该发生（INFLATED 必须有数据）
            currentY = sectionBottomY - 1;
            continue;
        }
        
        // 从 currentY 向下填充到 Section 底部或 toY
        for (int y = currentY; y >= std::max(sectionBottomY, toY); --y) {
            int localY = y & 15;
            int index = (localY << 8) | (localZ << 4) | localX;
            
            // 检查方块不透明度
            uint16_t blockId = data->blocks[index];
            if (getBlockOpacity(blockId) > 0) {
                return;  // 遇到不透明方块，停止填充
            }
            
            // 设置天空光为 15
            setNibble(data->sky_light, index, 15);
        }
        
        // 移动到下一个 Section
        currentY = sectionBottomY - 1;
    }
}

// ============================================================================
// 边界检查 - checkChunkEdges
// ============================================================================

void LightEngine::checkChunkEdges(World* world, int chunkX, int chunkZ) {
    // 获取区块列
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    // Minecraft Section Y 范围: -4 到 19 (1.18+)
    static constexpr int MIN_SECTION_Y = -4;
    static constexpr int MAX_SECTION_Y = 19;
    checkChunkEdges(world, chunkX, chunkZ, MIN_SECTION_Y, MAX_SECTION_Y);
}

void LightEngine::checkChunkEdges(World* world, int chunkX, int chunkZ, int fromSection, int toSection) {
    // 4个水平方向: -X, +X, -Z, +Z
    static const int neighbourOffX[] = {-1, 1, 0, 0};
    static const int neighbourOffZ[] = {0, 0, -1, 1};
    
    // 边界坐标范围 (16个方块的边界线)
    // -X方向: x=0, z=0-15
    // +X方向: x=15, z=0-15
    // -Z方向: x=0-15, z=0
    // +Z方向: x=0-15, z=15
    
    for (int dir = 0; dir < 4; ++dir) {
        int nChunkX = chunkX + neighbourOffX[dir];
        int nChunkZ = chunkZ + neighbourOffZ[dir];
        
        // 检查邻居区块是否存在
        ChunkColumn* neighbourColumn = world->getColumn(nChunkX, nChunkZ);
        if (!neighbourColumn) continue;
        
        // 确定边界线位置
        int startX, endX, startZ, endZ;
        int incX = 1, incZ = 1;
        
        if (neighbourOffX[dir] != 0) {
            // X方向边界
            startX = (neighbourOffX[dir] < 0) ? 0 : 15;
            endX = startX;
            startZ = 0;
            endZ = 15;
        } else {
            // Z方向边界
            startX = 0;
            endX = 15;
            startZ = (neighbourOffZ[dir] < 0) ? 0 : 15;
            endZ = startZ;
        }
        
        // 遍历每个 Section
        for (int sy = fromSection; sy <= toSection; ++sy) {
            Section* section = world->getSection(chunkX, sy, chunkZ);
            Section* neighbourSection = world->getSection(nChunkX, sy, nChunkZ);
            
            if (!section || !neighbourSection) continue;
            
            // if (!currNibble.isInitialisedUpdating() && !neighbourNibble.isInitialisedUpdating())
            bool currInitialized = section->isLightInitialized();
            bool neighbourInitialized = neighbourSection->isLightInitialized();
            
            if (!currInitialized && !neighbourInitialized) {
                // 两边都没有光照数据，无需检查
                continue;
            }
            
            // 跳过两个都是空的 Section
            if (section->isEmpty() && neighbourSection->isEmpty()) continue;
            
            // 检查边界上每个方块
            for (int localX = startX; localX <= endX; localX += incX) {
                for (int localZ = startZ; localZ <= endZ; localZ += incZ) {
                    for (int localY = 0; localY < 16; ++localY) {
                        int worldX = (chunkX << 4) + localX;
                        int worldY = (sy << 4) + localY;
                        int worldZ = (chunkZ << 4) + localZ;
                        
                        // 邻居坐标
                        int nWorldX = worldX + neighbourOffX[dir];
                        int nWorldZ = worldZ + neighbourOffZ[dir];
                        
                        // 直接传递Section指针,避免二次查找
                        auto& pool = world->getContext().getSectionDataPool();
                        checkEdgeBlock(pool, section, neighbourSection,
                                      worldX, worldY, worldZ, 
                                      nWorldX, worldY, nWorldZ, dir);
                    }
                }
            }
        }
    }
}

void LightEngine::checkEdgeBlock(SectionDataPool& pool, Section* section1, Section* section2,
                                  int x1, int y1, int z1, 
                                  int x2, int y2, int z2, int direction) {
    if (!section1 || !section2) return;
    
    // 计算局部坐标
    int localX1 = x1 & 15, localY1 = y1 & 15, localZ1 = z1 & 15;
    int localX2 = x2 & 15, localY2 = y2 & 15, localZ2 = z2 & 15;
    
    // 获取方块 ID (共享)
    uint16_t blockId1 = section1->getBlock(pool, localX1, localY1, localZ1);
    uint16_t blockId2 = section2->getBlock(pool, localX2, localY2, localZ2);
    
    // 面遮挡方向索引映射
    static const int dirToFace[] = {4, 5, 2, 3};  // -X, +X, -Z, +Z
    int faceDir = dirToFace[direction];
    
    // 获取当前光照等级 (同时获取BlockLight和SkyLight)
    uint8_t blockLight1 = 0, blockLight2 = 0;
    uint8_t skyLight1 = 0, skyLight2 = 0;
    
    // Section 1 的光照
    if (SectionData* data1 = section1->getSectionData(pool)) {
        int index1 = (localY1 << 8) | (localZ1 << 4) | localX1;
        blockLight1 = getNibble(data1->block_light, index1);
        skyLight1 = getNibble(data1->sky_light, index1);
    } else {
        // 非膨胀section：使用uniform光照
        blockLight1 = section1->getLOD().getUniformBlockLight();
        skyLight1 = section1->getLOD().getUniformSkyLight();
    }
    
    // Section 2 的光照
    if (SectionData* data2 = section2->getSectionData(pool)) {
        int index2 = (localY2 << 8) | (localZ2 << 4) | localX2;
        blockLight2 = getNibble(data2->block_light, index2);
        skyLight2 = getNibble(data2->sky_light, index2);
    } else {
        // 非膨胀section：使用uniform光照
        blockLight2 = section2->getLOD().getUniformBlockLight();
        skyLight2 = section2->getLOD().getUniformSkyLight();
    }
    
    // 一次性检查BlockLight和SkyLight,共享blockId和faceDir
    checkEdgeLightConsistency(nullptr, x1, y1, z1, x2, y2, z2, 
                               blockId1, blockId2, 
                               blockLight1, blockLight2,
                               skyLight1, skyLight2,
                               faceDir);
}

void LightEngine::checkEdgeLightConsistency(World* /*world*/, 
                                             int x1, int y1, int z1,
                                             int x2, int y2, int z2,
                                             uint16_t blockId1, uint16_t blockId2,
                                             uint8_t blockLight1, uint8_t blockLight2,
                                             uint8_t skyLight1, uint8_t skyLight2,
                                             int faceDir) {
    // 检查光照是否可以在两个方块之间传播
    if (!canLightPassDirection(blockId1, blockId2, faceDir)) return;
    
    // 共享的方块属性 (只计算一次)
    int opacity1 = getBlockOpacity(blockId1);
    int opacity2 = getBlockOpacity(blockId2);
    
    // 预计算坐标和分片索引 (复用)
    // 注意：packBlockPos 是静态方法，不需要 World 实例
    int64_t pos1, pos2;
    World::packBlockPos(x1, y1, z1, pos1);
    World::packBlockPos(x2, y2, z2, pos2);
    
    size_t shard1 = getQueueShardIndex(x1, z1);
    size_t shard2 = getQueueShardIndex(x2, z2);
    
    // ========== 方块光检查 ==========
    {
        int attenuation = std::max(1, opacity2);
        int expectedFromBlock1 = blockLight1 - attenuation;
        
        attenuation = std::max(1, opacity1);
        int expectedFromBlock2 = blockLight2 - attenuation;
        
        if (blockLight1 < expectedFromBlock2 && expectedFromBlock2 > 0) {
            std::lock_guard<std::mutex> lock(queueShards_[shard1].mutex);
            queueShards_[shard1].blockIncrease.push(LightNode(pos1, static_cast<uint8_t>(expectedFromBlock2)));
        }
        
        if (blockLight2 < expectedFromBlock1 && expectedFromBlock1 > 0) {
            std::lock_guard<std::mutex> lock(queueShards_[shard2].mutex);
            queueShards_[shard2].blockIncrease.push(LightNode(pos2, static_cast<uint8_t>(expectedFromBlock1)));
        }
    }
    
    // ========== 天空光检查 ==========
    {
        int attenuation = std::max(1, opacity2);
        int expectedFromBlock1 = skyLight1 - attenuation;
        
        attenuation = std::max(1, opacity1);
        int expectedFromBlock2 = skyLight2 - attenuation;
        
        if (skyLight1 < expectedFromBlock2 && expectedFromBlock2 > 0) {
            std::lock_guard<std::mutex> lock(queueShards_[shard1].mutex);
            queueShards_[shard1].skyIncrease.push(LightNode(pos1, static_cast<uint8_t>(expectedFromBlock2)));
        }
        
        if (skyLight2 < expectedFromBlock1 && expectedFromBlock1 > 0) {
            std::lock_guard<std::mutex> lock(queueShards_[shard2].mutex);
            queueShards_[shard2].skyIncrease.push(LightNode(pos2, static_cast<uint8_t>(expectedFromBlock1)));
        }
    }
}

// ============================================================================
// 从邻居区块边界拉取光照 (ScalableLux: propagateNeighbourLevels)
// ============================================================================

void LightEngine::propagateNeighbourLevels(World* world, int chunkX, int chunkZ, int fromSection, int toSection) {
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // 4个水平方向: -X, +X, -Z, +Z
    // 对应的传播方向: +X, -X, +Z, -Z (向当前区块传播)
    static const int neighbourOffX[] = {-1, 1, 0, 0};
    static const int neighbourOffZ[] = {0, 0, -1, 1};
    // 反方向标志 (从邻居向当前区块传播)
    static const uint8_t propagateDir[] = {
        1 << 5,  // -X邻居 -> 向+X传播
        1 << 4,  // +X邻居 -> 向-X传播
        1 << 3,  // -Z邻居 -> 向+Z传播
        1 << 2   // +Z邻居 -> 向-Z传播
    };
    
    for (int sy = toSection; sy >= fromSection; --sy) {
        // 当前区块的 Section
        Section* currSection = world->getSection(chunkX, sy, chunkZ);
        if (!currSection) continue;
        
        // 遍历4个水平方向
        for (int dir = 0; dir < 4; ++dir) {
            int nChunkX = chunkX + neighbourOffX[dir];
            int nChunkZ = chunkZ + neighbourOffZ[dir];
            
            // 获取邻居 Section
            Section* neighbourSection = world->getSection(nChunkX, sy, nChunkZ);
            if (!neighbourSection) continue;
            
            // 关键检查: 邻居的光照是否已初始化?
            if (!neighbourSection->isLightInitialized()) {
                // 邻居还没有光照数据，不能从它拉取
                continue;
            }
            
            // 获取邻居的光照数据
            SectionData* neighbourData = neighbourSection->getSectionData(pool);
            
            // 确定邻居边界线位置 (邻居内部的坐标)
            // -X邻居: 它的 x=15 边界
            // +X邻居: 它的 x=0 边界
            // -Z邻居: 它的 z=15 边界
            // +Z邻居: 它的 z=0 边界
            int startX, endX, startZ, endZ;
            int incX = 1, incZ = 1;
            
            if (neighbourOffX[dir] != 0) {
                // X方向邻居
                startX = (neighbourOffX[dir] < 0) ? 15 : 0;  // 邻居边界
                endX = startX;
                startZ = 0;
                endZ = 15;
            } else {
                // Z方向邻居
                startX = 0;
                endX = 15;
                startZ = (neighbourOffZ[dir] < 0) ? 15 : 0;  // 邻居边界
                endZ = startZ;
            }
            
            // 如果邻居没有膨胀，使用uniform光照值
            uint8_t uniformBlockLight = 0;
            uint8_t uniformSkyLight = 0;
            if (!neighbourData) {
                uniformBlockLight = neighbourSection->getLOD().getUniformBlockLight();
                uniformSkyLight = neighbourSection->getLOD().getUniformSkyLight();
                // 如果两个uniform值都 <= 1，没有什么可传播的
                if (uniformBlockLight <= 1 && uniformSkyLight <= 1) {
                    continue;
                }
            }
            
            // 遍历邻居边界上每个方块
            for (int localX = startX; localX <= endX; localX += incX) {
                for (int localZ = startZ; localZ <= endZ; localZ += incZ) {
                    for (int localY = 0; localY < 16; ++localY) {
                        int index = (localY << 8) | (localZ << 4) | localX;
                        
                        // 读取邻居边界的方块光和天空光
                        uint8_t blockLight, skyLight;
                        if (neighbourData) {
                            blockLight = getNibble(neighbourData->block_light, index);
                            skyLight = getNibble(neighbourData->sky_light, index);
                        } else {
                            // 使用uniform值
                            blockLight = uniformBlockLight;
                            skyLight = uniformSkyLight;
                        }
                        
                        // 邻居世界坐标
                        int nWorldX = (nChunkX << 4) + localX;
                        int nWorldY = (sy << 4) + localY;
                        int nWorldZ = (nChunkZ << 4) + localZ;
                        
                        // 打包邻居坐标
                        int64_t packedPos;
                        World::packBlockPos(nWorldX, nWorldY, nWorldZ, packedPos);
                        
                        size_t shardIndex = getQueueShardIndex(nWorldX, nWorldZ);
                        
                        // 方块光: 如果 > 1，加入增加队列
                        if (blockLight > 1) {
                            std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                            // 使用单向传播方向 (只向当前区块传播)
                            queueShards_[shardIndex].blockIncrease.push(
                                LightNode(packedPos, blockLight, propagateDir[dir], FLAG_HAS_SIDED_TRANSPARENT));
                        }
                        
                        // 天空光: 如果 > 1，加入增加队列
                        if (skyLight > 1) {
                            std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                            queueShards_[shardIndex].skyIncrease.push(
                                LightNode(packedPos, skyLight, propagateDir[dir], FLAG_HAS_SIDED_TRANSPARENT));
                        }
                    }
                }
            }
        }
    }
}

// ============================================================================
// 区块光照完整初始化 (装饰后调用)
// ============================================================================

void LightEngine::initializeChunkLight(World* world, int chunkX, int chunkZ) {
    // 阶段1: 扫描所有光源方块 (熔岩、火把等) 并加入 BFS 队列
    initializeChunkLightSources(world, chunkX, chunkZ);
    
    // 阶段2: 初始化天空光 (使用高度图 + bitmask 优化)
    initializeSkyLight(world, chunkX, chunkZ);
}

void LightEngine::propagateChunkLight(World* world, int chunkX, int chunkZ) {
    // 阶段1: 运行所有待处理的光照 BFS 传播
    runLightUpdates(world, INT32_MAX);
    
    // 阶段2: 检查区块边界与邻居的光照一致性
    // 这会将洞穴入口等需要跨区块传播的光照加入队列
    checkChunkEdges(world, chunkX, chunkZ);
    
    // 阶段3: 再次传播处理边界差异 (洞穴入口光照传入)
    runLightUpdates(world, INT32_MAX);
}

// ============================================================================
// 完整的区块光照初始化 (ScalableLux方式)
// ============================================================================

void LightEngine::lightChunk(World* world, int chunkX, int chunkZ) {
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // Minecraft Section Y 范围
    static constexpr int MIN_SECTION_Y = -4;  // Minecraft 1.18+
    static constexpr int MAX_SECTION_Y = 19;
    
    // ========================================================================
    // 阶段1: 清零该区块所有 Section 的光照数据并标记为已初始化
    // ========================================================================
    for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section) continue;

        // 清除光照初始化标记 (准备重新初始化)
        section->clearFlag(Section::FLAG_LIGHT_INITIALIZED);

        SectionData* data = section->getSectionData(pool);
        if (data) {
            // 清零方块光
            std::memset(data->block_light, 0, SECTION_BLOCK_LIGHT_SIZE);
            // 天空光初始化为0，稍后由 initializeSkyLight 设置正确值
            std::memset(data->sky_light, 0, SECTION_SKY_LIGHT_SIZE);
        }

        // 清除 LOD 的 uniform 光照值
        section->getLODMutable().setUniformBlockLight(0);
        section->getLODMutable().setUniformSkyLight(0);

        // 标记此 Section 的光照已初始化
        section->setFlag(Section::FLAG_LIGHT_INITIALIZED);
    }

    // ========================================================================
    // 阶段2: 扫描所有光源方块并加入 BFS 队列
    // ========================================================================
    initializeChunkLightSources(world, chunkX, chunkZ);

    // ========================================================================
    // 阶段3: 初始化天空光 (使用高度图 + bitmask 优化)
    // ========================================================================
    initializeSkyLight(world, chunkX, chunkZ);

    // ========================================================================
    // 阶段4: 从已有光照的邻居拉取光照到边界 (ScalableLux: propagateNeighbourLevels)
    // ========================================================================
    propagateNeighbourLevels(world, chunkX, chunkZ, MIN_SECTION_Y, MAX_SECTION_Y);

    // ========================================================================
    // 阶段5: 传播光照 (BFS)
    // ========================================================================
    runLightUpdates(world, INT32_MAX);

    // ========================================================================
    // 阶段6: 检查边界一致性并再次传播
    // ========================================================================
    // 注意: checkChunkEdges 现在会跳过未初始化光照的邻居
    checkChunkEdges(world, chunkX, chunkZ);
    runLightUpdates(world, INT32_MAX);
}

// ============================================================================
// 扫描区块内所有光源方块 (熔岩、火把等)
// ============================================================================

void LightEngine::initializeChunkLightSources(World* world, int chunkX, int chunkZ) {
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    // 获取 SectionData 池
    auto& pool = world->getContext().getSectionDataPool();
    
    // Minecraft Section Y 范围
    static constexpr int MIN_SECTION_Y = -4;  // Minecraft 1.18+
    static constexpr int MAX_SECTION_Y = 19;
    
    int worldXBase = chunkX << 4;
    int worldZBase = chunkZ << 4;
    
    for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section) continue;
        
        // 使用 bitmask 快速跳过空 Section
        if (section->isEmpty()) continue;
        
        int worldYBase = sy << 4;
        
        // 检查 Section 状态
        if (section->getState() != SectionState::INFLATED) {
            // UNIFORM/LOD_ONLY: 检查主导方块是否发光
            uint16_t dominantBlock = section->getLOD().dominant_block_id;
            uint8_t emission = getBlockEmission(dominantBlock);
            if (emission > 0) {
                // 整个 Section 统一发光 - 设置 uniform light
                section->getLODMutable().setUniformBlockLight(emission);
                
                // 将边界方块加入队列以传播到相邻 Section
                // 这里使用简化逻辑：只在需要时膨胀
                // 如果确实需要传播，checkChunkEdges 会处理
            }
            continue;
        }
        
        // INFLATED: 逐方块扫描发光源
        SectionData* data = section->getSectionData(pool);
        if (!data) continue;
        
        for (int localY = 0; localY < 16; ++localY) {
            for (int localZ = 0; localZ < 16; ++localZ) {
                for (int localX = 0; localX < 16; ++localX) {
                    int index = (localY << 8) | (localZ << 4) | localX;
                    uint16_t blockId = data->blocks[index];
                    uint8_t emission = getBlockEmission(blockId);
                    
                    if (emission > 0) {
                        // 设置光源本身的光照值
                        setNibble(data->block_light, index, emission);
                        
                        // 计算世界坐标
                        int worldX = worldXBase + localX;
                        int worldY = worldYBase + localY;
                        int worldZ = worldZBase + localZ;
                        
                        // 打包坐标并加入 BFS 增加队列
                        int64_t packedPos;
                        World::packBlockPos(worldX, worldY, worldZ, packedPos);
                        
                        uint8_t flags = 0;
                        if (BlockStateRegistry::instance().isConditionallyOpaque(blockId)) {
                            flags |= FLAG_HAS_SIDED_TRANSPARENT;
                        }
                        
                        size_t shardIndex = getQueueShardIndex(worldX, worldZ);
                        std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                        queueShards_[shardIndex].blockIncrease.push(
                            LightNode(packedPos, emission, ALL_DIRECTIONS, flags));
                    }
                }
            }
        }
    }
}

// ============================================================================
// 批量并行光照初始化 (9色棋盘格分批)
// ============================================================================

void LightEngine::lightChunkBatch(World* world, const ChunkCoord* chunks, int count,
                                   scheduler::ServiceScheduler* scheduler) {
    if (count <= 0) return;
    
    // 9色棋盘格分组: color = ((cx%3+3)%3)*3 + ((cz%3+3)%3)
    // 同色区块间隔 >= 3，BFS 写区域(chunk±1)不重叠
    std::array<std::vector<ChunkCoord>, 9> batches;
    for (int i = 0; i < count; ++i) {
        int cx = ((chunks[i].x % 3) + 3) % 3;
        int cz = ((chunks[i].z % 3) + 3) % 3;
        batches[cx * 3 + cz].push_back(chunks[i]);
    }
    
    // 9轮顺序执行，每轮内通过 ServiceScheduler 并行
    for (auto& batch : batches) {
        if (batch.empty()) continue;
        
        if (scheduler && batch.size() > 1) {
            auto handle = scheduler->submitParallel(
                [this, world, &batch](int idx) {
                    lightChunkIsolated(world, batch[idx].x, batch[idx].z);
                },
                static_cast<int>(batch.size()),
                scheduler::JobPriority::HIGH);
            handle.wait();
        } else {
            for (auto& c : batch) {
                lightChunkIsolated(world, c.x, c.z);
            }
        }
    }
}

// ============================================================================
// 独立区块光照初始化（使用本地队列，线程安全）
// ============================================================================

void LightEngine::lightChunkIsolated(World* world, int chunkX, int chunkZ) {
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    auto& pool = world->getContext().getSectionDataPool();
    static constexpr int MIN_SECTION_Y = -4;
    static constexpr int MAX_SECTION_Y = 19;
    
    // 阶段1: 清零光照数据
    for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section) continue;
        section->clearFlag(Section::FLAG_LIGHT_INITIALIZED);
        SectionData* data = section->getSectionData(pool);
        if (data) {
            std::memset(data->block_light, 0, SECTION_BLOCK_LIGHT_SIZE);
            std::memset(data->sky_light, 0, SECTION_SKY_LIGHT_SIZE);
        }
        section->getLODMutable().setUniformBlockLight(0);
        section->getLODMutable().setUniformSkyLight(0);
        section->setFlag(Section::FLAG_LIGHT_INITIALIZED);
    }
    
    // 本地队列（栈上分配，无锁）
    LocalLightQueues queues;
    
    // 阶段2-4: 初始化光源 + 天空光 + 邻居拉取
    initializeChunkLightSourcesLocal(world, chunkX, chunkZ, queues);
    initializeSkyLightLocal(world, chunkX, chunkZ, queues);
    propagateNeighbourLevelsLocal(world, chunkX, chunkZ, MIN_SECTION_Y, MAX_SECTION_Y, queues);
    
    // 阶段5: BFS 传播
    runLightUpdatesLocal(world, queues);
    
    // 阶段6-7: 边界检查 + 再次传播
    checkChunkEdgesLocal(world, chunkX, chunkZ, MIN_SECTION_Y, MAX_SECTION_Y, queues);
    runLightUpdatesLocal(world, queues);
    
    // 阶段8: 批量标记脏 Section
    if (!queues.dirtySections.empty()) {
        std::sort(queues.dirtySections.begin(), queues.dirtySections.end());
        queues.dirtySections.erase(
            std::unique(queues.dirtySections.begin(), queues.dirtySections.end()),
            queues.dirtySections.end());
        world->getContext().getDirtyTracker().markDirtyBulk(
            DirtyType::LIGHT_AFFECTED,
            queues.dirtySections.data(),
            static_cast<int>(queues.dirtySections.size()));
    }
}

// ============================================================================
// 本地队列 BFS 处理（减少优先）
// ============================================================================

int LightEngine::runLightUpdatesLocal(World* world, LocalLightQueues& q) {
    int total = 0;
    bool hasWork = true;
    while (hasWork) {
        hasWork = false;
        // 方块光减少（必须先于增加）
        if (!q.blockDecrease.empty()) {
            total += propagateLightLocal<false, true>(world, q.blockDecrease, &q.blockIncrease, q.dirtySections);
            q.blockDecrease.clear();
            hasWork = true;
        }
        // 方块光增加
        if (!q.blockIncrease.empty()) {
            total += propagateLightLocal<false, false>(world, q.blockIncrease, nullptr, q.dirtySections);
            q.blockIncrease.clear();
        }
        // 天空光减少
        if (!q.skyDecrease.empty()) {
            total += propagateLightLocal<true, true>(world, q.skyDecrease, &q.skyIncrease, q.dirtySections);
            q.skyDecrease.clear();
            hasWork = true;
        }
        // 天空光增加
        if (!q.skyIncrease.empty()) {
            total += propagateLightLocal<true, false>(world, q.skyIncrease, nullptr, q.dirtySections);
            q.skyIncrease.clear();
        }
    }
    return total;
}

// ============================================================================
// 扫描光源到本地队列
// ============================================================================

void LightEngine::initializeChunkLightSourcesLocal(World* world, int chunkX, int chunkZ,
                                                     LocalLightQueues& queues) {
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    auto& pool = world->getContext().getSectionDataPool();
    static constexpr int MIN_SECTION_Y = -4;
    static constexpr int MAX_SECTION_Y = 19;
    int worldXBase = chunkX << 4;
    int worldZBase = chunkZ << 4;
    
    for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section || section->isEmpty()) continue;
        
        int worldYBase = sy << 4;
        
        if (section->getState() != SectionState::INFLATED) {
            uint16_t dominantBlock = section->getLOD().dominant_block_id;
            uint8_t emission = getBlockEmission(dominantBlock);
            if (emission > 0) {
                section->getLODMutable().setUniformBlockLight(emission);
            }
            continue;
        }
        
        SectionData* data = section->getSectionData(pool);
        if (!data) continue;
        
        for (int localY = 0; localY < 16; ++localY) {
            for (int localZ = 0; localZ < 16; ++localZ) {
                for (int localX = 0; localX < 16; ++localX) {
                    int index = (localY << 8) | (localZ << 4) | localX;
                    uint16_t blockId = data->blocks[index];
                    uint8_t emission = getBlockEmission(blockId);
                    if (emission > 0) {
                        setNibble(data->block_light, index, emission);
                        int worldX = worldXBase + localX;
                        int worldY = worldYBase + localY;
                        int worldZ = worldZBase + localZ;
                        int64_t packedPos;
                        World::packBlockPos(worldX, worldY, worldZ, packedPos);
                        uint8_t flags = 0;
                        if (BlockStateRegistry::instance().isConditionallyOpaque(blockId))
                            flags |= FLAG_HAS_SIDED_TRANSPARENT;
                        queues.blockIncrease.emplace_back(packedPos, emission, ALL_DIRECTIONS, flags);
                    }
                }
            }
        }
    }
}

// ============================================================================
// 初始化天空光到本地队列
// ============================================================================

void LightEngine::initializeSkyLightLocal(World* world, int chunkX, int chunkZ,
                                            LocalLightQueues& queues) {
    constexpr int MIN_SECTION_Y = -4;
    constexpr int MAX_SECTION_Y = 19;
    constexpr int MAX_WORLD_Y = 319;
    constexpr int MIN_WORLD_Y = -64;
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    auto& pool = world->getContext().getSectionDataPool();
    int worldXBase = chunkX << 4;
    int worldZBase = chunkZ << 4;
    const int16_t* heightmap = column->getHeightmapArray(HeightmapType::WORLD_SURFACE);
    
    // 找最小高度图值
    int16_t minSurfaceY = MAX_WORLD_Y;
    for (int idx = 0; idx < 256; ++idx) {
        if (heightmap[idx] < minSurfaceY) minSurfaceY = heightmap[idx];
    }
    
    // 按 Section 处理
    for (int sy = MAX_SECTION_Y; sy >= MIN_SECTION_Y; --sy) {
        int sectionTopY = (sy << 4) + 15;
        int sectionBottomY = sy << 4;
        Section* section = world->getSection(chunkX, sy, chunkZ);
        if (!section) continue;
        SectionData* data = section->getSectionData(pool);
        
        if (sectionBottomY >= minSurfaceY) {
            // 整个 Section 在高度图以上
            if (data) {
                std::memset(data->sky_light, 0xFF, SECTION_SKY_LIGHT_SIZE);
            } else {
                section->getLODMutable().setUniformSkyLight(15);
            }
        } else if (sectionTopY >= minSurfaceY) {
            // 部分在高度图以上 — SIMD 层级优化
            if (!data) {
                section->inflate(pool);
                data = section->getSectionData(pool);
            }
            if (data) {
                // 找最大高度图值（用于全层 memset 快速路径）
                int16_t maxSY = -64;
                for (int i = 0; i < 256; ++i)
                    if (heightmap[i] > maxSY) maxSY = heightmap[i];
                
                // SSSE3 常量
                static const __m128i EVEN_SH = _mm_setr_epi8(0,2,4,6,8,10,12,14,-1,-1,-1,-1,-1,-1,-1,-1);
                static const __m128i ODD_SH  = _mm_setr_epi8(1,3,5,7,9,11,13,15,-1,-1,-1,-1,-1,-1,-1,-1);
                static const __m128i NIB_LO  = _mm_set1_epi8(0x0F);
                static const __m128i NIB_HI  = _mm_set1_epi8(static_cast<char>(0xF0));
                static const __m128i ALL1    = _mm_set1_epi8(-1);
                
                for (int y = sectionTopY; y >= sectionBottomY; --y) {
                    int localY = y & 15;
                    uint8_t* layerBase = &data->sky_light[localY * 128];
                    
                    if (y >= maxSY) {
                        // 所有 256 块在地表以上 → 128B memset
                        std::memset(layerBase, 0xFF, 128);
                    } else if (y < minSurfaceY) {
                        break; // 以下全部低于地表，已被阶段1清零
                    } else {
                        // 混合层: SSSE3 逐 Z-row 处理 (16 iter × 8 bytes = 128B)
                        __m128i yVec = _mm_set1_epi16(static_cast<int16_t>(y));
                        for (int lz = 0; lz < 16; ++lz) {
                            const int16_t* hRow = &heightmap[lz << 4];
                            __m128i h07 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(hRow));
                            __m128i h8F = _mm_loadu_si128(reinterpret_cast<const __m128i*>(hRow + 8));
                            // y >= heightmap ≡ NOT(heightmap > y)
                            __m128i m07 = _mm_andnot_si128(_mm_cmpgt_epi16(h07, yVec), ALL1);
                            __m128i m8F = _mm_andnot_si128(_mm_cmpgt_epi16(h8F, yVec), ALL1);
                            __m128i packed = _mm_packs_epi16(m07, m8F); // 16 bytes mask
                            // 分离偶数/奇数 lx → 低/高 nibble
                            __m128i evens = _mm_shuffle_epi8(packed, EVEN_SH);
                            __m128i odds  = _mm_shuffle_epi8(packed, ODD_SH);
                            __m128i result = _mm_or_si128(
                                _mm_and_si128(evens, NIB_LO),
                                _mm_and_si128(odds,  NIB_HI));
                            _mm_storel_epi64(reinterpret_cast<__m128i*>(&layerBase[lz * 8]), result);
                        }
                    }
                }
            }
        }
    }
    
    // 将 surfaceY 位置加入本地传播队列
    for (int localZ = 0; localZ < 16; ++localZ) {
        for (int localX = 0; localX < 16; ++localX) {
            int surfaceY = heightmap[(localZ << 4) | localX];
            if (surfaceY > MIN_WORLD_Y) {
                int64_t packedPos;
                World::packBlockPos(worldXBase + localX, surfaceY, worldZBase + localZ, packedPos);
                uint8_t dirs = DIR_NEG_X | DIR_POS_X | DIR_NEG_Z | DIR_POS_Z | DIR_NEG_Y;
                queues.skyIncrease.emplace_back(packedPos, static_cast<uint8_t>(15), dirs);
            }
        }
    }
}

// ============================================================================
// 从邻居拉取光照到本地队列
// ============================================================================

void LightEngine::propagateNeighbourLevelsLocal(World* world, int chunkX, int chunkZ,
                                                  int fromSection, int toSection,
                                                  LocalLightQueues& queues) {
    auto& pool = world->getContext().getSectionDataPool();
    
    static const int neighbourOffX[] = {-1, 1, 0, 0};
    static const int neighbourOffZ[] = {0, 0, -1, 1};
    static const uint8_t propagateDir[] = {
        DIR_POS_X,   // -X邻居 -> 向+X传播
        DIR_NEG_X,   // +X邻居 -> 向-X传播
        DIR_POS_Z,   // -Z邻居 -> 向+Z传播
        DIR_NEG_Z    // +Z邻居 -> 向-Z传播
    };
    
    for (int sy = toSection; sy >= fromSection; --sy) {
        Section* currSection = world->getSection(chunkX, sy, chunkZ);
        if (!currSection) continue;
        
        for (int dir = 0; dir < 4; ++dir) {
            int nChunkX = chunkX + neighbourOffX[dir];
            int nChunkZ = chunkZ + neighbourOffZ[dir];
            
            Section* nbSection = world->getSection(nChunkX, sy, nChunkZ);
            if (!nbSection || !nbSection->isLightInitialized()) continue;
            
            SectionData* nbData = nbSection->getSectionData(pool);
            
            int startX, endX, startZ, endZ;
            if (neighbourOffX[dir] != 0) {
                startX = endX = (neighbourOffX[dir] < 0) ? 15 : 0;
                startZ = 0; endZ = 15;
            } else {
                startX = 0; endX = 15;
                startZ = endZ = (neighbourOffZ[dir] < 0) ? 15 : 0;
            }
            
            uint8_t uBlockLight = 0, uSkyLight = 0;
            if (!nbData) {
                uBlockLight = nbSection->getLOD().getUniformBlockLight();
                uSkyLight = nbSection->getLOD().getUniformSkyLight();
                if (uBlockLight <= 1 && uSkyLight <= 1) continue;
            }
            
            for (int lx = startX; lx <= endX; ++lx) {
                for (int lz = startZ; lz <= endZ; ++lz) {
                    for (int ly = 0; ly < 16; ++ly) {
                        int index = (ly << 8) | (lz << 4) | lx;
                        uint8_t bLight, sLight;
                        if (nbData) {
                            bLight = getNibble(nbData->block_light, index);
                            sLight = getNibble(nbData->sky_light, index);
                        } else {
                            bLight = uBlockLight;
                            sLight = uSkyLight;
                        }
                        int nwx = (nChunkX << 4) + lx;
                        int nwy = (sy << 4) + ly;
                        int nwz = (nChunkZ << 4) + lz;
                        int64_t pp;
                        World::packBlockPos(nwx, nwy, nwz, pp);
                        if (bLight > 1)
                            queues.blockIncrease.emplace_back(pp, bLight, propagateDir[dir], FLAG_HAS_SIDED_TRANSPARENT);
                        if (sLight > 1)
                            queues.skyIncrease.emplace_back(pp, sLight, propagateDir[dir], FLAG_HAS_SIDED_TRANSPARENT);
                    }
                }
            }
        }
    }
}

// ============================================================================
// 检查边界一致性到本地队列
// ============================================================================

void LightEngine::checkChunkEdgesLocal(World* world, int chunkX, int chunkZ,
                                         int fromSection, int toSection,
                                         LocalLightQueues& queues) {
    static const int neighbourOffX[] = {-1, 1, 0, 0};
    static const int neighbourOffZ[] = {0, 0, -1, 1};
    static const int dirToFace[] = {4, 5, 2, 3};
    auto& pool = world->getContext().getSectionDataPool();
    
    for (int dir = 0; dir < 4; ++dir) {
        int nCX = chunkX + neighbourOffX[dir];
        int nCZ = chunkZ + neighbourOffZ[dir];
        if (!world->getColumn(nCX, nCZ)) continue;
        
        int startX, endX, startZ, endZ;
        if (neighbourOffX[dir] != 0) {
            startX = endX = (neighbourOffX[dir] < 0) ? 0 : 15;
            startZ = 0; endZ = 15;
        } else {
            startX = 0; endX = 15;
            startZ = endZ = (neighbourOffZ[dir] < 0) ? 0 : 15;
        }
        int faceDir = dirToFace[dir];
        
        for (int sy = fromSection; sy <= toSection; ++sy) {
            Section* sec = world->getSection(chunkX, sy, chunkZ);
            Section* nbSec = world->getSection(nCX, sy, nCZ);
            if (!sec || !nbSec) continue;
            if (!sec->isLightInitialized() && !nbSec->isLightInitialized()) continue;
            if (sec->isEmpty() && nbSec->isEmpty()) continue;
            
            for (int lx = startX; lx <= endX; ++lx) {
                for (int lz = startZ; lz <= endZ; ++lz) {
                    for (int ly = 0; ly < 16; ++ly) {
                        int wx = (chunkX << 4) + lx;
                        int wy = (sy << 4) + ly;
                        int wz = (chunkZ << 4) + lz;
                        int nwx = wx + neighbourOffX[dir];
                        int nwz = wz + neighbourOffZ[dir];
                        
                        int lx1 = wx & 15, ly1 = wy & 15, lz1 = wz & 15;
                        int lx2 = nwx & 15, ly2 = wy & 15, lz2 = nwz & 15;
                        
                        uint16_t bid1 = sec->getBlock(pool, lx1, ly1, lz1);
                        uint16_t bid2 = nbSec->getBlock(pool, lx2, ly2, lz2);
                        if (!canLightPassDirection(bid1, bid2, faceDir)) continue;
                        
                        int op1 = getBlockOpacity(bid1);
                        int op2 = getBlockOpacity(bid2);
                        
                        uint8_t bl1 = 0, bl2 = 0, sl1 = 0, sl2 = 0;
                        if (SectionData* d = sec->getSectionData(pool)) {
                            int idx = (ly1 << 8) | (lz1 << 4) | lx1;
                            bl1 = getNibble(d->block_light, idx);
                            sl1 = getNibble(d->sky_light, idx);
                        } else {
                            bl1 = sec->getLOD().getUniformBlockLight();
                            sl1 = sec->getLOD().getUniformSkyLight();
                        }
                        if (SectionData* d = nbSec->getSectionData(pool)) {
                            int idx = (ly2 << 8) | (lz2 << 4) | lx2;
                            bl2 = getNibble(d->block_light, idx);
                            sl2 = getNibble(d->sky_light, idx);
                        } else {
                            bl2 = nbSec->getLOD().getUniformBlockLight();
                            sl2 = nbSec->getLOD().getUniformSkyLight();
                        }
                        
                        int64_t pos1, pos2;
                        World::packBlockPos(wx, wy, wz, pos1);
                        World::packBlockPos(nwx, wy, nwz, pos2);
                        
                        // 方块光一致性
                        {
                            int ef1 = bl1 - std::max(1, op2);
                            int ef2 = bl2 - std::max(1, op1);
                            if (bl1 < ef2 && ef2 > 0)
                                queues.blockIncrease.emplace_back(pos1, static_cast<uint8_t>(ef2));
                            if (bl2 < ef1 && ef1 > 0)
                                queues.blockIncrease.emplace_back(pos2, static_cast<uint8_t>(ef1));
                        }
                        // 天空光一致性
                        {
                            int ef1 = sl1 - std::max(1, op2);
                            int ef2 = sl2 - std::max(1, op1);
                            if (sl1 < ef2 && ef2 > 0)
                                queues.skyIncrease.emplace_back(pos1, static_cast<uint8_t>(ef2));
                            if (sl2 < ef1 && ef1 > 0)
                                queues.skyIncrease.emplace_back(pos2, static_cast<uint8_t>(ef1));
                        }
                    }
                }
            }
        }
    }
}

// ============================================================================
// 本地 BFS 光照传播（无 shard、无锁）
// queue 既是输入也是输出：BFS 在处理过程中追加新节点到同一 vector
// ============================================================================

template<bool IsSkyLight, bool IsDecrease>
int LightEngine::propagateLightLocal(World* world,
                                      std::vector<LightNode>& queue,
                                      std::vector<LightNode>* otherQueue,
                                      std::vector<int64_t>& dirtySections) {
    if (queue.empty()) return 0;
    
    int updates = 0;
    size_t readPos = 0;
    auto& pool = world->getContext().getSectionDataPool();
    
    static const int dx[] = {-1, 1, 0, 0, 0, 0};
    static const int dy[] = {0, 0, -1, 1, 0, 0};
    static const int dz[] = {0, 0, 0, 0, -1, 1};
    static const int indexOffsets[] = {-1, 1, -256, 256, -16, 16};
    static const uint8_t dirToBit[] = {DIR_NEG_X, DIR_POS_X, DIR_NEG_Y, DIR_POS_Y, DIR_NEG_Z, DIR_POS_Z};
    static const int dirToFace[] = {4, 5, 0, 1, 2, 3};
    
    auto markDirty = [&](int sX, int sY, int sZ) {
        dirtySections.push_back(DirtyTracker::packSectionPos(sX, sY, sZ));
    };
    auto markAllNeighbors = [&](int sX, int sY, int sZ) {
        markDirty(sX, sY, sZ);
        markDirty(sX-1, sY, sZ); markDirty(sX+1, sY, sZ);
        markDirty(sX, sY-1, sZ); markDirty(sX, sY+1, sZ);
        markDirty(sX, sY, sZ-1); markDirty(sX, sY, sZ+1);
    };
    auto markBoundary = [&](int sX, int sY, int sZ, int lx, int ly, int lz) {
        if (lx == 0)       markDirty(sX-1, sY, sZ);
        else if (lx == 15) markDirty(sX+1, sY, sZ);
        if (ly == 0)       markDirty(sX, sY-1, sZ);
        else if (ly == 15) markDirty(sX, sY+1, sZ);
        if (lz == 0)       markDirty(sX, sY, sZ-1);
        else if (lz == 15) markDirty(sX, sY, sZ+1);
    };
    
    Section* cachedSection = nullptr;
    int cSx = -999999, cSy = -999999, cSz = -999999;
    
    while (readPos < queue.size()) {
        LightNode node = queue[readPos++];  // COPY: vector may reallocate
        
        int x, y, z;
        World::unpackBlockPos(node.packedPos, x, y, z);
        int sx = x >> 4, sy = y >> 4, sz = z >> 4;
        
        bool hit = cachedSection && (cSx == sx) && (cSy == sy) && (cSz == sz);
        Section* section = hit ? cachedSection : world->getSection(sx, sy, sz);
        if (!section) [[unlikely]] { cachedSection = nullptr; continue; }
        
        // UNIFORM Section 处理
        if (!section->getSectionData(pool)) {
            if constexpr (IsDecrease) {
                uint8_t cur = IsSkyLight ? section->getLOD().getUniformSkyLight()
                                         : section->getLOD().getUniformBlockLight();
                if (cur > 0) {
                    if constexpr (IsSkyLight) section->getLODMutable().setUniformSkyLight(0);
                    else section->getLODMutable().setUniformBlockLight(0);
                    markAllNeighbors(sx, sy, sz);
                    updates++;
                }
            } else {
                uint8_t cur = IsSkyLight ? section->getLOD().getUniformSkyLight()
                                         : section->getLOD().getUniformBlockLight();
                if (node.level > cur) {
                    if constexpr (IsSkyLight) {
                        section->getLODMutable().setUniformSkyLight(node.level);
                        markAllNeighbors(sx, sy, sz);
                        updates++;
                        // 向下传播到下方 UNIFORM Section
                        ChunkColumn* col = world->getColumn(sx, sz);
                        if (col) {
                            const int16_t* hm = col->getHeightmapArray(HeightmapType::WORLD_SURFACE);
                            int16_t minY = 319;
                            for (int i = 0; i < 256; ++i) if (hm[i] < minY) minY = hm[i];
                            if (((sy - 1) << 4) + 15 < minY) {
                                Section* below = world->getSection(sx, sy - 1, sz);
                                if (below && !below->getSectionData(pool)) {
                                    int64_t pos;
                                    World::packBlockPos((sx<<4)+8, ((sy-1)<<4)+8, (sz<<4)+8, pos);
                                    queue.emplace_back(pos, node.level, DIR_NEG_Y);
                                }
                            }
                        }
                    } else {
                        section->getLODMutable().setUniformBlockLight(node.level);
                        markDirty(sx, sy, sz);
                        updates++;
                    }
                }
            }
            cachedSection = nullptr;
            continue;
        }
        
        // INFLATED Section: 逐方块 BFS
        cachedSection = section;
        cSx = sx; cSy = sy; cSz = sz;
        SectionData* sd = section->getSectionData(pool);
        uint8_t* lightArr = IsSkyLight ? sd->sky_light : sd->block_light;
        uint16_t* blocks = sd->blocks;
        
        int lx = x & 15, ly = y & 15, lz = z & 15;
        int index = (ly << 8) | (lz << 4) | lx;
        bool inner = (lx >= 1 && lx <= 14 && ly >= 1 && ly <= 14 && lz >= 1 && lz <= 14);
        uint16_t srcBlock = blocks[index];
        uint8_t propLevel = node.level;
        
        if constexpr (IsDecrease) {
            markDirty(sx, sy, sz);
            markBoundary(sx, sy, sz, lx, ly, lz);
            updates++;
        } else {
            bool write = false;
            if (node.flags & FLAG_RECHECK_LEVEL) {
                if (getNibble(lightArr, index) != node.level) continue;
                updates++;
            } else {
                write = true;
            }
            if (write) {
                setNibble(lightArr, index, propLevel);
                markDirty(sx, sy, sz);
                markBoundary(sx, sy, sz, lx, ly, lz);
                updates++;
            }
        }
        
        // 6方向传播
        for (int dir = 0; dir < 6; ++dir) {
            if constexpr (!IsDecrease) {
                if (!(node.directions & dirToBit[dir])) continue;
            } else {
                if (node.directions != ALL_DIRECTIONS && !(node.directions & dirToBit[dir])) continue;
            }
            
            int nIdx, nLx, nLy, nLz, nSx, nSy, nSz;
            Section* nSec; uint16_t* nBlk; uint8_t* nLight;
            bool isUni = false;
            
            if (inner) [[likely]] {
                nIdx = index + indexOffsets[dir];
                nSec = section; nBlk = blocks; nLight = lightArr;
                nSx = sx; nSy = sy; nSz = sz;
                nLx = lx + dx[dir]; nLy = ly + dy[dir]; nLz = lz + dz[dir];
            } else {
                int nx = x+dx[dir], ny = y+dy[dir], nz = z+dz[dir];
                nSx = nx>>4; nSy = ny>>4; nSz = nz>>4;
                nLx = nx&15; nLy = ny&15; nLz = nz&15;
                nIdx = (nLy<<8)|(nLz<<4)|nLx;
                nSec = section; nBlk = blocks; nLight = lightArr;
                if (nSx != sx || nSy != sy || nSz != sz) [[unlikely]] {
                    nSec = world->getSection(nSx, nSy, nSz);
                    if (!nSec) [[unlikely]] continue;
                    if (nSec->getSectionData(pool)) {
                        SectionData* nd = nSec->getSectionData(pool);
                        nBlk = nd->blocks;
                        nLight = IsSkyLight ? nd->sky_light : nd->block_light;
                    } else { isUni = true; }
                }
            }
            
            uint16_t nbId; uint8_t nbLight;
            if (isUni) {
                nbId = nSec->getLOD().dominant_block_id;
                nbLight = IsSkyLight ? nSec->getLOD().getUniformSkyLight()
                                     : nSec->getLOD().getUniformBlockLight();
            } else {
                nbId = nBlk[nIdx];
                nbLight = getNibble(nLight, nIdx);
            }
            
            if constexpr (!IsDecrease) {
                // ===== 增加: 传播光照 =====
                int face = dirToFace[dir];
                const auto& reg = BlockStateRegistry::instance();
                if (node.flags & FLAG_HAS_SIDED_TRANSPARENT) {
                    if (reg.getFaceOcclusion(srcBlock) & (1 << face)) continue;
                }
                if (reg.isConditionallyOpaque(nbId)) {
                    static const int opp[] = {1,0,3,2,5,4};
                    if (reg.getFaceOcclusion(nbId) & (1 << opp[face])) continue;
                }
                int opacity = getBlockOpacity(nbId);
                int atten = std::max(1, opacity);
                int nextInt = propLevel;
                if constexpr (IsSkyLight) {
                    if (dir != 2 || opacity > 0) nextInt -= atten;
                } else { nextInt -= atten; }
                if (nbLight >= nextInt) [[unlikely]] continue;
                if (nextInt <= 0) [[unlikely]] continue;
                uint8_t next = static_cast<uint8_t>(nextInt);
                
                if (nbLight < next) {
                    uint8_t nDirs = ALL_DIRECTIONS & ~OPPOSITE_DIR[dir];
                    uint8_t nFlags = reg.isConditionallyOpaque(nbId) ? FLAG_HAS_SIDED_TRANSPARENT : 0;
                    if (isUni) {
                        if constexpr (IsSkyLight) {
                            if (dir == 2) {
                                uint8_t cu = nSec->getLOD().getUniformSkyLight();
                                if (next > cu) {
                                    nSec->getLODMutable().setUniformSkyLight(next);
                                    markDirty(nSx, nSy, nSz);
                                    int64_t p; World::packBlockPos((nSx<<4)+8,(nSy<<4)+8,(nSz<<4)+8,p);
                                    queue.emplace_back(p, next, DIR_NEG_Y);
                                }
                            }
                        }
                    } else {
                        setNibble(nLight, nIdx, next);
                        markDirty(nSx, nSy, nSz);
                        markBoundary(nSx, nSy, nSz, nLx, nLy, nLz);
                        int64_t np; World::packBlockPos((nSx<<4)|nLx,(nSy<<4)|nLy,(nSz<<4)|nLz,np);
                        queue.emplace_back(np, next, nDirs, nFlags);
                    }
                }
            } else {
                // ===== 减少: 移除光照 =====
                int face = dirToFace[dir];
                const auto& reg = BlockStateRegistry::instance();
                if (node.flags & FLAG_HAS_SIDED_TRANSPARENT) {
                    if (reg.getFaceOcclusion(srcBlock) & (1 << face)) continue;
                }
                if (reg.isConditionallyOpaque(nbId)) {
                    static const int opp[] = {1,0,3,2,5,4};
                    if (reg.getFaceOcclusion(nbId) & (1 << opp[face])) continue;
                }
                if (nbLight == 0) continue;
                
                int nx = (nSx<<4)|nLx, ny = (nSy<<4)|nLy, nz = (nSz<<4)|nLz;
                int64_t nbPos; World::packBlockPos(nx, ny, nz, nbPos);
                uint8_t nDirs = ALL_DIRECTIONS & ~OPPOSITE_DIR[dir];
                int opacity = getBlockOpacity(nbId);
                int atten = std::max(1, opacity);
                int target = std::max(0, static_cast<int>(node.level) - atten);
                if constexpr (IsSkyLight) {
                    if (dir == 2 && opacity == 0) target = node.level;
                }
                
                if (nbLight > target) {
                    uint8_t rf = FLAG_RECHECK_LEVEL;
                    if (reg.isConditionallyOpaque(nbId)) rf |= FLAG_HAS_SIDED_TRANSPARENT;
                    if (otherQueue) otherQueue->emplace_back(nbPos, nbLight, ALL_DIRECTIONS, rf);
                    continue;
                }
                if constexpr (!IsSkyLight) {
                    uint8_t em = getBlockEmission(nbId);
                    if (em > 0) {
                        uint8_t wf = FLAG_WRITE_LEVEL;
                        if (reg.isConditionallyOpaque(nbId)) wf |= FLAG_HAS_SIDED_TRANSPARENT;
                        if (otherQueue) otherQueue->emplace_back(nbPos, em, ALL_DIRECTIONS, wf);
                    }
                }
                if (isUni) {
                    if constexpr (IsSkyLight) {
                        if (nSec->getLOD().getUniformSkyLight() > 0) {
                            nSec->getLODMutable().setUniformSkyLight(0);
                            markAllNeighbors(nSx, nSy, nSz);
                        }
                    } else {
                        if (nSec->getLOD().getUniformBlockLight() > 0) {
                            nSec->getLODMutable().setUniformBlockLight(0);
                            markAllNeighbors(nSx, nSy, nSz);
                        }
                    }
                    continue;
                }
                setNibble(nLight, nIdx, 0);
                markDirty(nSx, nSy, nSz);
                markBoundary(nSx, nSy, nSz, nLx, nLy, nLz);
                if (target > 0) {
                    uint8_t pf = reg.isConditionallyOpaque(nbId) ? FLAG_HAS_SIDED_TRANSPARENT : 0;
                    queue.emplace_back(nbPos, static_cast<uint8_t>(target), nDirs, pf);
                }
            }
        } // for dir
    } // while
    
    return updates;
}

// 显式模板实例化
template int LightEngine::propagateLightLocal<false, false>(World*, std::vector<LightNode>&, std::vector<LightNode>*, std::vector<int64_t>&);
template int LightEngine::propagateLightLocal<false, true>(World*, std::vector<LightNode>&, std::vector<LightNode>*, std::vector<int64_t>&);
template int LightEngine::propagateLightLocal<true, false>(World*, std::vector<LightNode>&, std::vector<LightNode>*, std::vector<int64_t>&);
template int LightEngine::propagateLightLocal<true, true>(World*, std::vector<LightNode>&, std::vector<LightNode>*, std::vector<int64_t>&);

} // namespace crust