/**
 * @file biome_bvh_glsl.h
 * @brief BiomeSearchTree Quantized BVH GPU GLSL 代码生成
 *
 * 为 IR 编译器提供 BiomeSearchTree BVH 搜索的 GLSL 代码。
 *
 * BVH 特性:
 * 1. 32 字节节点，包含 7D 量化边界框
 * 2. SAH 构建，最小化子树重叠
 * 3. 距离有序遍历，最大化剪枝效率
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>

namespace crust
{
  namespace gpu
  {

    /**
     * @brief 获取 BiomeSearchTree BVH GLSL 绑定声明
     * @param bindingBase 起始绑定索引
     * @return GLSL 代码字符串
     */
    inline std::string getBiomeBVHBindings(int bindingBase = 5)
    {
      return R"GLSL(
// ============================================================================
// BiomeSearchTree Quantized BVH 数据绑定
// ============================================================================

// 缓冲区布局:
// [GpuBVHHeader: 32 bytes]
// [GpuBVHNode[nodeCount]: nodeCount × 32 bytes]
// [padding to 16-byte align]
// [GpuBVHLeafEntry[entryCount]: entryCount × 32 bytes]
//
// BVH 节点 (32 bytes = 2×uvec4):
//   uvec4[0]: boxMin0-2, boxMax0-2 (uint16×6) + config (uint32)
//   uvec4[1]: boxMin3-5, boxMax3-5 (uint16×6) + offsetMin (uint16) + childOrSize (uint16)
//
//   config: bits[0] = isLeaf, bits[1:31] = leftChild/bucketStart
//   childOrSize: rightChildIdx (内部节点) / bucketSize (叶子节点)
//
// BVH 叶子条目 (32 bytes):
//   int16 paramMin[7]  (14 bytes)
//   int16 paramMax[7]  (14 bytes)
//   uint16 biomeId     (2 bytes)
//   uint16 pad         (2 bytes)

layout(set = 0, binding = )GLSL" +
             std::to_string(bindingBase) + R"GLSL() readonly buffer BiomeBVHData {
    uint nodeCount;
    uint entryCount;
    uint nodeArrayOffset;
    uint entryArrayOffset;
    uint maxDepth;
    uint rootNodeIdx;
    uint _headerPad[2];
    uint data[];  // BVHNode[] + BVHLeafEntry[] 连续存储
} uBiomeBVH;

)GLSL";
    }

    /**
     * @brief 获取 BiomeSearchTree BVH GLSL 辅助函数
     * @return GLSL 代码字符串
     */
    inline std::string getBiomeBVHHelperFunctions()
    {
      return R"GLSL(
// ============================================================================
// BiomeSearchTree BVH 辅助函数
// ============================================================================

// BVH 节点结构 (从 2×uvec4 解码)
struct BVHNode {
    int boxMin[7];   // 6D bbox min + offset min
    int boxMax[6];   // 6D bbox max
    bool isLeaf;
    uint leftChildOrBucketStart;
    uint rightChildOrBucketSize;
};

// 读取 BVH 节点
BVHNode readBVHNode(uint nodeIdx) {
    BVHNode node;
    
    // nodeArrayOffset 是绝对字节偏移，需减去 header 大小（32 bytes = 8 uints）
    uint baseOffset = uBiomeBVH.nodeArrayOffset / 4u - 8u;
    uint idx = baseOffset + nodeIdx * 8u;  // 32 bytes = 8 uints
    
    // 读取 8 个 uint
    uint w0 = uBiomeBVH.data[idx + 0u];
    uint w1 = uBiomeBVH.data[idx + 1u];
    uint w2 = uBiomeBVH.data[idx + 2u];
    uint config = uBiomeBVH.data[idx + 3u];
    uint w4 = uBiomeBVH.data[idx + 4u];
    uint w5 = uBiomeBVH.data[idx + 5u];
    uint w6 = uBiomeBVH.data[idx + 6u];
    uint w7 = uBiomeBVH.data[idx + 7u];
    
    // 解码边界框 (uint16 -> int, 减去 32768)
    node.boxMin[0] = int(w0 & 0xFFFFu) - 32768;
    node.boxMax[0] = int(w0 >> 16u) - 32768;
    node.boxMin[1] = int(w1 & 0xFFFFu) - 32768;
    node.boxMax[1] = int(w1 >> 16u) - 32768;
    node.boxMin[2] = int(w2 & 0xFFFFu) - 32768;
    node.boxMax[2] = int(w2 >> 16u) - 32768;
    
    node.boxMin[3] = int(w4 & 0xFFFFu) - 32768;
    node.boxMax[3] = int(w4 >> 16u) - 32768;
    node.boxMin[4] = int(w5 & 0xFFFFu) - 32768;
    node.boxMax[4] = int(w5 >> 16u) - 32768;
    node.boxMin[5] = int(w6 & 0xFFFFu) - 32768;
    node.boxMax[5] = int(w6 >> 16u) - 32768;
    
    // 第 7 维 (offset min) 和 childOrSize
    node.boxMin[6] = int(w7 & 0xFFFFu) - 32768;
    node.rightChildOrBucketSize = (w7 >> 16u);
    
    // 解码 config
    node.isLeaf = (config & 1u) != 0u;
    node.leftChildOrBucketStart = config >> 1u;
    
    return node;
}

// 读取叶子条目参数
int bvhGetParamMin(uint entryIdx, int dim) {
    // entryArrayOffset 是绝对字节偏移，需减去 header 大小（32 bytes = 8 uints）
    uint baseOffset = uBiomeBVH.entryArrayOffset / 4u - 8u;
    uint entryOffset = baseOffset + entryIdx * 8u;  // 32 bytes = 8 uints
    
    uint wordIdx = uint(dim) / 2u;
    bool isLow = (uint(dim) & 1u) == 0u;
    
    uint word = uBiomeBVH.data[entryOffset + wordIdx];
    int val = isLow ? int(word & 0xFFFFu) : int(word >> 16u);
    
    return (val >= 32768) ? (val - 65536) : val;
}

int bvhGetParamMax(uint entryIdx, int dim) {
    return bvhGetParamMin(entryIdx, dim + 7);
}

uint bvhGetBiomeId(uint entryIdx) {
    // entryArrayOffset 是绝对字节偏移，需减去 header 大小（32 bytes = 8 uints）
    uint baseOffset = uBiomeBVH.entryArrayOffset / 4u - 8u;
    uint entryOffset = baseOffset + entryIdx * 8u;
    return uBiomeBVH.data[entryOffset + 7u] & 0xFFFFu;
}

// 计算点到 7D 边界框的最小距离平方（无分支）
uint bvhBoxDistance(BVHNode node, int climate[7]) {
    uint dist = 0u;
    
    // 前 6 维（无分支距离计算）
    for (int dim = 0; dim < 6; dim++) {
        int target = climate[dim];
        int boxMin = node.boxMin[dim];
        int boxMax = node.boxMax[dim];
        
        // 无分支: d = max(0, boxMin - target) + max(0, target - boxMax)
        int d = max(0, boxMin - target) + max(0, target - boxMax);
        d = clamp(d, -20000, 20000);
        dist += uint(d * d);
    }
    
    // 第 7 维 (offset): 距离下界 = min_offset^2
    int offsetMin = node.boxMin[6];
    if (offsetMin > 0) {
        dist += uint(offsetMin * offsetMin);
    }
    
    return dist;
}

// 计算 entry 的 fitness（无分支）
uint bvhCalcFitness(int climate[7], uint entryIdx) {
    uint fitness = 0u;
    
    for (int dim = 0; dim < 6; dim++) {
        int target = climate[dim];
        int pMin = bvhGetParamMin(entryIdx, dim);
        int pMax = bvhGetParamMax(entryIdx, dim);
        
        // 无分支: dist = max(0, pMin - target) + max(0, target - pMax)
        int dist = max(0, pMin - target) + max(0, target - pMax);
        dist = clamp(dist, -20000, 20000);
        fitness += uint(dist * dist);
    }
    
    // offset 维度
    int offset = bvhGetParamMin(entryIdx, 6);
    if (offset > 0) {
        fitness += uint(offset * offset);
    }
    
    return fitness;
}

)GLSL";
    }

    /**
     * @brief 获取 BiomeSearchTree BVH 主搜索函数
     * @param maxStackSize 最大栈深度 (推荐 32)
     * @return GLSL 代码字符串
     */
    inline std::string getBiomeBVHMainSearch(int maxStackSize = 32)
    {
      return R"GLSL(
// ============================================================================
// BVH 搜索函数 (带剪枝和距离有序遍历)
// ============================================================================

uint findBiomeBVH(int climate[7]) {
    // 栈
    uint stack[)GLSL" +
             std::to_string(maxStackSize) + R"GLSL(];
    int stackPtr = 0;
    
    stack[stackPtr++] = uBiomeBVH.rootNodeIdx;
    
    uint bestBiome = 0u;
    uint bestFitness = 0xFFFFFFFFu;
    
    while (stackPtr > 0) {
        uint nodeIdx = stack[--stackPtr];
        BVHNode node = readBVHNode(nodeIdx);
        
        // 剪枝: 边界框距离 >= 当前最优
        uint boxDist = bvhBoxDistance(node, climate);
        if (boxDist >= bestFitness) continue;
        
        if (node.isLeaf) {
            // 叶子节点: 遍历 bucket
            uint bucketStart = node.leftChildOrBucketStart;
            uint bucketSize = node.rightChildOrBucketSize;
            
            for (uint i = 0u; i < bucketSize; i++) {
                uint entryIdx = bucketStart + i;
                uint fit = bvhCalcFitness(climate, entryIdx);
                
                if (fit < bestFitness) {
                    bestFitness = fit;
                    bestBiome = bvhGetBiomeId(entryIdx);
                }
            }
        } else {
            // 内部节点：无分支排序后压栈
            uint leftChild = node.leftChildOrBucketStart;
            uint rightChild = node.rightChildOrBucketSize;
            
            BVHNode leftNode = readBVHNode(leftChild);
            BVHNode rightNode = readBVHNode(rightChild);
            
            uint leftDist = bvhBoxDistance(leftNode, climate);
            uint rightDist = bvhBoxDistance(rightNode, climate);
            
            // 无分支确定 near/far (条件选择编译为 CMOV)
            bool leftNear = leftDist <= rightDist;
            uint nearChild = leftNear ? leftChild : rightChild;
            uint farChild  = leftNear ? rightChild : leftChild;
            uint nearDist  = leftNear ? leftDist : rightDist;
            uint farDist   = leftNear ? rightDist : leftDist;
            
            // 统一压栈逻辑：先远后近（近的先弹出）
            if (farDist < bestFitness && stackPtr < )GLSL" +
             std::to_string(maxStackSize) + R"GLSL() {
                stack[stackPtr++] = farChild;
            }
            if (nearDist < bestFitness && stackPtr < )GLSL" +
             std::to_string(maxStackSize) + R"GLSL() {
                stack[stackPtr++] = nearChild;
            }
        }
    }
    
    return bestBiome;
}

)GLSL";
    }

    /**
     * @brief 获取完整的 BVH GLSL 代码 (用于嵌入 IR 编译器)
     * @param bindingBase 绑定索引
     * @param maxStackSize 栈大小
     * @return 完整的 GLSL 代码
     */
    inline std::string getBiomeBVHFullGLSL(int bindingBase = 5, int maxStackSize = 32)
    {
      return getBiomeBVHBindings(bindingBase) +
             getBiomeBVHHelperFunctions() +
             getBiomeBVHMainSearch(maxStackSize);
    }

    /**
     * @brief 获取独立的 BiomeBVH 测试 Compute Shader
     *
     * 用于 BiomeBVHGpuExecutor，不依赖 IR 编译器。
     *
     * @param maxStackSize 栈大小
     * @return 完整的可编译 GLSL compute shader
     */
    inline std::string getBiomeBVHTestShader(int maxStackSize = 32)
    {
      return R"GLSL(#version 450

layout(local_size_x = 64) in;

// ============================================================================
// Bindings
// ============================================================================

// Binding 0: 输入气候参数 (每个点 7 个 int)
layout(set = 0, binding = 0) readonly buffer InputData {
    int climates[];  // [pointIdx * 7 + dim]
} uInput;

// Binding 1: 输出 biome ID
layout(set = 0, binding = 1) writeonly buffer OutputData {
    uint biomeIds[];
} uOutput;

// Binding 2: BVH 数据
layout(set = 0, binding = 2) readonly buffer BiomeBVHData {
    uint nodeCount;
    uint entryCount;
    uint nodeArrayOffset;
    uint entryArrayOffset;
    uint maxDepth;
    uint rootNodeIdx;
    uint _headerPad[2];
    uint data[];
} uBiomeBVH;

// ============================================================================
// BVH 节点结构
// ============================================================================

struct BVHNode {
    int boxMin[7];
    int boxMax[6];
    bool isLeaf;
    uint leftChildOrBucketStart;
    uint rightChildOrBucketSize;
};

// 读取 BVH 节点
BVHNode readBVHNode(uint nodeIdx) {
    BVHNode node;
    
    // nodeArrayOffset 是从 buffer 开始的绝对字节偏移
    // data[] 从 header 后开始（header = 32 bytes = 8 uints）
    // 所以 data[0] 对应 buffer[32]
    // 正确索引 = (nodeArrayOffset - 32) / 4 = nodeArrayOffset / 4 - 8
    uint baseOffset = uBiomeBVH.nodeArrayOffset / 4u - 8u;
    uint idx = baseOffset + nodeIdx * 8u;
    
    uint w0 = uBiomeBVH.data[idx + 0u];
    uint w1 = uBiomeBVH.data[idx + 1u];
    uint w2 = uBiomeBVH.data[idx + 2u];
    uint config = uBiomeBVH.data[idx + 3u];
    uint w4 = uBiomeBVH.data[idx + 4u];
    uint w5 = uBiomeBVH.data[idx + 5u];
    uint w6 = uBiomeBVH.data[idx + 6u];
    uint w7 = uBiomeBVH.data[idx + 7u];
    
    node.boxMin[0] = int(w0 & 0xFFFFu) - 32768;
    node.boxMax[0] = int(w0 >> 16u) - 32768;
    node.boxMin[1] = int(w1 & 0xFFFFu) - 32768;
    node.boxMax[1] = int(w1 >> 16u) - 32768;
    node.boxMin[2] = int(w2 & 0xFFFFu) - 32768;
    node.boxMax[2] = int(w2 >> 16u) - 32768;
    
    node.boxMin[3] = int(w4 & 0xFFFFu) - 32768;
    node.boxMax[3] = int(w4 >> 16u) - 32768;
    node.boxMin[4] = int(w5 & 0xFFFFu) - 32768;
    node.boxMax[4] = int(w5 >> 16u) - 32768;
    node.boxMin[5] = int(w6 & 0xFFFFu) - 32768;
    node.boxMax[5] = int(w6 >> 16u) - 32768;
    
    node.boxMin[6] = int(w7 & 0xFFFFu) - 32768;
    node.rightChildOrBucketSize = (w7 >> 16u);
    
    node.isLeaf = (config & 1u) != 0u;
    node.leftChildOrBucketStart = config >> 1u;
    
    return node;
}

// 读取叶子条目参数
int bvhGetParamMin(uint entryIdx, int dim) {
    // entryArrayOffset 是绝对字节偏移，需减去 header 大小（32 bytes = 8 uints）
    uint baseOffset = uBiomeBVH.entryArrayOffset / 4u - 8u;
    uint entryOffset = baseOffset + entryIdx * 8u;
    
    uint wordIdx = uint(dim) / 2u;
    bool isLow = (uint(dim) & 1u) == 0u;
    
    uint word = uBiomeBVH.data[entryOffset + wordIdx];
    int val = isLow ? int(word & 0xFFFFu) : int(word >> 16u);
    
    return (val >= 32768) ? (val - 65536) : val;
}

int bvhGetParamMax(uint entryIdx, int dim) {
    return bvhGetParamMin(entryIdx, dim + 7);
}

uint bvhGetBiomeId(uint entryIdx) {
    // entryArrayOffset 是绝对字节偏移，需减去 header 大小（32 bytes = 8 uints）
    uint baseOffset = uBiomeBVH.entryArrayOffset / 4u - 8u;
    uint entryOffset = baseOffset + entryIdx * 8u;
    return uBiomeBVH.data[entryOffset + 7u] & 0xFFFFu;
}

// 计算点到 7D 边界框的最小距离平方 (无分支版本)
uint bvhBoxDistance(BVHNode node, int climate[7]) {
    uint dist = 0u;
    
    // 优化: 使用 max() 消除分支
    // 点到区间距离 = max(0, min-p) + max(0, p-max)
    for (int dim = 0; dim < 6; dim++) {
        int target = climate[dim];
        int bMin = node.boxMin[dim];
        int bMax = node.boxMax[dim];
        
        // 无分支距离计算
        int d = max(0, bMin - target) + max(0, target - bMax);
        dist += uint(d * d);
    }
    
    // 第 7 维 (offset): 只有正向距离
    int offsetMin = node.boxMin[6];
    dist += uint(max(0, offsetMin) * max(0, offsetMin));
    
    return dist;
}

// 计算 entry 的 fitness (无分支版本)
uint bvhCalcFitness(int climate[7], uint entryIdx) {
    uint fitness = 0u;
    
    for (int dim = 0; dim < 6; dim++) {
        int target = climate[dim];
        int pMin = bvhGetParamMin(entryIdx, dim);
        int pMax = bvhGetParamMax(entryIdx, dim);
        
        // 无分支距离计算
        int dist = max(0, pMin - target) + max(0, target - pMax);
        fitness += uint(dist * dist);
    }
    
    // offset 维度
    int offset = bvhGetParamMin(entryIdx, 6);
    fitness += uint(max(0, offset) * max(0, offset));
    
    return fitness;
}

// ============================================================================
// BVH 搜索
// ============================================================================

uint findBiomeBVH(int climate[7]) {
    uint stack[)GLSL" +
             std::to_string(maxStackSize) + R"GLSL(];
    int stackPtr = 0;
    
    stack[stackPtr++] = uBiomeBVH.rootNodeIdx;
    
    uint bestBiome = 0u;
    uint bestFitness = 0xFFFFFFFFu;
    
    while (stackPtr > 0) {
        uint nodeIdx = stack[--stackPtr];
        BVHNode node = readBVHNode(nodeIdx);
        
        uint boxDist = bvhBoxDistance(node, climate);
        if (boxDist >= bestFitness) continue;
        
        if (node.isLeaf) {
            uint bucketStart = node.leftChildOrBucketStart;
            uint bucketSize = node.rightChildOrBucketSize;
            
            for (uint i = 0u; i < bucketSize; i++) {
                uint entryIdx = bucketStart + i;
                uint fit = bvhCalcFitness(climate, entryIdx);
                
                if (fit < bestFitness) {
                    bestFitness = fit;
                    bestBiome = bvhGetBiomeId(entryIdx);
                }
            }
        } else {
            // 内部节点：无分支排序后压栈
            uint leftChild = node.leftChildOrBucketStart;
            uint rightChild = node.rightChildOrBucketSize;
            
            BVHNode leftNode = readBVHNode(leftChild);
            BVHNode rightNode = readBVHNode(rightChild);
            
            uint leftDist = bvhBoxDistance(leftNode, climate);
            uint rightDist = bvhBoxDistance(rightNode, climate);
            
            // 无分支确定 near/far (条件选择编译为 CMOV)
            bool leftNear = leftDist <= rightDist;
            uint nearChild = leftNear ? leftChild : rightChild;
            uint farChild  = leftNear ? rightChild : leftChild;
            uint nearDist  = leftNear ? leftDist : rightDist;
            uint farDist   = leftNear ? rightDist : leftDist;
            
            // 统一压栈逻辑：先远后近（近的先弹出）
            if (farDist < bestFitness && stackPtr < )GLSL" +
             std::to_string(maxStackSize) + R"GLSL() {
                stack[stackPtr++] = farChild;
            }
            if (nearDist < bestFitness && stackPtr < )GLSL" +
             std::to_string(maxStackSize) + R"GLSL() {
                stack[stackPtr++] = nearChild;
            }
        }
    }
    
    return bestBiome;
}

// ============================================================================
// Main
// ============================================================================

void main() {
    uint idx = gl_GlobalInvocationID.x;
    
    // 读取气候参数
    int climate[7];
    climate[0] = uInput.climates[idx * 7u + 0u];
    climate[1] = uInput.climates[idx * 7u + 1u];
    climate[2] = uInput.climates[idx * 7u + 2u];
    climate[3] = uInput.climates[idx * 7u + 3u];
    climate[4] = uInput.climates[idx * 7u + 4u];
    climate[5] = uInput.climates[idx * 7u + 5u];
    climate[6] = uInput.climates[idx * 7u + 6u];
    
    // 搜索 BVH
    uint biome = findBiomeBVH(climate);
    
    // 写入结果
    uOutput.biomeIds[idx] = biome;
}
)GLSL";
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
