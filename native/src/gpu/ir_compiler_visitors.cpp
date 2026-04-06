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

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 基础节点
    // ============================================================================

    std::string DensityIRCompiler::visitConstant(const IRNode &node)
    {
      std::string var = newTempVar();

      // 使用 std::setprecision 保证浮点精度
      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8) << node.data.constant.value;

      emit("    float " + var + " = " + oss.str() + ";");
      return var;
    }

    std::string DensityIRCompiler::visitYClampedGradient(const IRNode &node)
    {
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

    std::string DensityIRCompiler::visitUnaryOp(const IRNode &node)
    {
      // 先递归处理子节点
      std::string inputVar = visitNode(node.child1);
      std::string var = newTempVar();

      std::string op;
      switch (node.type)
      {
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
      case IRNodeType::Squeeze:
      {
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

    std::string DensityIRCompiler::visitBinaryOp(const IRNode &node)
    {
      // 先递归处理两个子节点
      std::string leftVar = visitNode(node.child1);
      std::string rightVar = visitNode(node.child2);
      std::string var = newTempVar();

      std::string op;
      switch (node.type)
      {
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

    std::string DensityIRCompiler::visitClamp(const IRNode &node)
    {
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

    std::string DensityIRCompiler::visitRangeChoice(const IRNode &node)
    {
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

    std::string DensityIRCompiler::visitCache(const IRNode &node)
    {
      // 缓存节点在 GPU 上直接透传
      // Cache 节点的意义是在 CPU 端缓存计算结果，GPU 不需要
      return visitNode(node.child1);
    }

    // ============================================================================
    // 噪声节点 - 使用 NormalNoise 多八度采样
    // ============================================================================

    std::string DensityIRCompiler::visitNoise(const IRNode &node)
    {
      std::string var = newTempVar();

      // 获取 scale 参数
      double xzScale = node.data.noise.xzScale;
      double yScale = node.data.noise.yScale;
      uint32_t localNoiseIdx = node.data.noise.noiseIndex;

      // 应用噪声索引偏移 (用于多 IR 合并场景)
      // 注意：BlendedNoise 使用独立的 blendedNoiseData，不需要偏移
      uint32_t globalNoiseIdx = localNoiseIdx + m_noiseIndexOffset;

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);

      // 根据噪声类型生成不同代码
      switch (node.type)
      {
      case IRNodeType::Noise:
      {
        emitComment("Noise localIdx=" + std::to_string(localNoiseIdx) +
                    " globalIdx=" + std::to_string(globalNoiseIdx) +
                    " - NormalNoise multi-octave sampling");
        oss << "    // Scale: xz=" << xzScale << ", y=" << yScale
            << ", localNoiseIdx=" << localNoiseIdx << ", globalNoiseIdx=" << globalNoiseIdx;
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

        // 使用 sampleNormalNoise 进行完整的多八度采样 (使用全局索引)
        emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
      }
      break;

      case IRNodeType::ShiftedNoise:
      {
        // ShiftedNoise: noise(x*scale + shiftX, y*scale + shiftY, z*scale + shiftZ)
        // child1 = shiftX function, child2 = shiftY function, child3 = shiftZ function
        emitComment("ShiftedNoise localIdx=" + std::to_string(localNoiseIdx) +
                    " globalIdx=" + std::to_string(globalNoiseIdx));

        // 先计算 shift 值
        std::string shiftXVar = "0.0";
        std::string shiftYVar = "0.0";
        std::string shiftZVar = "0.0";

        if (node.child1 != UINT32_MAX)
        {
          shiftXVar = visitNode(node.child1);
        }
        if (node.child2 != UINT32_MAX)
        {
          shiftYVar = visitNode(node.child2);
        }
        if (node.child3 != UINT32_MAX)
        {
          shiftZVar = visitNode(node.child3);
        }

        oss << "    // Scale: xz=" << xzScale << ", y=" << yScale
            << ", localNoiseIdx=" << localNoiseIdx << ", globalNoiseIdx=" << globalNoiseIdx;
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

        // 使用 sampleNormalNoise (使用全局索引)
        emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
      }
      break;

      case IRNodeType::BlendedNoise:
      {
        // BlendedNoise - 3 层 Perlin 噪声混合
        // 参考 CPU: BlendedNoiseData::compute()
        // 注意：BlendedNoise 使用独立的 blendedNoiseData，本地索引直接使用
        uint32_t noiseIdx = localNoiseIdx;

        emitComment("BlendedNoise - compile-time unrolled implementation");

        // 获取编译期 octave 数量和 xzMultiplier/yMultiplier
        const DensityIR &ir = *m_currentIR;
        uint32_t minOctaves = 16, maxOctaves = 16, mainOctaves = 8; // defaults
        // 注意: BlendedNoise 的 xzMultiplier 和 yMultiplier 应该从 blendedNoiseData 读取
        // 而不是从节点的 xzScale/yScale 计算（节点中这些值是 0）
        if (noiseIdx < ir.blendedNoiseData.size())
        {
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
        for (uint32_t i = 0; i < mainOctaves && i < 8; i++)
        {
          uint32_t octaveIdx = mainStartIdx + (mainOctaves - 1 - i);
          std::ostringstream ossOct;
          ossOct << std::fixed << std::setprecision(8);

          emit("    {");
          // 坐标 = d3 * d11, d4 * d11, d5 * d11 (经过 perlinWrap)
          ossOct << "        float mx = perlinWrap(bn_d3_" << var << " * " << d11 << ");";
          emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float my = perlinWrap(bn_d4_" << var << " * " << d11 << ");";
          emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float mz = perlinWrap(bn_d5_" << var << " * " << d11 << ");";
          emit(ossOct.str());
          ossOct.str("");
          // yScale = d7 * d11, yMax = d4 * d11
          ossOct << "        float yScale = bn_d7_" << var << " * " << d11 << ";";
          emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float yMax = bn_d4_" << var << " * " << d11 << ";";
          emit(ossOct.str());
          ossOct.str("");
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
        emit("    float bn_d8_" + var + " = 0.0;"); // minLimit
        emit("    float bn_d9_" + var + " = 0.0;"); // maxLimit

        // 编译期展开 limit noise 采样
        // CPU: limitNoise.octaves[octIdx].sampleWithYScale(d12, d13, d14, d15, d1 * d11)
        // 其中 d12=perlinWrap(d0*d11), d13=perlinWrap(d1*d11), d14=perlinWrap(d2*d11)
        // d15 = d6 * d11 = yMultiplier * smear * d11
        // yMax = d1 * d11 = blockY * yMultiplier * d11
        uint32_t limitCount = std::max(minOctaves, maxOctaves);
        d11 = 1.0;
        for (uint32_t j = 0; j < limitCount && j < 16; j++)
        {
          std::ostringstream ossLim;
          ossLim << std::fixed << std::setprecision(8);

          emit("    {");
          // 坐标 = perlinWrap(d0*d11), perlinWrap(d1*d11), perlinWrap(d2*d11)
          ossLim << "        float lx = perlinWrap(bn_d0_" << var << " * " << d11 << ");";
          emit(ossLim.str());
          ossLim.str("");
          ossLim << "        float ly = perlinWrap(bn_d1_" << var << " * " << d11 << ");";
          emit(ossLim.str());
          ossLim.str("");
          ossLim << "        float lz = perlinWrap(bn_d2_" << var << " * " << d11 << ");";
          emit(ossLim.str());
          ossLim.str("");
          // yScale = d6 * d11 = bn_d6_ * d11
          ossLim << "        float yScale = bn_d6_" << var << " * " << d11 << ";";
          emit(ossLim.str());
          ossLim.str("");
          // yMax = d1 * d11 = bn_d1_ * d11
          ossLim << "        float yMax = bn_d1_" << var << " * " << d11 << ";";
          emit(ossLim.str());
          ossLim.str("");

          if (j < minOctaves)
          {
            uint32_t minIdx = minOctaves - 1 - j;
            ossLim << "        if (!bn_flag1_" << var << ") bn_d8_" << var
                   << " += blendedNoiseOctave(" << minIdx << "u, lx, ly, lz, yScale, yMax) / " << d11 << ";";
            emit(ossLim.str());
            ossLim.str("");
          }

          if (j < maxOctaves)
          {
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
        if (node.child1 != UINT32_MAX)
        {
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
    // 样条节点 - 向量化 Branchless 实现 (GPU 友好)
    // ============================================================================
    // 优化策略:
    // 1. 用 vec4 + step() 一次性比较多个 location，避免 if-else 链
    // 2. 用 branchless mix() 处理边界外推
    // 3. 预计算所有常量数组 (locations, dx, m0, m1)
    // ============================================================================

    std::string DensityIRCompiler::visitSpline(const IRNode &node)
    {
      // 先递归处理输入节点
      std::string inputVar = visitNode(node.child1);
      std::string var = newTempVar();

      // 获取样条索引
      uint32_t splineIdx = node.data.spline.splineIndex;

      // 检查样条数据是否可用
      const DensityIR &ir = *m_currentIR;
      if (splineIdx >= ir.splines.size())
      {
        emitComment("Spline error: invalid index " + std::to_string(splineIdx));
        emit("    float " + var + " = " + inputVar + ";");
        return var;
      }

      const SplineEntry &spline = ir.splines[splineIdx];
      uint32_t pointCount = spline.pointCount;
      uint32_t baseOffset = spline.pointOffset;

      if (pointCount == 0)
      {
        emitComment("Spline: empty spline");
        emit("    float " + var + " = 0.0;");
        return var;
      }

      if (pointCount == 1)
      {
        // 只有一个点，递归访问该点的值节点
        const SplinePoint &p0 = ir.splinePoints[baseOffset];
        std::string valVar = visitNode(p0.valueIndex);
        emit("    float " + var + " = " + valVar + "; // Single point spline");
        return var;
      }

      emitComment("Spline[" + std::to_string(pointCount) + "pts] branchless");

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);

      // 获取边界点
      const SplinePoint &pFirst = ir.splinePoints[baseOffset];
      const SplinePoint &pLast = ir.splinePoints[baseOffset + pointCount - 1];

      // 首先为所有样条点值递归生成代码
      std::vector<std::string> pointVars;
      for (uint32_t i = 0; i < pointCount; i++)
      {
        const SplinePoint &pt = ir.splinePoints[baseOffset + i];
        std::string ptVar = visitNode(pt.valueIndex);
        pointVars.push_back(ptVar);
      }

      // 预计算区间数据: 每区间需要 (loc0, dx, m0, m1)
      uint32_t segCount = pointCount - 1;
      std::vector<float> locs, dxs, m0s, m1s;
      for (uint32_t i = 0; i < segCount; i++)
      {
        const SplinePoint &p0 = ir.splinePoints[baseOffset + i];
        const SplinePoint &p1 = ir.splinePoints[baseOffset + i + 1];
        float dx = p1.location - p0.location;
        locs.push_back(p0.location);
        dxs.push_back(dx);
        m0s.push_back(p0.derivative * dx);
        m1s.push_back(p1.derivative * dx);
      }

      emit("    float sp_x_" + var + " = " + inputVar + ";");

      // ========== 步骤1: 向量化索引查找 ==========
      // segIdx = 落在第几个区间 (0 到 segCount-1)
      // 计算方法: 累加 step(loc[i+1], x)，得到 x 超过了多少个分界点
      emit("    // Vectorized segment index lookup");

      // 生成 vec4 批量比较
      uint32_t numVec4 = (segCount + 3) / 4;
      std::string idxExpr = "";

      for (uint32_t v = 0; v < numVec4; v++)
      {
        oss.str("");
        oss << "vec4(";
        for (uint32_t j = 0; j < 4; j++)
        {
          uint32_t idx = v * 4 + j;
          if (idx < segCount)
          {
            // 比较 x >= loc[idx+1]，即下一个点的位置
            const SplinePoint &pNext = ir.splinePoints[baseOffset + idx + 1];
            oss << pNext.location;
          }
          else
          {
            oss << "1e30"; // 填充大数，永远不会触发
          }
          if (j < 3)
            oss << ", ";
        }
        oss << ")";

        std::string vecName = "sp_locs" + std::to_string(v) + "_" + var;
        emit("    vec4 " + vecName + " = " + oss.str() + ";");

        if (v == 0)
        {
          idxExpr = "dot(step(" + vecName + ", vec4(sp_x_" + var + ")), vec4(1.0))";
        }
        else
        {
          idxExpr += " + dot(step(" + vecName + ", vec4(sp_x_" + var + ")), vec4(1.0))";
        }
      }

      emit("    int sp_seg_" + var + " = int(" + idxExpr + ");");
      emit("    sp_seg_" + var + " = clamp(sp_seg_" + var + ", 0, " + std::to_string(segCount - 1) + ");");

      // ========== 步骤2: 生成常量数组 ==========
      // 区间起始位置数组
      oss.str("");
      oss << "float[" << segCount << "](";
      for (uint32_t i = 0; i < segCount; i++)
      {
        oss << locs[i];
        if (i < segCount - 1)
          oss << ", ";
      }
      oss << ")";
      emit("    float sp_loc0_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

      // dx 数组
      oss.str("");
      oss << "float[" << segCount << "](";
      for (uint32_t i = 0; i < segCount; i++)
      {
        oss << dxs[i];
        if (i < segCount - 1)
          oss << ", ";
      }
      oss << ")";
      emit("    float sp_dx_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

      // m0 数组
      oss.str("");
      oss << "float[" << segCount << "](";
      for (uint32_t i = 0; i < segCount; i++)
      {
        oss << m0s[i];
        if (i < segCount - 1)
          oss << ", ";
      }
      oss << ")";
      emit("    float sp_m0_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

      // m1 数组
      oss.str("");
      oss << "float[" << segCount << "](";
      for (uint32_t i = 0; i < segCount; i++)
      {
        oss << m1s[i];
        if (i < segCount - 1)
          oss << ", ";
      }
      oss << ")";
      emit("    float sp_m1_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

      // ========== 步骤3: 生成值数组并索引 ==========
      oss.str("");
      oss << "float[" << pointCount << "](";
      for (uint32_t i = 0; i < pointCount; i++)
      {
        oss << pointVars[i];
        if (i < pointCount - 1)
          oss << ", ";
      }
      oss << ")";
      std::string valArrayStr = oss.str();

      emit("    float sp_v0_" + var + " = " + valArrayStr + "[sp_seg_" + var + "];");
      emit("    float sp_v1_" + var + " = " + valArrayStr + "[sp_seg_" + var + " + 1];");

      // ========== 步骤4: Hermite 插值计算 ==========
      emit("    // Hermite interpolation");
      emit("    float sp_t_" + var + " = (sp_x_" + var + " - sp_loc0_" + var + ") / sp_dx_" + var + ";");
      emit("    sp_t_" + var + " = clamp(sp_t_" + var + ", 0.0, 1.0);");
      emit("    float sp_dv_" + var + " = sp_v1_" + var + " - sp_v0_" + var + ";");
      emit("    float sp_h8_" + var + " = sp_m0_" + var + " - sp_dv_" + var + ";");
      emit("    float sp_h9_" + var + " = -sp_m1_" + var + " + sp_dv_" + var + ";");
      emit("    float sp_inner_" + var + " = mix(sp_v0_" + var + ", sp_v1_" + var + ", sp_t_" + var + ") + "
                                                                                                      "sp_t_" +
           var + " * (1.0 - sp_t_" + var + ") * mix(sp_h8_" + var + ", sp_h9_" + var + ", sp_t_" + var + ");");

      // ========== 步骤5: Branchless 边界外推 ==========
      // 原始逻辑: x < pFirst.location → 左外推, x >= pLast.location → 右外推
      emit("    // Branchless boundary extrapolation");
      oss.str("");
      oss << "    float sp_leftExtrap_" << var << " = " << pointVars[0];
      if (pFirst.derivative != 0.0f)
      {
        oss << " + " << pFirst.derivative << " * (sp_x_" << var << " - " << pFirst.location << ")";
      }
      oss << ";";
      emit(oss.str());

      oss.str("");
      oss << "    float sp_rightExtrap_" << var << " = " << pointVars[pointCount - 1];
      if (pLast.derivative != 0.0f)
      {
        oss << " + " << pLast.derivative << " * (sp_x_" << var << " - " << pLast.location << ")";
      }
      oss << ";";
      emit(oss.str());

      // step(edge, x) = 1.0 if x >= edge, else 0.0
      // 左边界: x < pFirst.location → 使用 1.0 - step(pFirst.location, x)
      // 右边界: x >= pLast.location → 使用 step(pLast.location, x)
      oss.str("");
      oss << "    float sp_inLeft_" << var << " = 1.0 - step(" << pFirst.location << ", sp_x_" << var << ");";
      emit(oss.str());

      oss.str("");
      oss << "    float sp_inRight_" << var << " = step(" << pLast.location << ", sp_x_" << var << ");";
      emit(oss.str());

      // 最终结果: 优先左边界，其次右边界，否则内部插值
      emit("    float " + var + " = mix(mix(sp_inner_" + var + ", sp_rightExtrap_" + var + ", sp_inRight_" + var + "), "
                                                                                                                   "sp_leftExtrap_" +
           var + ", sp_inLeft_" + var + ");");

      return var;
    }

    // ============================================================================
    // BlendAlpha - 返回常量 1.0
    // ============================================================================

    std::string DensityIRCompiler::visitBlendAlpha(const IRNode &node)
    {
      std::string var = newTempVar();
      emit("    float " + var + " = 1.0; // BlendAlpha");
      return var;
    }

    // ============================================================================
    // BlendOffset - 返回常量 0.0
    // ============================================================================

    std::string DensityIRCompiler::visitBlendOffset(const IRNode &node)
    {
      std::string var = newTempVar();
      emit("    float " + var + " = 0.0; // BlendOffset");
      return var;
    }

    // ============================================================================
    // Shift/ShiftA/ShiftB - 坐标偏移噪声
    // ============================================================================

    std::string DensityIRCompiler::visitShift(const IRNode &node)
    {
      std::string var = newTempVar();

      // Shift 节点生成一个偏移值 (噪声采样结果 * 4)
      // 参考 CPU 实现: density_ir.cpp
      // 固定 scale = 0.25 (Vanilla: offsetNoise().getValue(x*0.25, y*0.25, z*0.25) * 4.0)
      // Shift:  (x, y, z)
      // ShiftA: (x, 0, z)
      // ShiftB: (z, x, 0)

      // 固定使用 0.25 scale
      constexpr double scale = 0.25;
      uint32_t localNoiseIdx = node.data.noise.noiseIndex;
      // 应用噪声索引偏移 (用于多 IR 合并场景)
      uint32_t globalNoiseIdx = localNoiseIdx + m_noiseIndexOffset;

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);

      switch (node.type)
      {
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
      // 注意: globalNoiseIdx 是应用偏移后的 NormalNoise 索引
      emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ") * 4.0;");

      return var;
    }

    // ============================================================================
    // WeirdScaled - 洞穴变形噪声
    // ============================================================================

    std::string DensityIRCompiler::visitWeirdScaled(const IRNode &node)
    {
      // WeirdScaled: 根据输入值动态调整采样尺度
      // 用于意大利面洞穴等
      // 参考 CPU: scale = getSpaghettiRarity3D/2D(input)
      //          noise = sample(x/scale, y/scale, z/scale)
      //          result = scale * abs(noise)

      std::string inputVar = visitNode(node.child1);
      std::string var = newTempVar();

      // 从节点获取参数
      uint32_t localNoiseIdx = node.data.weirdScaled.noiseIndex;
      // 应用噪声索引偏移 (用于多 IR 合并场景)
      uint32_t globalNoiseIdx = localNoiseIdx + m_noiseIndexOffset;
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

      switch (mapperType)
      {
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
      // 注意: globalNoiseIdx 是应用偏移后的 NormalNoise 索引
      emit("    float coordX_" + var + " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) / scale_" + var + ";");
      emit("    float coordY_" + var + " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) / scale_" + var + ";");
      emit("    float coordZ_" + var + " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) / scale_" + var + ";");

      emit("    float noise_" + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");

      // 最终值: scale * abs(noise)
      emit("    float " + var + " = scale_" + var + " * abs(noise_" + var + ");");

      return var;
    }

    // ============================================================================
    // EndIsland - 末地岛屿密度
    // ============================================================================

    std::string DensityIRCompiler::visitEndIsland(const IRNode &node)
    {
      // 末地岛屿: 使用 SimplexNoise 生成岛屿分布
      // 算法: (getHeightValue(noise, blockX/8, blockZ/8) - 8.0) / 128.0
      //
      // Java 原版使用整数 blockX/blockZ，所以我们也用整数计算
      // 使用 absInt (整数部分) + localPos * cellWidth 计算精确 block 坐标
      // 注意: absFrac 在这里被忽略，因为我们需要的是整数 block 坐标

      std::string var = newTempVar();
      uint32_t endIslandIdx = node.data.endIsland.endIslandIndex;

      emitComment("EndIsland - End dimension island density");
      emitComment("使用 absInt (整数部分) 计算精确的整数 block 坐标");

      // 计算精确的整数 block 坐标
      if (m_isStandaloneBody) {
        // 独立函数体模式: localPos = uvec3(0), 无 uDensityConfig，直接使用 absInt
        emit("    int blockX_" + var + " = uCoord.absInt.x;");
        emit("    int blockZ_" + var + " = uCoord.absInt.z;");
      } else if (m_inPhase1Interp) {
        // Phase 1 Interp 模式: 使用 uGlobalConfig 而非 uDensityConfig
        emit("    int blockX_" + var + " = uCoord.absInt.x + int(localPos.x) * int(uGlobalConfig.cellWidth);");
        emit("    int blockZ_" + var + " = uCoord.absInt.z + int(localPos.z) * int(uGlobalConfig.cellWidth);");
      } else {
        // 完整着色器模式: 使用 absInt + localPos * cellWidth
        emit("    int blockX_" + var + " = uCoord.absInt.x + int(localPos.x) * int(uDensityConfig.cellWidth);");
        emit("    int blockZ_" + var + " = uCoord.absInt.z + int(localPos.z) * int(uDensityConfig.cellWidth);");
      }
      emit("    float " + var + " = computeEndIsland(" + std::to_string(endIslandIdx) +
           "u, blockX_" + var + ", blockZ_" + var + ");");

      return var;
    }

    // ============================================================================
    // Reference - 引用其他密度函数
    // ============================================================================

    std::string DensityIRCompiler::visitReference(const IRNode &node)
    {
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

    std::string DensityIRCompiler::visitBlendDensity(const IRNode &node)
    {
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

    std::string getNoiseAccessFunctionsGLSL()
    {
      return R"GLSL(
// =============================================================================
// 噪声数据访问函数 (从 uNoiseData SSBO 读取)
// =============================================================================

PerlinNoiseDef getPerlinNoiseDef(uint idx) {
    PerlinNoiseDef def;
    def.octaveOffset = uNoiseData.rawData[idx + 0u];
    def.octaveCount = uNoiseData.rawData[idx + 1u];
    def.firstOctave = int(uNoiseData.rawData[idx + 2u]);
    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[idx + 3u]);
    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 4u]);
    return def;
}

NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {
    // header 大小是 32 bytes = 8 uints
    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;
    uint idx = baseOffset + noiseIdx * 20u;  // NormalNoiseDef = 80 bytes = 20 uints
    NormalNoiseDef def;
    def.first = getPerlinNoiseDef(idx);
    def.second = getPerlinNoiseDef(idx + 8u);
    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);
    return def;
}

// 获取八度 permutation 表 (SoA: perm 在 meta 之后，每八度 256 int32)
int getOctavePerm(uint octaveIdx, int permIdx) {
    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveIdx * 256u;  // 256 uints per octave
    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

// 获取八度原点偏移和振幅 (SoA: meta 在 def 之后，每八度 4 floats)
vec4 getOctaveData(uint octaveIdx) {
    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;
    uint metaBase = baseOffset + octaveIdx * 4u;  // 4 uints per meta
    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);
    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);
    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);
    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);
    return vec4(xo, yo, zo, amplitude);
}

)GLSL";
    }

    std::string getNoiseLibraryGLSL()
    {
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
            // 采样八度 - 使用 perlinWrap 防止大坐标精度问题
            // 匹配 Java: improvedNoise.noise(wrap(x * e), wrap(y * e), wrap(z * e))
            float octaveVal = sampleOctave(octaveIdx, 
                                           perlinWrap(x * inputFactor), 
                                           perlinWrap(y * inputFactor), 
                                           perlinWrap(z * inputFactor));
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

    std::string getBlendedNoiseLibraryGLSL()
    {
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

    std::string getEndIslandLibraryGLSL()
    {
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

    std::string getPerlinSimplexNoiseLibraryGLSL()
    {
      return R"GLSL(
// =============================================================================
// PerlinSimplexNoise 多八度 2D Simplex Noise (装饰阶段)
// =============================================================================

// 注意: 使用与 EndIsland 相同的 Simplex Noise 常量 (F2, G2, GRAD2 等)
// 如果 EndIsland 未启用，这里需要重新定义

#ifndef SIMPLEX_CONSTANTS_DEFINED
#define SIMPLEX_CONSTANTS_DEFINED
const float PS_SQRT_3 = 1.7320508075688772;
const float PS_F2 = 0.5 * (PS_SQRT_3 - 1.0);
const float PS_G2 = (3.0 - PS_SQRT_3) / 6.0;

const vec2 PS_GRAD2[12] = vec2[12](
    vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
    vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
    vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
);
#endif

// 获取 PerlinSimplex 实例的八度数据
int getSimplexOctavePerm(uint instanceIdx, uint octaveOffset, int permIdx) {
    // SimplexOctave = 1040 bytes = 260 uints
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    return int(uPerlinSimplex.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

vec2 getSimplexOctaveOffset(uint instanceIdx, uint octaveOffset) {
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    float xo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 256u]);
    float yo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 257u]);
    return vec2(xo, yo);
}

// 获取 PerlinSimplex 实例头部信息
void getPerlinSimplexHeader(uint instanceIdx, out float freqInputFactor, 
                            out float freqValueFactor, out uint octaveCount,
                            out uint validMask, out uint octaveArrayOffset) {
    // PerlinSimplexHeader = 32 bytes = 8 uints
    uint baseOffset = (uPerlinSimplex.headerArrayOffset / 4u) - 8u;
    uint headerBase = baseOffset + instanceIdx * 8u;
    
    freqInputFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 0u]);
    freqValueFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 1u]);
    octaveCount = uPerlinSimplex.rawData[headerBase + 2u];
    validMask = uPerlinSimplex.rawData[headerBase + 3u];
    octaveArrayOffset = uPerlinSimplex.rawData[headerBase + 4u];
}

// 单八度 Simplex Noise 2D (用于 PerlinSimplex)
float simplexNoise2D_PS(uint octaveArrayBase, uint localOctaveIdx, float x, float y) {
    uint octaveOffset = octaveArrayBase + localOctaveIdx;
    
    // 倾斜到单纯形网格
    float s = (x + y) * PS_F2;
    int i = int(floor(x + s));
    int j = int(floor(y + s));
    
    // 反倾斜
    float t = float(i + j) * PS_G2;
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;
    
    // 三角形顺序
    int i1 = x0 > y0 ? 1 : 0;
    int j1 = x0 > y0 ? 0 : 1;
    
    float x1 = x0 - float(i1) + PS_G2;
    float y1 = y0 - float(j1) + PS_G2;
    float x2 = x0 - 1.0 + 2.0 * PS_G2;
    float y2 = y0 - 1.0 + 2.0 * PS_G2;
    
    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;
    
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    
    int pjj = int(uPerlinSimplex.rawData[octaveBase + uint(jj)]);
    int pjj1 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + j1) & 255)]);
    int pjj2 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + 1) & 255)]);
    
    int gi0 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + pjj) & 255)]) % 12;
    int gi1 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + i1 + pjj1) & 255)]) % 12;
    int gi2 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + 1 + pjj2) & 255)]) % 12;
    
    // 各角贡献
    float t0 = 0.5 - x0*x0 - y0*y0;
    float n0 = t0 < 0.0 ? 0.0 : t0*t0*t0*t0 * dot(PS_GRAD2[gi0], vec2(x0, y0));
    
    float t1 = 0.5 - x1*x1 - y1*y1;
    float n1 = t1 < 0.0 ? 0.0 : t1*t1*t1*t1 * dot(PS_GRAD2[gi1], vec2(x1, y1));
    
    float t2 = 0.5 - x2*x2 - y2*y2;
    float n2 = t2 < 0.0 ? 0.0 : t2*t2*t2*t2 * dot(PS_GRAD2[gi2], vec2(x2, y2));
    
    return 70.0 * (n0 + n1 + n2);
}

// 完整的多八度 PerlinSimplexNoise
float computePerlinSimplexNoise(uint instanceIdx, float x, float y, bool useOffsets) {
    float freqInputFactor, freqValueFactor;
    uint octaveCount, validMask, octaveArrayBase;
    getPerlinSimplexHeader(instanceIdx, freqInputFactor, freqValueFactor, 
                           octaveCount, validMask, octaveArrayBase);
    
    float value = 0.0;
    float freq = freqInputFactor;
    uint localOctaveIdx = 0u;
    
    for (uint i = 0u; i < octaveCount && i < 16u; i++) {
        if ((validMask & (1u << i)) != 0u) {
            float sampleX = x * freq;
            float sampleY = y * freq;
            
            if (useOffsets) {
                vec2 offset = getSimplexOctaveOffset(instanceIdx, octaveArrayBase + localOctaveIdx);
                sampleX += offset.x;
                sampleY += offset.y;
            }
            
            float noiseVal = simplexNoise2D_PS(octaveArrayBase, localOctaveIdx, sampleX, sampleY);
            value += freqValueFactor * noiseVal;
            
            localOctaveIdx++;
        }
        
        freqValueFactor *= 2.0;
        freq /= 2.0;
    }
    
    return value;
}
)GLSL";
    }

    std::string getPerlinNoiseGLSL()
    {
      return getNoiseLibraryGLSL();
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
