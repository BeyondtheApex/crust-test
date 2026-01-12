/**
 * @file block_generator.cpp
 * @brief GPU 方块生成器实现 - 阶段 2: 插值 + 方块决定
 */

#include "gpu/block_generator.h"
#include <sstream>
#include <iomanip>

namespace crust {
namespace gpu {

// ============================================================================
// 辅助函数
// ============================================================================

GpuBlockGenConfigUBO createBlockGenConfig(
    const DensitySamplingConfig& samplingConfig,
    int32_t seaLevel,
    int32_t minY,
    int32_t deepSlateY
) {
    GpuBlockGenConfigUBO config{};
    config.cellWidth = samplingConfig.cellWidth;
    config.cellHeight = samplingConfig.cellHeight;
    config.pointsX = samplingConfig.pointsX;
    config.pointsY = samplingConfig.pointsY;
    config.pointsZ = samplingConfig.pointsZ;
    config.strideY = samplingConfig.strideY;
    config.strideZ = samplingConfig.strideZ;
    config.totalPoints = samplingConfig.totalPoints;
    config.seaLevel = seaLevel;
    config.minY = minY;
    config.deepSlateY = deepSlateY;
    config._pad = 0;
    return config;
}

// ============================================================================
// BlockGeneratorCompiler
// ============================================================================

void BlockGeneratorCompiler::emit(const std::string& line) {
    m_code += line + "\n";
}

void BlockGeneratorCompiler::emitComment(const std::string& comment) {
    emit("// " + comment);
}

std::string BlockGeneratorCompiler::compile(
    const DensitySamplingConfig& samplingConfig,
    const BlockGenCompileOptions& options
) {
    m_code.clear();
    
    emitHeader();
    emitBindings();
    emitInterpolationFunctions();
    emitBlockDecisionFunction(options);
    emitMainFunction(samplingConfig);
    
    return m_code;
}

void BlockGeneratorCompiler::emitHeader() {
    emit("#version 450");
    emit("#extension GL_EXT_shader_explicit_arithmetic_types : enable");
    emit("");
    emitComment("========================================");
    emitComment(" 方块生成 Kernel (阶段 2)");
    emitComment(" 输入: 密度采样点 (75 floats/section)");
    emitComment(" 输出: 方块数据 (4096 bytes/section)");
    emitComment("========================================");
    emit("");
    
    // 工作组大小: 64 线程
    // 每线程处理 4 个 X 方向连续方块 × 16 个 Y 层 = 64 方块
    // 64 线程 × 64 方块 = 4096 方块 = 1 Section
    emit("layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;");
    emit("");
}

void BlockGeneratorCompiler::emitBindings() {
    emitComment("=== Bindings ===");
    emit("");
    
    // Section 坐标参数
    emit("layout(set = 0, binding = 0) uniform CoordParams {");
    emit("    ivec4 sectionWorldPos;  // (x, y, z, sectionIndex)");
    emit("} uCoord;");
    emit("");
    
    // 方块输出 (4096 bytes per section)
    emit("layout(set = 0, binding = 1) buffer BlockOutput {");
    emit("    uint blocks[];  // 打包的方块数据 (4 blocks per uint)");
    emit("} uBlockOutput;");
    emit("");
    
    // 方块生成配置
    emit("layout(set = 0, binding = 2) uniform BlockGenConfig {");
    emit("    uint cellWidth;");
    emit("    uint cellHeight;");
    emit("    uint pointsX;");
    emit("    uint pointsY;");
    emit("    uint pointsZ;");
    emit("    uint strideY;");
    emit("    uint strideZ;");
    emit("    uint totalPoints;");
    emit("    int seaLevel;");
    emit("    int minY;");
    emit("    int deepSlateY;");
    emit("    uint _pad;");
    emit("} uConfig;");
    emit("");
    
    // 密度采样输入 (来自阶段 1)
    emit("layout(set = 0, binding = 3) buffer DensitySamples {");
    emit("    float samples[];  // 每个 Section 有 totalPoints 个采样点");
    emit("} uDensity;");
    emit("");
}

void BlockGeneratorCompiler::emitInterpolationFunctions() {
    emitComment("=== 三线性插值函数 ===");
    emit("");
    
    // 获取采样点密度
    emit("// 获取采样点密度值");
    emit("// sectionOffset: 该 Section 在 uDensity 中的起始偏移");
    emit("// lx, ly, lz: 采样点的局部网格坐标 (0..pointsX-1, 0..pointsY-1, 0..pointsZ-1)");
    emit("float getSampleDensity(uint sectionOffset, uint lx, uint ly, uint lz) {");
    emit("    uint idx = sectionOffset + lz * uConfig.strideZ + ly * uConfig.strideY + lx;");
    emit("    return uDensity.samples[idx];");
    emit("}");
    emit("");
    
    // 三线性插值核心
    emit("// 三线性插值 - 输入 8 个角点值和插值因子");
    emit("float lerp3(float tx, float ty, float tz,");
    emit("           float v000, float v100, float v010, float v110,");
    emit("           float v001, float v101, float v011, float v111) {");
    emit("    // X 方向插值 (4 组)");
    emit("    float c00 = mix(v000, v100, tx);");
    emit("    float c10 = mix(v010, v110, tx);");
    emit("    float c01 = mix(v001, v101, tx);");
    emit("    float c11 = mix(v011, v111, tx);");
    emit("    // Y 方向插值 (2 组)");
    emit("    float c0 = mix(c00, c10, ty);");
    emit("    float c1 = mix(c01, c11, ty);");
    emit("    // Z 方向插值");
    emit("    return mix(c0, c1, tz);");
    emit("}");
    emit("");
    
    // 计算方块位置的密度
    emit("// 计算方块位置的插值密度");
    emit("// sectionOffset: Section 在 uDensity 中的起始偏移");
    emit("// bx, by, bz: 方块在 Section 内的局部坐标 (0..15)");
    emit("float getBlockDensity(uint sectionOffset, uint bx, uint by, uint bz) {");
    emit("    // 计算方块所在的单元格和插值因子");
    emit("    uint cellX = bx / uConfig.cellWidth;");
    emit("    uint cellY = by / uConfig.cellHeight;");
    emit("    uint cellZ = bz / uConfig.cellWidth;");
    emit("    ");
    emit("    float tx = float(bx % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    float ty = float(by % uConfig.cellHeight) / float(uConfig.cellHeight);");
    emit("    float tz = float(bz % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    ");
    emit("    // 获取 8 个角点的采样值");
    emit("    float v000 = getSampleDensity(sectionOffset, cellX,     cellY,     cellZ);");
    emit("    float v100 = getSampleDensity(sectionOffset, cellX + 1, cellY,     cellZ);");
    emit("    float v010 = getSampleDensity(sectionOffset, cellX,     cellY + 1, cellZ);");
    emit("    float v110 = getSampleDensity(sectionOffset, cellX + 1, cellY + 1, cellZ);");
    emit("    float v001 = getSampleDensity(sectionOffset, cellX,     cellY,     cellZ + 1);");
    emit("    float v101 = getSampleDensity(sectionOffset, cellX + 1, cellY,     cellZ + 1);");
    emit("    float v011 = getSampleDensity(sectionOffset, cellX,     cellY + 1, cellZ + 1);");
    emit("    float v111 = getSampleDensity(sectionOffset, cellX + 1, cellY + 1, cellZ + 1);");
    emit("    ");
    emit("    return lerp3(tx, ty, tz, v000, v100, v010, v110, v001, v101, v011, v111);");
    emit("}");
    emit("");
}

void BlockGeneratorCompiler::emitBlockDecisionFunction(const BlockGenCompileOptions& options) {
    emitComment("=== 方块类型常量 ===");
    emit("const uint BLOCK_AIR = 0u;");
    emit("const uint BLOCK_STONE = 1u;");
    emit("const uint BLOCK_WATER = 2u;");
    emit("const uint BLOCK_BEDROCK = 3u;");
    emit("const uint BLOCK_DEEPSLATE = 4u;");
    emit("");
    
    emitComment("=== 方块决定函数 (混合优化) ===");
    emitComment("利用 worldY 在同一 Y 层的 Uniform 特性");
    emitComment("分支条件对于相邻方块是一致的，不产生 Warp Divergence");
    emitComment("?: 运算符编译为 CSEL 指令，比纯数学更高效");
    emit("uint decideBlockType(float density, int worldY) {");
    emit("    // 基岩检测 (仅在最底层触发，极少发生)");
    emit("    if (worldY == uConfig.minY) return BLOCK_BEDROCK;");
    emit("    ");
    emit("    // 核心判断：固体 vs 非固体");
    emit("    bool isSolid = density > 0.0;");
    emit("    ");
    emit("    if (isSolid) {");
    emit("        // 固体分支: 石头 或 深板岩");
    emit("        // 同一 Y 层的方块类型完全一致，无 Warp Divergence");
    emit("        return (worldY < uConfig.deepSlateY) ? BLOCK_DEEPSLATE : BLOCK_STONE;");
    emit("    } else {");
    emit("        // 非固体分支: 空气 或 水");
    emit("        return (worldY < uConfig.seaLevel) ? BLOCK_WATER : BLOCK_AIR;");
    emit("    }");
    emit("}");
    emit("");
}

void BlockGeneratorCompiler::emitMainFunction(const DensitySamplingConfig& config) {
    emitComment("=== 主函数 (寄存器缓存优化版) ===");
    emit("void main() {");
    emit("    uint threadId = gl_GlobalInvocationID.x;");
    emit("    uint sectionIndex = gl_WorkGroupID.x;");
    emit("    ");
    emit("    // 线程映射: 64 threads cover 16 Z-rows * 4 X-groups");
    emit("    uint xGroup = threadId % 4u;       // 0..3");
    emit("    uint localZ = threadId / 4u;       // 0..15");
    emit("    uint baseX = xGroup * 4u;          // 0, 4, 8, 12");
    emit("    ");
    emit("    // 预计算偏移");
    emit("    uint sectionOffset = sectionIndex * uConfig.totalPoints;");
    emit("    int sectionWorldY = uCoord.sectionWorldPos.y;");
    emit("    ");
    emit("    // 预计算 X 和 Z 的 Cell 索引 (假设 cellWidth >= 4, 这一组 4 个方块在同一个 cell 内)");
    emit("    // 注意：如果 cellWidth < 4 (比如 2)，这个假设可能失效，但在 Minecraft 这种场景下通常 cellWidth >= 4");
    emit("    uint cellX = baseX / uConfig.cellWidth;");
    emit("    uint cellZ = localZ / uConfig.cellWidth;");
    emit("    ");
    emit("    // 预计算 X 和 Z 的插值因子 (这些对于 Y 循环是常数)");
    emit("    // 我们需要计算 4 个 block 的 tx");
    emit("    float tx0 = float((baseX + 0u) % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    float tx1 = float((baseX + 1u) % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    float tx2 = float((baseX + 2u) % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    float tx3 = float((baseX + 3u) % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    float tz  = float(localZ % uConfig.cellWidth) / float(uConfig.cellWidth);");
    emit("    ");
    emit("    // Y 循环");
    emit("    for (uint localY = 0u; localY < 16u; localY++) {");
    emit("        uint cellY = localY / uConfig.cellHeight;");
    emit("        float ty   = float(localY % uConfig.cellHeight) / float(uConfig.cellHeight);");
    emit("        ");
    emit("        // === 关键优化：只读取一次 8 个角点 ===");
    emit("        // 只要 cellWidth >= 4，这 4 个方块共享同样的 8 个角点");
    emit("        float v000 = getSampleDensity(sectionOffset, cellX,   cellY,   cellZ);");
    emit("        float v100 = getSampleDensity(sectionOffset, cellX+1, cellY,   cellZ);");
    emit("        float v010 = getSampleDensity(sectionOffset, cellX,   cellY+1, cellZ);");
    emit("        float v110 = getSampleDensity(sectionOffset, cellX+1, cellY+1, cellZ);");
    emit("        float v001 = getSampleDensity(sectionOffset, cellX,   cellY,   cellZ+1);");
    emit("        float v101 = getSampleDensity(sectionOffset, cellX+1, cellY,   cellZ+1);");
    emit("        float v011 = getSampleDensity(sectionOffset, cellX,   cellY+1, cellZ+1);");
    emit("        float v111 = getSampleDensity(sectionOffset, cellX+1, cellY+1, cellZ+1);");
    emit("        ");
    emit("        // 计算世界 Y");
    emit("        int worldY = sectionWorldY + int(localY);");
    emit("        uint packed = 0u;");
    emit("        ");
    emit("        // === 纯 ALU 插值 (无内存读取) ===");
    emit("        // Block 0");
    emit("        float d0 = lerp3(tx0, ty, tz, v000, v100, v010, v110, v001, v101, v011, v111);");
    emit("        packed |= decideBlockType(d0, worldY);"); // 移位操作移入 decide 函数或这里
    emit("        ");
    emit("        // Block 1");
    emit("        float d1 = lerp3(tx1, ty, tz, v000, v100, v010, v110, v001, v101, v011, v111);");
    emit("        packed |= (decideBlockType(d1, worldY) << 8u);");
    emit("        ");
    emit("        // Block 2");
    emit("        float d2 = lerp3(tx2, ty, tz, v000, v100, v010, v110, v001, v101, v011, v111);");
    emit("        packed |= (decideBlockType(d2, worldY) << 16u);");
    emit("        ");
    emit("        // Block 3");
    emit("        float d3 = lerp3(tx3, ty, tz, v000, v100, v010, v110, v001, v101, v011, v111);");
    emit("        packed |= (decideBlockType(d3, worldY) << 24u);");
    emit("        ");
    emit("        // 写入显存");
    emit("        uint packedIndex = localY * 64u + localZ * 4u + xGroup;");
    emit("        uBlockOutput.blocks[sectionIndex * 1024u + packedIndex] = packed;");
    emit("    }");
    emit("}");
}

} // namespace gpu
} // namespace crust
