/**
 * @file biome_bvh.cpp
 * @brief Quantized BVH Builder 实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/biome_bvh.h"
#include <cstring>
#include <numeric>
#include <algorithm>
#include <limits>

namespace crust {
namespace gpu {

BiomeBVHBuilder::BuildStats BiomeBVHBuilder::lastStats_ = {};

GpuBVHLeafEntry BiomeBVHBuilder::convertEntry(const generator::BiomeEntry& entry) {
    GpuBVHLeafEntry gpu;
    
    auto clampToInt16 = [](int64_t v) -> int16_t {
        if (v < -32768) return -32768;
        if (v > 32767) return 32767;
        return static_cast<int16_t>(v);
    };
    
    const auto& p = entry.parameters;
    
    gpu.paramMin[0] = clampToInt16(p.temperature.min);
    gpu.paramMax[0] = clampToInt16(p.temperature.max);
    gpu.paramMin[1] = clampToInt16(p.humidity.min);
    gpu.paramMax[1] = clampToInt16(p.humidity.max);
    gpu.paramMin[2] = clampToInt16(p.continentalness.min);
    gpu.paramMax[2] = clampToInt16(p.continentalness.max);
    gpu.paramMin[3] = clampToInt16(p.erosion.min);
    gpu.paramMax[3] = clampToInt16(p.erosion.max);
    gpu.paramMin[4] = clampToInt16(p.depth.min);
    gpu.paramMax[4] = clampToInt16(p.depth.max);
    gpu.paramMin[5] = clampToInt16(p.weirdness.min);
    gpu.paramMax[5] = clampToInt16(p.weirdness.max);
    
    // offset 作为第 7 维 (在 fitness 计算中使用)
    int16_t offsetVal = clampToInt16(p.offset);
    gpu.paramMin[6] = offsetVal;
    gpu.paramMax[6] = offsetVal;
    
    gpu.biomeId = static_cast<uint16_t>(entry.biomeId);
    gpu._pad = 0;
    
    return gpu;
}

int64_t BiomeBVHBuilder::getEntryCentroid(const GpuBVHLeafEntry& entry, int dim) {
    return (static_cast<int64_t>(entry.paramMin[dim]) + 
            static_cast<int64_t>(entry.paramMax[dim])) / 2;
}

void BiomeBVHBuilder::setNodeBox(GpuBVHNode& node, const AABB7D& box) {
    // 转换 int16 到 uint16 用于 GPU 节点
    // 偏移 32768 使范围从 [-32768, 32767] 变为 [0, 65535]
    node.boxMin0 = static_cast<uint16_t>(box.mins[0] + 32768);
    node.boxMax0 = static_cast<uint16_t>(box.maxs[0] + 32768);
    node.boxMin1 = static_cast<uint16_t>(box.mins[1] + 32768);
    node.boxMax1 = static_cast<uint16_t>(box.maxs[1] + 32768);
    node.boxMin2 = static_cast<uint16_t>(box.mins[2] + 32768);
    node.boxMax2 = static_cast<uint16_t>(box.maxs[2] + 32768);
    node.boxMin3 = static_cast<uint16_t>(box.mins[3] + 32768);
    node.boxMax3 = static_cast<uint16_t>(box.maxs[3] + 32768);
    node.boxMin4 = static_cast<uint16_t>(box.mins[4] + 32768);
    node.boxMax4 = static_cast<uint16_t>(box.maxs[4] + 32768);
    node.boxMin5 = static_cast<uint16_t>(box.mins[5] + 32768);
    node.boxMax5 = static_cast<uint16_t>(box.maxs[5] + 32768);
    // 第 7 维 (offset) 最小值，偏移 32768
    node.offsetMin = static_cast<uint16_t>(box.mins[6] + 32768);
}

int BiomeBVHBuilder::selectSplitDimAndPos(BuildContext& ctx,
                                           uint32_t start, uint32_t end,
                                           uint32_t& outSplitPos) {
    // 选择中心点范围最大的维度
    int bestDim = 0;
    int64_t bestRange = -1;
    
    for (int dim = 0; dim < 6; ++dim) {  // 不包括 offset
        int64_t minVal = std::numeric_limits<int64_t>::max();
        int64_t maxVal = std::numeric_limits<int64_t>::min();
        
        for (uint32_t i = start; i < end; ++i) {
            int64_t c = getEntryCentroid(ctx.entries[ctx.indices[i]], dim);
            minVal = std::min(minVal, c);
            maxVal = std::max(maxVal, c);
        }
        
        int64_t range = maxVal - minVal;
        if (range > bestRange) {
            bestRange = range;
            bestDim = dim;
        }
    }
    
    // 按该维度的中心点排序
    std::sort(ctx.indices.begin() + start, 
              ctx.indices.begin() + end,
              [&ctx, bestDim](uint32_t a, uint32_t b) {
                  return getEntryCentroid(ctx.entries[a], bestDim) <
                         getEntryCentroid(ctx.entries[b], bestDim);
              });
    
    // SAH: 尝试多个分割点，选择代价最小的
    uint32_t count = end - start;
    int64_t bestCost = INT64_MAX;
    uint32_t bestSplitPos = start + count / 2;
    
    // 预计算从左到右的累积 AABB
    std::vector<AABB7D> leftBoxes(count);
    AABB7D accumBox;
    accumBox.reset();
    for (uint32_t i = 0; i < count; ++i) {
        const auto& entry = ctx.entries[ctx.indices[start + i]];
        accumBox.expand(entry.paramMin, entry.paramMax);
        leftBoxes[i] = accumBox;
    }
    
    // 预计算从右到左的累积 AABB
    std::vector<AABB7D> rightBoxes(count);
    accumBox.reset();
    for (uint32_t i = count; i > 0; --i) {
        const auto& entry = ctx.entries[ctx.indices[start + i - 1]];
        accumBox.expand(entry.paramMin, entry.paramMax);
        rightBoxes[i - 1] = accumBox;
    }
    
    // 计算 AABB 的"表面积" (7D)
    auto boxSurfaceArea = [](const AABB7D& box) -> int64_t {
        int64_t area = 0;
        for (int i = 0; i < 6; ++i) {
            area += static_cast<int64_t>(box.maxs[i]) - box.mins[i];
        }
        // 也考虑 offset 维度 (第 7 维)
        area += box.mins[6];  // offset 越小越好
        return area;
    };
    
    // 尝试每个分割点
    for (uint32_t split = 1; split < count; ++split) {
        uint32_t nLeft = split;
        uint32_t nRight = count - split;
        
        int64_t leftArea = boxSurfaceArea(leftBoxes[split - 1]);
        int64_t rightArea = boxSurfaceArea(rightBoxes[split]);
        
        // SAH cost: P(left) * N_left + P(right) * N_right
        // 使用 area 作为概率代理
        int64_t cost = leftArea * nLeft + rightArea * nRight;
        
        if (cost < bestCost) {
            bestCost = cost;
            bestSplitPos = start + split;
        }
    }
    
    outSplitPos = bestSplitPos;
    return bestDim;
}

uint32_t BiomeBVHBuilder::buildRecursive(BuildContext& ctx, 
                                          uint32_t start, uint32_t end,
                                          uint32_t depth,
                                          AABB7D& outBox) {
    uint32_t count = end - start;
    ctx.actualMaxDepth = std::max(ctx.actualMaxDepth, depth);
    
    // 计算这些 entries 的边界框 (7 维)
    outBox.reset();
    for (uint32_t i = start; i < end; ++i) {
        const auto& entry = ctx.entries[ctx.indices[i]];
        outBox.expand(entry.paramMin, entry.paramMax);
    }
    
    // 叶子条件
    if (count <= ctx.maxLeafSize || depth >= ctx.maxDepth) {
        // 创建叶子节点
        uint32_t nodeIdx = static_cast<uint32_t>(ctx.nodes.size());
        GpuBVHNode node = {};
        setNodeBox(node, outBox);
        node.setLeaf(start, count);  // bucketStart = start (in sorted indices)
        ctx.nodes.push_back(node);
        return nodeIdx;
    }
    
    // 选择分割维度和位置 (使用 SAH)
    uint32_t splitPos;
    selectSplitDimAndPos(ctx, start, end, splitPos);
    
    // 预留当前节点位置
    uint32_t nodeIdx = static_cast<uint32_t>(ctx.nodes.size());
    ctx.nodes.push_back(GpuBVHNode{});  // 占位
    
    // 递归构建子树 - 连续存储左右孩子
    AABB7D leftBox, rightBox;
    uint32_t leftChildIdx = buildRecursive(ctx, start, splitPos, depth + 1, leftBox);
    uint32_t rightChildIdx = buildRecursive(ctx, splitPos, end, depth + 1, rightBox);
    
    // 合并子树边界框
    outBox = leftBox;
    outBox.merge(rightBox);
    
    // 填充内部节点
    setNodeBox(ctx.nodes[nodeIdx], outBox);
    ctx.nodes[nodeIdx].setInternal(leftChildIdx, rightChildIdx);
    
    return nodeIdx;
}

std::vector<uint8_t> BiomeBVHBuilder::build(
    const generator::BiomeSearchTree& biomeTree,
    const BVHBuildConfig& config) 
{
    if (biomeTree.entries.empty()) {
        return {};
    }
    
    BuildContext ctx;
    ctx.maxLeafSize = config.maxLeafSize;
    ctx.maxDepth = config.maxDepth;
    ctx.actualMaxDepth = 0;
    
    // 转换所有 entries
    ctx.entries.reserve(biomeTree.entries.size());
    for (const auto& entry : biomeTree.entries) {
        ctx.entries.push_back(convertEntry(entry));
    }
    
    // 初始化索引
    ctx.indices.resize(ctx.entries.size());
    std::iota(ctx.indices.begin(), ctx.indices.end(), 0);
    
    // 预分配节点
    ctx.nodes.reserve(ctx.entries.size() * 2);
    
    // 构建 BVH
    AABB7D rootBox;
    buildRecursive(ctx, 0, static_cast<uint32_t>(ctx.entries.size()), 0, rootBox);
    
    // 重排 entries 按照 indices 顺序
    std::vector<GpuBVHLeafEntry> sortedEntries(ctx.entries.size());
    for (size_t i = 0; i < ctx.indices.size(); ++i) {
        sortedEntries[i] = ctx.entries[ctx.indices[i]];
    }
    
    // 计算偏移量
    size_t headerSize = sizeof(GpuBVHHeader);
    size_t nodesSize = ctx.nodes.size() * sizeof(GpuBVHNode);
    size_t entriesSize = sortedEntries.size() * sizeof(GpuBVHLeafEntry);
    
    size_t nodesOffset = headerSize;
    size_t entriesOffset = ((nodesOffset + nodesSize + 15) / 16) * 16;
    size_t totalSize = entriesOffset + entriesSize;
    
    // 分配并填充缓冲区
    std::vector<uint8_t> buffer(totalSize, 0);
    
    GpuBVHHeader header;
    header.nodeCount = static_cast<uint32_t>(ctx.nodes.size());
    header.entryCount = static_cast<uint32_t>(sortedEntries.size());
    header.nodeArrayOffset = static_cast<uint32_t>(nodesOffset);
    header.entryArrayOffset = static_cast<uint32_t>(entriesOffset);
    header.maxDepth = ctx.actualMaxDepth;
    header.rootNodeIdx = 0;
    header._pad[0] = 0;
    header._pad[1] = 0;
    
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + nodesOffset, ctx.nodes.data(), nodesSize);
    std::memcpy(buffer.data() + entriesOffset, sortedEntries.data(), entriesSize);
    
    // 统计
    uint32_t leafCount = 0;
    for (const auto& node : ctx.nodes) {
        if (node.isLeaf()) leafCount++;
    }
    
    lastStats_.nodeCount = static_cast<uint32_t>(ctx.nodes.size());
    lastStats_.leafCount = leafCount;
    lastStats_.internalCount = static_cast<uint32_t>(ctx.nodes.size()) - leafCount;
    lastStats_.maxDepth = ctx.actualMaxDepth;
    lastStats_.entryCount = static_cast<uint32_t>(sortedEntries.size());
    lastStats_.totalBytes = totalSize;
    
    return buffer;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
