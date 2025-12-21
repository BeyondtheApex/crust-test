/**
 * LightEngine - 光照传播引擎实现
 */

#include "lighting/LightEngine.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "BlockStateRegistry.h"
#include "Logger.h"
#include <algorithm>
#include <unordered_set>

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
// 光照更新通知 (仿原版 sectionsAffectedByLightUpdates)
// ============================================================================

void LightEngine::markSectionAffected(int sx, int sy, int sz) {
    int64_t packed = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(affectedSectionsMutex_);
    affectedSections_.insert(packed);
}

void LightEngine::markBlockAffected(int x, int y, int z) {
    // 类似原版的 SectionPos.aroundAndAtBlockPos
    // 标记方块所在的 Section 及其相邻 Section（跨边界时）
    int sx = x >> 4;
    int sy = y >> 4;
    int sz = z >> 4;
    
    // 方块在 Section 内的局部坐标
    int lx = x & 15;
    int ly = y & 15;
    int lz = z & 15;
    
    std::lock_guard<std::mutex> lock(affectedSectionsMutex_);
    
    // 始终标记当前 Section
    affectedSections_.insert(packSectionPos(sx, sy, sz));
    
    // 如果在边界，标记相邻 Section
    if (lx == 0)  affectedSections_.insert(packSectionPos(sx - 1, sy, sz));
    if (lx == 15) affectedSections_.insert(packSectionPos(sx + 1, sy, sz));
    if (ly == 0)  affectedSections_.insert(packSectionPos(sx, sy - 1, sz));
    if (ly == 15) affectedSections_.insert(packSectionPos(sx, sy + 1, sz));
    if (lz == 0)  affectedSections_.insert(packSectionPos(sx, sy, sz - 1));
    if (lz == 15) affectedSections_.insert(packSectionPos(sx, sy, sz + 1));
}

int LightEngine::consumeAffectedSections(int64_t* outPositions, int maxCount) {
    std::lock_guard<std::mutex> lock(affectedSectionsMutex_);
    
    int count = 0;
    for (auto it = affectedSections_.begin(); 
         it != affectedSections_.end() && count < maxCount; 
         ++it, ++count) {
        // 转换为 Minecraft 格式
        outPositions[count] = convertToMinecraftFormat(*it);
    }
    
    // 清空集合
    affectedSections_.clear();
    
    return count;
}

size_t LightEngine::getAffectedSectionCount() const {
    std::lock_guard<std::mutex> lock(affectedSectionsMutex_);
    return affectedSections_.size();
}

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
    world->packBlockPos(x, y, z, packedPos);
    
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
    SectionData* sectionData = section->getSectionData();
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
    //    这处理：发光等级增加 + 新增光源
    if (newEmission > 0) {
        shard.blockIncrease.push(LightNode(packedPos, newEmission, ALL_DIRECTIONS, newBlockFlags));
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
    thread_local static std::unordered_set<int64_t> dirtySections;
    thread_local static std::unordered_set<int64_t> dirtySectionsCache; // 本轮循环已插入的缓存
    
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
    dirtySections.clear();
    dirtySectionsCache.clear(); // 清空本轮缓存
    
    // ========== Helper Lambda: 优化的脏Section标记（使用缓存避免重复哈希） ==========
    auto markSectionDirty = [](int sX, int sY, int sZ) {
        int64_t packed = packSectionPos(sX, sY, sZ);
        // 先检查缓存，避免对同一Section重复计算哈希
        if (dirtySectionsCache.insert(packed).second) {
            dirtySections.insert(packed);
        }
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
        world->unpackBlockPos(node.packedPos, x, y, z);
        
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
        
        // 特殊处理 UNIFORM Section
        if (!section->getSectionData()) {
            uniformSectionSkip++;
            if constexpr (IsDecrease) {
                // 减少队列:直接将整个 UNIFORM Section 光照清零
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
            }
            cachedSection = nullptr;
            continue;
        }
        
        // 更新缓存（包括裸指针优化）
        cachedSection = section;
        cachedSx = sx; cachedSy = sy; cachedSz = sz;
        SectionData* sectionData = section->getSectionData();
        
        // 根据模板参数选择光照数组
        uint8_t* lightArray = IsSkyLight ? sectionData->sky_light : sectionData->block_light;
        uint16_t* cachedBlocks = sectionData->blocks;
        
        int localX = x & 15;
        int localY = y & 15;
        int localZ = z & 15;
        int index = (localY << 8) | (localZ << 4) | localX;
        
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
        
        // 4. 传播到相邻方块（分为三部分，此为第一部分）
        for (int dir = 0; dir < 6; ++dir) {
            totalAttempts++;
            
            // 方向跳过优化（仅适用于增加队列）
            if constexpr (!IsDecrease) {
                if (!(node.directions & dirToBit[dir])) continue;
            } else {
                // 减少队列也使用方向跳过（如果节点携带了方向信息）
                if (node.directions != ALL_DIRECTIONS && !(node.directions & dirToBit[dir])) continue;
            }
            
            int nx = x + dx[dir];
            int ny = y + dy[dir];
            int nz = z + dz[dir];
            
            int nSx = nx >> 4;
            int nSy = ny >> 4;
            int nSz = nz >> 4;
            
            int nLocalX = nx & 15;
            int nLocalY = ny & 15;
            int nLocalZ = nz & 15;
            int nIndex = (nLocalY << 8) | (nLocalZ << 4) | nLocalX;
            
            // 快速路径：90%的邻居在同一Section内
            Section* nSection = section;
            uint16_t* nBlocks = cachedBlocks;
            uint8_t* nLightArray = lightArray;
            bool isUniform = false;
            
            // 跨 Section 边界是小概率事件（90%+ 的邻居在同一 Section）
            if (nSx != sx || nSy != sy || nSz != sz) [[unlikely]] {
                // 跨Section访问
                nSection = world->getSection(nSx, nSy, nSz);
                if (!nSection) [[unlikely]] {
                    neighborNotFound++;
                    continue;
                }
                
                if (nSection->getSectionData()) {
                    SectionData* nSectionData = nSection->getSectionData();
                    nBlocks = nSectionData->blocks;
                    nLightArray = IsSkyLight ? nSectionData->sky_light : nSectionData->block_light;
                } else {
                    isUniform = true;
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
                // 早期退出：邻居光照已经足够亮（小概率，除非多光源交汇）
                if (neighborLight >= (propagationLevel - 1)) [[unlikely]] {
                    lightAlreadyBright++;
                    continue;
                }
                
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
                        // 不应该调用 propagateUniformLight() 继续传播！
                        // 这会导致光传播到大量未膨胀的区块
                        // 正确做法：只更新 LOD 的 uniform light 值
                        uniformUpdated++;
                        if constexpr (IsSkyLight) {
                            nSection->getLODMutable().setUniformSkyLight(nextLevel);
                        } else {
                            nSection->getLODMutable().setUniformBlockLight(nextLevel);
                        }
                        // 标记为脏，但不传播到内部方块
                        // 如果需要传播，应该在 checkChunkEdges 中膨胀后再处理
                        markSectionDirty(nSx, nSy, nSz);
                        // 不加入队列，避免过度传播
                    } else {
                        // 立即更新邻居光照，防止重复加入队列
                        setNibble(nLightArray, nIndex, nextLevel);
                        markSectionDirty(nSx, nSy, nSz);
                        markBoundaryNeighbors(nSx, nSy, nSz, nLocalX, nLocalY, nLocalZ);
                        
                        int64_t neighborPos;
                        world->packBlockPos(nx, ny, nz, neighborPos);
                        
                        size_t targetShard = getQueueShardIndex(nx, nz);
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
                
                int64_t neighborPos;
                world->packBlockPos(nx, ny, nz, neighborPos);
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
                    pendingVec1[targetShard].emplace_back(neighborPos, static_cast<uint8_t>(targetLevel), nextDirs, propagateFlags);
                }
            }
        } // end for dir
    } // end while
    
    // 5. 批量推送到各个分片
    for (size_t i = 0; i < QUEUE_SHARD_COUNT; ++i) {
        if (pendingVec1[i].empty() && (IsDecrease ? pendingVec2[i].empty() : true)) continue;
        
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
    
    // 6. 批量标记受光照更新影响的 Section
    {
        std::lock_guard<std::mutex> lock(affectedSectionsMutex_);
        for (int64_t sectionPos : dirtySections) {
            affectedSections_.insert(sectionPos);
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
                if (section && section->getSectionData()) {
                    int localY = y & 15;
                    int index = (localY << 8) | (localZ << 4) | localX;
                    setNibble(section->getSectionData()->sky_light, index, 15);
                }
            }
            
            // 从高度开始向下传播
            if (height > ChunkColumn::MIN_WORLD_Y) {
                int64_t pos;
                world->packBlockPos(x, height, z, pos);
                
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
    Section* section = world->getSection(sx, sy, sz);
    if (!section || !section->getSectionData()) return;
    
    // 清空当前光照
    std::memset(section->getSectionData()->block_light, 0, SECTION_BLOCK_LIGHT_SIZE);
    
    // 扫描所有发光方块
    for (int localY = 0; localY < 16; ++localY) {
        for (int localZ = 0; localZ < 16; ++localZ) {
            for (int localX = 0; localX < 16; ++localX) {
                int index = (localY << 8) | (localZ << 4) | localX;
                uint16_t blockId = section->getSectionData()->blocks[index];
                
                uint8_t emission = getBlockEmission(blockId);
                if (emission > 0) {
                    // 发光方块 → 加入增加队列
                    int x = (sx << 4) | localX;
                    int y = (sy << 4) | localY;
                    int z = (sz << 4) | localZ;
                    
                    int64_t pos;
                    world->packBlockPos(x, y, z, pos);
                    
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
        world->packBlockPos(x, y, z, pos);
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
// 天空光初始化（基于高度图优化）
// ============================================================================

void LightEngine::initializeSkyLight(World* world, int chunkX, int chunkZ) {
    constexpr int MAX_Y = 319;  // 世界最高高度（根据 ChunkColumn::MAX_WORLD_Y 调整）
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
    int worldXBase = chunkX << 4;
    int worldZBase = chunkZ << 4;
    
    // 遍历 16×16 列
    for (int localX = 0; localX < 16; ++localX) {
        for (int localZ = 0; localZ < 16; ++localZ) {
            // 🚀 核心优化：通过高度图直接获取最高方块位置
            // MOTION_BLOCKING 类型会返回阻挡移动的最高方块上方的 Y 坐标
            int16_t surfaceY = column->getHeight(localX, localZ, HeightmapType::MOTION_BLOCKING);
            
            // 如果高度图返回世界底部，说明整列都是空气
            if (surfaceY < -16384 || surfaceY > MAX_Y + 1) {
                surfaceY = -64;  // 默认为世界底部附近
            }
            
            // 世界坐标
            int worldX = worldXBase + localX;
            int worldZ = worldZBase + localZ;
            
            // 填充天空光：从世界顶部到表面
            // surfaceY 是表面方块上方的 Y 坐标
            fillSkyLightColumn(world, worldX, worldZ, MAX_Y, surfaceY);
            
            // 【关键】将表面方块加入天空光增加队列
            // 这会触发天空光向洞穴入口传播
            if (surfaceY > -2048 && surfaceY <= MAX_Y) {
                int64_t packedPos;
                world->packBlockPos(worldX, surfaceY, worldZ, packedPos);
                
                size_t shardIndex = getQueueShardIndex(worldX, worldZ);
                std::lock_guard<std::mutex> lock(queueShards_[shardIndex].mutex);
                // 从表面向下传播天空光（向四周和下方）
                // 使用 ALL_DIRECTIONS 确保检查所有方向包括洞穴入口
                queueShards_[shardIndex].skyIncrease.push(
                    LightNode(packedPos, 15, ALL_DIRECTIONS));
            }
        }
    }
}

void LightEngine::fillSkyLightColumn(World* world, int worldX, int worldZ, int fromY, int toY) {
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
        
        SectionData* data = section->getSectionData();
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
                        checkEdgeBlock(section, neighbourSection,
                                      worldX, worldY, worldZ, 
                                      nWorldX, worldY, nWorldZ, dir);
                    }
                }
            }
        }
    }
}

void LightEngine::checkEdgeBlock(Section* section1, Section* section2,
                                  int x1, int y1, int z1, 
                                  int x2, int y2, int z2, int direction) {
    if (!section1 || !section2) return;
    
    // 计算局部坐标
    int localX1 = x1 & 15, localY1 = y1 & 15, localZ1 = z1 & 15;
    int localX2 = x2 & 15, localY2 = y2 & 15, localZ2 = z2 & 15;
    
    // 获取方块 ID (共享)
    uint16_t blockId1 = section1->getBlock(localX1, localY1, localZ1);
    uint16_t blockId2 = section2->getBlock(localX2, localY2, localZ2);
    
    // 面遮挡方向索引映射
    static const int dirToFace[] = {4, 5, 2, 3};  // -X, +X, -Z, +Z
    int faceDir = dirToFace[direction];
    
    // 获取当前光照等级 (同时获取BlockLight和SkyLight)
    uint8_t blockLight1 = 0, blockLight2 = 0;
    uint8_t skyLight1 = 0, skyLight2 = 0;
    
    if (section1->getSectionData()) {
        int index1 = (localY1 << 8) | (localZ1 << 4) | localX1;
        blockLight1 = getNibble(section1->getSectionData()->block_light, index1);
        skyLight1 = getNibble(section1->getSectionData()->sky_light, index1);
    }
    
    if (section2->getSectionData()) {
        int index2 = (localY2 << 8) | (localZ2 << 4) | localX2;
        blockLight2 = getNibble(section2->getSectionData()->block_light, index2);
        skyLight2 = getNibble(section2->getSectionData()->sky_light, index2);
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

void LightEngine::initializeChunkLightSources(World* world, int chunkX, int chunkZ) {
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    if (!column) return;
    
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
        SectionData* data = section->getSectionData();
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
                        
                        // ScalableLux: 检查是否条件性不透明，设置 FLAG_HAS_SIDED_TRANSPARENT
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

} // namespace crust