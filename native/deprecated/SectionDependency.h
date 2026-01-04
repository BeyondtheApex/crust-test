/**
 * SectionDependency - Section 粒度地形生成依赖系统
 * 
 * 定义每个生成阶段的 3D 依赖范围（水平 XZ + 垂直 Y）
 * 
 * 设计原则：
 * 1. 等待依赖，不主动触发链式生成
 * 2. 水平和垂直依赖可分别定义
 * 3. 支持快速依赖检查（Bitmask 优化）
 */

#ifndef CRUST_SECTION_DEPENDENCY_H
#define CRUST_SECTION_DEPENDENCY_H

#include "section/Section.h"  // For GenerationStatus
#include <cstdint>
#include <array>

namespace crust {

// 前向声明
class World;
class ChunkColumn;

/**
 * Section 依赖规则
 * 
 * 定义从一个 GenerationStatus 推进到下一个状态时需要的邻居依赖
 */
struct SectionDependencyRule {
    GenerationStatus targetStatus;    // 目标状态
    GenerationStatus requiredStatus;  // 依赖的邻居需要达到的状态
    int8_t horizontalRadius;          // 水平依赖半径 (XZ 方向, 切比雪夫距离)
    int8_t verticalRadiusUp;          // 向上依赖半径 (Y+)
    int8_t verticalRadiusDown;        // 向下依赖半径 (Y-)
    bool selfOnly;                    // 只检查自身（无邻居依赖）
    
    /**
     * 获取邻居总数 (不含自身)
     */
    int getNeighborCount() const {
        if (selfOnly) return 0;
        int hDim = 2 * horizontalRadius + 1;
        int vDim = verticalRadiusUp + verticalRadiusDown + 1;
        return hDim * hDim * vDim - 1;  // 减去自身
    }
};

/**
 * 预定义的 Section 依赖规则表
 * 
 * 基于原版 ChunkPyramid 依赖，但扩展到 3D：
 * 
 * | 目标状态           | 水平(XZ) | Y+ | Y- | 依赖状态 | 说明 |
 * |--------------------|----------|----|----|----------|------|
 * | STRUCTURE_STARTS   | 0        | 0  | 0  | EMPTY    | 无依赖 |
 * | STRUCTURE_REFS     | 1        | 0  | 0  | STRUCT_STARTS | 引用周围结构 |
 * | BIOMES             | 0        | 0  | 0  | STRUCT_STARTS | 无邻居依赖 |
 * | NOISE              | 1        | 1  | 1  | BIOMES   | 噪声采样需要邻居 |
 * | SURFACE            | 0        | 0  | 0  | NOISE    | 使用 Phase A 元数据 |
 * | CARVERS            | 1        | 2  | 2  | NOISE    | 洞穴跨多个 Section |
 * | FEATURES           | 1        | 1  | 1  | SURFACE  | 树木等跨越 Section |
 * | INITIALIZE_LIGHT   | 0        | 0  | 0  | FEATURES | 初始化光源 |
 * | LIGHT              | 1        | 1  | 1  | INIT_LIGHT | 光照传播 |
 * | SPAWN              | 0        | 0  | 0  | LIGHT    | 生物生成 |
 * | FULL               | 0        | 0  | 0  | SPAWN    | 完成 |
 */
class SectionDependencyTable {
public:
    static constexpr int STATUS_COUNT = 12;  // GenerationStatus 数量
    
    /**
     * 获取指定状态的依赖规则
     * @param status 目标状态
     * @return 对应的依赖规则
     */
    static const SectionDependencyRule& getRule(GenerationStatus status);
    
    /**
     * 获取依赖规则表
     */
    static const std::array<SectionDependencyRule, STATUS_COUNT>& getRules();
    
private:
    static const std::array<SectionDependencyRule, STATUS_COUNT> rules_;
};

/**
 * Section 依赖检查器
 * 
 * 提供高效的 3D 依赖检查功能
 */
class SectionDependencyChecker {
public:
    /**
     * 检查 Section 是否可以推进到目标状态
     * 
     * @param world 世界指针
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param targetStatus 目标状态
     * @return true = 所有依赖满足，可以推进
     */
    static bool canAdvanceToStatus(World* world, int sx, int sy, int sz, 
                                    GenerationStatus targetStatus);
    
    /**
     * 获取阻塞推进的依赖列表
     * 
     * @param world 世界指针
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @param targetStatus 目标状态
     * @param outBlockers 输出：阻塞的邻居坐标列表 (最多 outMaxCount 个)
     * @param outMaxCount 最大输出数量
     * @return 实际阻塞的邻居数量
     */
    static int getBlockingDependencies(World* world, int sx, int sy, int sz,
                                        GenerationStatus targetStatus,
                                        int32_t* outBlockers, int outMaxCount);
    
    /**
     * 批量检查一个 ChunkColumn 中所有 Section 的可推进状态
     * 
     * @param world 世界指针
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @param targetStatus 目标状态
     * @param outMask 输出：可推进的 Section Bitmask (256 bits)
     */
    static void getAdvanceableSections(World* world, int cx, int cz,
                                         GenerationStatus targetStatus,
                                         uint64_t* outMask);
    
private:
    /**
     * 检查单个邻居的状态
     */
    static bool checkNeighborStatus(World* world, int sx, int sy, int sz,
                                     GenerationStatus requiredStatus);
};

} // namespace crust

#endif // CRUST_SECTION_DEPENDENCY_H
