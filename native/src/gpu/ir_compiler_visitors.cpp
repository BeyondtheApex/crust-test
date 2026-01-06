/**
 * @file ir_compiler_visitors.cpp
 * @brief DensityIR 节点访问者实现
 * 
 * 各类型节点的 GLSL 代码生成
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/ir_compiler.h"
#include <sstream>
#include <iomanip>
#include <cmath>

namespace crust {
namespace gpu {

using namespace generator;

// ============================================================================
// 基础节点
// ============================================================================

std::string DensityIRCompiler::visitConstant(const IRNode& node) {
    std::string var = newTempVar();
    
    // 使用 std::setprecision 保证浮点精度
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8) << node.data.constant.value;
    
    emit("    float " + var + " = " + oss.str() + ";");
    return var;
}

std::string DensityIRCompiler::visitYClampedGradient(const IRNode& node) {
    std::string var = newTempVar();
    
    // YClampedGradient: 基于 Y 坐标的线性渐变
    // value = clamp((y - fromY) / (toY - fromY), 0, 1) * (toValue - fromValue) + fromValue
    
    float fromY = static_cast<float>(node.data.yGradient.fromY);
    float toY = static_cast<float>(node.data.yGradient.toY);
    float fromVal = static_cast<float>(node.data.yGradient.fromValue);
    float toVal = static_cast<float>(node.data.yGradient.toValue);
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    
    oss << "    float " << var << " = mix("
        << fromVal << ", " << toVal << ", "
        << "clamp((y - " << fromY << ") / " << (toY - fromY) << ", 0.0, 1.0));";
    
    emit(oss.str());
    return var;
}

// ============================================================================
// 一元运算
// ============================================================================

std::string DensityIRCompiler::visitUnaryOp(const IRNode& node) {
    // 先递归处理子节点
    std::string inputVar = visitNode(node.child1);
    std::string var = newTempVar();
    
    std::string op;
    switch (node.type) {
        case IRNodeType::Abs:
            op = "abs(" + inputVar + ")";
            break;
        case IRNodeType::Square:
            op = inputVar + " * " + inputVar;
            break;
        case IRNodeType::Cube:
            op = inputVar + " * " + inputVar + " * " + inputVar;
            break;
        case IRNodeType::HalfNegative:
            // halfNegative = x < 0 ? x * 0.5 : x
            op = "(" + inputVar + " < 0.0 ? " + inputVar + " * 0.5 : " + inputVar + ")";
            break;
        case IRNodeType::QuarterNegative:
            // quarterNegative = x < 0 ? x * 0.25 : x
            op = "(" + inputVar + " < 0.0 ? " + inputVar + " * 0.25 : " + inputVar + ")";
            break;
        case IRNodeType::Squeeze: {
            // squeeze = clamp(x, -1, 1) then d/2 - d*d*d/24
            // 匹配 Java: DensityFunctions.Squeeze
            std::string d = "clamp(" + inputVar + ", -1.0, 1.0)";
            op = "(" + d + " * 0.5 - " + d + " * " + d + " * " + d + " / 24.0)";
            break;
        }
        default:
            op = inputVar; // fallback
            break;
    }
    
    emit("    float " + var + " = " + op + ";");
    return var;
}

// ============================================================================
// 二元运算
// ============================================================================

std::string DensityIRCompiler::visitBinaryOp(const IRNode& node) {
    // 先递归处理两个子节点
    std::string leftVar = visitNode(node.child1);
    std::string rightVar = visitNode(node.child2);
    std::string var = newTempVar();
    
    std::string op;
    switch (node.type) {
        case IRNodeType::Add:
            op = leftVar + " + " + rightVar;
            break;
        case IRNodeType::Mul:
            op = leftVar + " * " + rightVar;
            break;
        case IRNodeType::Min:
            op = "min(" + leftVar + ", " + rightVar + ")";
            break;
        case IRNodeType::Max:
            op = "max(" + leftVar + ", " + rightVar + ")";
            break;
        default:
            op = leftVar; // fallback
            break;
    }
    
    emit("    float " + var + " = " + op + ";");
    return var;
}

// ============================================================================
// 范围操作
// ============================================================================

std::string DensityIRCompiler::visitClamp(const IRNode& node) {
    std::string inputVar = visitNode(node.child1);
    std::string var = newTempVar();
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8);
    oss << "    float " << var << " = clamp(" << inputVar 
        << ", " << node.data.clamp.minValue
        << ", " << node.data.clamp.maxValue << ");";
    
    emit(oss.str());
    return var;
}

// ============================================================================
// 条件选择
// ============================================================================

std::string DensityIRCompiler::visitRangeChoice(const IRNode& node) {
    // RangeChoice: 根据 input 值选择 whenInRange 或 whenOutOfRange
    std::string inputVar = visitNode(node.child1);
    std::string inRangeVar = visitNode(node.child2);
    std::string outRangeVar = visitNode(node.child3);
    std::string var = newTempVar();
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8);
    oss << "    float " << var << " = (" << inputVar 
        << " >= " << node.data.rangeChoice.minInclusive
        << " && " << inputVar << " < " << node.data.rangeChoice.maxExclusive
        << ") ? " << inRangeVar << " : " << outRangeVar << ";";
    
    emit(oss.str());
    return var;
}

// ============================================================================
// 缓存节点 (直接透传)
// ============================================================================

std::string DensityIRCompiler::visitCache(const IRNode& node) {
    // 缓存节点在 GPU 上直接透传
    // Cache 节点的意义是在 CPU 端缓存计算结果，GPU 不需要
    return visitNode(node.child1);
}

// ============================================================================
// 噪声节点 - 使用 NormalNoise 多八度采样
// ============================================================================

std::string DensityIRCompiler::visitNoise(const IRNode& node) {
    std::string var = newTempVar();
    
    // 获取 scale 参数
    double xzScale = node.data.noise.xzScale;
    double yScale = node.data.noise.yScale;
    uint32_t noiseIdx = node.data.noise.noiseIndex;
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8);
    
    // 根据噪声类型生成不同代码
    switch (node.type) {
        case IRNodeType::Noise:
            {
                emitComment("Noise idx=" + std::to_string(noiseIdx) + " - NormalNoise multi-octave sampling");
                oss << "    // Scale: xz=" << xzScale << ", y=" << yScale << ", noiseIdx=" << noiseIdx;
                emit(oss.str());
                oss.str("");
                
                // 使用精度分割坐标 (absInt + absFrac) 以保持与 CPU double 精度一致
                oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << xzScale << ";";
                emit(oss.str());
                oss.str("");
                
                oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << yScale << ";";
                emit(oss.str());
                oss.str("");
                
                oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << xzScale << ";";
                emit(oss.str());
                oss.str("");
                
                // 使用 sampleNormalNoise 进行完整的多八度采样
                emit("    float " + var + " = sampleNormalNoise(" + std::to_string(noiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
            }
            break;
            
        case IRNodeType::ShiftedNoise:
            {
                // ShiftedNoise: noise(x*scale + shiftX, y*scale + shiftY, z*scale + shiftZ)
                // child1 = shiftX function, child2 = shiftY function, child3 = shiftZ function
                emitComment("ShiftedNoise idx=" + std::to_string(noiseIdx));
                
                // 先计算 shift 值
                std::string shiftXVar = "0.0";
                std::string shiftYVar = "0.0";
                std::string shiftZVar = "0.0";
                
                if (node.child1 != UINT32_MAX) {
                    shiftXVar = visitNode(node.child1);
                }
                if (node.child2 != UINT32_MAX) {
                    shiftYVar = visitNode(node.child2);
                }
                if (node.child3 != UINT32_MAX) {
                    shiftZVar = visitNode(node.child3);
                }
                
                oss << "    // Scale: xz=" << xzScale << ", y=" << yScale << ", noiseIdx=" << noiseIdx;
                emit(oss.str());
                oss.str("");
                
                // 使用精度分割坐标 (absInt + absFrac) + shiftX/Y/Z
                oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << xzScale 
                    << " + " << shiftXVar << ";";
                emit(oss.str());
                oss.str("");
                
                // Y 坐标 + shiftY
                oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << yScale 
                    << " + " << shiftYVar << ";";
                emit(oss.str());
                oss.str("");
                
                // Z 坐标 + shiftZ
                oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << xzScale 
                    << " + " << shiftZVar << ";";
                emit(oss.str());
                oss.str("");
                
                // 使用 sampleNormalNoise
                emit("    float " + var + " = sampleNormalNoise(" + std::to_string(noiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
            }
            break;
            
        case IRNodeType::BlendedNoise:
            {
                // BlendedNoise - 3 层 Perlin 噪声混合
                // 参考 CPU: BlendedNoiseData::compute()
                
                uint32_t noiseIdx = node.data.noise.noiseIndex;
                
                emitComment("BlendedNoise - compile-time unrolled implementation");
                
                // 获取编译期 octave 数量和 xzMultiplier/yMultiplier
                const DensityIR& ir = *m_currentIR;
                uint32_t minOctaves = 16, maxOctaves = 16, mainOctaves = 8; // defaults
                // 注意: BlendedNoise 的 xzMultiplier 和 yMultiplier 应该从 blendedNoiseData 读取
                // 而不是从节点的 xzScale/yScale 计算（节点中这些值是 0）
                if (noiseIdx < ir.blendedNoiseData.size()) {
                    minOctaves = static_cast<uint32_t>(ir.blendedNoiseData[noiseIdx].minLimitNoise.octaves.size());
                    maxOctaves = static_cast<uint32_t>(ir.blendedNoiseData[noiseIdx].maxLimitNoise.octaves.size());
                    mainOctaves = static_cast<uint32_t>(ir.blendedNoiseData[noiseIdx].mainNoise.octaves.size());
                }
                uint32_t mainStartIdx = minOctaves + maxOctaves;
                
                // 从 SSBO 读取 xzMultiplier 和 yMultiplier (运行时值)
                emit("    float bn_xzMult_" + var + " = uBlendedNoise.header.xzMultiplier;");
                emit("    float bn_yMult_" + var + " = uBlendedNoise.header.yMultiplier;");
                
                // d0 = blockX * xzMultiplier, d1 = blockY * yMultiplier, d2 = blockZ * xzMultiplier
                emit("    float bn_d0_" + var + " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * bn_xzMult_" + var + ";");
                emit("    float bn_d1_" + var + " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * bn_yMult_" + var + ";");
                emit("    float bn_d2_" + var + " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * bn_xzMult_" + var + ";");
                
                // 从 BlendedNoiseData SSBO 读取参数 (使用 header)
                emit("    float bn_xzFactor_" + var + " = uBlendedNoise.header.xzFactor;");
                emit("    float bn_yFactor_" + var + " = uBlendedNoise.header.yFactor;");
                emit("    float bn_smear_" + var + " = uBlendedNoise.header.smearScaleMultiplier;");
                
                // 主噪声坐标 (scaled by factor)
                emit("    float bn_d3_" + var + " = bn_d0_" + var + " / bn_xzFactor_" + var + ";");
                emit("    float bn_d4_" + var + " = bn_d1_" + var + " / bn_yFactor_" + var + ";");
                emit("    float bn_d5_" + var + " = bn_d2_" + var + " / bn_xzFactor_" + var + ";");
                
                // Smear 参数 (使用运行时读取的 bn_yMult_)
                emit("    float bn_d6_" + var + " = bn_yMult_" + var + " * bn_smear_" + var + ";");
                emit("    float bn_d7_" + var + " = bn_d6_" + var + " / bn_yFactor_" + var + ";");
                
                emit("");
                emitComment("Sample main noise (" + std::to_string(mainOctaves) + " octaves, compile-time unrolled)");
                emit("    float bn_d10_" + var + " = 0.0;");
                
                // 编译期展开 main noise 采样
                // CPU: mainNoise.octaves[octIdx].sampleWithYScale(perlinWrap(d3*d11), perlinWrap(d4*d11), perlinWrap(d5*d11), d7*d11, d4*d11)
                double d11 = 1.0;
                for (uint32_t i = 0; i < mainOctaves && i < 8; i++) {
                    uint32_t octaveIdx = mainStartIdx + (mainOctaves - 1 - i);
                    std::ostringstream ossOct;
                    ossOct << std::fixed << std::setprecision(8);
                    
                    emit("    {");
                    // 坐标 = d3 * d11, d4 * d11, d5 * d11 (经过 perlinWrap)
                    ossOct << "        float mx = perlinWrap(bn_d3_" << var << " * " << d11 << ");";
                    emit(ossOct.str()); ossOct.str("");
                    ossOct << "        float my = perlinWrap(bn_d4_" << var << " * " << d11 << ");";
                    emit(ossOct.str()); ossOct.str("");
                    ossOct << "        float mz = perlinWrap(bn_d5_" << var << " * " << d11 << ");";
                    emit(ossOct.str()); ossOct.str("");
                    // yScale = d7 * d11, yMax = d4 * d11
                    ossOct << "        float yScale = bn_d7_" << var << " * " << d11 << ";";
                    emit(ossOct.str()); ossOct.str("");
                    ossOct << "        float yMax = bn_d4_" << var << " * " << d11 << ";";
                    emit(ossOct.str()); ossOct.str("");
                    // 调用新版本的 blendedNoiseOctave (带 yScale, yMax)
                    ossOct << "        bn_d10_" << var << " += blendedNoiseOctave(" << octaveIdx << "u, mx, my, mz, yScale, yMax) / " << d11 << ";";
                    emit(ossOct.str());
                    emit("    }");
                    d11 /= 2.0;
                }
                
                emit("");
                emitComment("Interpolation factor from main noise");
                emit("    float bn_d16_" + var + " = (bn_d10_" + var + " / 10.0 + 1.0) / 2.0;");
                emit("    bool bn_flag1_" + var + " = bn_d16_" + var + " >= 1.0;");
                emit("    bool bn_flag2_" + var + " = bn_d16_" + var + " <= 0.0;");
                
                emit("");
                emitComment("Sample limit noises (" + std::to_string(std::max(minOctaves, maxOctaves)) + " octaves, compile-time unrolled)");
                emit("    float bn_d8_" + var + " = 0.0;");  // minLimit
                emit("    float bn_d9_" + var + " = 0.0;");  // maxLimit
                
                // 编译期展开 limit noise 采样
                // CPU: limitNoise.octaves[octIdx].sampleWithYScale(d12, d13, d14, d15, d1 * d11)
                // 其中 d12=perlinWrap(d0*d11), d13=perlinWrap(d1*d11), d14=perlinWrap(d2*d11)
                // d15 = d6 * d11 = yMultiplier * smear * d11
                // yMax = d1 * d11 = blockY * yMultiplier * d11
                uint32_t limitCount = std::max(minOctaves, maxOctaves);
                d11 = 1.0;
                for (uint32_t j = 0; j < limitCount && j < 16; j++) {
                    std::ostringstream ossLim;
                    ossLim << std::fixed << std::setprecision(8);
                    
                    emit("    {");
                    // 坐标 = perlinWrap(d0*d11), perlinWrap(d1*d11), perlinWrap(d2*d11)
                    ossLim << "        float lx = perlinWrap(bn_d0_" << var << " * " << d11 << ");";
                    emit(ossLim.str()); ossLim.str("");
                    ossLim << "        float ly = perlinWrap(bn_d1_" << var << " * " << d11 << ");";
                    emit(ossLim.str()); ossLim.str("");
                    ossLim << "        float lz = perlinWrap(bn_d2_" << var << " * " << d11 << ");";
                    emit(ossLim.str()); ossLim.str("");
                    // yScale = d6 * d11 = bn_d6_ * d11
                    ossLim << "        float yScale = bn_d6_" << var << " * " << d11 << ";";
                    emit(ossLim.str()); ossLim.str("");
                    // yMax = d1 * d11 = bn_d1_ * d11
                    ossLim << "        float yMax = bn_d1_" << var << " * " << d11 << ";";
                    emit(ossLim.str()); ossLim.str("");
                    
                    if (j < minOctaves) {
                        uint32_t minIdx = minOctaves - 1 - j;
                        ossLim << "        if (!bn_flag1_" << var << ") bn_d8_" << var 
                               << " += blendedNoiseOctave(" << minIdx << "u, lx, ly, lz, yScale, yMax) / " << d11 << ";";
                        emit(ossLim.str()); ossLim.str("");
                    }
                    
                    if (j < maxOctaves) {
                        uint32_t maxIdx = minOctaves + (maxOctaves - 1 - j);
                        ossLim << "        if (!bn_flag2_" << var << ") bn_d9_" << var
                               << " += blendedNoiseOctave(" << maxIdx << "u, lx, ly, lz, yScale, yMax) / " << d11 << ";";
                        emit(ossLim.str());
                    }
                    
                    emit("    }");
                    d11 /= 2.0;
                }
                
                emit("");
                emitComment("Final interpolation: clampedLerp(d8/512, d9/512, d16) / 128");
                emit("    float bn_minVal_" + var + " = bn_d8_" + var + " / 512.0;");
                emit("    float bn_maxVal_" + var + " = bn_d9_" + var + " / 512.0;");
                emit("    float bn_t_" + var + " = clamp(bn_d16_" + var + ", 0.0, 1.0);");
                emit("    float " + var + " = (bn_minVal_" + var + " + bn_t_" + var + " * (bn_maxVal_" + var + " - bn_minVal_" + var + ")) / 128.0;");
            }
            break;
            
        case IRNodeType::FlatCache:
            // 扁平缓存 - 透传子节点
            // FlatCache 只是缓存优化标记，实际计算由子节点完成
            if (node.child1 != UINT32_MAX) {
                return visitNode(node.child1);
            }
            // 无子节点时返回 0.0 (不应发生)
            emitComment("FlatCache without child - returning 0.0");
            emit("    float " + var + " = 0.0;");
            break;
            
        default:
            emit("    float " + var + " = 0.0;");
            break;
    }
    
    return var;
}

// ============================================================================
// 样条节点 (完整实现)
// ============================================================================

std::string DensityIRCompiler::visitSpline(const IRNode& node) {
    // 先递归处理输入节点
    std::string inputVar = visitNode(node.child1);
    std::string var = newTempVar();
    
    // 获取样条索引
    uint32_t splineIdx = node.data.spline.splineIndex;
    
    // 检查样条数据是否可用
    const DensityIR& ir = *m_currentIR;
    if (splineIdx >= ir.splines.size()) {
        emitComment("Spline error: invalid index " + std::to_string(splineIdx));
        emit("    float " + var + " = " + inputVar + ";");
        return var;
    }
    
    const SplineEntry& spline = ir.splines[splineIdx];
    uint32_t pointCount = spline.pointCount;
    uint32_t baseOffset = spline.pointOffset;
    
    if (pointCount == 0) {
        emitComment("Spline: empty spline");
        emit("    float " + var + " = 0.0;");
        return var;
    }
    
    if (pointCount == 1) {
        // 只有一个点，递归访问该点的值节点
        const SplinePoint& p0 = ir.splinePoints[baseOffset];
        std::string valVar = visitNode(p0.valueIndex);
        emit("    float " + var + " = " + valVar + "; // Single point spline");
        return var;
    }
    
    emitComment("Spline with " + std::to_string(pointCount) + " points");
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8);
    
    // 获取第一个和最后一个点的位置用于边界检查
    const SplinePoint& pFirst = ir.splinePoints[baseOffset];
    const SplinePoint& pLast = ir.splinePoints[baseOffset + pointCount - 1];
    
    // 首先为所有样条点值递归生成代码
    std::vector<std::string> pointVars;
    for (uint32_t i = 0; i < pointCount; i++) {
        const SplinePoint& pt = ir.splinePoints[baseOffset + i];
        std::string ptVar = visitNode(pt.valueIndex);
        pointVars.push_back(ptVar);
    }
    
    // 生成查找和插值代码
    emit("    float splineCoord_" + var + " = " + inputVar + ";");
    
    // 初始化结果变量
    emit("    float " + var + ";");
    
    // 左边界外推
    oss << "    if (splineCoord_" << var << " < " << pFirst.location << ") {";
    emit(oss.str());
    oss.str("");
    
    if (pFirst.derivative == 0.0f) {
        emit("        " + var + " = " + pointVars[0] + ";");
    } else {
        oss << "        " << var << " = " << pointVars[0] << " + " << pFirst.derivative 
            << " * (splineCoord_" << var << " - " << pFirst.location << ");";
        emit(oss.str());
        oss.str("");
    }
    
    // 右边界外推
    oss << "    } else if (splineCoord_" << var << " >= " << pLast.location << ") {";
    emit(oss.str());
    oss.str("");
    
    if (pLast.derivative == 0.0f) {
        emit("        " + var + " = " + pointVars[pointCount-1] + ";");
    } else {
        oss << "        " << var << " = " << pointVars[pointCount-1] << " + " << pLast.derivative 
            << " * (splineCoord_" << var << " - " << pLast.location << ");";
        emit(oss.str());
        oss.str("");
    }
    
    // 内部区间 - 使用 Java 风格的 Hermite 插值
    // Java: lerp(t, v0, v1) + t * (1 - t) * lerp(t, h8, h9)
    // 其中 h8 = d0 * dx - (v1 - v0), h9 = -d1 * dx + (v1 - v0)
    for (uint32_t i = 0; i < pointCount - 1; i++) {
        const SplinePoint& p0 = ir.splinePoints[baseOffset + i];
        const SplinePoint& p1 = ir.splinePoints[baseOffset + i + 1];
        
        // 最后一个区间使用 else，其他区间使用 else if
        // 注意：当 pointCount == 2 时，i == 0 也是最后一个区间
        if (i == pointCount - 2) {
            // 最后一个区间（包括只有2个点的情况）
            emit("    } else {");
        } else {
            // 非最后区间
            oss << "    } else if (splineCoord_" << var << " < " << p1.location << ") {";
            emit(oss.str());
            oss.str("");
        }
        
        // 预计算常量 (在 C++ 端完成，减少 GPU 负担)
        float dx = p1.location - p0.location;
        float m0 = p0.derivative * dx;  // Java: f4 * (f2 - f1)
        float m1 = p1.derivative * dx;  // Java: f5 * (f2 - f1)
        
        std::string iStr = std::to_string(i);
        std::string tVar = "t_" + iStr;
        
        // 计算归一化坐标 t
        oss << "        float " << tVar << " = (splineCoord_" << var << " - " << p0.location 
            << ") / " << dx << ";";
        emit(oss.str());
        oss.str("");
        
        // 计算 dv = v1 - v0 (需要在 GPU 端计算，因为值是动态的)
        std::string dvVar = "dv_" + iStr;
        emit("        float " + dvVar + " = " + pointVars[i+1] + " - " + pointVars[i] + ";");
        
        // 计算 h8 = m0 - dv, h9 = -m1 + dv (使用预计算的 m0, m1 常量)
        std::string h8Var = "h8_" + iStr;
        std::string h9Var = "h9_" + iStr;
        oss << "        float " << h8Var << " = " << m0 << " - " << dvVar << ";";
        emit(oss.str());
        oss.str("");
        
        oss << "        float " << h9Var << " = " << -m1 << " + " << dvVar << ";";
        emit(oss.str());
        oss.str("");
        
        // Java 风格的最终计算: lerp(t, v0, v1) + t * (1 - t) * lerp(t, h8, h9)
        // GLSL mix(a, b, t) = a * (1-t) + b * t = lerp(t, a, b)
        emit("        " + var + " = mix(" + pointVars[i] + ", " + pointVars[i+1] + ", " + tVar + ") + " 
             + tVar + " * (1.0 - " + tVar + ") * mix(" + h8Var + ", " + h9Var + ", " + tVar + ");");
    }
    
    emit("    }");
    
    return var;
}

// ============================================================================
// BlendAlpha - 返回常量 1.0
// ============================================================================

std::string DensityIRCompiler::visitBlendAlpha(const IRNode& node) {
    std::string var = newTempVar();
    emit("    float " + var + " = 1.0; // BlendAlpha");
    return var;
}

// ============================================================================
// BlendOffset - 返回常量 0.0
// ============================================================================

std::string DensityIRCompiler::visitBlendOffset(const IRNode& node) {
    std::string var = newTempVar();
    emit("    float " + var + " = 0.0; // BlendOffset");
    return var;
}

// ============================================================================
// Shift/ShiftA/ShiftB - 坐标偏移噪声
// ============================================================================

std::string DensityIRCompiler::visitShift(const IRNode& node) {
    std::string var = newTempVar();
    
    // Shift 节点生成一个偏移值 (噪声采样结果 * 4)
    // 参考 CPU 实现: density_ir.cpp
    // 固定 scale = 0.25 (Vanilla: offsetNoise().getValue(x*0.25, y*0.25, z*0.25) * 4.0)
    // Shift:  (x, y, z)
    // ShiftA: (x, 0, z)  
    // ShiftB: (z, x, 0)
    
    // 固定使用 0.25 scale
    constexpr double scale = 0.25;
    uint32_t noiseIdx = node.data.noise.noiseIndex;
    
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(8);
    
    switch (node.type) {
        case IRNodeType::Shift:
            emitComment("Shift: sample at (x*0.25, y*0.25, z*0.25) * 4");
            oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
            emit(oss.str());
            oss.str("");
            
            oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << scale << ";";
            emit(oss.str());
            oss.str("");
            
            oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
            emit(oss.str());
            break;
            
        case IRNodeType::ShiftA:
            emitComment("ShiftA: sample at (x*0.25, 0, z*0.25) * 4");
            oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
            emit(oss.str());
            oss.str("");
            
            emit("    float coordY_" + var + " = 0.0;");
            
            oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
            emit(oss.str());
            break;
            
        case IRNodeType::ShiftB:
            emitComment("ShiftB: sample at (z*0.25, x*0.25, 0) * 4");
            // 使用 z, x, 0 采样
            oss << "    float coordX_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
            emit(oss.str());
            oss.str("");
            
            oss << "    float coordY_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
            emit(oss.str());
            oss.str("");
            
            emit("    float coordZ_" + var + " = 0.0;");
            break;
            
        default:
            break;
    }
    
    // 提取整数和小数部分并采样
    // 注意: noiseIdx 是 NormalNoise 的索引，使用 sampleNormalNoise
    emit("    float " + var + " = sampleNormalNoise(" + std::to_string(noiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ") * 4.0;");
    
    return var;
}

// ============================================================================
// WeirdScaled - 洞穴变形噪声
// ============================================================================

std::string DensityIRCompiler::visitWeirdScaled(const IRNode& node) {
    // WeirdScaled: 根据输入值动态调整采样尺度
    // 用于意大利面洞穴等
    // 参考 CPU: scale = getSpaghettiRarity3D/2D(input)
    //          noise = sample(x/scale, y/scale, z/scale)
    //          result = scale * abs(noise)
    
    std::string inputVar = visitNode(node.child1);
    std::string var = newTempVar();
    
    // 从节点获取参数
    uint32_t noiseIdx = node.data.weirdScaled.noiseIndex;
    uint8_t mapperType = node.data.weirdScaled.mapperType;
    
    emitComment("WeirdScaled - dynamic scale based on input");
    
    // 分段常量稀有度映射 (匹配 Java)
    // TYPE_1 (getSpaghettiRarity3D):
    //   value < -0.5 → 0.75
    //   value < 0.0  → 1.0
    //   value < 0.5  → 1.5
    //   else         → 2.0
    // TYPE_2 (getSpaghettiRarity2D):
    //   value < -0.75 → 0.5
    //   value < -0.5  → 0.75
    //   value < 0.5   → 1.0
    //   value < 0.75  → 2.0
    //   else          → 3.0
    
    emit("    float scale_" + var + ";");
    
    switch (mapperType) {
        case 0: // TYPE_1 - 3D spaghetti
            emit("    if (" + inputVar + " < -0.5) scale_" + var + " = 0.75;");
            emit("    else if (" + inputVar + " < 0.0) scale_" + var + " = 1.0;");
            emit("    else if (" + inputVar + " < 0.5) scale_" + var + " = 1.5;");
            emit("    else scale_" + var + " = 2.0;");
            break;
        case 1: // TYPE_2 - 2D spaghetti
            emit("    if (" + inputVar + " < -0.75) scale_" + var + " = 0.5;");
            emit("    else if (" + inputVar + " < -0.5) scale_" + var + " = 0.75;");
            emit("    else if (" + inputVar + " < 0.5) scale_" + var + " = 1.0;");
            emit("    else if (" + inputVar + " < 0.75) scale_" + var + " = 2.0;");
            emit("    else scale_" + var + " = 3.0;");
            break;
        default:
            emit("    scale_" + var + " = 1.0;");
            break;
    }
    
    // 使用动态尺度采样噪声: coord / scale
    // 注意: noiseIdx 是 NormalNoise 的索引
    emit("    float coordX_" + var + " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) / scale_" + var + ";");
    emit("    float coordY_" + var + " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) / scale_" + var + ";");
    emit("    float coordZ_" + var + " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) / scale_" + var + ";");
    
    emit("    float noise_" + var + " = sampleNormalNoise(" + std::to_string(noiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
    
    // 最终值: scale * abs(noise)
    emit("    float " + var + " = scale_" + var + " * abs(noise_" + var + ");");
    
    return var;
}

// ============================================================================
// EndIsland - 末地岛屿密度
// ============================================================================

std::string DensityIRCompiler::visitEndIsland(const IRNode& node) {
    // 末地岛屿: 使用 SimplexNoise 生成岛屿分布
    // 算法: (getHeightValue(noise, blockX/8, blockZ/8) - 8.0) / 128.0
    
    std::string var = newTempVar();
    uint32_t endIslandIdx = node.data.endIsland.endIslandIndex;
    
    emitComment("EndIsland - End dimension island density");
    emit("    float " + var + " = computeEndIsland(" + std::to_string(endIslandIdx) + 
         "u, int(x), int(z));");
    
    return var;
}

// ============================================================================
// Reference - 引用其他密度函数
// ============================================================================

std::string DensityIRCompiler::visitReference(const IRNode& node) {
    // Reference 通常在预处理时被内联
    // 如果运行时遇到，返回占位值
    
    std::string var = newTempVar();
    uint32_t refId = node.data.reference.functionId;
    
    emitComment("Reference to function " + std::to_string(refId) + " (should be inlined)");
    emit("    float " + var + " = 0.0; // TODO: Reference resolution");
    
    return var;
}

// ============================================================================
// BlendDensity - 区块边界混合
// ============================================================================

std::string DensityIRCompiler::visitBlendDensity(const IRNode& node) {
    // BlendDensity: 在区块边界混合密度以平滑过渡
    // GPU 实现中通常不需要，因为我们在 Section 粒度工作
    
    std::string inputVar = visitNode(node.child1);
    std::string var = newTempVar();
    
    emitComment("BlendDensity - chunk boundary blending (passthrough for GPU)");
    emit("    float " + var + " = " + inputVar + ";");
    
    return var;
}

// ============================================================================
// 噪声函数库
// ============================================================================

std::string getNoiseLibraryGLSL() {
    return R"GLSL(
// =============================================================================
// 噪声基础函数
// =============================================================================

// PerlinNoise.wrap() - 防止大坐标时的精度问题
// 匹配 Java: value - Math.floor(value / ROUND_OFF + 0.5) * ROUND_OFF
const float PERLIN_ROUND_OFF = 3.3554432e7;

float perlinWrap(float value) {
    return value - floor(value / PERLIN_ROUND_OFF + 0.5) * PERLIN_ROUND_OFF;
}

float fade(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

float noiseLerp(float a, float b, float t) {
    return mix(a, b, t);
}

float grad(int hash, float x, float y, float z) {
    int h = hash & 15;
    float u = (h < 8) ? x : y;
    float v = (h < 4) ? y : ((h == 12 || h == 14) ? x : z);
    return (((h & 1) == 0) ? u : -u) + (((h & 2) == 0) ? v : -v);
}

// =============================================================================
// 单八度 Perlin 采样 (使用 getOctaveData 获取原点和振幅)
// =============================================================================

float sampleOctave(uint octaveIdx, float inX, float inY, float inZ) {
    // 获取八度数据: vec4(xo, yo, zo, amplitude)
    vec4 octaveData = getOctaveData(octaveIdx);
    
    // 应用原点偏移
    float x = inX + octaveData.x;
    float y = inY + octaveData.y;
    float z = inZ + octaveData.z;
    
    // 计算整数和小数部分
    int ix = int(floor(x)) & 255;
    int iy = int(floor(y)) & 255;
    int iz = int(floor(z)) & 255;
    float fx = x - floor(x);
    float fy = y - floor(y);
    float fz = z - floor(z);
    
    float u = fade(fx);
    float v = fade(fy);
    float w = fade(fz);
    
    // 使用偏移访问 permutation 表
    int A  = (getOctavePerm(octaveIdx, ix) + iy) & 255;
    int AA = (getOctavePerm(octaveIdx, A) + iz) & 255;
    int AB = (getOctavePerm(octaveIdx, (A + 1) & 255) + iz) & 255;
    int B  = (getOctavePerm(octaveIdx, (ix + 1) & 255) + iy) & 255;
    int BA = (getOctavePerm(octaveIdx, B) + iz) & 255;
    int BB = (getOctavePerm(octaveIdx, (B + 1) & 255) + iz) & 255;
    
    float g000 = grad(getOctavePerm(octaveIdx, AA),           fx,       fy,       fz);
    float g100 = grad(getOctavePerm(octaveIdx, BA),           fx - 1.0, fy,       fz);
    float g010 = grad(getOctavePerm(octaveIdx, AB),           fx,       fy - 1.0, fz);
    float g110 = grad(getOctavePerm(octaveIdx, BB),           fx - 1.0, fy - 1.0, fz);
    float g001 = grad(getOctavePerm(octaveIdx, (AA + 1) & 255), fx,       fy,       fz - 1.0);
    float g101 = grad(getOctavePerm(octaveIdx, (BA + 1) & 255), fx - 1.0, fy,       fz - 1.0);
    float g011 = grad(getOctavePerm(octaveIdx, (AB + 1) & 255), fx,       fy - 1.0, fz - 1.0);
    float g111 = grad(getOctavePerm(octaveIdx, (BB + 1) & 255), fx - 1.0, fy - 1.0, fz - 1.0);
    
    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);
    
    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);
    
    return noiseLerp(y0, y1, w);
}

// =============================================================================
// PerlinNoise 多八度采样 (匹配 Java PerlinNoiseData::getValue)
// =============================================================================

float samplePerlinNoise(PerlinNoiseDef def, float x, float y, float z) {
    float result = 0.0;
    float inputFactor = def.lowestFreqInputFactor;
    float valueFactor = def.lowestFreqValueFactor;
    
    // 对每个八度采样 - 匹配 Java 算法
    for (uint i = 0u; i < def.octaveCount; i++) {
        uint octaveIdx = def.octaveOffset + i;
        
        // 获取八度数据: vec4(xo, yo, zo, amplitude)
        vec4 octaveData = getOctaveData(octaveIdx);
        float amplitude = octaveData.w;
        
        // 只有当振幅非零时才采样
        if (amplitude != 0.0) {
            // 采样八度 (sampleOctave 内部应用原点偏移)
            float octaveVal = sampleOctave(octaveIdx, 
                                           x * inputFactor, 
                                           y * inputFactor, 
                                           z * inputFactor);
            result += amplitude * valueFactor * octaveVal;
        }
        
        inputFactor *= 2.0;
        valueFactor *= 0.5;
    }
    
    return result;
}

// =============================================================================
// NormalNoise 采样 (完整实现)
// =============================================================================

const float NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

float sampleNormalNoise(uint noiseIdx, float x, float y, float z) {
    NormalNoiseDef def = getNormalNoiseDef(noiseIdx);
    
    // First PerlinNoise
    float firstVal = samplePerlinNoise(def.first, x, y, z);
    
    // Second PerlinNoise (使用 INPUT_FACTOR 缩放坐标)
    float secondVal = samplePerlinNoise(def.second,
                                        x * NORMAL_NOISE_INPUT_FACTOR,
                                        y * NORMAL_NOISE_INPUT_FACTOR,
                                        z * NORMAL_NOISE_INPUT_FACTOR);
    
    return (firstVal + secondVal) * def.valueFactor;
}
)GLSL";
}

std::string getBlendedNoiseLibraryGLSL() {
    return R"GLSL(
// =============================================================================
// BlendedNoise 八度采样 - 使用 uBlendedNoise.octaves[]
// 匹配 CPU ImprovedNoiseOctave::sampleWithYScale()
// =============================================================================

// 带 yScale/yMax 的版本 - 匹配 Minecraft 的 ImprovedNoise.noise(x, y, z, yScale, yMax)
float blendedNoiseOctave(uint octaveIdx, float x, float y, float z, float yScale, float yMax) {
    // 应用八度偏移
    float d0 = x + uBlendedNoise.octaves[octaveIdx].xo;
    float d1 = y + uBlendedNoise.octaves[octaveIdx].yo;
    float d2 = z + uBlendedNoise.octaves[octaveIdx].zo;
    
    // 获取网格整数坐标
    int gridX = int(floor(d0));
    int gridY = int(floor(d1));
    int gridZ = int(floor(d2));
    
    // 获取分数增量
    float deltaX = d0 - floor(d0);
    float deltaY = d1 - floor(d1);
    float deltaZ = d2 - floor(d2);
    
    // 计算 d6 (yScale 调整) - 这是 "weird" 部分
    float d6 = 0.0;
    if (yScale != 0.0) {
        float d7 = (yMax >= 0.0 && yMax < deltaY) ? yMax : deltaY;
        d6 = floor(d7 / yScale + 1.0e-7) * yScale;
    }
    
    // weirdDeltaY 用于 gradient 计算，但 deltaY 用于 smoothstep
    float weirdDeltaY = deltaY - d6;
    
    // smoothstep 使用原始 deltaY，不是 weirdDeltaY
    float u = fade(deltaX);
    float v = fade(deltaY);  // 原始 deltaY 用于插值
    float w = fade(deltaZ);
    
    // Hash 坐标
    int ix = gridX & 255;
    int iy = gridY & 255;
    int iz = gridZ & 255;
    
    // 从 BlendedNoise octaves 获取 permutation 表
    int A  = (uBlendedNoise.octaves[octaveIdx].perm[ix] + iy) & 255;
    int AA = (uBlendedNoise.octaves[octaveIdx].perm[A] + iz) & 255;
    int AB = (uBlendedNoise.octaves[octaveIdx].perm[(A + 1) & 255] + iz) & 255;
    int B  = (uBlendedNoise.octaves[octaveIdx].perm[(ix + 1) & 255] + iy) & 255;
    int BA = (uBlendedNoise.octaves[octaveIdx].perm[B] + iz) & 255;
    int BB = (uBlendedNoise.octaves[octaveIdx].perm[(B + 1) & 255] + iz) & 255;
    
    // Gradient 点积使用 weirdDeltaY
    float g000 = grad(uBlendedNoise.octaves[octaveIdx].perm[AA],           deltaX,       weirdDeltaY,       deltaZ);
    float g100 = grad(uBlendedNoise.octaves[octaveIdx].perm[BA],           deltaX - 1.0, weirdDeltaY,       deltaZ);
    float g010 = grad(uBlendedNoise.octaves[octaveIdx].perm[AB],           deltaX,       weirdDeltaY - 1.0, deltaZ);
    float g110 = grad(uBlendedNoise.octaves[octaveIdx].perm[BB],           deltaX - 1.0, weirdDeltaY - 1.0, deltaZ);
    float g001 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AA + 1) & 255], deltaX,       weirdDeltaY,       deltaZ - 1.0);
    float g101 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BA + 1) & 255], deltaX - 1.0, weirdDeltaY,       deltaZ - 1.0);
    float g011 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AB + 1) & 255], deltaX,       weirdDeltaY - 1.0, deltaZ - 1.0);
    float g111 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BB + 1) & 255], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ - 1.0);
    
    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);
    
    // 使用 smoothstep 值进行三线性插值（使用原始 deltaY）
    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);
    
    return noiseLerp(y0, y1, w);
}
)GLSL";
}

std::string getEndIslandLibraryGLSL() {
    return R"GLSL(
// =============================================================================
// EndIsland Simplex Noise 2D
// =============================================================================

// Simplex Noise 常量
const float SQRT_3 = 1.7320508075688772;
const float F2 = 0.5 * (SQRT_3 - 1.0);   // 0.3660254037844386
const float G2 = (3.0 - SQRT_3) / 6.0;   // 0.21132486540518713

// 2D 梯度向量 (只需要 x,y 分量)
const vec2 GRAD2[12] = vec2[12](
    vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
    vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
    vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
);

// 2D 梯度点积
float dot2(int gradIdx, float x, float y) {
    return GRAD2[gradIdx].x * x + GRAD2[gradIdx].y * y;
}

// Simplex Noise 角贡献
float cornerNoise2D(int gradIdx, float x, float y) {
    float t = 0.5 - x * x - y * y;
    if (t < 0.0) return 0.0;
    t = t * t;
    return t * t * dot2(gradIdx, x, y);
}

// 2D Simplex Noise - 使用 EndIsland 实例
float simplexNoise2D(uint islandIdx, float x, float y) {
    // 倾斜到单纯形网格
    float s = (x + y) * float(F2);
    int i = int(floor(x + s));
    int j = int(floor(y + s));
    
    // 反倾斜回笛卡尔坐标
    float t = float(i + j) * float(G2);
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;
    
    // 确定三角形顺序
    int i1, j1;
    if (x0 > y0) { i1 = 1; j1 = 0; }
    else { i1 = 0; j1 = 1; }
    
    float x1 = x0 - float(i1) + float(G2);
    float y1 = y0 - float(j1) + float(G2);
    float x2 = x0 - 1.0 + 2.0 * float(G2);
    float y2 = y0 - 1.0 + 2.0 * float(G2);
    
    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;
    int gi0 = uEndIsland.islands[islandIdx].perm[(ii + uEndIsland.islands[islandIdx].perm[jj]) & 255] % 12;
    int gi1 = uEndIsland.islands[islandIdx].perm[(ii + i1 + uEndIsland.islands[islandIdx].perm[(jj + j1) & 255]) & 255] % 12;
    int gi2 = uEndIsland.islands[islandIdx].perm[(ii + 1 + uEndIsland.islands[islandIdx].perm[(jj + 1) & 255]) & 255] % 12;
    
    // 累加各角贡献
    float n0 = cornerNoise2D(gi0, x0, y0);
    float n1 = cornerNoise2D(gi1, x1, y1);
    float n2 = cornerNoise2D(gi2, x2, y2);
    
    // 缩放到 [-1, 1]
    return 70.0 * (n0 + n1 + n2);
}

// 获取末地岛屿高度值
float getEndIslandHeight(uint islandIdx, int gridX, int gridZ) {
    int i = gridX / 2;
    int j = gridZ / 2;
    int k = gridX - i * 2;  // gridX % 2
    int l = gridZ - j * 2;  // gridZ % 2
    
    // 基础值: 距离中心的衰减
    float f = 100.0 - sqrt(float(gridX * gridX + gridZ * gridZ)) * 8.0;
    f = clamp(f, -100.0, 80.0);
    
    // 检查周围 25x25 网格寻找岛屿
    for (int i1 = -12; i1 <= 12; i1++) {
        for (int j1 = -12; j1 <= 12; j1++) {
            int k1 = i + i1;
            int l1 = j + j1;
            
            // 跳过太接近中心的位置
            if (k1 * k1 + l1 * l1 > 4096 && 
                simplexNoise2D(islandIdx, float(k1), float(l1)) < -0.9) {
                // 根据坐标计算岛屿大小
                float f1 = mod(abs(float(k1)) * 3439.0 + abs(float(l1)) * 147.0, 13.0) + 9.0;
                
                float f2 = float(k - i1 * 2);
                float f3 = float(l - j1 * 2);
                float f4 = 100.0 - sqrt(f2 * f2 + f3 * f3) * f1;
                f4 = clamp(f4, -100.0, 80.0);
                f = max(f, f4);
            }
        }
    }
    
    return f;
}

// 完整的 EndIsland 计算
float computeEndIsland(uint islandIdx, int blockX, int blockZ) {
    return (getEndIslandHeight(islandIdx, blockX / 8, blockZ / 8) - 8.0) / 128.0;
}
)GLSL";
}

std::string getPerlinNoiseGLSL() {
    return getNoiseLibraryGLSL();
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
