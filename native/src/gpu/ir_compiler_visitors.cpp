/**
 * @file ir_compiler_visitors.cpp
 * @brief Builtin DensityIR node emitter implementations.
 *
 * Default node semantics live here and are registered through
 * BuiltinIRNodeGenerators.cpp. DensityIRCompiler owns traversal/state only.
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/BuiltinIRNodeEmitters.h"
#include "gpu/ir_plugin.h"
#include <sstream>
#include <iomanip>
#include <cmath>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 基础节点
    // ============================================================================

    std::string emitConstantNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();

      // 使用 std::setprecision 保证浮点精度
      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8) << node.data.constant.value;

      ctx.emit("    float " + var + " = " + oss.str() + ";");
      return var;
    }

    std::string emitYClampedGradientNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();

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

      ctx.emit(oss.str());
      return var;
    }

    // ============================================================================
    // 一元运算
    // ============================================================================

    std::string emitUnaryNode(const IRNode &node, CodeGenContext &ctx)
    {
      // 先递归处理子节点
      std::string inputVar = ctx.visitChild(node.child1);
      std::string var = ctx.newTempVar();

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

      ctx.emit("    float " + var + " = " + op + ";");
      return var;
    }

    // ============================================================================
    // 二元运算
    // ============================================================================

    std::string emitBinaryNode(const IRNode &node, CodeGenContext &ctx)
    {
      // 先递归处理两个子节点
      std::string leftVar = ctx.visitChild(node.child1);
      std::string rightVar = ctx.visitChild(node.child2);
      std::string var = ctx.newTempVar();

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

      ctx.emit("    float " + var + " = " + op + ";");
      return var;
    }

    // ============================================================================
    // 范围操作
    // ============================================================================

    std::string emitClampNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string inputVar = ctx.visitChild(node.child1);
      std::string var = ctx.newTempVar();

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);
      oss << "    float " << var << " = clamp(" << inputVar
          << ", " << node.data.clamp.minValue
          << ", " << node.data.clamp.maxValue << ");";

      ctx.emit(oss.str());
      return var;
    }

    // ============================================================================
    // 条件选择
    // ============================================================================

    std::string emitRangeChoiceNode(const IRNode &node, CodeGenContext &ctx)
    {
      // RangeChoice: 根据 input 值选择 whenInRange 或 whenOutOfRange
      std::string inputVar = ctx.visitChild(node.child1);
      std::string inRangeVar = ctx.visitChild(node.child2);
      std::string outRangeVar = ctx.visitChild(node.child3);
      std::string var = ctx.newTempVar();

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);
      oss << "    float " << var << " = (" << inputVar
          << " >= " << node.data.rangeChoice.minInclusive
          << " && " << inputVar << " < " << node.data.rangeChoice.maxExclusive
          << ") ? " << inRangeVar << " : " << outRangeVar << ";";

      ctx.emit(oss.str());
      return var;
    }

    // ============================================================================
    // 噪声节点 - 使用 NormalNoise 多八度采样
    // ============================================================================

    std::string emitNoiseNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();

      // 获取 scale 参数
      double xzScale = node.data.noise.xzScale;
      double yScale = node.data.noise.yScale;
      uint32_t localNoiseIdx = node.data.noise.noiseIndex;

      // 应用噪声索引偏移 (用于多 IR 合并场景)
      // 注意：BlendedNoise 使用独立的 blendedNoiseData，不需要偏移
      uint32_t globalNoiseIdx = localNoiseIdx + ctx.noiseIndexOffset();

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);

      // 根据噪声类型生成不同代码
      switch (node.type)
      {
      case IRNodeType::Noise:
      {
        ctx.emitComment("Noise localIdx=" + std::to_string(localNoiseIdx) +
                    " globalIdx=" + std::to_string(globalNoiseIdx) +
                    " - NormalNoise multi-octave sampling");
        oss << "    // Scale: xz=" << xzScale << ", y=" << yScale
            << ", localNoiseIdx=" << localNoiseIdx << ", globalNoiseIdx=" << globalNoiseIdx;
        ctx.emit(oss.str());
        oss.str("");

        // 使用精度分割坐标 (absInt + absFrac) 以保持与 CPU double 精度一致
        oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << xzScale << ";";
        ctx.emit(oss.str());
        oss.str("");

        oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << yScale << ";";
        ctx.emit(oss.str());
        oss.str("");

        oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << xzScale << ";";
        ctx.emit(oss.str());
        oss.str("");

        // 使用 sampleNormalNoise 进行完整的多八度采样 (使用全局索引)
        ctx.emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
      }
      break;

      case IRNodeType::ShiftedNoise:
      {
        // ShiftedNoise: noise(x*scale + shiftX, y*scale + shiftY, z*scale + shiftZ)
        // child1 = shiftX function, child2 = shiftY function, child3 = shiftZ function
        ctx.emitComment("ShiftedNoise localIdx=" + std::to_string(localNoiseIdx) +
                    " globalIdx=" + std::to_string(globalNoiseIdx));

        // 先计算 shift 值
        std::string shiftXVar = "0.0";
        std::string shiftYVar = "0.0";
        std::string shiftZVar = "0.0";

        if (node.child1 != UINT32_MAX)
        {
          shiftXVar = ctx.visitChild(node.child1);
        }
        if (node.child2 != UINT32_MAX)
        {
          shiftYVar = ctx.visitChild(node.child2);
        }
        if (node.child3 != UINT32_MAX)
        {
          shiftZVar = ctx.visitChild(node.child3);
        }

        oss << "    // Scale: xz=" << xzScale << ", y=" << yScale
            << ", localNoiseIdx=" << localNoiseIdx << ", globalNoiseIdx=" << globalNoiseIdx;
        ctx.emit(oss.str());
        oss.str("");

        // 使用精度分割坐标 (absInt + absFrac) + shiftX/Y/Z
        oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << xzScale
            << " + " << shiftXVar << ";";
        ctx.emit(oss.str());
        oss.str("");

        // Y 坐标 + shiftY
        oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << yScale
            << " + " << shiftYVar << ";";
        ctx.emit(oss.str());
        oss.str("");

        // Z 坐标 + shiftZ
        oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << xzScale
            << " + " << shiftZVar << ";";
        ctx.emit(oss.str());
        oss.str("");

        // 使用 sampleNormalNoise (使用全局索引)
        ctx.emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");
      }
      break;

      case IRNodeType::BlendedNoise:
      {
        // BlendedNoise - 3 层 Perlin 噪声混合
        // 参考 CPU: BlendedNoiseData::compute()
        // 注意：BlendedNoise 使用独立的 blendedNoiseData，本地索引直接使用
        uint32_t noiseIdx = localNoiseIdx;

        ctx.emitComment("BlendedNoise - compile-time unrolled implementation");

        // 获取编译期 octave 数量和 xzMultiplier/yMultiplier
        const DensityIR &ir = ctx.getIR();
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
        ctx.emit("    float bn_xzMult_" + var + " = uBlendedNoise.header.xzMultiplier;");
        ctx.emit("    float bn_yMult_" + var + " = uBlendedNoise.header.yMultiplier;");

        // d0 = blockX * xzMultiplier, d1 = blockY * yMultiplier, d2 = blockZ * xzMultiplier
        ctx.emit("    float bn_d0_" + var + " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * bn_xzMult_" + var + ";");
        ctx.emit("    float bn_d1_" + var + " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * bn_yMult_" + var + ";");
        ctx.emit("    float bn_d2_" + var + " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * bn_xzMult_" + var + ";");

        // 从 BlendedNoiseData SSBO 读取参数 (使用 header)
        ctx.emit("    float bn_xzFactor_" + var + " = uBlendedNoise.header.xzFactor;");
        ctx.emit("    float bn_yFactor_" + var + " = uBlendedNoise.header.yFactor;");
        ctx.emit("    float bn_smear_" + var + " = uBlendedNoise.header.smearScaleMultiplier;");

        // 主噪声坐标 (scaled by factor)
        ctx.emit("    float bn_d3_" + var + " = bn_d0_" + var + " / bn_xzFactor_" + var + ";");
        ctx.emit("    float bn_d4_" + var + " = bn_d1_" + var + " / bn_yFactor_" + var + ";");
        ctx.emit("    float bn_d5_" + var + " = bn_d2_" + var + " / bn_xzFactor_" + var + ";");

        // Smear 参数 (使用运行时读取的 bn_yMult_)
        ctx.emit("    float bn_d6_" + var + " = bn_yMult_" + var + " * bn_smear_" + var + ";");
        ctx.emit("    float bn_d7_" + var + " = bn_d6_" + var + " / bn_yFactor_" + var + ";");

        ctx.emit("");
        ctx.emitComment("Sample main noise (" + std::to_string(mainOctaves) + " octaves, compile-time unrolled)");
        ctx.emit("    float bn_d10_" + var + " = 0.0;");

        // 编译期展开 main noise 采样
        // CPU: mainNoise.octaves[octIdx].sampleWithYScale(perlinWrap(d3*d11), perlinWrap(d4*d11), perlinWrap(d5*d11), d7*d11, d4*d11)
        double d11 = 1.0;
        for (uint32_t i = 0; i < mainOctaves && i < 8; i++)
        {
          uint32_t octaveIdx = mainStartIdx + (mainOctaves - 1 - i);
          std::ostringstream ossOct;
          ossOct << std::fixed << std::setprecision(8);

          ctx.emit("    {");
          // 坐标 = d3 * d11, d4 * d11, d5 * d11 (经过 perlinWrap)
          ossOct << "        float mx = perlinWrap(bn_d3_" << var << " * " << d11 << ");";
          ctx.emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float my = perlinWrap(bn_d4_" << var << " * " << d11 << ");";
          ctx.emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float mz = perlinWrap(bn_d5_" << var << " * " << d11 << ");";
          ctx.emit(ossOct.str());
          ossOct.str("");
          // yScale = d7 * d11, yMax = d4 * d11
          ossOct << "        float yScale = bn_d7_" << var << " * " << d11 << ";";
          ctx.emit(ossOct.str());
          ossOct.str("");
          ossOct << "        float yMax = bn_d4_" << var << " * " << d11 << ";";
          ctx.emit(ossOct.str());
          ossOct.str("");
          // 调用新版本的 blendedNoiseOctave (带 yScale, yMax)
          ossOct << "        bn_d10_" << var << " += blendedNoiseOctave(" << octaveIdx << "u, mx, my, mz, yScale, yMax) / " << d11 << ";";
          ctx.emit(ossOct.str());
          ctx.emit("    }");
          d11 /= 2.0;
        }

        ctx.emit("");
        ctx.emitComment("Interpolation factor from main noise");
        ctx.emit("    float bn_d16_" + var + " = (bn_d10_" + var + " / 10.0 + 1.0) / 2.0;");
        ctx.emit("    bool bn_flag1_" + var + " = bn_d16_" + var + " >= 1.0;");
        ctx.emit("    bool bn_flag2_" + var + " = bn_d16_" + var + " <= 0.0;");

        ctx.emit("");
        ctx.emitComment("Sample limit noises (" + std::to_string(std::max(minOctaves, maxOctaves)) + " octaves, compile-time unrolled)");
        ctx.emit("    float bn_d8_" + var + " = 0.0;"); // minLimit
        ctx.emit("    float bn_d9_" + var + " = 0.0;"); // maxLimit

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

          ctx.emit("    {");
          // 坐标 = perlinWrap(d0*d11), perlinWrap(d1*d11), perlinWrap(d2*d11)
          ossLim << "        float lx = perlinWrap(bn_d0_" << var << " * " << d11 << ");";
          ctx.emit(ossLim.str());
          ossLim.str("");
          ossLim << "        float ly = perlinWrap(bn_d1_" << var << " * " << d11 << ");";
          ctx.emit(ossLim.str());
          ossLim.str("");
          ossLim << "        float lz = perlinWrap(bn_d2_" << var << " * " << d11 << ");";
          ctx.emit(ossLim.str());
          ossLim.str("");
          // yScale = d6 * d11 = bn_d6_ * d11
          ossLim << "        float yScale = bn_d6_" << var << " * " << d11 << ";";
          ctx.emit(ossLim.str());
          ossLim.str("");
          // yMax = d1 * d11 = bn_d1_ * d11
          ossLim << "        float yMax = bn_d1_" << var << " * " << d11 << ";";
          ctx.emit(ossLim.str());
          ossLim.str("");

          if (j < minOctaves)
          {
            uint32_t minIdx = minOctaves - 1 - j;
            ossLim << "        if (!bn_flag1_" << var << ") bn_d8_" << var
                   << " += blendedNoiseOctave(" << minIdx << "u, lx, ly, lz, yScale, yMax) / " << d11 << ";";
            ctx.emit(ossLim.str());
            ossLim.str("");
          }

          if (j < maxOctaves)
          {
            uint32_t maxIdx = minOctaves + (maxOctaves - 1 - j);
            ossLim << "        if (!bn_flag2_" << var << ") bn_d9_" << var
                   << " += blendedNoiseOctave(" << maxIdx << "u, lx, ly, lz, yScale, yMax) / " << d11 << ";";
            ctx.emit(ossLim.str());
          }

          ctx.emit("    }");
          d11 /= 2.0;
        }

        ctx.emit("");
        ctx.emitComment("Final interpolation: clampedLerp(d8/512, d9/512, d16) / 128");
        ctx.emit("    float bn_minVal_" + var + " = bn_d8_" + var + " / 512.0;");
        ctx.emit("    float bn_maxVal_" + var + " = bn_d9_" + var + " / 512.0;");
        ctx.emit("    float bn_t_" + var + " = clamp(bn_d16_" + var + ", 0.0, 1.0);");
        ctx.emit("    float " + var + " = (bn_minVal_" + var + " + bn_t_" + var + " * (bn_maxVal_" + var + " - bn_minVal_" + var + ")) / 128.0;");
      }
      break;

      default:
        throw std::runtime_error("emitNoiseNode called for non-noise IR node");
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

    std::string emitSplineNode(const IRNode &node, CodeGenContext &ctx)
    {
      // 先递归处理输入节点
      std::string inputVar = ctx.visitChild(node.child1);
      std::string var = ctx.newTempVar();

      // 获取样条索引
      uint32_t splineIdx = node.data.spline.splineIndex;

      // 检查样条数据是否可用
      const DensityIR &ir = ctx.getIR();
      if (splineIdx >= ir.splines.size())
      {
        ctx.emitComment("Spline error: invalid index " + std::to_string(splineIdx));
        ctx.emit("    float " + var + " = " + inputVar + ";");
        return var;
      }

      const SplineEntry &spline = ir.splines[splineIdx];
      uint32_t pointCount = spline.pointCount;
      uint32_t baseOffset = spline.pointOffset;

      if (pointCount == 0)
      {
        ctx.emitComment("Spline: empty spline");
        ctx.emit("    float " + var + " = 0.0;");
        return var;
      }

      if (pointCount == 1)
      {
        // 只有一个点，递归访问该点的值节点
        const SplinePoint &p0 = ir.splinePoints[baseOffset];
        std::string valVar = ctx.visitChild(p0.valueIndex);
        ctx.emit("    float " + var + " = " + valVar + "; // Single point spline");
        return var;
      }

      ctx.emitComment("Spline[" + std::to_string(pointCount) + "pts] branchless");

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
        std::string ptVar = ctx.visitChild(pt.valueIndex);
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

      ctx.emit("    float sp_x_" + var + " = " + inputVar + ";");

      // ========== 步骤1: 向量化索引查找 ==========
      // segIdx = 落在第几个区间 (0 到 segCount-1)
      // 计算方法: 累加 step(loc[i+1], x)，得到 x 超过了多少个分界点
      ctx.emit("    // Vectorized segment index lookup");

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
        ctx.emit("    vec4 " + vecName + " = " + oss.str() + ";");

        if (v == 0)
        {
          idxExpr = "dot(step(" + vecName + ", vec4(sp_x_" + var + ")), vec4(1.0))";
        }
        else
        {
          idxExpr += " + dot(step(" + vecName + ", vec4(sp_x_" + var + ")), vec4(1.0))";
        }
      }

      ctx.emit("    int sp_seg_" + var + " = int(" + idxExpr + ");");
      ctx.emit("    sp_seg_" + var + " = clamp(sp_seg_" + var + ", 0, " + std::to_string(segCount - 1) + ");");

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
      ctx.emit("    float sp_loc0_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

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
      ctx.emit("    float sp_dx_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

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
      ctx.emit("    float sp_m0_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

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
      ctx.emit("    float sp_m1_" + var + " = " + oss.str() + "[sp_seg_" + var + "];");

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

      ctx.emit("    float sp_v0_" + var + " = " + valArrayStr + "[sp_seg_" + var + "];");
      ctx.emit("    float sp_v1_" + var + " = " + valArrayStr + "[sp_seg_" + var + " + 1];");

      // ========== 步骤4: Hermite 插值计算 ==========
      ctx.emit("    // Hermite interpolation");
      ctx.emit("    float sp_t_" + var + " = (sp_x_" + var + " - sp_loc0_" + var + ") / sp_dx_" + var + ";");
      ctx.emit("    sp_t_" + var + " = clamp(sp_t_" + var + ", 0.0, 1.0);");
      ctx.emit("    float sp_dv_" + var + " = sp_v1_" + var + " - sp_v0_" + var + ";");
      ctx.emit("    float sp_h8_" + var + " = sp_m0_" + var + " - sp_dv_" + var + ";");
      ctx.emit("    float sp_h9_" + var + " = -sp_m1_" + var + " + sp_dv_" + var + ";");
      ctx.emit("    float sp_inner_" + var + " = mix(sp_v0_" + var + ", sp_v1_" + var + ", sp_t_" + var + ") + "
                                                                                                      "sp_t_" +
           var + " * (1.0 - sp_t_" + var + ") * mix(sp_h8_" + var + ", sp_h9_" + var + ", sp_t_" + var + ");");

      // ========== 步骤5: Branchless 边界外推 ==========
      // 原始逻辑: x < pFirst.location → 左外推, x >= pLast.location → 右外推
      ctx.emit("    // Branchless boundary extrapolation");
      oss.str("");
      oss << "    float sp_leftExtrap_" << var << " = " << pointVars[0];
      if (pFirst.derivative != 0.0f)
      {
        oss << " + " << pFirst.derivative << " * (sp_x_" << var << " - " << pFirst.location << ")";
      }
      oss << ";";
      ctx.emit(oss.str());

      oss.str("");
      oss << "    float sp_rightExtrap_" << var << " = " << pointVars[pointCount - 1];
      if (pLast.derivative != 0.0f)
      {
        oss << " + " << pLast.derivative << " * (sp_x_" << var << " - " << pLast.location << ")";
      }
      oss << ";";
      ctx.emit(oss.str());

      // step(edge, x) = 1.0 if x >= edge, else 0.0
      // 左边界: x < pFirst.location → 使用 1.0 - step(pFirst.location, x)
      // 右边界: x >= pLast.location → 使用 step(pLast.location, x)
      oss.str("");
      oss << "    float sp_inLeft_" << var << " = 1.0 - step(" << pFirst.location << ", sp_x_" << var << ");";
      ctx.emit(oss.str());

      oss.str("");
      oss << "    float sp_inRight_" << var << " = step(" << pLast.location << ", sp_x_" << var << ");";
      ctx.emit(oss.str());

      // 最终结果: 优先左边界，其次右边界，否则内部插值
      ctx.emit("    float " + var + " = mix(mix(sp_inner_" + var + ", sp_rightExtrap_" + var + ", sp_inRight_" + var + "), "
                                                                                                                   "sp_leftExtrap_" +
           var + ", sp_inLeft_" + var + ");");

      return var;
    }

    // ============================================================================
    // BlendAlpha - 返回常量 1.0
    // ============================================================================

    std::string emitBlendAlphaNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();
      ctx.emit("    float " + var + " = 1.0; // BlendAlpha");
      return var;
    }

    // ============================================================================
    // BlendOffset - 返回常量 0.0
    // ============================================================================

    std::string emitBlendOffsetNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();
      ctx.emit("    float " + var + " = 0.0; // BlendOffset");
      return var;
    }

    // ============================================================================
    // Shift/ShiftA/ShiftB - 坐标偏移噪声
    // ============================================================================

    std::string emitShiftNode(const IRNode &node, CodeGenContext &ctx)
    {
      std::string var = ctx.newTempVar();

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
      uint32_t globalNoiseIdx = localNoiseIdx + ctx.noiseIndexOffset();

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(8);

      switch (node.type)
      {
      case IRNodeType::Shift:
        ctx.emitComment("Shift: sample at (x*0.25, y*0.25, z*0.25) * 4");
        oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
        ctx.emit(oss.str());
        oss.str("");

        oss << "    float coordY_" << var << " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) * " << scale << ";";
        ctx.emit(oss.str());
        oss.str("");

        oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
        ctx.emit(oss.str());
        break;

      case IRNodeType::ShiftA:
        ctx.emitComment("ShiftA: sample at (x*0.25, 0, z*0.25) * 4");
        oss << "    float coordX_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
        ctx.emit(oss.str());
        oss.str("");

        ctx.emit("    float coordY_" + var + " = 0.0;");

        oss << "    float coordZ_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
        ctx.emit(oss.str());
        break;

      case IRNodeType::ShiftB:
        ctx.emitComment("ShiftB: sample at (z*0.25, x*0.25, 0) * 4");
        // 使用 z, x, 0 采样
        oss << "    float coordX_" << var << " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) * " << scale << ";";
        ctx.emit(oss.str());
        oss.str("");

        oss << "    float coordY_" << var << " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) * " << scale << ";";
        ctx.emit(oss.str());
        oss.str("");

        ctx.emit("    float coordZ_" + var + " = 0.0;");
        break;

      default:
        break;
      }

      // 提取整数和小数部分并采样
      // 注意: globalNoiseIdx 是应用偏移后的 NormalNoise 索引
      ctx.emit("    float " + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ") * 4.0;");

      return var;
    }

    // ============================================================================
    // WeirdScaled - 洞穴变形噪声
    // ============================================================================

    std::string emitWeirdScaledNode(const IRNode &node, CodeGenContext &ctx)
    {
      // WeirdScaled: 根据输入值动态调整采样尺度
      // 用于意大利面洞穴等
      // 参考 CPU: scale = getSpaghettiRarity3D/2D(input)
      //          noise = sample(x/scale, y/scale, z/scale)
      //          result = scale * abs(noise)

      std::string inputVar = ctx.visitChild(node.child1);
      std::string var = ctx.newTempVar();

      // 从节点获取参数
      uint32_t localNoiseIdx = node.data.weirdScaled.noiseIndex;
      // 应用噪声索引偏移 (用于多 IR 合并场景)
      uint32_t globalNoiseIdx = localNoiseIdx + ctx.noiseIndexOffset();
      uint8_t mapperType = node.data.weirdScaled.mapperType;

      ctx.emitComment("WeirdScaled - dynamic scale based on input");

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

      ctx.emit("    float scale_" + var + ";");

      switch (mapperType)
      {
      case 0: // TYPE_1 - 3D spaghetti
        ctx.emit("    if (" + inputVar + " < -0.5) scale_" + var + " = 0.75;");
        ctx.emit("    else if (" + inputVar + " < 0.0) scale_" + var + " = 1.0;");
        ctx.emit("    else if (" + inputVar + " < 0.5) scale_" + var + " = 1.5;");
        ctx.emit("    else scale_" + var + " = 2.0;");
        break;
      case 1: // TYPE_2 - 2D spaghetti
        ctx.emit("    if (" + inputVar + " < -0.75) scale_" + var + " = 0.5;");
        ctx.emit("    else if (" + inputVar + " < -0.5) scale_" + var + " = 0.75;");
        ctx.emit("    else if (" + inputVar + " < 0.5) scale_" + var + " = 1.0;");
        ctx.emit("    else if (" + inputVar + " < 0.75) scale_" + var + " = 2.0;");
        ctx.emit("    else scale_" + var + " = 3.0;");
        break;
      default:
        ctx.emit("    scale_" + var + " = 1.0;");
        break;
      }

      // 使用动态尺度采样噪声: coord / scale
      // 注意: globalNoiseIdx 是应用偏移后的 NormalNoise 索引
      ctx.emit("    float coordX_" + var + " = (float(uCoord.absInt.x) + uCoord.absFrac.x + float(localPos.x)) / scale_" + var + ";");
      ctx.emit("    float coordY_" + var + " = (float(uCoord.absInt.y) + uCoord.absFrac.y + float(localPos.y)) / scale_" + var + ";");
      ctx.emit("    float coordZ_" + var + " = (float(uCoord.absInt.z) + uCoord.absFrac.z + float(localPos.z)) / scale_" + var + ";");

      ctx.emit("    float noise_" + var + " = sampleNormalNoise(" + std::to_string(globalNoiseIdx) + "u, coordX_" + var + ", coordY_" + var + ", coordZ_" + var + ");");

      // 最终值: scale * abs(noise)
      ctx.emit("    float " + var + " = scale_" + var + " * abs(noise_" + var + ");");

      return var;
    }

    // ============================================================================
    // EndIsland - 末地岛屿密度
    // ============================================================================

    std::string emitEndIslandNode(const IRNode &node, CodeGenContext &ctx)
    {
      // 末地岛屿: 使用 SimplexNoise 生成岛屿分布
      // 算法: (getHeightValue(noise, blockX/8, blockZ/8) - 8.0) / 128.0
      //
      // Java 原版使用整数 blockX/blockZ，所以我们也用整数计算
      // 使用 absInt (整数部分) + localPos * cellWidth 计算精确 block 坐标
      // 注意: absFrac 在这里被忽略，因为我们需要的是整数 block 坐标

      std::string var = ctx.newTempVar();
      uint32_t endIslandIdx = node.data.endIsland.endIslandIndex;

      ctx.emitComment("EndIsland - End dimension island density");
      ctx.emitComment("使用 absInt (整数部分) 计算精确的整数 block 坐标");

      // 计算精确的整数 block 坐标
      if (ctx.isStandaloneBody()) {
        // 独立函数体模式: localPos = uvec3(0), 无 uDensityConfig，直接使用 absInt
        ctx.emit("    int blockX_" + var + " = uCoord.absInt.x;");
        ctx.emit("    int blockZ_" + var + " = uCoord.absInt.z;");
      } else if (ctx.isInPhase1Interp()) {
        // Phase 1 Interp 模式: 使用 uGlobalConfig 而非 uDensityConfig
        ctx.emit("    int blockX_" + var + " = uCoord.absInt.x + int(localPos.x) * int(uGlobalConfig.cellWidth);");
        ctx.emit("    int blockZ_" + var + " = uCoord.absInt.z + int(localPos.z) * int(uGlobalConfig.cellWidth);");
      } else {
        // 完整着色器模式: 使用 absInt + localPos * cellWidth
        ctx.emit("    int blockX_" + var + " = uCoord.absInt.x + int(localPos.x) * int(uDensityConfig.cellWidth);");
        ctx.emit("    int blockZ_" + var + " = uCoord.absInt.z + int(localPos.z) * int(uDensityConfig.cellWidth);");
      }
      ctx.emit("    float " + var + " = computeEndIsland(" + std::to_string(endIslandIdx) +
           "u, blockX_" + var + ", blockZ_" + var + ");");

      return var;
    }

    // ============================================================================
    // Reference - 引用其他密度函数
    // ============================================================================

    std::string emitReferenceNode(const IRNode &node, CodeGenContext &ctx)
    {
      // Reference 通常在预处理时被内联
      // 如果运行时遇到，返回占位值

      std::string var = ctx.newTempVar();
      uint32_t refId = node.data.reference.functionId;

      ctx.emitComment("Reference to function " + std::to_string(refId) + " (should be inlined)");
      ctx.emit("    float " + var + " = 0.0; // TODO: Reference resolution");

      return var;
    }

    // ============================================================================
    // BlendDensity - 区块边界混合
    // ============================================================================

    std::string emitBlendDensityNode(const IRNode &node, CodeGenContext &ctx)
    {
      // BlendDensity: 在区块边界混合密度以平滑过渡
      // GPU 实现中通常不需要，因为我们在 Section 粒度工作

      std::string inputVar = ctx.visitChild(node.child1);
      std::string var = ctx.newTempVar();

      ctx.emitComment("BlendDensity - chunk boundary blending (passthrough for GPU)");
      ctx.emit("    float " + var + " = " + inputVar + ";");

      return var;
    }

    std::string emitBeardifierNode(const IRNode &, CodeGenContext &ctx)
    {
      // Phase 1 Interp: Beardifier 不在 Interpolated 子树中 (vanilla)
      // 但 data pack 理论上可以放入，此时返回 0.0 (优雅降级)
      if (ctx.isInPhase1Interp())
      {
        return "0.0";
      }

      // 着色器变体: 仅在 Beardifier 变体中生成真正的计算代码
      if (!ctx.isBeardifierEnabled())
      {
        std::string resultVar = ctx.newTempVar();
        ctx.emitComment("Beardifier: 常规变体 (= 0.0)");
        ctx.emit("    float " + resultVar + " = 0.0;");
        return resultVar;
      }

      std::string resultVar = ctx.newTempVar();
      ctx.emitComment("Beardifier: 结构地形平滑");
      ctx.emit("    float " + resultVar + " = computeBeardifier(x, y, z);");
      return resultVar;
    }

    std::string emitFindTopSurfaceNode(const IRNode &node, CodeGenContext &ctx)
    {
      // FindTopSurface 算法 (与原版和 C2ME OpenCL 一致):
      // 1. 计算 upperBound (child2)
      // 2. 将 upperBound 对齐到 cellHeight 边界: floor(upperBound / cellHeight) * cellHeight
      // 3. 从对齐后的起始 Y 向下搜索到 lowerBound
      // 4. 返回第一个 density > 0 的 Y 值，如果未找到返回 lowerBound

      const uint32_t nodeIdx = ctx.currentNodeIndex();
      std::string resultVar = ctx.newTempVar();
      int32_t lowerBound = node.data.findTopSurface.lowerBound;
      int32_t cellHeight = node.data.findTopSurface.cellHeight;

      ctx.emitComment("FindTopSurface: 从 upperBound 向下搜索 density > 0 的 Y");
      ctx.emitComment("  lowerBound = " + std::to_string(lowerBound) +
                      ", cellHeight = " + std::to_string(cellHeight));

      std::string upperBoundVar = ctx.visitChild(node.child2);

      std::string startYVar = "fts_startY_" + std::to_string(nodeIdx);
      std::string searchYVar = "fts_searchY_" + std::to_string(nodeIdx);
      std::string foundVar = "fts_found_" + std::to_string(nodeIdx);
      std::string savedYVar = "fts_savedY_" + std::to_string(nodeIdx);

      ctx.emit("    int " + startYVar + " = (int(floor(" + upperBoundVar +
               " / " + std::to_string(cellHeight) + ".0)) * " + std::to_string(cellHeight) + ");");
      ctx.emit("    float " + resultVar + " = " + std::to_string(lowerBound) + ".0;");
      ctx.emit("    bool " + foundVar + " = false;");
      ctx.emit("    float " + savedYVar + " = y;");

      ctx.emit("    for (int " + searchYVar + " = " + startYVar + "; " +
               searchYVar + " >= " + std::to_string(lowerBound) + " && !" + foundVar + "; " +
               searchYVar + " -= " + std::to_string(cellHeight) + ") {");
      ctx.emit("        y = float(" + searchYVar + ");");

      auto savedNodeVarMap = ctx.snapshotNodeCache();
      ctx.clearNodeCache();

      ctx.emit("        // 评估 density 子树 @ y = " + searchYVar);
      ctx.emit("        {");
      std::string densityVar = ctx.visitChild(node.child1);
      ctx.emit("            if (" + densityVar + " > 0.0) {");
      ctx.emit("                " + resultVar + " = float(" + searchYVar + ");");
      ctx.emit("                " + foundVar + " = true;");
      ctx.emit("            }");
      ctx.emit("        }");

      ctx.restoreNodeCache(std::move(savedNodeVarMap));

      ctx.emit("    }");
      ctx.emit("    y = " + savedYVar + ";");

      return resultVar;
    }

    std::string emitCache2DNode(const IRNode &node, CodeGenContext &ctx)
    {
      return ctx.emitCache2DNode(node);
    }

    std::string emitInterpolatedNode(const IRNode &node, CodeGenContext &ctx)
    {
      return ctx.emitInterpolatedNode(node);
    }

    std::string emitCacheAllInCellNode(const IRNode &node, CodeGenContext &ctx)
    {
      return ctx.emitCacheAllInCellNode(node);
    }

    std::string emitCacheOnceNode(const IRNode &node, CodeGenContext &ctx)
    {
      return ctx.emitCacheOnceNode(node);
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
