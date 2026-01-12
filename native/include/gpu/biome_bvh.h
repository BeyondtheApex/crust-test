/**
 * @file biome_bvh.h
 * @brief Quantized BVH Builder for Biome Search
 * 
 * 使用 16-bit 量化的 7D 边界框，支持高效剪枝。
 * 7 个维度: temperature, humidity, continentalness, erosion, depth, weirdness, offset
 * 
 * 优势：
 * 1. 32 字节节点，适合 GPU 缓存
 * 2. 完整的 7D 边界框，支持精确剪枝
 * 3. 无需 Reference Duplication，entry 数量不膨胀
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu_data_layout.h"
#include "generator/density_ir.h"
#include <vector>
#include <cstdint>

namespace crust {
namespace gpu {

/**
 * @brief BVH 构建配置
 */
struct BVHBuildConfig {
    uint32_t maxLeafSize = 8;   // 叶子最大条目数
    uint32_t maxDepth = 20;     // 最大树深
};

/**
 * @brief Quantized BVH 构建器
 */
class BiomeBVHBuilder {
public:
    /**
     * @brief 从 BiomeSearchTree 构建 BVH
     * @param biomeTree 原始群系搜索树
     * @param config 构建配置
     * @return 打包后的 GPU 数据 (Header + Nodes + Entries)
     */
    static std::vector<uint8_t> build(const generator::BiomeSearchTree& biomeTree,
                                       const BVHBuildConfig& config = {});
    
    /**
     * @brief 构建统计信息
     */
    struct BuildStats {
        uint32_t nodeCount;         // 总节点数
        uint32_t leafCount;         // 叶子节点数
        uint32_t internalCount;     // 内部节点数
        uint32_t maxDepth;          // 实际树深
        uint32_t entryCount;        // 条目数量 (无膨胀)
        size_t totalBytes;          // 总字节数
    };
    
    static BuildStats getLastBuildStats() { return lastStats_; }
    
private:
    // 7D 边界框 (第7维仅跟踪最小值用于剪枝)
    struct AABB7D {
        int16_t mins[7];  // 包含 offset 维度最小值
        int16_t maxs[6];  // 只有前6维需要最大值
        
        void reset() {
            for (int i = 0; i < 7; ++i) {
                mins[i] = 32767;
            }
            for (int i = 0; i < 6; ++i) {
                maxs[i] = -32768;
            }
        }
        
        void expand(const int16_t entryMins[7], const int16_t entryMaxs[7]) {
            for (int i = 0; i < 7; ++i) {
                if (entryMins[i] < mins[i]) mins[i] = entryMins[i];
            }
            for (int i = 0; i < 6; ++i) {
                if (entryMaxs[i] > maxs[i]) maxs[i] = entryMaxs[i];
            }
        }
        
        void merge(const AABB7D& other) {
            for (int i = 0; i < 7; ++i) {
                if (other.mins[i] < mins[i]) mins[i] = other.mins[i];
            }
            for (int i = 0; i < 6; ++i) {
                if (other.maxs[i] > maxs[i]) maxs[i] = other.maxs[i];
            }
        }
    };
    
    // 构建上下文
    struct BuildContext {
        std::vector<GpuBVHNode> nodes;
        std::vector<GpuBVHLeafEntry> entries;
        std::vector<uint32_t> indices;      // 当前排序的 entry 索引
        uint32_t maxLeafSize;
        uint32_t maxDepth;
        uint32_t actualMaxDepth;
    };
    
    // 递归构建 (返回节点索引)
    static uint32_t buildRecursive(BuildContext& ctx, 
                                    uint32_t start, uint32_t end,
                                    uint32_t depth,
                                    AABB7D& outBox);
    
    // 选择最佳分割维度和位置
    static int selectSplitDimAndPos(BuildContext& ctx,
                                     uint32_t start, uint32_t end,
                                     uint32_t& outSplitPos);
    
    // 计算 entry 的中心点
    static int64_t getEntryCentroid(const GpuBVHLeafEntry& entry, int dim);
    
    // 转换 BiomeEntry 到 GpuBVHLeafEntry
    static GpuBVHLeafEntry convertEntry(const generator::BiomeEntry& entry);
    
    // 设置节点边界框
    static void setNodeBox(GpuBVHNode& node, const AABB7D& box);
    
    static BuildStats lastStats_;
};

/**
 * @brief 便捷函数：打包 BVH 数据
 */
inline std::vector<uint8_t> packBiomeBVHData(
    const generator::BiomeSearchTree& biomeTree,
    uint32_t maxLeafSize = 8) 
{
    BVHBuildConfig config;
    config.maxLeafSize = maxLeafSize;
    return BiomeBVHBuilder::build(biomeTree, config);
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
