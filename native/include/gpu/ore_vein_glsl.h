/**
 * @file ore_vein_glsl.h
 * @brief OreVeinifier 系统 GPU GLSL 代码生成
 * 
 * 实现 Minecraft OreVeinifier (大型矿脉) 系统的 GPU 版本。
 * 
 * OreVeinifier 系统特性:
 * 1. 两种矿脉类型: 铜矿脉 (Y: 0-50) 和铁矿脉 (Y: -60 to -8)
 * 2. veinToggle 控制矿脉类型和强度
 * 3. veinRidged 控制矿脉形状
 * 4. veinGap 控制矿石密度
 * 5. positionalRandom 控制随机稀疏化
 * 
 * 依赖的 DensityFunctions (IR):
 * - veinToggle (IR 13): 矿脉类型切换 (>0 铜, <0 铁)
 * - veinRidged (IR 14): 矿脉形状/边界
 * - veinGap (IR 15): 矿石间隙
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>

namespace crust {
namespace gpu {

// ============================================================================
// OreVein 配置
// ============================================================================

/**
 * @brief OreVein 系统配置
 */
struct OreVeinConfig {
    // 矿脉类型 Y 范围 (Minecraft 原版固定值)
    static constexpr int COPPER_MIN_Y = 0;
    static constexpr int COPPER_MAX_Y = 50;
    static constexpr int IRON_MIN_Y = -60;
    static constexpr int IRON_MAX_Y = -8;
    
    // 阈值常量
    static constexpr float VEININESS_THRESHOLD = 0.4f;
    static constexpr float EDGE_ROUNDOFF_BEGIN = 20.0f;
    static constexpr float MAX_EDGE_ROUNDOFF = 0.2f;
    static constexpr float VEIN_SOLIDNESS = 0.7f;
    static constexpr float MIN_RICHNESS = 0.1f;
    static constexpr float MAX_RICHNESS = 0.3f;
    static constexpr float MAX_RICHNESS_THRESHOLD = 0.6f;
    static constexpr float CHANCE_OF_RAW_ORE_BLOCK = 0.02f;
    static constexpr float SKIP_ORE_IF_GAP_NOISE_IS_BELOW = -0.3f;
    
    // SSBO binding 索引
    uint32_t oreVeinOutputBinding = 11;
};

// ============================================================================
// GLSL 代码生成函数
// ============================================================================

/**
 * @brief 获取 OreVein GLSL 常量定义
 */
inline std::string getOreVeinConstants() {
    return R"GLSL(
// ============================================================================
// OreVein 常量定义 (Minecraft 原版固定值)
// ============================================================================

// 矿脉类型 Y 范围
const int COPPER_MIN_Y = 0;
const int COPPER_MAX_Y = 50;
const int IRON_MIN_Y = -60;
const int IRON_MAX_Y = -8;

// 阈值常量 (来自 OreVeinifier.java)
const float VEININESS_THRESHOLD = 0.4;
const float EDGE_ROUNDOFF_BEGIN = 20.0;
const float MAX_EDGE_ROUNDOFF = 0.2;
const float VEIN_SOLIDNESS = 0.7;
const float MIN_RICHNESS = 0.1;
const float MAX_RICHNESS = 0.3;
const float MAX_RICHNESS_THRESHOLD = 0.6;
const float CHANCE_OF_RAW_ORE_BLOCK = 0.02;
const float SKIP_ORE_IF_GAP_NOISE_IS_BELOW = -0.3;

// 输出方块类型 (用于后续映射到实际方块ID)
const uint VEIN_NONE = 0u;           // 不生成矿脉
const uint VEIN_COPPER_ORE = 1u;     // 铜矿石 (copper_ore)
const uint VEIN_COPPER_RAW = 2u;     // 粗铜块 (raw_copper_block)
const uint VEIN_GRANITE = 3u;        // 花岗岩 (granite) - 铜矿脉填充
const uint VEIN_IRON_ORE = 4u;       // 深层铁矿石 (deepslate_iron_ore)
const uint VEIN_IRON_RAW = 5u;       // 粗铁块 (raw_iron_block)
const uint VEIN_TUFF = 6u;           // 凝灰岩 (tuff) - 铁矿脉填充

)GLSL";
}

/**
 * @brief 获取 OreVein 随机数函数
 * 
 * 使用简化的 32 位哈希，生成 [0, 1) 范围的 float
 */
inline std::string getOreVeinRandom() {
    return R"GLSL(
// ============================================================================
// OreVein 随机数生成 (简化版 positionalRandom)
// ============================================================================

// 简化的位置哈希 (与 Aquifer 类似，但更轻量)
uint oreVeinHash(int x, int y, int z, uint seed) {
    uint h = uint(x) * 374761393u;
    h = (h + uint(y) * 668265263u) ^ seed;
    h = (h + uint(z) * 1274126177u);
    h ^= h >> 16;
    h *= 2654435769u;
    h ^= h >> 16;
    return h;
}

// 生成 [0, 1) 范围的 float (模拟 nextFloat)
float oreVeinNextFloat(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    word = (word >> 22u) ^ word;
    return float(word) / 4294967296.0;  // 2^32
}

// 为给定位置创建 RNG 状态
uint oreVeinCreateRNG(int x, int y, int z, uint worldSeed) {
    return oreVeinHash(x, y, z, worldSeed);
}

)GLSL";
}

/**
 * @brief 获取矿脉类型计算函数
 * 
 * 根据 veinToggle 值和 Y 坐标判断矿脉类型
 */
inline std::string getOreVeinTypeCalc() {
    return R"GLSL(
// ============================================================================
// 矿脉类型计算
// ============================================================================

// 矿脉类型枚举
const uint VEIN_TYPE_NONE = 0u;
const uint VEIN_TYPE_COPPER = 1u;
const uint VEIN_TYPE_IRON = 2u;

// 判断矿脉类型和有效性
// 返回: 0 = 无效, 1 = 铜, 2 = 铁
uint getVeinType(float veinToggle, int blockY) {
    // veinToggle > 0 表示铜矿脉, < 0 表示铁矿脉
    bool isCopper = veinToggle > 0.0;
    
    int minY = isCopper ? COPPER_MIN_Y : IRON_MIN_Y;
    int maxY = isCopper ? COPPER_MAX_Y : IRON_MAX_Y;
    
    // Y 范围检查
    if (blockY < minY || blockY > maxY) {
        return VEIN_TYPE_NONE;
    }
    
    return isCopper ? VEIN_TYPE_COPPER : VEIN_TYPE_IRON;
}

// 计算到 Y 边界的最小距离 (用于边缘衰减)
int getEdgeDistance(uint veinType, int blockY) {
    if (veinType == VEIN_TYPE_COPPER) {
        int toMax = COPPER_MAX_Y - blockY;
        int toMin = blockY - COPPER_MIN_Y;
        return min(toMax, toMin);
    } else if (veinType == VEIN_TYPE_IRON) {
        int toMax = IRON_MAX_Y - blockY;
        int toMin = blockY - IRON_MIN_Y;
        return min(toMax, toMin);
    }
    return 0;
}

// clampedMap: 与 Java Mth.clampedMap 一致
// map value from [inMin, inMax] to [outMin, outMax], clamped
float clampedMap(float value, float inMin, float inMax, float outMin, float outMax) {
    float t = clamp((value - inMin) / (inMax - inMin), 0.0, 1.0);
    return mix(outMin, outMax, t);
}

)GLSL";
}

/**
 * @brief 获取 OreVein 主计算函数
 * 
 * 实现完整的矿脉判断逻辑
 */
inline std::string getOreVeinMainFunction() {
    return R"GLSL(
// ============================================================================
// OreVein 主计算函数
// ============================================================================

// 计算矿脉方块类型
// 
// 输入:
//   blockX, blockY, blockZ: 方块坐标
//   veinToggle: veinToggle 噪声值 (IR 13)
//   veinRidged: veinRidged 噪声值 (IR 14)
//   veinGap: veinGap 噪声值 (IR 15)
//   worldSeed: 世界种子 (用于随机数)
// 
// 返回:
//   VEIN_NONE (0) = 不生成矿脉
//   VEIN_COPPER_ORE (1) = 铜矿石
//   VEIN_COPPER_RAW (2) = 粗铜块
//   VEIN_GRANITE (3) = 花岗岩
//   VEIN_IRON_ORE (4) = 深层铁矿石
//   VEIN_IRON_RAW (5) = 粗铁块
//   VEIN_TUFF (6) = 凝灰岩
uint computeOreVein(
    int blockX, int blockY, int blockZ,
    float veinToggle,
    float veinRidged,
    float veinGap,
    uint worldSeed
) {
    // 1. 判断矿脉类型
    uint veinType = getVeinType(veinToggle, blockY);
    if (veinType == VEIN_TYPE_NONE) {
        return VEIN_NONE;
    }
    
    // 2. 计算矿脉强度 (取绝对值)
    float veininess = abs(veinToggle);
    
    // 3. 边缘衰减
    int edgeDist = getEdgeDistance(veinType, blockY);
    float edgeRoundoff = clampedMap(float(edgeDist), 0.0, EDGE_ROUNDOFF_BEGIN, -MAX_EDGE_ROUNDOFF, 0.0);
    
    // 4. 强度检查: veininess + edgeRoundoff < 0.4 则跳过
    if (veininess + edgeRoundoff < VEININESS_THRESHOLD) {
        return VEIN_NONE;
    }
    
    // 5. 随机稀疏化 (30% 的点直接跳过)
    uint rng = oreVeinCreateRNG(blockX, blockY, blockZ, worldSeed);
    float rand1 = oreVeinNextFloat(rng);
    if (rand1 > VEIN_SOLIDNESS) {
        return VEIN_NONE;
    }
    
    // 6. veinRidged 检查 (矿脉形状边界)
    if (veinRidged >= 0.0) {
        return VEIN_NONE;
    }
    
    // 7. 矿石富集度计算
    // richness = clampedMap(veininess, 0.4, 0.6, 0.1, 0.3)
    float richness = clampedMap(veininess, VEININESS_THRESHOLD, MAX_RICHNESS_THRESHOLD, MIN_RICHNESS, MAX_RICHNESS);
    
    // 8. 判断是矿石还是填充物
    float rand2 = oreVeinNextFloat(rng);
    
    if (rand2 < richness && veinGap > SKIP_ORE_IF_GAP_NOISE_IS_BELOW) {
        // 生成矿石
        float rand3 = oreVeinNextFloat(rng);
        if (rand3 < CHANCE_OF_RAW_ORE_BLOCK) {
            // 2% 概率生成粗矿块
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_RAW : VEIN_IRON_RAW;
        } else {
            // 98% 概率生成矿石
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_ORE : VEIN_IRON_ORE;
        }
    } else {
        // 生成填充物 (花岗岩/凝灰岩)
        return (veinType == VEIN_TYPE_COPPER) ? VEIN_GRANITE : VEIN_TUFF;
    }
}

)GLSL";
}

/**
 * @brief 获取批量处理版本 (用于整个 Section)
 * 
 * 适用于 compute shader，处理整个 Section 的矿脉计算
 */
inline std::string getOreVeinBatchFunction() {
    return R"GLSL(
// ============================================================================
// OreVein 批量计算 (Compute Shader 入口)
// ============================================================================

// 用于批量处理时的条件检查
// 只有当 finalDensity > 0 (实心方块) 时才考虑矿脉替换
// 
// 返回: true = 需要检查矿脉, false = 跳过
bool shouldCheckOreVein(float finalDensity, int blockY) {
    // 只在实心方块位置考虑矿脉
    if (finalDensity <= 0.0) {
        return false;
    }
    
    // 快速 Y 范围检查 (矿脉只在 -60 到 50 之间)
    if (blockY < IRON_MIN_Y || blockY > COPPER_MAX_Y) {
        return false;
    }
    
    return true;
}

// 将矿脉类型转换为方块 ID
// 需要外部提供方块 ID 映射
// 这是一个模板函数，实际 ID 由调用者定义
/*
uint oreVeinToBlockId(uint veinResult, uint stoneBlockId) {
    switch (veinResult) {
        case VEIN_NONE:       return stoneBlockId;  // 保持原方块
        case VEIN_COPPER_ORE: return BLOCK_COPPER_ORE;
        case VEIN_COPPER_RAW: return BLOCK_RAW_COPPER_BLOCK;
        case VEIN_GRANITE:    return BLOCK_GRANITE;
        case VEIN_IRON_ORE:   return BLOCK_DEEPSLATE_IRON_ORE;
        case VEIN_IRON_RAW:   return BLOCK_RAW_IRON_BLOCK;
        case VEIN_TUFF:       return BLOCK_TUFF;
        default:              return stoneBlockId;
    }
}
*/

)GLSL";
}

/**
 * @brief 获取完整的 OreVein GLSL 库代码
 * 
 * 依赖:
 * - veinToggle 噪声值 (由 IR 编译器计算)
 * - veinRidged 噪声值 (由 IR 编译器计算)
 * - veinGap 噪声值 (由 IR 编译器计算)
 * 
 * 使用方式:
 * 1. 在 compute shader 中导入此库
 * 2. 计算 veinToggle, veinRidged, veinGap 噪声值
 * 3. 调用 computeOreVein() 获取方块类型
 * 4. 根据返回值替换方块
 */
inline std::string getOreVeinLibraryGLSL() {
    return getOreVeinConstants() +
           getOreVeinRandom() +
           getOreVeinTypeCalc() +
           getOreVeinMainFunction() +
           getOreVeinBatchFunction();
}

// ============================================================================
// 方块 ID 映射参考 (需要与 Java 端同步)
// ============================================================================

/**
 * @brief 默认方块 ID 常量 (示例，实际值需要从运行时获取)
 * 
 * 这些 ID 需要在初始化时从 Minecraft 的 Block Registry 获取
 */
struct OreVeinBlockIds {
    uint32_t copperOre = 0;        // minecraft:copper_ore
    uint32_t rawCopperBlock = 0;   // minecraft:raw_copper_block
    uint32_t granite = 0;          // minecraft:granite
    uint32_t deepslateIronOre = 0; // minecraft:deepslate_iron_ore
    uint32_t rawIronBlock = 0;     // minecraft:raw_iron_block
    uint32_t tuff = 0;             // minecraft:tuff
    
    // 生成 GLSL 常量定义
    std::string toGLSL() const {
        std::ostringstream ss;
        ss << "// 方块 ID 常量 (运行时初始化)\n";
        ss << "const uint BLOCK_COPPER_ORE = " << copperOre << "u;\n";
        ss << "const uint BLOCK_RAW_COPPER_BLOCK = " << rawCopperBlock << "u;\n";
        ss << "const uint BLOCK_GRANITE = " << granite << "u;\n";
        ss << "const uint BLOCK_DEEPSLATE_IRON_ORE = " << deepslateIronOre << "u;\n";
        ss << "const uint BLOCK_RAW_IRON_BLOCK = " << rawIronBlock << "u;\n";
        ss << "const uint BLOCK_TUFF = " << tuff << "u;\n";
        return ss.str();
    }
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
