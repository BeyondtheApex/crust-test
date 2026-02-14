/**
 * @file ir_compiler.cpp
 * @brief DensityIR → GLSL 编译器实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/ir_compiler.h"
#include "gpu/ir_plugin.h"
#include "gpu/GpuCommon.h"
#include "gpu/biome_bvh_glsl.h"
#include "gpu/region_cache2d_glsl.h"
#include "gpu/glsl_math_utils.h"
#include "gpu/SectionBatchSSBO.h" // for SectionBatchLimits::MAX_SECTIONS_PER_BATCH
#include <iomanip>
#include <algorithm>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 编译入口
    // ============================================================================

    IRCompileResult DensityIRCompiler::compile(const DensityIR &ir)
    {
      IRCompileResult result;

      // 重置状态
      m_code.str("");
      m_code.clear();
      m_tempVarCounter = 0;
      m_nodeVarMap.clear();
      m_cache2dLayout = Cache2DExtendedLayout{};
      m_interpLayout = InterpolatedCacheLayout{};
      m_cacheAllLayout = CacheAllInCellLayout{};
      m_inPhase2 = false;
      m_hasBeardifier = false;
      m_phase1Code.clear();
      m_phase1InterpCode.clear();
      m_currentIR = &ir;
      m_mainIR = &ir;         // 保存主 IR 引用
      m_noiseIndexOffset = 0; // 重置噪声索引偏移 (单独编译时不需要偏移)

      // 从 NoiseSettings 初始化 interpLayout (用于 Phase 1 Interp shader workgroup 大小)
      m_interpLayout.recalculate(m_config.noiseSettings);

      // 验证 IR
      if (ir.nodes.empty())
      {
        result.success = false;
        result.errorMessage = "Empty IR: no nodes to compile";
        return result;
      }

      try
      {
        // ========================================================================
        // 使用全局缓存分析结果 (由 IRCacheAnalyzer 预先分析)
        // 对于需要缓存的编译模式，必须在 compile() 之前调用 setCacheAnalysis()
        // ========================================================================

        // 检查是否禁用了所有缓存 (IRGpuExecutor 简单测试模式)
        bool allCachesDisabled = m_config.disableCache2D && m_config.disableInterpolatedCache;

        if (!allCachesDisabled && (!m_cache2dAnalysis || !m_cache3dAnalysis))
        {
          result.success = false;
          result.errorMessage = "Cache analysis not set. Call setCacheAnalysis() before compile().";
          GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
          return result;
        }

        // 从全局分析获取缓存信息 (如果有缓存分析)
        uint32_t customCache2dCount = m_cache2dAnalysis ? static_cast<uint32_t>(m_cache2dAnalysis->customEntries.size()) : 0;
        uint32_t interpNodeCount = m_cache3dAnalysis ? static_cast<uint32_t>(m_cache3dAnalysis->interpEntries.size()) : 0;
        uint32_t cacheAllNodeCount = m_cache3dAnalysis ? static_cast<uint32_t>(m_cache3dAnalysis->cacheAllEntries.size()) : 0;

        // 设置内部布局信息 (用于 shader 编译)
        // 注意: 必须在 compilePhase1InterpShader() 之前设置，否则 CUSTOM_NOISE_COUNT 会是 0
        m_cache2dLayout.customNoiseCount = customCache2dCount;

        // 复制布局信息到结果
        result.cache2dLayout = m_cache2dLayout;
        result.hasCustomCache2d = (customCache2dCount > 0);
        result.interpLayout = m_interpLayout;
        result.interpLayout.interpNodeCount = interpNodeCount;
        result.hasInterpolatedCache = (interpNodeCount > 0);
        result.cacheAllLayout = m_cacheAllLayout;
        result.cacheAllLayout.cacheAllNodeCount = cacheAllNodeCount;
        result.hasCacheAllInCell = (cacheAllNodeCount > 0);

        // Phase 1 2D: 跳过 - 由 VE 阶段 (VerticalExistenceGpuExecutor) 处理

        // Phase 1 Interp: 3D Interpolated 角点预计算 (如果有 Interpolated 节点)
        if (interpNodeCount > 0)
        {
          compilePhase1InterpShader();
          result.phase1InterpGlslCode = m_phase1InterpCode;
        }

        // Phase 2: 密度计算
        m_code.str("");
        m_code.clear();
        m_tempVarCounter = 0;
        m_nodeVarMap.clear();

        compilePhase2Shader();
        result.glslCode = m_code.str();

        // 填充结果
        result.success = true;
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;

        GPU_LOG_INFO("[IRCompiler] Compiled {} nodes: 2D custom={}, Interp={}, CacheAll={}",
                     result.nodeCount, customCache2dCount, interpNodeCount, cacheAllNodeCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      m_currentIR = nullptr;
      m_mainIR = nullptr;
      return result;
    }

    // ============================================================================
    // 代码生成 - 框架
    // ============================================================================

    void DensityIRCompiler::emitHeader()
    {
      emit("#version 450");
      emit("");
      emitComment("===========================================");
      emitComment("DensityIR Compiled Shader");
      emitComment("Generated by crust::gpu::DensityIRCompiler");
      emitComment("===========================================");
      emit("");

      // 使用 1D 线性工作组
      emit("layout(local_size_x = " + std::to_string(m_config.sampling.workGroupSize) +
           ", local_size_y = 1, local_size_z = 1) in;");
      emit("");
    }

    void DensityIRCompiler::emitBindings()
    {
      emitComment("=== Binding 布局 ===");
      emitComment("Set 0: 每帧变化 | Set 1: 每 DensityFunction 变化 (可缓存)");
      emit("");

      // =========================================================================
      // Set 0: 每帧变化的数据
      // =========================================================================

      // Push Constants (高精度坐标)
      emitComment("--- Push Constants: 每 Section 更新的高精度坐标 (48 bytes) ---");
      emit("layout(push_constant) uniform PushConstants {");
      emit("    ivec4 sectionWorldPos;    // .xyz = world pos (整数), .w = sectionIndex");
      emit("    ivec4 absInt;             // .xyz = 高精度整数部分, .w = regionSlotIndex (Region Pool)");
      emit("    vec4  absFrac;            // .xyz = 高精度小数部分, .w = chunkLocalIdx (Region 内 Chunk 索引: 0-15)");
      emit("} uPush;");
      emit("");

      emitComment("--- Set 0, Binding 1: 密度输出 (SSBO) ---");
      emit("layout(set = 0, binding = 1) buffer OutputBuffer {");
      emit("    float density[];");
      emit("} uOutput;");
      emit("");

      // =========================================================================
      // 动态采样配置
      // =========================================================================
      emitComment("--- Set 0, Binding 2: 密度采样配置 (UBO) ---");
      emit("layout(set = 0, binding = 2) uniform DensityConfig {");
      emit("    uint cellWidth;       // 单元格 X/Z 宽度 (2的幂)");
      emit("    uint cellHeight;      // 单元格 Y 高度 (2的幂)");
      emit("    uint pointsX;         // X 方向采样点数");
      emit("    uint pointsY;         // Y 方向采样点数");
      emit("    uint pointsZ;         // Z 方向采样点数");
      emit("    uint strideY;         // Y 方向步长 (pointsX)");
      emit("    uint strideZ;         // Z 方向步长 (pointsX * pointsY)");
      emit("    uint totalPoints;     // 总采样点数");
      emit("    uint sectionsPerBatch;// 每个 WorkGroup 处理的 Section 数");
      emit("    uint workGroupSize;   // WorkGroup 大小");
      emit("    uint _pad[2];");
      emit("} uDensityConfig;");
      emit("");

      // 坐标查找表 - 预计算所有采样点的 (x,y,z) 坐标
      // Phase 1 Corner Sampling: 最大支持 17×17×17 = 4913 个角点
      // 常见配置: cellWidth=4,cellHeight=8 → 5×3×5=75 个角点
      emitComment("--- 坐标查找表 (避免除法) ---");
      emitComment("u_coordLUT[i] = (localX, localY, localZ, 0)");
      emitComment("i = 0..totalPoints-1 的预计算坐标");
      emit("layout(set = 0, binding = 3) buffer CoordLUT {");
      emit("    uvec4 coords[];  // (lx, ly, lz, 0)");
      emit("} uCoordLUT;");
      emit("");

      emitComment("--- Set 0, Binding 4: Section 生成参数 (UBO) ---");
      emit("layout(set = 0, binding = 4) uniform SectionParams {");
      emit("    int sectionWorldX;    // Section 世界坐标 X");
      emit("    int sectionWorldY;    // Section 世界坐标 Y");
      emit("    int sectionWorldZ;    // Section 世界坐标 Z");
      emit("    uint cache2dSlot;     // Cache2D 池中的槽位索引");
      emit("    uint _pad[12];        // 填充到 64 bytes");
      emit("} uParams;");
      emit("");

      emitComment("--- Set 0, Binding 5: Cache2D 预计算数据 (SSBO) ---");
      emitComment("VE 阶段预计算的 (7 + customCount) 种 2D 噪声");
      emitComment("布局: [slot][noiseType][pointIndex], 每 slot (7+N)*25 floats");
      emit("layout(set = 0, binding = 5) readonly buffer Cache2DPool {");
      emit("    float data[];  // slotBase + noiseType * 25 + idx2d");
      emit("} uCache2D;");
      emit("");

      // =========================================================================
      // Set 1: 每 DensityFunction 变化的数据
      // =========================================================================
      emitComment("--- Set 1, Binding 0: NormalNoise 数据 (SSBO, SoA 布局) ---");

      // PerlinNoise 定义结构 (对应 C++ GpuPerlinNoiseDef, 32 bytes)
      emit("struct PerlinNoiseDef {");
      emit("    uint octaveOffset;");
      emit("    uint octaveCount;");
      emit("    int firstOctave;");
      emit("    float lowestFreqInputFactor;");
      emit("    float lowestFreqValueFactor;");
      emit("    uint _pad0, _pad1, _pad2;");
      emit("};");
      emit("");

      // NormalNoise 定义结构 (对应 C++ GpuNormalNoiseDef, 80 bytes = 20 uints)
      emit("struct NormalNoiseDef {");
      emit("    PerlinNoiseDef first;");
      emit("    PerlinNoiseDef second;");
      emit("    float valueFactor;");
      emit("    uint _pad0, _pad1, _pad2;");
      emit("};");
      emit("");

      // 噪声数据缓冲区 (SoA 布局)
      emit("layout(set = 1, binding = 0) buffer NoiseData {");
      emit("    uint normalNoiseCount;");
      emit("    uint octaveCount;");
      emit("    uint defArrayOffset;   // NormalNoiseDef[] 偏移");
      emit("    uint metaArrayOffset;  // OctaveMeta[] 偏移 (SoA)");
      emit("    uint permArrayOffset;  // OctavePerm[] 偏移 (SoA)");
      emit("    uint _pad[3];");
      emit("    uint rawData[];        // 用于偏移访问");
      emit("} uNoiseData;");
      emit("");

      // NormalNoise 辅助函数
      emit("// 获取 PerlinNoise 定义 (8 uints = 32 bytes)");
      emit("PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {");
      emit("    PerlinNoiseDef def;");
      emit("    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];");
      emit("    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];");
      emit("    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);");
      emit("    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);");
      emit("    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);");
      emit("    return def;");
      emit("}");
      emit("");

      emit("// 获取 NormalNoise 定义 (20 uints = 80 bytes)");
      emit("NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {");
      emit("    // header 大小是 32 bytes = 8 uints");
      emit("    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;");
      emit("    uint idx = baseOffset + noiseIdx * 20u;  // NormalNoiseDef = 80 bytes = 20 uints");
      emit("    NormalNoiseDef def;");
      emit("    def.first = getPerlinNoiseDef(idx);");
      emit("    def.second = getPerlinNoiseDef(idx + 8u);");
      emit("    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);");
      emit("    return def;");
      emit("}");
      emit("");

      // SoA 访问函数
      emit("// 获取八度 permutation 表 (SoA: perm 在 meta 之后，每八度 256 int32)");
      emit("int getOctavePerm(uint octaveIdx, int permIdx) {");
      emit("    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;");
      emit("    uint octaveBase = baseOffset + octaveIdx * 256u;  // 256 uints per octave");
      emit("    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);");
      emit("}");
      emit("");

      emit("// 获取八度原点偏移和振幅 (SoA: meta 在 def 之后，每八度 4 floats)");
      emit("vec4 getOctaveData(uint octaveIdx) {");
      emit("    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;");
      emit("    uint metaBase = baseOffset + octaveIdx * 4u;  // 4 uints per meta");
      emit("    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);");
      emit("    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);");
      emit("    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);");
      emit("    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);");
      emit("    return vec4(xo, yo, zo, amplitude);");
      emit("}");
      emit("");

      // 检查是否需要样条数据
      const DensityIR &ir = *m_currentIR;
      bool hasSpline = !ir.splines.empty();
      bool hasBlendedNoise = !ir.blendedNoiseData.empty();

      if (hasSpline)
      {
        emitComment("--- Set 1, Binding 1: 样条数据 (SSBO) ---");
        emit("struct SplinePoint {");
        emit("    float location;");
        emit("    float value;");
        emit("    float derivative;");
        emit("    uint pad;");
        emit("};");
        emit("");
        emit("struct SplineEntry {");
        emit("    uint pointOffset;");
        emit("    uint pointCount;");
        emit("};");
        emit("");
        emit("layout(set = 1, binding = 1) buffer SplineData {");
        emit("    uint splineCount;");
        emit("    uint totalPoints;");
        emit("    uint pad[2];");
        emit("    SplineEntry entries[];");
        emit("} uSplineData;");
        emit("");
      }

      if (hasBlendedNoise)
      {
        emitComment("--- Set 1, Binding 2: BlendedNoise 多八度数据 (SSBO) ---");
        emit("struct BlendedNoiseOctave {");
        emit("    int perm[512];");
        emit("    float xo, yo, zo;");
        emit("    float amplitude;");
        emit("};");
        emit("");
        emit("struct BlendedNoiseHeader {");
        emit("    float xzMultiplier;");
        emit("    float yMultiplier;");
        emit("    float xzFactor;");
        emit("    float yFactor;");
        emit("    float smearScaleMultiplier;");
        emit("    float maxValue;");
        emit("    uint minLimitOctaves;");
        emit("    uint maxLimitOctaves;");
        emit("    uint mainOctaves;");
        emit("    uint pad[3];");
        emit("};");
        emit("");
        emit("layout(set = 1, binding = 2) buffer BlendedNoiseData {");
        emit("    BlendedNoiseHeader header;");
        emit("    BlendedNoiseOctave octaves[];");
        emit("} uBlendedNoise;");
        emit("");
      }

      // 检查是否需要 EndIsland 数据
      bool hasEndIsland = !ir.endIslandData.empty();

      if (hasEndIsland)
      {
        emitComment("--- Set 1, Binding 3: EndIsland 数据 (SSBO) ---");
        emit("struct EndIslandNoiseData {");
        emit("    int perm[512];");
        emit("    double xo, yo, zo;");
        emit("};");
        emit("");
        emit("layout(set = 1, binding = 3) buffer EndIslandData {");
        emit("    uint endIslandCount;");
        emit("    uint pad[3];");
        emit("    EndIslandNoiseData islands[];");
        emit("} uEndIsland;");
        emit("");
      }

      // 检查是否需要 PerlinSimplexNoise 数据 (装饰阶段噪声)
      bool hasPerlinSimplex = !ir.perlinSimplexData.empty();

      if (hasPerlinSimplex)
      {
        emitComment("--- Set 1, Binding 4: PerlinSimplexNoise 数据 (SSBO) ---");
        emit("struct SimplexOctave {");
        emit("    int perm[256];       // Permutation 表");
        emit("    float xo, yo;        // 原点偏移");
        emit("    float _pad[2];");
        emit("};");
        emit("");
        emit("struct PerlinSimplexHeader {");
        emit("    float highestFreqInputFactor;   // pow(2, lastOctave)");
        emit("    float highestFreqValueFactor;   // 归一化因子");
        emit("    uint octaveCount;");
        emit("    uint octaveValidMask;           // 有效八度位掩码");
        emit("    uint octaveArrayOffset;         // 八度数据偏移");
        emit("    uint _pad[3];");
        emit("};");
        emit("");
        emit("layout(set = 1, binding = 4) buffer PerlinSimplexData {");
        emit("    uint instanceCount;");
        emit("    uint totalOctaveCount;");
        emit("    uint headerArrayOffset;");
        emit("    uint octaveArrayOffset;");
        emit("    uint _pad[4];");
        emit("    uint rawData[];");
        emit("} uPerlinSimplex;");
        emit("");
      }

      // 检查是否有 Beardifier 节点
      bool hasBeardifier = false;
      for (const auto &node : ir.nodes)
      {
        if (node.type == IRNodeType::Beardifier)
        {
          hasBeardifier = true;
          break;
        }
      }

      if (hasBeardifier)
      {
        emitComment("--- Set 2, Binding 0: Beardifier 动态数据 (SSBO, per-chunk) ---");
        emitComment("地形调整类型: NONE=0, BURY=1, BEARD_THIN=2, BEARD_BOX=3, ENCAPSULATE=4");
        emit("");
        emit("struct BeardifierPiece {");
        emit("    int minX, minY, minZ;   // BoundingBox 最小坐标");
        emit("    int maxX, maxY, maxZ;   // BoundingBox 最大坐标");
        emit("    int groundLevelDelta;   // 地面高度偏移");
        emit("    uint terrainAdjustment; // 调整类型枚举");
        emit("};");
        emit("");
        emit("struct JigsawJunction {");
        emit("    int sourceX, sourceY, sourceZ;");
        emit("    int groundLevelDelta;");
        emit("};");
        emit("");
        emit("layout(set = 2, binding = 0) buffer BeardifierData {");
        emit("    uint pieceCount;");
        emit("    uint junctionCount;");
        emit("    uint pieceArrayOffset;");
        emit("    uint junctionArrayOffset;");
        emit("    int chunkMinBlockX;");
        emit("    int chunkMinBlockZ;");
        emit("    uint _pad[2];");
        emit("    uint rawData[];");
        emit("} uBeardifier;");
        emit("");

        // 记录需要生成 Beardifier 函数
        m_hasBeardifier = true;
      }
    }

    // 检查 IR 是否需要基础噪声函数库 (Perlin noise 采样等)
    bool DensityIRCompiler::needsNoiseLibrary() const
    {
      if (!m_currentIR)
        return false;

      // 检查是否启用了 Aquifer/OreVein 噪声输出 (这些需要 Perlin noise)
      if (m_config.enableAquiferNoiseOutput || m_config.enableOreVeinNoiseOutput)
      {
        return true;
      }

      // 检查 IR 中是否有噪声相关数据
      if (!m_currentIR->blendedNoiseData.empty() ||
          !m_currentIR->endIslandData.empty() ||
          !m_currentIR->perlinSimplexData.empty() ||
          !m_currentIR->noiseData.empty())
      {
        return true;
      }

      // 检查 IR 节点是否有噪声类型
      for (const auto &node : m_currentIR->nodes)
      {
        switch (node.type)
        {
        case IRNodeType::Noise:
        case IRNodeType::ShiftedNoise:
        case IRNodeType::Shift:
        case IRNodeType::ShiftA:
        case IRNodeType::ShiftB:
        case IRNodeType::BlendedNoise:
        case IRNodeType::WeirdScaled:
        case IRNodeType::EndIsland:
          return true;
        default:
          break;
        }
      }

      return false;
    }

    void DensityIRCompiler::emitNoiseLibrary()
    {
      // 只有当 IR 需要噪声函数时才生成噪声库
      if (!needsNoiseLibrary())
      {
        emitComment("--- 噪声函数库 (跳过: IR 无噪声节点) ---");
        emit("");
        return;
      }

      emitComment("--- 噪声函数库 ---");
      emit("");
      emit(getNoiseLibraryGLSL());
      emit("");

      // 与 emitBindings() 保持一致：使用 blendedNoiseData 判断是否需要 BlendedNoise 支持
      // 这确保 SSBO 声明和函数定义同步
      if (!m_currentIR->blendedNoiseData.empty())
      {
        emit(getBlendedNoiseLibraryGLSL());
        emit("");
      }

      // EndIsland 需要 SimplexNoise2D 和 getEndIslandHeight 函数
      if (!m_currentIR->endIslandData.empty())
      {
        emit(getEndIslandLibraryGLSL());
        emit("");
      }

      // PerlinSimplexNoise 需要 2D simplex noise 和多八度采样函数
      if (!m_currentIR->perlinSimplexData.empty())
      {
        emit(getPerlinSimplexNoiseLibraryGLSL());
        emit("");
      }

      // Beardifier 需要结构地形平滑算法
      if (m_hasBeardifier)
      {
        emit(getBeardifierLibraryGLSL());
        emit("");
      }

      // === 插件扩展点：注入自定义 GLSL 库 ===
      std::string customLibs = GLSLLibraryExtension::instance().getAllCustomLibraries();
      if (!customLibs.empty())
      {
        emitComment("--- 自定义 GLSL 库 (插件注入) ---");
        emit(customLibs);
      }

      // 从注册表收集生成器需要的 GLSL 库
      auto generatorLibs = NodeGeneratorRegistry::instance().getCustomGLSLLibraries();
      for (const auto &lib : generatorLibs)
      {
        emit(lib);
        emit("");
      }
    }

    void DensityIRCompiler::emitFooter()
    {
      // 空的，如果需要可以添加后缀
    }

    // ============================================================================
    // 节点访问 - 分发
    // ============================================================================

    std::string DensityIRCompiler::visitNode(uint32_t nodeIdx)
    {
      // 检查是否已经访问过（DAG 共享）
      auto it = m_nodeVarMap.find(nodeIdx);
      if (it != m_nodeVarMap.end())
      {
        return it->second;
      }

      const DensityIR &ir = *m_currentIR;
      const IRNode &node = ir.nodes[nodeIdx];

      std::string resultVar;

      // === 优先检查插件注册表 ===
      // 这允许开发者覆盖内置节点或添加自定义节点类型
      auto &registry = NodeGeneratorRegistry::instance();
      if (registry.hasGenerator(static_cast<uint8_t>(node.type)))
      {
        auto generator = registry.getGenerator(static_cast<uint8_t>(node.type));
        if (generator)
        {
          CodeGenContext ctx(this);
          resultVar = generator->generate(node, ctx);
          m_nodeVarMap[nodeIdx] = resultVar;
          return resultVar;
        }
      }

      // === 内置节点处理 ===
      switch (node.type)
      {
      // === 常量和基础 ===
      case IRNodeType::Constant:
        resultVar = visitConstant(node);
        break;

      case IRNodeType::YClampedGradient:
        resultVar = visitYClampedGradient(node);
        break;

      // === 一元运算 ===
      case IRNodeType::Abs:
      case IRNodeType::Square:
      case IRNodeType::Cube:
      case IRNodeType::HalfNegative:
      case IRNodeType::QuarterNegative:
      case IRNodeType::Squeeze:
        resultVar = visitUnaryOp(node);
        break;

      // === 二元运算 ===
      case IRNodeType::Add:
      case IRNodeType::Mul:
      case IRNodeType::Min:
      case IRNodeType::Max:
        resultVar = visitBinaryOp(node);
        break;

      // === 范围操作 ===
      case IRNodeType::Clamp:
        resultVar = visitClamp(node);
        break;

      // === 噪声 ===
      case IRNodeType::Noise:
      case IRNodeType::ShiftedNoise:
      case IRNodeType::BlendedNoise:
        resultVar = visitNoise(node);
        break;

      // === Y-Invariant 缓存节点 (FlatCache/Cache2D) ===
      case IRNodeType::FlatCache:
      case IRNodeType::Cache2D:
        // 如果禁用 Cache2D，直接透传子节点
        if (m_config.disableCache2D)
        {
          resultVar = visitNode(node.child1);
          break;
        }

        // 使用全局缓存分析结果 (必须由 setCacheAnalysis 设置)
        if (m_cache2dAnalysis != nullptr)
        {
          int slot = m_cache2dAnalysis->findSlot(m_currentIRType, nodeIdx, node.noiseTypeHint);
          if (slot >= 0 && (m_inPhase2 || m_inPhase1Interp || m_inBiomePhase))
          {
            // 从 VE 预计算的 Region Pool Cache2D 读取
            // 4×4 网格布局，每 Chunk 16 个采样点
            // 使用绝对 Chunk 坐标 + findRegionSlotIndex 查找正确的 Region Slot
            std::string var = newTempVar();
            emitComment("从 Region Pool Cache2D 读取 (slot=" + std::to_string(slot) + ")");

            emit("    float " + var + " = readCache2DFromPool(" + std::to_string(slot) + "u);");
            resultVar = var;
            break;
          }
          else if (slot < 0)
          {
            // 全局分析中未找到，直接计算
            resultVar = visitNode(node.child1);
            break;
          }
        }
        // 无全局分析或非 Phase2/Phase1Interp/BiomePhase: 直接透传子节点
        resultVar = visitNode(node.child1);
        break;

      // === Interpolated 缓存 (3D 三线性插值) ===
      case IRNodeType::Interpolated:
        // 如果禁用 Interpolated 缓存，直接透传子节点
        if (m_config.disableInterpolatedCache)
        {
          resultVar = visitNode(node.child1);
          break;
        }
        if (m_inPhase2)
        {
          // Phase 2: 从 SSBO 读取角点并进行三线性插值
          // 使用全局缓存分析结果 (必须由 setCacheAnalysis 设置)
          if (m_cache3dAnalysis != nullptr)
          {
            int slot = m_cache3dAnalysis->findInterpSlot(m_currentIRType, nodeIdx);
            if (slot >= 0)
            {
              InterpolatedNodeInfo info;
              info.nodeIndex = nodeIdx;
              info.slotIndex = static_cast<uint32_t>(slot);
              resultVar = emitInterpTrilinearLookup(info);
              break;
            }
          }
          // 无缓存命中，透传
          resultVar = visitNode(node.child1);
        }
        else
        {
          // Phase 1: 直接透传
          resultVar = visitNode(node.child1);
        }
        break;

      // === CacheAllInCell 缓存 (3D 查表) ===
      case IRNodeType::CacheAllInCell:
        if (m_inPhase2)
        {
          // Phase 2: 从 SSBO 直接读取预计算值
          // 使用全局缓存分析结果 (必须由 setCacheAnalysis 设置)
          if (m_cache3dAnalysis != nullptr)
          {
            int slot = m_cache3dAnalysis->findCacheAllSlot(m_currentIRType, nodeIdx);
            if (slot >= 0)
            {
              CacheAllInCellNodeInfo info;
              info.nodeIndex = nodeIdx;
              info.slotIndex = static_cast<uint32_t>(slot);
              resultVar = emitCacheAllLookup(info);
              break;
            }
          }
          // 无缓存命中，透传
          resultVar = visitNode(node.child1);
        }
        else
        {
          // Phase 1: 直接透传
          resultVar = visitNode(node.child1);
        }
        break;

      // === CacheOnce (在 GPU 上直接透传) ===
      case IRNodeType::CacheOnce:
        resultVar = visitNode(node.child1);
        break;

      // === 条件 ===
      case IRNodeType::RangeChoice:
        resultVar = visitRangeChoice(node);
        break;

      // === 样条 ===
      case IRNodeType::Spline:
        resultVar = visitSpline(node);
        break;

      // === 常量节点 ===
      case IRNodeType::BlendAlpha:
        resultVar = visitBlendAlpha(node);
        break;

      case IRNodeType::BlendOffset:
        resultVar = visitBlendOffset(node);
        break;

      // === 偏移噪声 ===
      case IRNodeType::Shift:
      case IRNodeType::ShiftA:
      case IRNodeType::ShiftB:
        resultVar = visitShift(node);
        break;

      // === 洞穴变形 ===
      case IRNodeType::WeirdScaled:
        resultVar = visitWeirdScaled(node);
        break;

      // === 末地岛屿 ===
      case IRNodeType::EndIsland:
        resultVar = visitEndIsland(node);
        break;

      // === 引用 ===
      case IRNodeType::Reference:
        resultVar = visitReference(node);
        break;

      // === 混合 ===
      case IRNodeType::BlendDensity:
        resultVar = visitBlendDensity(node);
        break;

      // === Beardifier (结构地形平滑) ===
      case IRNodeType::Beardifier:
        resultVar = visitBeardifier(node);
        break;

      // === FindTopSurface (MC 1.21.11+ 表面高度搜索) ===
      case IRNodeType::FindTopSurface:
        resultVar = visitFindTopSurface(node, nodeIdx);
        break;

      default:
        // 未实现的类型，生成警告并返回 0
        emitComment("WARNING: Unimplemented node type: " +
                    nodeTypeToString(node.type));
        resultVar = newTempVar();
        emit("    float " + resultVar + " = 0.0; // TODO: " +
             nodeTypeToString(node.type));
        break;
      }

      // 缓存结果
      m_nodeVarMap[nodeIdx] = resultVar;
      return resultVar;
    }

    // ============================================================================
    // 辅助方法
    // ============================================================================

    std::string DensityIRCompiler::newTempVar()
    {
      return "v" + std::to_string(m_tempVarCounter++);
    }

    void DensityIRCompiler::emit(const std::string &line)
    {
      m_code << line << "\n";
    }

    void DensityIRCompiler::emitComment(const std::string &comment)
    {
      if (m_config.emitDebugComments)
      {
        m_code << "// " << comment << "\n";
      }
    }

    std::string DensityIRCompiler::nodeTypeToString(IRNodeType type)
    {
      switch (type)
      {
      case IRNodeType::Constant:
        return "Constant";
      case IRNodeType::YClampedGradient:
        return "YClampedGradient";
      case IRNodeType::Noise:
        return "Noise";
      case IRNodeType::ShiftedNoise:
        return "ShiftedNoise";
      case IRNodeType::BlendedNoise:
        return "BlendedNoise";
      case IRNodeType::FlatCache:
        return "FlatCache";
      case IRNodeType::Add:
        return "Add";
      case IRNodeType::Mul:
        return "Mul";
      case IRNodeType::Min:
        return "Min";
      case IRNodeType::Max:
        return "Max";
      case IRNodeType::Abs:
        return "Abs";
      case IRNodeType::Square:
        return "Square";
      case IRNodeType::Cube:
        return "Cube";
      case IRNodeType::HalfNegative:
        return "HalfNegative";
      case IRNodeType::QuarterNegative:
        return "QuarterNegative";
      case IRNodeType::Squeeze:
        return "Squeeze";
      case IRNodeType::Clamp:
        return "Clamp";
      case IRNodeType::RangeChoice:
        return "RangeChoice";
      case IRNodeType::Spline:
        return "Spline";
      case IRNodeType::Interpolated:
        return "Interpolated";
      case IRNodeType::Cache2D:
        return "Cache2D";
      case IRNodeType::CacheOnce:
        return "CacheOnce";
      case IRNodeType::CacheAllInCell:
        return "CacheAllInCell";
      case IRNodeType::FindTopSurface:
        return "FindTopSurface";
      default:
        return "Unknown";
      }
    }

    // ============================================================================
    // 节点访问 - 特殊类型
    // ============================================================================

    std::string DensityIRCompiler::visitBeardifier(const generator::IRNode &node)
    {
      std::string resultVar = newTempVar();
      emitComment("Beardifier: 结构地形平滑");
      emit("    float " + resultVar + " = computeBeardifier(x, y, z);");
      return resultVar;
    }

    // ============================================================================
    // FindTopSurface: 表面高度搜索 (MC 1.21.11+)
    // ============================================================================

    std::string DensityIRCompiler::visitFindTopSurface(const generator::IRNode &node, uint32_t nodeIdx)
    {
      // FindTopSurface 算法 (与原版和 C2ME OpenCL 一致):
      // 1. 计算 upperBound (child2)
      // 2. 将 upperBound 对齐到 cellHeight 边界: floor(upperBound / cellHeight) * cellHeight
      // 3. 从对齐后的起始 Y 向下搜索到 lowerBound
      // 4. 返回第一个 density > 0 的 Y 值，如果未找到返回 lowerBound
      //
      // GPU 实现策略:
      // 直接在循环内重新访问 child1 子树，让编译器生成独立的变量名
      // 每次循环迭代需要使用不同的 y 坐标，通过保存/恢复全局 y 值实现

      std::string resultVar = newTempVar();
      int32_t lowerBound = node.data.findTopSurface.lowerBound;
      int32_t cellHeight = node.data.findTopSurface.cellHeight;

      emitComment("FindTopSurface: 从 upperBound 向下搜索 density > 0 的 Y");
      emitComment("  lowerBound = " + std::to_string(lowerBound) +
                  ", cellHeight = " + std::to_string(cellHeight));

      // ========================================================================
      // Step 1: 计算 upperBound (child2)
      // ========================================================================
      std::string upperBoundVar = visitNode(node.child2);

      // ========================================================================
      // Step 2: 生成搜索循环
      // ========================================================================
      std::string startYVar = "fts_startY_" + std::to_string(nodeIdx);
      std::string searchYVar = "fts_searchY_" + std::to_string(nodeIdx);
      std::string foundVar = "fts_found_" + std::to_string(nodeIdx);
      std::string savedYVar = "fts_savedY_" + std::to_string(nodeIdx);

      // 计算起始 Y: floor(upperBound / cellHeight) * cellHeight
      emit("    int " + startYVar + " = (int(floor(" + upperBoundVar +
           " / " + std::to_string(cellHeight) + ".0)) * " + std::to_string(cellHeight) + ");");

      // 初始化结果为 lowerBound
      emit("    float " + resultVar + " = " + std::to_string(lowerBound) + ".0;");
      emit("    bool " + foundVar + " = false;");

      // 保存原始 y 坐标
      emit("    float " + savedYVar + " = y;");

      // 搜索循环 (从高到低)
      // 注意: 只有当 startY > lowerBound 时才进入循环
      emit("    for (int " + searchYVar + " = " + startYVar + "; " +
           searchYVar + " >= " + std::to_string(lowerBound) + " && !" + foundVar + "; " +
           searchYVar + " -= " + std::to_string(cellHeight) + ") {");

      // 更新 y 坐标为当前搜索位置
      emit("        y = float(" + searchYVar + ");");

      // 清空节点映射，让子树针对新的 y 值重新生成代码
      auto savedNodeVarMap = m_nodeVarMap;
      m_nodeVarMap.clear();

      // 在循环内评估 density (child1)
      emit("        // 评估 density 子树 @ y = " + searchYVar);
      emit("        {");
      std::string densityVar = visitNode(node.child1);
      emit("            if (" + densityVar + " > 0.0) {");
      emit("                " + resultVar + " = float(" + searchYVar + ");");
      emit("                " + foundVar + " = true;");
      emit("            }");
      emit("        }");

      // 恢复节点映射
      m_nodeVarMap = savedNodeVarMap;

      emit("    }");

      // 恢复原始 y 坐标
      emit("    y = " + savedYVar + ";");

      return resultVar;
    }

    std::string getBeardifierLibraryGLSL()
    {
      return R"GLSL(
// =============================================================================
// Beardifier: 结构地形平滑算法
// 基于 Minecraft 原版 Beardifier 实现
// =============================================================================

// 地形调整类型常量
const uint TERRAIN_NONE = 0u;
const uint TERRAIN_BURY = 1u;
const uint TERRAIN_BEARD_THIN = 2u;
const uint TERRAIN_BEARD_BOX = 3u;
const uint TERRAIN_ENCAPSULATE = 4u;

// 预计算的胡须核 (24x24x24 Gaussian 衰减)
// BEARD_KERNEL[y][z][x] = exp(-(x^2 + y^2 + z^2) / 16.0)
// 这里使用运行时计算，避免大量常量数据

float getBeardContribution(int relX, int relY, int relZ) {
    // 超出 24x24x24 范围返回 0
    if (relX < 0 || relX >= 24 || relZ < 0 || relZ >= 24) {
        return 0.0;
    }
    // Y 范围 [-24, 24] 映射到 [0, 48]
    int kernelY = relY + 24;
    if (kernelY < 0 || kernelY >= 48) {
        return 0.0;
    }
    
    // 计算 Gaussian 衰减
    float distSq = float(relX * relX + relY * relY + relZ * relZ);
    return exp(-distSq / 16.0);
}

// 从 SSBO 获取结构件
BeardifierPiece getBeardifierPiece(uint idx) {
    uint baseOffset = (uBeardifier.pieceArrayOffset / 4u);
    uint pieceOffset = baseOffset + idx * 8u;  // 32 bytes = 8 uints
    
    BeardifierPiece piece;
    piece.minX = int(uBeardifier.rawData[pieceOffset + 0u] & 0xFFFFu);
    piece.minY = int((uBeardifier.rawData[pieceOffset + 0u] >> 16u) & 0xFFFFu);
    piece.minZ = int(uBeardifier.rawData[pieceOffset + 1u] & 0xFFFFu);
    piece.maxX = int((uBeardifier.rawData[pieceOffset + 1u] >> 16u) & 0xFFFFu);
    piece.maxY = int(uBeardifier.rawData[pieceOffset + 2u] & 0xFFFFu);
    piece.maxZ = int((uBeardifier.rawData[pieceOffset + 2u] >> 16u) & 0xFFFFu);
    piece.groundLevelDelta = int(uBeardifier.rawData[pieceOffset + 3u] & 0xFFFFu);
    piece.terrainAdjustment = (uBeardifier.rawData[pieceOffset + 3u] >> 16u) & 0xFFFFu;
    
    return piece;
}

// 从 SSBO 获取 Jigsaw 连接点
JigsawJunction getJigsawJunction(uint idx) {
    uint baseOffset = (uBeardifier.junctionArrayOffset / 4u);
    uint juncOffset = baseOffset + idx * 4u;  // 16 bytes = 4 uints
    
    JigsawJunction junc;
    junc.sourceX = int(uBeardifier.rawData[juncOffset + 0u]);
    junc.sourceY = int(uBeardifier.rawData[juncOffset + 1u]);
    junc.sourceZ = int(uBeardifier.rawData[juncOffset + 2u]);
    junc.groundLevelDelta = int(uBeardifier.rawData[juncOffset + 3u]);
    
    return junc;
}

// 计算结构件对密度的贡献
float computePieceContribution(BeardifierPiece piece, int blockX, int blockY, int blockZ) {
    uint adjustment = piece.terrainAdjustment;
    
    // NONE: 无贡献
    if (adjustment == TERRAIN_NONE) {
        return 0.0;
    }
    
    int groundY = piece.maxY + piece.groundLevelDelta;
    
    // BURY: 掩埋 (在结构内部返回负密度)
    if (adjustment == TERRAIN_BURY) {
        // 简化的掩埋逻辑: 在 BoundingBox 内部返回负值
        if (blockX >= piece.minX && blockX <= piece.maxX &&
            blockY >= piece.minY && blockY <= piece.maxY &&
            blockZ >= piece.minZ && blockZ <= piece.maxZ) {
            return -1.0;
        }
        return 0.0;
    }
    
    // ENCAPSULATE: 包裹 (类似 BURY 但有边界衰减)
    if (adjustment == TERRAIN_ENCAPSULATE) {
        if (blockX >= piece.minX && blockX <= piece.maxX &&
            blockY >= piece.minY && blockY <= piece.maxY &&
            blockZ >= piece.minZ && blockZ <= piece.maxZ) {
            // 边界衰减
            float dx = min(float(blockX - piece.minX), float(piece.maxX - blockX));
            float dy = min(float(blockY - piece.minY), float(piece.maxY - blockY));
            float dz = min(float(blockZ - piece.minZ), float(piece.maxZ - blockZ));
            float minDist = min(dx, min(dy, dz));
            return -clamp(minDist / 4.0, 0.0, 1.0);
        }
        return 0.0;
    }
    
    // BEARD_THIN / BEARD_BOX: Gaussian 衰减
    // 计算相对坐标
    int relX = blockX - piece.minX;
    int relY = blockY - groundY;
    int relZ = blockZ - piece.minZ;
    
    // 边界检查
    int width = piece.maxX - piece.minX;
    int depth = piece.maxZ - piece.minZ;
    
    float contribution = 0.0;
    
    if (adjustment == TERRAIN_BEARD_THIN) {
        // BEARD_THIN: 标准 Gaussian
        contribution = getBeardContribution(relX, relY, relZ);
        contribution += getBeardContribution(width - relX, relY, relZ);
        contribution += getBeardContribution(relX, relY, depth - relZ);
        contribution += getBeardContribution(width - relX, relY, depth - relZ);
    } else if (adjustment == TERRAIN_BEARD_BOX) {
        // BEARD_BOX: Box 内部直接返回
        if (blockX >= piece.minX && blockX <= piece.maxX &&
            blockZ >= piece.minZ && blockZ <= piece.maxZ &&
            blockY <= groundY) {
            contribution = 1.0;
        }
    }
    
    return contribution;
}

// 计算 Jigsaw 连接点对密度的贡献
float computeJunctionContribution(JigsawJunction junc, int blockX, int blockY, int blockZ) {
    int groundY = junc.sourceY + junc.groundLevelDelta;
    
    int relX = blockX - junc.sourceX;
    int relY = blockY - groundY;
    int relZ = blockZ - junc.sourceZ;
    
    return getBeardContribution(relX, relY, relZ);
}

// 主计算函数
float computeBeardifier(float fx, float fy, float fz) {
    // 无结构数据时返回 0
    if (uBeardifier.pieceCount == 0u && uBeardifier.junctionCount == 0u) {
        return 0.0;
    }
    
    int blockX = int(floor(fx));
    int blockY = int(floor(fy));
    int blockZ = int(floor(fz));
    
    float totalContribution = 0.0;
    
    // 累加所有结构件的贡献
    for (uint i = 0u; i < uBeardifier.pieceCount; i++) {
        BeardifierPiece piece = getBeardifierPiece(i);
        totalContribution += computePieceContribution(piece, blockX, blockY, blockZ);
    }
    
    // 累加所有 Jigsaw 连接点的贡献
    for (uint i = 0u; i < uBeardifier.junctionCount; i++) {
        JigsawJunction junc = getJigsawJunction(i);
        totalContribution += computeJunctionContribution(junc, blockX, blockY, blockZ);
    }
    
    return totalContribution;
}
)GLSL";
    }

    // ============================================================================
    // 两阶段编译 - Phase 1 Shader
    // ============================================================================

    void DensityIRCompiler::compilePhase1Shader()
    {
      // Phase 1: Column 级别计算 Cache2D
      // 每个 Column 用 25 个线程 (5x5 grid) 计算所有 Cache2D 值
      // 输出到 SSBO 扩展布局

      std::ostringstream phase1;

      phase1 << "#version 450\n\n";

      phase1 << "// ==========================================\n";
      phase1 << "// Phase 1 Shader: Cache2D 预计算 (Column 级)\n";
      phase1 << "// ==========================================\n\n";

      // WorkGroup: 25 threads per Column (5x5 grid)
      phase1 << "layout(local_size_x = 25, local_size_y = 1, local_size_z = 1) in;\n\n";

      // 生成 bindings
      phase1 << emitBindingsPhase1();

      // 生成噪声库代码
      {
        // 临时保存当前 code stream
        std::ostringstream savedCode;
        savedCode << m_code.str();
        m_code.str("");
        m_code.clear();

        emitNoiseLibrary();
        phase1 << m_code.str();

        // 恢复
        m_code.str("");
        m_code.clear();
        m_code << savedCode.str();
      }

      // 生成 main 函数
      phase1 << emitMainFunctionPhase1();

      m_phase1Code = phase1.str();
    }

    std::string DensityIRCompiler::emitBindingsPhase1()
    {
      std::ostringstream ss;

      // =========================================================================
      // Set 0: Phase 1 专用绑定
      // =========================================================================

      ss << "// =========================================================================\n";
      ss << "// Set 0: Phase 1 专用绑定\n";
      ss << "// =========================================================================\n\n";

      ss << "// === Set 0, Binding 0: 配置 UBO ===\n";
      ss << "layout(std140, set = 0, binding = 0) uniform DensityConfig {\n";
      ss << "    uvec4 pointsPerAxis;      // x, y, z, totalPoints\n";
      ss << "    uvec4 batchConfig;        // sectionsPerBatch, cellWidth, cellHeight, pad\n";
      ss << "} uDensityConfig;\n\n";

      ss << "// === Set 0, Binding 1: Column 坐标 UBO ===\n";
      ss << "layout(std140, set = 0, binding = 1) uniform ColumnCoord {\n";
      ss << "    ivec4 columnWorldPos;     // x, -, z, sectionCount\n";
      ss << "    ivec4 absPosInt;          // 整数部分\n";
      ss << "    vec4  absPosFrac;         // 小数部分\n";
      ss << "} uColumnCoord;\n\n";

      ss << "// === Set 0, Binding 2: Cache2D 输出 SSBO ===\n";
      ss << "layout(std430, set = 0, binding = 2) buffer Cache2DOutput {\n";
      ss << "    float cache2dData[];      // [slotIndex * totalFloatsPerSlot + noiseIndex * 25 + gridIdx]\n";
      ss << "} uCache2DOut;\n\n";

      ss << "// === Set 0, Binding 3: Cache2D 布局 UBO ===\n";
      ss << "layout(std140, set = 0, binding = 3) uniform Cache2DLayout {\n";
      ss << "    uint fixedNoiseCount;     // = 12 (8 标准 + 4 Large Biomes)\n";
      ss << "    uint customNoiseCount;    // 自定义 Cache2D 数量\n";
      ss << "    uint totalFloatsPerSlot;  // (12 + custom) * 25\n";
      ss << "    uint pad;\n";
      ss << "} uCache2DLayout;\n\n";

      // =========================================================================
      // Set 1: 共享噪声数据 (与传统模式相同)
      // =========================================================================

      ss << "// =========================================================================\n";
      ss << "// Set 1: 共享噪声数据\n";
      ss << "// =========================================================================\n\n";

      // PerlinNoise 定义结构
      ss << "// PerlinNoise 定义结构 (32 bytes)\n";
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      // NormalNoise 定义结构
      ss << "// NormalNoise 定义结构 (80 bytes)\n";
      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      // 噪声数据 SSBO
      ss << "// === Set 1, Binding 0: NormalNoise 数据 SSBO ===\n";
      ss << "layout(std430, set = 1, binding = 0) buffer NoiseData {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // 噪声数据访问函数
      ss << "// 获取 PerlinNoise 定义\n";
      ss << "PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {\n";
      ss << "    PerlinNoiseDef def;\n";
      ss << "    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];\n";
      ss << "    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];\n";
      ss << "    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);\n";
      ss << "    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);\n";
      ss << "    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "// 获取 NormalNoise 定义\n";
      ss << "NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;\n";
      ss << "    uint idx = baseOffset + noiseIdx * 20u;\n";
      ss << "    NormalNoiseDef def;\n";
      ss << "    def.first = getPerlinNoiseDef(idx);\n";
      ss << "    def.second = getPerlinNoiseDef(idx + 8u);\n";
      ss << "    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "// 获取八度 permutation 表\n";
      ss << "int getOctavePerm(uint octaveIdx, int permIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;\n";
      ss << "    uint octaveBase = baseOffset + octaveIdx * 256u;\n";
      ss << "    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);\n";
      ss << "}\n\n";

      ss << "// 获取八度原点和振幅\n";
      ss << "vec4 getOctaveData(uint octaveIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;\n";
      ss << "    uint metaBase = baseOffset + octaveIdx * 4u;\n";
      ss << "    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);\n";
      ss << "    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);\n";
      ss << "    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);\n";
      ss << "    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);\n";
      ss << "    return vec4(xo, yo, zo, amplitude);\n";
      ss << "}\n\n";

      // =========================================================================
      // Set 1: 可选噪声数据绑定 (与 emitBindings() 同步)
      // =========================================================================

      const DensityIR &ir = *m_currentIR;
      bool hasSpline = !ir.splines.empty();
      bool hasBlendedNoise = !ir.blendedNoiseData.empty();
      bool hasEndIsland = !ir.endIslandData.empty();
      bool hasPerlinSimplex = !ir.perlinSimplexData.empty();

      if (hasSpline)
      {
        ss << "// === Set 1, Binding 1: 样条数据 (SSBO) ===\n";
        ss << "struct SplinePoint {\n";
        ss << "    float location;\n";
        ss << "    float value;\n";
        ss << "    float derivative;\n";
        ss << "    uint pad;\n";
        ss << "};\n\n";
        ss << "struct SplineEntry {\n";
        ss << "    uint pointOffset;\n";
        ss << "    uint pointCount;\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 1) buffer SplineData {\n";
        ss << "    uint splineCount;\n";
        ss << "    uint totalPoints;\n";
        ss << "    uint pad[2];\n";
        ss << "    SplineEntry entries[];\n";
        ss << "} uSplineData;\n\n";
      }

      if (hasBlendedNoise)
      {
        ss << "// === Set 1, Binding 2: BlendedNoise 多八度数据 (SSBO) ===\n";
        ss << "struct BlendedNoiseOctave {\n";
        ss << "    int perm[512];\n";
        ss << "    float xo, yo, zo;\n";
        ss << "    float amplitude;\n";
        ss << "};\n\n";
        ss << "struct BlendedNoiseHeader {\n";
        ss << "    float xzMultiplier;\n";
        ss << "    float yMultiplier;\n";
        ss << "    float xzFactor;\n";
        ss << "    float yFactor;\n";
        ss << "    float smearScaleMultiplier;\n";
        ss << "    float maxValue;\n";
        ss << "    uint minLimitOctaves;\n";
        ss << "    uint maxLimitOctaves;\n";
        ss << "    uint mainOctaves;\n";
        ss << "    uint pad[3];\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 2) buffer BlendedNoiseData {\n";
        ss << "    BlendedNoiseHeader header;\n";
        ss << "    BlendedNoiseOctave octaves[];\n";
        ss << "} uBlendedNoise;\n\n";
      }

      if (hasEndIsland)
      {
        ss << "// === Set 1, Binding 3: EndIsland 数据 (SSBO) ===\n";
        ss << "struct EndIslandNoiseData {\n";
        ss << "    int perm[512];\n";
        ss << "    double xo, yo, zo;\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 3) buffer EndIslandData {\n";
        ss << "    uint endIslandCount;\n";
        ss << "    uint pad[3];\n";
        ss << "    EndIslandNoiseData islands[];\n";
        ss << "} uEndIsland;\n\n";
      }

      if (hasPerlinSimplex)
      {
        ss << "// === Set 1, Binding 4: PerlinSimplexNoise 数据 (SSBO) ===\n";
        ss << "struct SimplexOctave {\n";
        ss << "    int perm[256];\n";
        ss << "    float xo, yo;\n";
        ss << "    float _pad[2];\n";
        ss << "};\n\n";
        ss << "struct PerlinSimplexHeader {\n";
        ss << "    float highestFreqInputFactor;\n";
        ss << "    float highestFreqValueFactor;\n";
        ss << "    uint octaveCount;\n";
        ss << "    uint octaveValidMask;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[3];\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 4) buffer PerlinSimplexData {\n";
        ss << "    uint instanceCount;\n";
        ss << "    uint totalOctaveCount;\n";
        ss << "    uint headerArrayOffset;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[4];\n";
        ss << "    uint rawData[];\n";
        ss << "} uPerlinSimplex;\n\n";
      }

      return ss.str();
    }

    std::string DensityIRCompiler::emitBindingsPhase1Interp()
    {
      std::ostringstream ss;

      // =========================================================================
      // Set 0: Phase 1 Interp 扁平化任务绑定 (Point-First 布局优化)
      // 每个线程处理一个空间位置的所有 interpNodeCount 个噪声值
      // =========================================================================

      ss << "// =========================================================================\n";
      ss << "// Set 0: Phase 1 Interp 扁平化任务绑定 (Point-First 布局)\n";
      ss << "// 每个线程处理一个空间位置的所有 interpNodeCount 个噪声值\n";
      ss << "// =========================================================================\n\n";

      // 生成 RegionSlotParams 结构 (使用统一定义)
      ss << getRegionSlotParamsStructGLSL();

      // ColumnInterpTask 结构定义 (64 bytes, 与 FlatTaskStructures.h 一致)
      // 优化: RegionSlotParams 通过 columnIdx 从 ColumnInfo SSBO 读取
      ss << "// === ColumnInterpTask 结构 (64 bytes) ===\n";
      ss << "// 与 C++ FlatTaskStructures.h::ColumnInterpTask 一致\n";
      ss << "// RegionSlotParams 通过 columnIdx 从 ColumnInfo SSBO 读取\n";
      ss << "struct ColumnInterpTask {\n";
      ss << "    // Group 1: 身份和 Y 区间 (16 bytes)\n";
      ss << "    uint columnIdx;         // Column 索引 (用于访问 ColumnInfo.regionParams)\n";
      ss << "    uint sectionMask;\n";
      ss << "    uint minCellY;\n";
      ss << "    uint activeCellCountY;\n";
      ss << "    // Group 2: Slice 参数 (16 bytes)\n";
      ss << "    uint sliceSize;\n";
      ss << "    uint totalSlices;\n";
      ss << "    uint cornerOutputOffset;  // 在 Interp SSBO 的起始偏移\n";
      ss << "    uint pointCount;          // 空间点数\n";
      ss << "    // Group 3: 节点信息 (16 bytes)\n";
      ss << "    uint interpNodeCount;     // 节点数量\n";
      ss << "    uint _reserved0;\n";
      ss << "    uint _reserved1;\n";
      ss << "    uint _reserved2;\n";
      ss << "    // Group 4: 高精度坐标 - 整数部分 (16 bytes)\n";
      ss << "    int absIntX;\n";
      ss << "    int absIntY;\n";
      ss << "    int absIntZ;\n";
      ss << "    int _padInt;\n";
      ss << "};\n\n";

      // ColumnInfo 结构定义 (144 bytes, 与 FlatTaskStructures.h 一致)
      ss << "// === ColumnInfo 结构 (144 bytes) ===\n";
      ss << "// 与 C++ FlatTaskStructures.h::ColumnInfo 一致\n";
      ss << "struct ColumnInfo {\n";
      ss << "    // Interp 布局信息 (32 bytes)\n";
      ss << "    uint cornerOutputOffset;\n";
      ss << "    uint minCellY;\n";
      ss << "    uint activeCellCountY;\n";
      ss << "    uint sliceSize;\n";
      ss << "    uint totalSlices;\n";
      ss << "    uint interpNodeCount;\n";
      ss << "    uint cellWidth;\n";
      ss << "    uint cellHeight;\n";
      ss << "    // Region Slot 访问参数 (112 bytes)\n";
      ss << "    RegionSlotParams regionParams;\n";
      ss << "};\n\n";

      ss << "// === Set 0, Binding 0: 任务缓冲区 ===\n";
      ss << "layout(std430, set = 0, binding = 0) readonly buffer TaskBuffer {\n";
      ss << "    ColumnInterpTask tasks[];\n";
      ss << "} uTasks;\n\n";

      ss << "// === Set 0, Binding 1: 前缀和缓冲区 ===\n";
      ss << "layout(std430, set = 0, binding = 1) readonly buffer PrefixSumBuffer {\n";
      ss << "    uint taskCount;\n";
      ss << "    uint totalItems;  // 总空间点数 (用于边界检查)\n";
      ss << "    uint prefixSum[]; // prefixSum[taskCount + 1], 空间点前缀和\n";
      ss << "} uPrefixSum;\n\n";

      ss << "// === Set 0, Binding 2: Interpolated 输出 SSBO (Point-First 布局) ===\n";
      ss << "// 布局: [point0_node0, point0_node1, ..., point1_node0, point1_node1, ...]\n";
      ss << "// 索引: pointIdx * interpNodeCount + nodeIdx\n";
      ss << "layout(std430, set = 0, binding = 2) buffer InterpOutput {\n";
      ss << "    float interpData[];\n";
      ss << "} uInterpOut;\n\n";

      ss << "// === Set 0, Binding 3: Region Cache2D Pool SSBO ===\n";
      ss << "// 使用 uint + uintBitsToFloat 以支持与 Phase 2/3 共享 buffer\n";
      ss << "layout(std430, set = 0, binding = 3) readonly buffer RegionCache2DPool {\n";
      ss << "    uint data[];\n";
      ss << "} uRegionPool;\n\n";

      ss << "// === Set 0, Binding 4: 全局配置 UBO ===\n";
      ss << "layout(std140, set = 0, binding = 4) uniform GlobalConfig {\n";
      ss << "    uint cellWidth;          // Cell 宽度 (4, 8, 12, 16)\n";
      ss << "    uint cellHeight;         // Cell 高度 (4, 8, 12, 16)\n";
      ss << "    uint cellCountXZ;        // 16 / cellWidth\n";
      ss << "    uint interpNodeCount;    // Interpolated 节点数量\n";
      ss << "    uint totalFloatsPerSlot; // Cache2D: (fixedCount + customCount) * 25\n";
      ss << "    uint fixedNoiseCount;    // Cache2D 固定噪声数量 (11)\n";
      ss << "    uint _pad0, _pad1;\n";
      ss << "} uGlobalConfig;\n\n";

      ss << "// === Set 0, Binding 5: ColumnInfo 缓冲区 ===\n";
      ss << "// Phase 1 通过 columnIdx 访问 ColumnInfo.regionParams\n";
      ss << "layout(std430, set = 0, binding = 5) readonly buffer ColumnInfoBuffer {\n";
      ss << "    ColumnInfo columns[];\n";
      ss << "} uColumnInfo;\n\n";

      // =========================================================================
      // Set 1: 共享噪声数据
      // =========================================================================

      ss << "// =========================================================================\n";
      ss << "// Set 1: 共享噪声数据\n";
      ss << "// =========================================================================\n\n";

      // PerlinNoise 定义结构
      ss << "// PerlinNoise 定义结构 (32 bytes)\n";
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      // NormalNoise 定义结构 (80 bytes)
      ss << "// NormalNoise 定义结构 (80 bytes)\n";
      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      // 噪声数据 SSBO
      ss << "// === Set 1, Binding 0: 噪声数据 SSBO ===\n";
      ss << "layout(std430, set = 1, binding = 0) buffer NoiseData {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // 噪声数据访问器函数
      ss << "// === 噪声数据访问器函数 ===\n\n";

      ss << "PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {\n";
      ss << "    PerlinNoiseDef def;\n";
      ss << "    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];\n";
      ss << "    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];\n";
      ss << "    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);\n";
      ss << "    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);\n";
      ss << "    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;\n";
      ss << "    uint idx = baseOffset + noiseIdx * 20u;\n";
      ss << "    NormalNoiseDef def;\n";
      ss << "    def.first = getPerlinNoiseDef(idx);\n";
      ss << "    def.second = getPerlinNoiseDef(idx + 8u);\n";
      ss << "    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "int getOctavePerm(uint octaveIdx, int permIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;\n";
      ss << "    uint octaveBase = baseOffset + octaveIdx * 256u;\n";
      ss << "    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);\n";
      ss << "}\n\n";

      ss << "vec4 getOctaveData(uint octaveIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;\n";
      ss << "    uint metaBase = baseOffset + octaveIdx * 4u;\n";
      ss << "    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);\n";
      ss << "    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);\n";
      ss << "    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);\n";
      ss << "    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);\n";
      ss << "    return vec4(xo, yo, zo, amplitude);\n";
      ss << "}\n\n";

      // 检查是否需要 BlendedNoise 数据
      const DensityIR &ir = *m_currentIR;
      if (!ir.blendedNoiseData.empty())
      {
        ss << "// --- Set 1, Binding 2: BlendedNoise 数据 ---\n";
        ss << "struct BlendedNoiseOctave {\n";
        ss << "    int perm[512];\n";
        ss << "    float xo, yo, zo;\n";
        ss << "    float amplitude;\n";
        ss << "};\n\n";

        ss << "struct BlendedNoiseHeader {\n";
        ss << "    float xzMultiplier;\n";
        ss << "    float yMultiplier;\n";
        ss << "    float xzFactor;\n";
        ss << "    float yFactor;\n";
        ss << "    float smearScaleMultiplier;\n";
        ss << "    float maxValue;\n";
        ss << "    uint minLimitOctaves;\n";
        ss << "    uint maxLimitOctaves;\n";
        ss << "    uint mainOctaves;\n";
        ss << "    uint pad[3];\n";
        ss << "};\n\n";

        ss << "layout(set = 1, binding = 2) buffer BlendedNoiseData {\n";
        ss << "    BlendedNoiseHeader header;\n";
        ss << "    BlendedNoiseOctave octaves[];\n";
        ss << "} uBlendedNoise;\n\n";
      }

      // 检查是否需要 EndIsland 数据
      if (!ir.endIslandData.empty())
      {
        ss << "// --- Set 1, Binding 3: EndIsland 数据 ---\n";
        ss << "struct EndIslandNoiseData {\n";
        ss << "    int perm[512];\n";
        ss << "    double xo, yo, zo;\n";
        ss << "};\n\n";

        ss << "layout(set = 1, binding = 3) buffer EndIslandData {\n";
        ss << "    uint endIslandCount;\n";
        ss << "    uint pad[3];\n";
        ss << "    EndIslandNoiseData islands[];\n";
        ss << "} uEndIsland;\n\n";
      }

      // 检查是否需要 PerlinSimplexNoise 数据
      if (!ir.perlinSimplexData.empty())
      {
        ss << "// --- Set 1, Binding 4: PerlinSimplexNoise 数据 ---\n";
        ss << "struct SimplexOctave {\n";
        ss << "    int perm[256];\n";
        ss << "    float xo, yo;\n";
        ss << "    float _pad[2];\n";
        ss << "};\n\n";

        ss << "struct PerlinSimplexHeader {\n";
        ss << "    float highestFreqInputFactor;\n";
        ss << "    float highestFreqValueFactor;\n";
        ss << "    uint octaveCount;\n";
        ss << "    uint octaveValidMask;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[3];\n";
        ss << "};\n\n";

        ss << "layout(set = 1, binding = 4) buffer PerlinSimplexData {\n";
        ss << "    uint instanceCount;\n";
        ss << "    uint totalOctaveCount;\n";
        ss << "    uint headerArrayOffset;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[4];\n";
        ss << "    uint rawData[];\n";
        ss << "} uPerlinSimplex;\n\n";
      }

      return ss.str();
    }

    std::string DensityIRCompiler::emitMainFunctionPhase1()
    {
      std::ostringstream ss;

      ss << "void main() {\n";
      ss << "    uint gridIdx = gl_LocalInvocationID.x;  // 0..15 (4x4 grid)\n";
      ss << "    uint columnSlotIdx = gl_WorkGroupID.x;  // Column 在批次中的索引\n\n";

      ss << "    // 计算 2D 网格坐标\n";
      ss << "    uint localX = gridIdx % 4;\n";
      ss << "    uint localZ = gridIdx / 4;\n\n";

      ss << "    // === 高精度坐标: 使用 CPU 预分割的 absInt/absFrac ===\n";
      ss << "    // 兼容结构: 模拟 uCoord (供 visitor 代码使用)\n";
      ss << "    struct { ivec4 absInt; vec4 absFrac; } uCoord;\n";
      ss << "    uCoord.absInt = uColumnCoord.absPosInt;\n";
      ss << "    uCoord.absFrac = uColumnCoord.absPosFrac;\n";
      ss << "    // localPos 需要是方块单位偏移，不是网格索引\n";
      ss << "    uvec3 localPos = uvec3(localX * uDensityConfig.batchConfig.y, 0, localZ * uDensityConfig.batchConfig.y);\n\n";

      ss << "    // 计算世界坐标 (使用高精度分割: absInt + absFrac + localOffset)\n";
      ss << "    // 注意: 对于噪声采样，应使用 absInt/absFrac 而非直接使用 float 世界坐标\n";
      ss << "    float localOffsetX = float(localX * uDensityConfig.batchConfig.y);\n";
      ss << "    float localOffsetZ = float(localZ * uDensityConfig.batchConfig.y);\n";
      ss << "    // x/z 仅用于非噪声计算，噪声采样使用 uCoord.absInt + uCoord.absFrac + localPos\n";
      ss << "    float x = float(uCoord.absInt.x) + uCoord.absFrac.x + localOffsetX;\n";
      ss << "    float z = float(uCoord.absInt.z) + uCoord.absFrac.z + localOffsetZ;\n";
      ss << "    float y = 0.0;  // Phase 1 不需要 Y\n\n";

      ss << "    // 计算 SSBO 基址\n";
      ss << "    uint slotBase = columnSlotIdx * uCache2DLayout.totalFloatsPerSlot;\n\n";

      // 为每个 Cache2D 节点生成计算代码
      ss << "    // === 计算所有 Cache2D 噪声值 ===\n";

      // 临时编译子节点
      m_code.str("");
      m_code.clear();
      m_nodeVarMap.clear();
      m_inPhase2 = false;

      // 使用全局缓存分析结果 (必须由 setCacheAnalysis 设置)
      // 注意: 已知类型的 Cache2D (slot 0-10) 由 VE 直接计算，这里只需要生成自定义条目的代码
      if (m_cache2dAnalysis)
      {
        // 自定义条目 (slot 11+)
        for (const auto &entry : m_cache2dAnalysis->customEntries)
        {
          const DensityIR *targetIR = getIRForIRType(entry.sourceIR);
          if (!targetIR || entry.sourceNodeIndex >= targetIR->nodes.size())
          {
            continue;
          }

          const DensityIR *savedIR = m_currentIR;
          IRType savedIRType = m_currentIRType;
          m_currentIR = targetIR;
          m_currentIRType = entry.sourceIR;

          const IRNode &cacheNode = targetIR->nodes[entry.sourceNodeIndex];

          ss << "\n    // Cache2D node " << entry.sourceNodeIndex;
          ss << " (slot=" << entry.slotIndex << ", custom, IRType=" << static_cast<int>(entry.sourceIR) << ")\n";

          m_code.str("");
          m_code.clear();
          std::string childVar = visitNode(cacheNode.child1);
          ss << m_code.str();

          ss << "    uCache2DOut.cache2dData[slotBase + " << entry.slotIndex << "u * 16u + gridIdx] = "
             << childVar << ";\n";

          m_currentIR = savedIR;
          m_currentIRType = savedIRType;
          m_nodeVarMap.clear();
        }
      }

      ss << "}\n";

      return ss.str();
    }

    // ============================================================================
    // 两阶段编译 - Phase 1 Interpolated Shader (3D 角点预计算)
    // ============================================================================

    void DensityIRCompiler::compilePhase1InterpShader()
    {
      // ========================================================================
      // Phase 1 Interpolated: 预计算 3D 噪声的角点值 (扁平化重构版)
      // ========================================================================
      //
      // 核心思想：扁平化 + Group-Level Search
      // - 所有 Column 的角点扁平化为一维任务流
      // - 固定工作组大小 (64 线程)
      // - 工作组级别二分查找任务，线程级别微调
      // - 每个 Column 可独立计算和返回结果
      // - 动态 Y 区间：每个 Column 按 sectionMask 计算最小需要的高度范围
      //
      // GPU Dispatch: vkCmdDispatchIndirect(indirectBuffer, 0)
      // - groupCountX = ceil(totalSpatialPoints / 64)
      // - 每个线程计算一个空间位置的所有 interpNodeCount 个噪声值
      // ========================================================================

      // 使用全局分析结果 (必须在 compile() 之前设置)
      if (!m_cache3dAnalysis || m_cache3dAnalysis->interpEntries.empty())
      {
        m_phase1InterpCode.clear();
        return;
      }

      size_t interpCount = m_cache3dAnalysis->interpEntries.size();

      std::ostringstream phase1;

      phase1 << "#version 450\n\n";

      phase1 << "// ==========================================\n";
      phase1 << "// Phase 1 Interpolated Shader (Point-First 优化版)\n";
      phase1 << "// 核心特性:\n";
      phase1 << "//   - 每个线程处理一个空间位置的所有 node\n";
      phase1 << "//   - 无条件分支，编译期展开所有 node\n";
      phase1 << "//   - Point-First 内存布局，连续写入\n";
      phase1 << "//   - 固定工作组大小 (64 线程)\n";
      phase1 << "// ==========================================\n\n";

      // 固定工作组大小: 64 线程
      phase1 << "layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;\n\n";

      // === Phase 1 Interp Bindings (扁平化版本) ===
      phase1 << emitBindingsPhase1Interp();

      // 生成噪声库代码
      {
        std::ostringstream savedCode;
        savedCode << m_code.str();
        m_code.str("");
        m_code.clear();

        emitNoiseLibrary();
        phase1 << m_code.str();

        m_code.str("");
        m_code.clear();
        m_code << savedCode.str();
      }

      // === Cache2D 读取 Helper 函数 (使用 region_cache2d_glsl.h 统一代码) ===
      {
        RegionCache2DConfig cache2dConfig;
        cache2dConfig.customNoiseCount = m_cache2dLayout.customNoiseCount;
        cache2dConfig.regionPoolBinding = 3; // Phase 1 Interp 使用 binding 3

        // 先生成數學輔助函數 (floorDivInt, floorModInt)
        phase1 << glsl::getMathUtilsGLSL();
        // 再生成 Region 常量 (REGION_SIZE, SKIP_SAMPLING_Y_UNCOMPUTED 等)
        phase1 << getRegionConstantsGLSL(cache2dConfig);
        // 最后生成访问函数 (不包含 skipSamplingY 函数, 因为 Phase 1 使用 readonly buffer)
        phase1 << getRegionAccessFunctionsWithParamsGLSL(cache2dConfig, false);

        // 全局变量和便捷函数
        phase1 << "// === 全局变量 (由 main 函数设置) ===\n";
        phase1 << "RegionSlotParams g_regionAccess;  // 当前 Region 访问参数\n";
        phase1 << "uvec3 g_gridPos;                  // 当前采样点网格坐标 (0-4)\n\n";

        phase1 << "// 便捷函数: 使用全局变量读取 Cache2D\n";
        phase1 << "float readCache2DFromPool(uint noiseSlot) {\n";
        phase1 << "    return readCache2DByGrid(g_gridPos.x, g_gridPos.z, noiseSlot, g_regionAccess);\n";
        phase1 << "}\n\n";
      }

      // === Shared Memory: 工作组级别任务查找 ===
      phase1 << "// === Shared Memory: 工作组级别任务查找 ===\n";
      phase1 << "shared uint s_taskID;          // 工作组起始任务 ID\n";
      phase1 << "shared uint s_taskEndGlobalID; // 当前任务的结束 globalID\n\n";

      // === 二分查找辅助函数 ===
      phase1 << "// 二分查找: 找到 index 使得 prefixSum[index] <= target < prefixSum[index+1]\n";
      phase1 << "uint binarySearch(uint target) {\n";
      phase1 << "    uint left = 0u;\n";
      phase1 << "    uint right = uPrefixSum.taskCount;\n";
      phase1 << "    while (left < right) {\n";
      phase1 << "        uint mid = left + (right - left) / 2u + 1u;\n";
      phase1 << "        if (uPrefixSum.prefixSum[mid] <= target) {\n";
      phase1 << "            left = mid;\n";
      phase1 << "        } else {\n";
      phase1 << "            right = mid - 1u;\n";
      phase1 << "        }\n";
      phase1 << "    }\n";
      phase1 << "    return left;\n";
      phase1 << "}\n\n";

      // === Main 函数 ===
      phase1 << "void main() {\n";
      phase1 << "    uint globalID = gl_GlobalInvocationID.x;\n\n";

      phase1 << "    // 边界检查: 如果超出总空间点数，直接返回\n";
      phase1 << "    if (globalID >= uPrefixSum.totalItems) return;\n\n";

      phase1 << "    // === Step 1: Group-Level Binary Search ===\n";
      phase1 << "    // 工作组的第一个线程执行二分查找，结果存入 shared memory\n";
      phase1 << "    if (gl_LocalInvocationID.x == 0u) {\n";
      phase1 << "        s_taskID = binarySearch(globalID);\n";
      phase1 << "        s_taskEndGlobalID = uPrefixSum.prefixSum[s_taskID + 1u];\n";
      phase1 << "    }\n";
      phase1 << "    barrier();\n\n";

      phase1 << "    // === Step 2: 跨界处理 ===\n";
      phase1 << "    // 大多数线程不会进入循环 (任务 pointCount >> 64)\n";
      phase1 << "    uint myTaskID = s_taskID;\n";
      phase1 << "    while (myTaskID < uPrefixSum.taskCount && globalID >= uPrefixSum.prefixSum[myTaskID + 1u]) {\n";
      phase1 << "        myTaskID++;\n";
      phase1 << "    }\n\n";

      phase1 << "    // === Step 3: 读取任务参数 ===\n";
      phase1 << "    ColumnInterpTask task = uTasks.tasks[myTaskID];\n";
      phase1 << "    uint localPointIdx = globalID - uPrefixSum.prefixSum[myTaskID];\n\n";

      phase1 << "    // 跳过空任务 (pointCount == 0)\n";
      phase1 << "    if (task.pointCount == 0u) return;\n\n";

      phase1 << "    // 设置 Region 访问参数 (从 ColumnInfo SSBO 读取 regionParams)\n";
      phase1 << "    g_regionAccess = uColumnInfo.columns[task.columnIdx].regionParams;\n\n";

      phase1 << "    // === Step 4: 解码空间位置坐标 (无 nodeIdx 维度) ===\n";
      phase1 << "    // localPointIdx 直接是空间索引: [sliceX, cz, cy] 展开\n";
      phase1 << "    uint sliceX = localPointIdx / task.sliceSize;\n";
      phase1 << "    uint sliceLocalIdx = localPointIdx % task.sliceSize;\n";
      phase1 << "    uint cz = sliceLocalIdx / (task.activeCellCountY + 1u);\n";
      phase1 << "    uint cy = sliceLocalIdx % (task.activeCellCountY + 1u);\n";
      phase1 << "    uint cyAbsolute = task.minCellY + cy;  // 绝对 cell Y\n\n";

      phase1 << "    // 设置网格坐标供 Cache2D 读取使用 (sliceX 和 cz 对应 gridX 和 gridZ)\n";
      phase1 << "    g_gridPos = uvec3(sliceX, cyAbsolute, cz);\n\n";

      phase1 << "    // === Step 5: 计算世界坐标 (高精度分割) ===\n";
      phase1 << "    // 所有 node 共用同一个坐标，只计算一次\n";
      phase1 << "    // 定义与 Phase 2 兼容的坐标结构\n";
      phase1 << "    struct { ivec4 absInt; vec4 absFrac; } uCoord;\n";
      phase1 << "    uCoord.absInt = ivec4(task.absIntX, task.absIntY, task.absIntZ, 0);\n";
      phase1 << "    uCoord.absFrac = vec4(0.0);  // Phase 1 不使用小数部分\n\n";

      phase1 << "    float localOffsetX = float(sliceX * uGlobalConfig.cellWidth);\n";
      phase1 << "    float localOffsetY = float(cyAbsolute * uGlobalConfig.cellHeight);\n";
      phase1 << "    float localOffsetZ = float(cz * uGlobalConfig.cellWidth);\n";
      phase1 << "    float x = float(uCoord.absInt.x) + localOffsetX;\n";
      phase1 << "    float y = float(uCoord.absInt.y) + localOffsetY;\n";
      phase1 << "    float z = float(uCoord.absInt.z) + localOffsetZ;\n\n";

      phase1 << "    // localPos 供噪声采样使用\n";
      phase1 << "    uvec3 localPos = uvec3(sliceX * uGlobalConfig.cellWidth, cyAbsolute * uGlobalConfig.cellHeight, cz * uGlobalConfig.cellWidth);\n\n";

      // === Step 6: 编译期展开，计算所有 node ===
      // Point-First 输出布局: interpData[pointIdx * interpNodeCount + nodeSlotIdx]
      phase1 << "    // === Step 6: 编译期展开，计算所有 " << interpCount << " 个 Interpolated 节点 ===\n";
      phase1 << "    // Point-First 内存布局: 相邻线程写入相邻的点组\n";
      phase1 << "    uint baseOutIdx = task.cornerOutputOffset + localPointIdx * " << interpCount << "u;\n\n";

      m_code.str("");
      m_code.clear();
      m_nodeVarMap.clear();
      m_inPhase2 = false;
      m_inPhase1Interp = true; // 启用 Phase 1 Interp 模式，允许使用 Cache2D 缓存

      // 保存当前 IR 指针
      const DensityIR *savedIR = m_currentIR;
      IRType savedIRType = m_currentIRType;

      // 使用全局分析结果 (必须由 setCacheAnalysis 设置)
      if (m_cache3dAnalysis && !m_cache3dAnalysis->interpEntries.empty())
      {
        // 保存原始噪声偏移
        uint32_t savedNoiseOffset = m_noiseIndexOffset;

        // 编译期展开: 为每个 Interpolated 节点生成顺序计算代码
        // 每个线程按顺序计算所有 node，完全没有条件分支
        for (size_t idx = 0; idx < m_cache3dAnalysis->interpEntries.size(); idx++)
        {
          const auto &entry = m_cache3dAnalysis->interpEntries[idx];

          // 通过 IRType 获取 IR
          const DensityIR *targetIR = getIRForIRType(entry.irType);
          if (!targetIR || entry.nodeIndex >= targetIR->nodes.size())
          {
            phase1 << "\n    // [ERROR] Invalid IR type or node index for slot "
                   << entry.slotIndex << "\n";
            continue;
          }
          m_currentIR = targetIR;
          m_currentIRType = entry.irType;

          // 设置噪声索引偏移
          m_noiseIndexOffset = getPhase1InterpNoiseOffset(entry.irType);

          const IRNode &interpNode = targetIR->nodes[entry.nodeIndex];

          // 无条件顺序计算 (编译期展开)
          phase1 << "    // Node slot " << entry.slotIndex
                 << " (IRType=" << static_cast<int>(entry.irType) << ")\n";
          phase1 << "    {\n";

          // 递归生成子节点代码
          m_code.str("");
          m_code.clear();
          std::string childVar = visitNode(interpNode.child1);

          // 缩进子节点代码
          std::string childCode = m_code.str();
          std::istringstream iss(childCode);
          std::string line;
          while (std::getline(iss, line))
          {
            phase1 << "        " << line << "\n";
          }

          // Point-First 输出: baseOutIdx + slotIndex
          phase1 << "        uInterpOut.interpData[baseOutIdx + " << entry.slotIndex << "u] = " << childVar << ";\n";
          phase1 << "    }\n";

          m_nodeVarMap.clear();
        }

        // 恢复噪声偏移
        m_noiseIndexOffset = savedNoiseOffset;
      }

      // 恢复原来的 IR
      m_currentIR = savedIR;
      m_currentIRType = savedIRType;
      m_inPhase1Interp = false;

      phase1 << "}\n";

      m_phase1InterpCode = phase1.str();
    }

    // ============================================================================
    // 两阶段编译 - Phase 2 Shader (扁平化架构)
    // ============================================================================

    void DensityIRCompiler::compilePhase2Shader()
    {
      // Phase 2: Section 级别计算密度 + 可选的群系计算
      // 扁平化架构: 固定 64 线程工作组 + Indirect Dispatch
      // 使用 SectionDensityTask + ColumnInfo

      // 生成 header (固定 local_size = 64)
      emit("#version 450");
      emit("");
      emitComment("===========================================");
      emitComment("Phase 2 Density Shader (扁平化架构)");
      emitComment("Generated by crust::gpu::DensityIRCompiler");
      emitComment("===========================================");
      emit("");
      emit("layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;");
      emit("");

      // 生成绑定
      emitBindingsPhase2();
      emitNoiseLibrary();

      // 注意: 群系計算已移至獨立的 Phase 1.5 BiomeGpuExecutor
      // Phase 2 現在只負責密度計算

      emitMainFunctionPhase2();
      emitFooter();
    }

    void DensityIRCompiler::emitBindingsPhase2()
    {
      emitComment("============================================");
      emitComment("资源绑定 (Phase 2 - 扁平化架构)");
      emitComment("============================================");
      emit("");

      // =========================================================================
      // 首先生成 RegionSlotParams 结构 (被其他结构引用)
      // =========================================================================
      m_code << getRegionSlotParamsStructGLSL();
      emit("");

      // =========================================================================
      // 扁平化任务结构定义
      // =========================================================================

      emit("// === SectionDensityTask 结构 (32 bytes) ===");
      emit("struct SectionDensityTask {");
      emit("    uint columnIdx;           // 对应的 Column 索引");
      emit("    uint sectionY;            // Section Y 索引 (0-23)");
      emit("    uint densityOutputOffset; // 在 Density SSBO 的偏移");
      emit("    uint blockCount;          // 该 Section 的 block 数 (通常 4096)");
      emit("    int sectionWorldX;        // Section 世界坐标 X");
      emit("    int sectionWorldY;        // Section 世界坐标 Y");
      emit("    int sectionWorldZ;        // Section 世界坐标 Z");
      emit("    uint _reserved;           // 保留");
      emit("};");
      emit("");

      emit("// === ColumnInfo 结构 (144 bytes) ===");
      emit("// 与 C++ FlatTaskStructures.h::ColumnInfo 一致");
      emit("struct ColumnInfo {");
      emit("    // Interp 布局信息 (32 bytes)");
      emit("    uint cornerOutputOffset;  // Interp SSBO 中的偏移");
      emit("    uint minCellY;            // 最小 cell Y");
      emit("    uint activeCellCountY;    // Y 区间 cell 数");
      emit("    uint sliceSize;           // 单 slice 角点数");
      emit("    uint totalSlices;         // X 方向 slice 数");
      emit("    uint interpNodeCount;     // Interpolated 节点数量");
      emit("    uint cellWidth;           // cell 宽度");
      emit("    uint cellHeight;          // cell 高度");
      emit("    // RegionSlotParams (112 bytes)");
      emit("    RegionSlotParams regionParams;  // 统一的 Region Slot 参数");
      emit("};");
      emit("");

      // =========================================================================
      // Set 0: Phase 2 扁平化任务绑定
      // =========================================================================

      emit("// === Set 0, Binding 0: Section 任务缓冲区 ===");
      emit("layout(std430, set = 0, binding = 0) readonly buffer SectionTaskBuffer {");
      emit("    SectionDensityTask tasks[];");
      emit("} uSectionTasks;");
      emit("");

      emit("// === Set 0, Binding 1: 前缀和缓冲区 ===");
      emit("layout(std430, set = 0, binding = 1) readonly buffer PrefixSumBuffer {");
      emit("    uint taskCount;");
      emit("    uint totalItems;  // 总 block 数");
      emit("    uint prefixSum[]; // prefixSum[taskCount + 1]");
      emit("} uPrefixSum;");
      emit("");

      emit("// === Set 0, Binding 2: ColumnInfo 缓冲区 ===");
      emit("layout(std430, set = 0, binding = 2) readonly buffer ColumnInfoBuffer {");
      emit("    ColumnInfo columns[];");
      emit("} uColumnInfo;");
      emit("");

      emit("// === Set 0, Binding 3: Interpolated 缓存 (来自 Phase 1) ===");
      emit("layout(std430, set = 0, binding = 3) readonly buffer InterpCache {");
      emit("    float interpData[];");
      emit("} uInterpCache;");
      emit("");

      emit("// === Set 0, Binding 4: Region Cache2D Pool SSBO ===");
      emit("// 使用 uint + uintBitsToFloat 以支持与 Phase 3 共享 buffer");
      emit("layout(std430, set = 0, binding = 4) readonly buffer RegionCache2DPool {");
      emit("    uint data[];");
      emit("} uRegionPool;");
      emit("");

      emit("// === Set 0, Binding 5: 密度输出 SSBO ===");
      emit("layout(std430, set = 0, binding = 5) buffer DensityOutput {");
      emit("    float density[];");
      emit("} uOutput;");
      emit("");

      emit("// === Set 0, Binding 6: 全局配置 UBO (std140 对齐) ===");
      emit("layout(std140, set = 0, binding = 6) uniform GlobalConfig {");
      emit("    uint cellWidth;           // Cell 宽度 (offset 0)");
      emit("    uint cellHeight;          // Cell 高度 (offset 4)");
      emit("    uint cellCountXZ;         // 16 / cellWidth (offset 8)");
      emit("    uint interpNodeCount;     // Interpolated 节点数量 (offset 12)");
      emit("    uint pointsX;             // 16 (per-block 模式, 保留用於佈局對齊) (offset 16)");
      emit("    uint pointsY;             // 16 (offset 20)");
      emit("    uint pointsZ;             // 16 (offset 24)");
      emit("    uint totalPoints;         // 4096 (offset 28)");
      emit("    uint totalFloatsPerSlot;  // Cache2D slot 大小 (offset 32)");
      emit("    uint fixedNoiseCount;     // Cache2D 固定噪声数量 (offset 36)");
      emit("    uint _pad0, _pad1;        // padding (offset 40, 44)");
      emit("} uGlobalConfig;");
      emit("");

      // CacheAllInCell 缓存 SSBO (如果有) - 使用全局分析结果
      bool hasCacheAllNodes = m_cache3dAnalysis && !m_cache3dAnalysis->cacheAllEntries.empty();
      if (hasCacheAllNodes)
      {
        emit("// === Set 0, Binding 7: CacheAllInCell 缓存 ===");
        emit("layout(std430, set = 0, binding = 7) readonly buffer CacheAllInCellData {");
        emit("    float cacheAllData[];");
        emit("} uCacheAllInCell;");
        emit("");
      }

      // ========================================================================
      // Set 1: 静态噪声数据
      // 条件: IR 中有噪声相关数据
      // ========================================================================
      const DensityIR &ir = *m_currentIR;
      bool hasNoiseData = !ir.noiseData.empty();
      bool hasBlendedNoise = !ir.blendedNoiseData.empty();
      bool hasEndIsland = !ir.endIslandData.empty();
      bool hasPerlinSimplex = !ir.perlinSimplexData.empty();
      bool needSet1Bindings = hasNoiseData || hasBlendedNoise || hasEndIsland || hasPerlinSimplex;

      if (needSet1Bindings)
      {
        emitComment("============================================");
        emitComment("Set 1: 静态噪声数据");
        emitComment("============================================");
        emit("");

        // 噪声数据结构定义
        emit("// PerlinNoise 定义结构 (32 bytes)");
        emit("struct PerlinNoiseDef {");
        emit("    uint octaveOffset;");
        emit("    uint octaveCount;");
        emit("    int firstOctave;");
        emit("    float lowestFreqInputFactor;");
        emit("    float lowestFreqValueFactor;");
        emit("    uint _pad0, _pad1, _pad2;");
        emit("};");
        emit("");

        emit("// NormalNoise 定义结构 (80 bytes)");
        emit("struct NormalNoiseDef {");
        emit("    PerlinNoiseDef first;");
        emit("    PerlinNoiseDef second;");
        emit("    float valueFactor;");
        emit("    uint _pad0, _pad1, _pad2;");
        emit("};");
        emit("");

        // 噪声数据缓冲区 (Set 1)
        emit("// === Set 1: 噪声数据缓冲区 ===");
        emit("layout(std430, set = 1, binding = 0) buffer NoiseData {");
        emit("    uint normalNoiseCount;");
        emit("    uint octaveCount;");
        emit("    uint defArrayOffset;");
        emit("    uint metaArrayOffset;");
        emit("    uint permArrayOffset;");
        emit("    uint _pad[3];");
        emit("    uint rawData[];");
        emit("} uNoiseData;");
        emit("");

        // 辅助函数
        emit("// 获取 PerlinNoise 定义");
        emit("PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {");
        emit("    PerlinNoiseDef def;");
        emit("    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];");
        emit("    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];");
        emit("    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);");
        emit("    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);");
        emit("    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);");
        emit("    return def;");
        emit("}");
        emit("");

        emit("// 获取 NormalNoise 定义");
        emit("NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {");
        emit("    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;");
        emit("    uint idx = baseOffset + noiseIdx * 20u;");
        emit("    NormalNoiseDef def;");
        emit("    def.first = getPerlinNoiseDef(idx);");
        emit("    def.second = getPerlinNoiseDef(idx + 8u);");
        emit("    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);");
        emit("    return def;");
        emit("}");
        emit("");

        emit("// 获取八度 permutation 表");
        emit("int getOctavePerm(uint octaveIdx, int permIdx) {");
        emit("    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;");
        emit("    uint octaveBase = baseOffset + octaveIdx * 256u;");
        emit("    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);");
        emit("}");
        emit("");

        emit("// 获取八度原点偏移和振幅");
        emit("vec4 getOctaveData(uint octaveIdx) {");
        emit("    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;");
        emit("    uint metaBase = baseOffset + octaveIdx * 4u;");
        emit("    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);");
        emit("    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);");
        emit("    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);");
        emit("    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);");
        emit("    return vec4(xo, yo, zo, amplitude);");
        emit("}");
        emit("");

        // BlendedNoise SSBO (Set 1, Binding 2)
        if (hasBlendedNoise)
        {
          emitComment("--- Set 1, Binding 2: BlendedNoise 多八度数据 (SSBO) ---");
          emit("struct BlendedNoiseOctave {");
          emit("    int perm[512];");
          emit("    float xo, yo, zo;");
          emit("    float amplitude;");
          emit("};");
          emit("");
          emit("struct BlendedNoiseHeader {");
          emit("    float xzMultiplier;");
          emit("    float yMultiplier;");
          emit("    float xzFactor;");
          emit("    float yFactor;");
          emit("    float smearScaleMultiplier;");
          emit("    float maxValue;");
          emit("    uint minLimitOctaves;");
          emit("    uint maxLimitOctaves;");
          emit("    uint mainOctaves;");
          emit("    uint pad[3];");
          emit("};");
          emit("");
          emit("layout(set = 1, binding = 2) buffer BlendedNoiseData {");
          emit("    BlendedNoiseHeader header;");
          emit("    BlendedNoiseOctave octaves[];");
          emit("} uBlendedNoise;");
          emit("");
        }

        // EndIsland SSBO (Set 1, Binding 3)
        if (hasEndIsland)
        {
          emitComment("--- Set 1, Binding 3: EndIsland 数据 (SSBO) ---");
          emit("struct EndIslandNoiseData {");
          emit("    int perm[512];");
          emit("    double xo, yo, zo;");
          emit("};");
          emit("");
          emit("layout(set = 1, binding = 3) buffer EndIslandData {");
          emit("    uint endIslandCount;");
          emit("    uint pad[3];");
          emit("    EndIslandNoiseData islands[];");
          emit("} uEndIsland;");
          emit("");
        }

        // PerlinSimplexNoise SSBO (Set 1, Binding 4)
        if (hasPerlinSimplex)
        {
          emitComment("--- Set 1, Binding 4: PerlinSimplexNoise 数据 (SSBO) ---");
          emit("struct SimplexOctave {");
          emit("    int perm[256];       // Permutation 表");
          emit("    float xo, yo;        // 原点偏移");
          emit("    float _pad[2];");
          emit("};");
          emit("");
          emit("struct PerlinSimplexHeader {");
          emit("    float highestFreqInputFactor;   // pow(2, lastOctave)");
          emit("    float highestFreqValueFactor;   // 归一化因子");
          emit("    uint octaveCount;");
          emit("    uint octaveValidMask;           // 有效八度位掩码");
          emit("    uint octaveArrayOffset;         // 八度数据偏移");
          emit("    uint _pad[3];");
          emit("};");
          emit("");
          emit("layout(set = 1, binding = 4) buffer PerlinSimplexData {");
          emit("    uint instanceCount;");
          emit("    uint totalOctaveCount;");
          emit("    uint headerArrayOffset;");
          emit("    uint octaveArrayOffset;");
          emit("    uint _pad[4];");
          emit("    uint rawData[];");
          emit("} uPerlinSimplex;");
          emit("");
        }
      }

      // =========================================================================
      // Cache2D 读取 Helper 函数 (使用 region_cache2d_glsl.h 统一代码)
      // 注意: 必须在 emitClimateCalculations() 之前生成，否则 readCache2DByGrid 未定义
      // =========================================================================
      RegionCache2DConfig cache2dConfig;
      cache2dConfig.customNoiseCount = m_cache2dLayout.customNoiseCount;
      cache2dConfig.regionPoolBinding = 4; // Phase 2 使用 binding 4

      // 先生成數學輔助函數 (floorDivInt, floorModInt)
      m_code << glsl::getMathUtilsGLSL();
      // 生成 Region 常量 (REGION_SIZE, SKIP_SAMPLING_Y_UNCOMPUTED 等)
      m_code << getRegionConstantsGLSL(cache2dConfig);
      // 生成访问函数 (RegionSlotParams 已在 emitBindingsPhase2 开头定义)
      // Phase 2 使用 readonly buffer，不需要 skipSamplingY 函数
      m_code << getRegionAccessFunctionsWithParamsGLSL(cache2dConfig, false);

      // 全局变量: 当前 RegionSlotParams 和 Cache2D 网格坐标
      emit("// === 全局变量 (由 main 函数设置) ===");
      emit("RegionSlotParams g_regionAccess;  // 当前 Region 访问参数");
      emit("uvec3 g_gridPos;                  // Cache2D 网格坐标 (localPos / cellWidth, 0-3)");
      emit("");

      // 便捷函数: 从全局变量读取 Cache2D
      emit("// 便捷函数: 使用全局变量读取 Cache2D");
      emit("float readCache2DFromPool(uint noiseSlot) {");
      emit("    return readCache2DByGrid(g_gridPos.x, g_gridPos.z, noiseSlot, g_regionAccess);");
      emit("}");
      emit("");
    }

    void DensityIRCompiler::emitMainFunctionPhase2()
    {
      // =========================================================================
      // Phase 2 per-block 密度求值 (4096 invocations per Section)
      //
      // 每個 invocation 對應一個方塊位置，Interpolated 節點從 InterpCache
      // 做三線性插值得到精確值，外層非線性操作 (Abs, Max, Add 等) 在 per-block
      // 精度下執行，確保與 Java 版行為一致。
      //
      // 輸出佈局: X-Z-Y 順序 (與 Phase 3 localBlockIdx 一致)
      // idx = localX + localZ * 16 + localY * 256
      // =========================================================================

      emit("// === Shared Memory (Group-Level Task Lookup) ===");
      emit("shared uint s_taskID;");
      emit("shared uint s_taskEndGlobalID;");
      emit("");

      emit("// === 二分查找函数 ===");
      emit("uint binarySearchTask(uint globalID) {");
      emit("    uint lo = 0u;");
      emit("    uint hi = uPrefixSum.taskCount;");
      emit("    while (lo < hi) {");
      emit("        uint mid = (lo + hi) >> 1u;");
      emit("        if (uPrefixSum.prefixSum[mid + 1u] <= globalID) {");
      emit("            lo = mid + 1u;");
      emit("        } else {");
      emit("            hi = mid;");
      emit("        }");
      emit("    }");
      emit("    return lo;");
      emit("}");
      emit("");

      // 注意: Cache2D 相关函数已在 emitBindingsPhase2() 中生成

      // =========================================================================
      // Main 函数
      // =========================================================================
      emit("void main() {");
      emit("    uint localID = gl_LocalInvocationID.x;");
      emit("    uint globalID = gl_GlobalInvocationID.x;");
      emit("    ");

      emitComment("=== 边界检查 ===");
      emit("    if (globalID >= uPrefixSum.totalItems) return;");
      emit("    ");

      emitComment("=== Group-Level 任务查找 (线程 0 执行二分查找) ===");
      emit("    if (localID == 0u) {");
      emit("        uint groupStartGlobalID = gl_WorkGroupID.x * 64u;");
      emit("        s_taskID = binarySearchTask(groupStartGlobalID);");
      emit("        s_taskEndGlobalID = uPrefixSum.prefixSum[s_taskID + 1u];");
      emit("    }");
      emit("    barrier();");
      emit("    ");

      emitComment("=== 处理跨任务边界 (大多数线程不会进入循环) ===");
      emit("    uint myTaskID = s_taskID;");
      emit("    while (globalID >= uPrefixSum.prefixSum[myTaskID + 1u]) {");
      emit("        myTaskID++;");
      emit("    }");
      emit("    ");

      emitComment("=== 读取任务参数 ===");
      emit("    SectionDensityTask task = uSectionTasks.tasks[myTaskID];");
      emit("    ColumnInfo colInfo = uColumnInfo.columns[task.columnIdx];");
      emit("    ");
      emit("    // 直接使用 ColumnInfo 中的 RegionSlotParams");
      emit("    g_regionAccess = colInfo.regionParams;");
      emit("    ");

      emitComment("=== 计算方塊局部坐標 (X-Z-Y order, 0-15) ===");
      emit("    uint localSampleIdx = globalID - uPrefixSum.prefixSum[myTaskID];");
      emit("    ");
      emit("    // Per-block 佈局: X-Z-Y 順序 (與 Phase 3 localBlockIdx 一致)");
      emit("    uint localX = localSampleIdx & 15u;");
      emit("    uint localZ = (localSampleIdx >> 4u) & 15u;");
      emit("    uint localY = (localSampleIdx >> 8u) & 15u;");
      emit("    uvec3 localPos = uvec3(localX, localY, localZ);");
      emit("    ");
      emit("    // Cache2D 網格坐標 (block pos / cellWidth, 0-3)");
      emit("    g_gridPos = uvec3(localX / uGlobalConfig.cellWidth, 0u, localZ / uGlobalConfig.cellWidth);");
      emit("    ");

      emitComment("=== 计算方塊世界坐標 ===");
      emit("    float x = float(task.sectionWorldX) + float(localX);");
      emit("    float y = float(task.sectionWorldY) + float(localY);");
      emit("    float z = float(task.sectionWorldZ) + float(localZ);");
      emit("    ");

      emitComment("=== Section 索引 (供 InterpCache 查找使用) ===");
      emit("    uint sectionIdx = task.sectionY;");
      emit("    ");

      emitComment("=== 计算密度函数 ===");

      // 标记 Phase 2 模式
      m_inPhase2 = true;
      m_nodeVarMap.clear();

      // 设置 FinalDensity 的噪声索引偏移量 (从 Cache2D 分析结果获取)
      if (m_cache2dAnalysis)
      {
        m_noiseIndexOffset = m_cache2dAnalysis->getNoiseOffset(IRType::FinalDensity);
      }

      const DensityIR &ir = *m_currentIR;
      uint32_t rootIdx = ir.rootIndex;
      std::string resultVar = visitNode(rootIdx);

      emit("    ");
      emitComment("=== 输出 per-block 密度 (Channel 0) ===");
      emit("    uint outIdx = task.densityOutputOffset + localSampleIdx;");
      emit("    uOutput.density[outIdx] = " + resultVar + ";");

      // ========================================================================
      // Phase 2 多通道輸出: veinToggle 和 veinRidged
      // ========================================================================
      if (m_config.enableVeinOutputChannels)
      {
        emit("    ");
        emitComment("=== 計算並輸出 veinToggle/veinRidged (Channel 1, 2) ===");
        emit("    // 多通道輸出: density[0..N-1], veinToggle[N..2N-1], veinRidged[2N..3N-1]");
        emit("    uint channelStride = 4096u * " + std::to_string(SectionBatchLimits::MAX_SECTIONS_PER_BATCH) + "u;");

        // 保存當前 IR 狀態
        const DensityIR *savedIR = m_currentIR;
        IRType savedIRType = m_currentIRType;
        uint32_t savedNoiseOffset = m_noiseIndexOffset;

        // === 計算 veinToggle ===
        if (m_config.veinToggleIR)
        {
          emit("    ");
          emitComment("--- veinToggle (Channel 1) ---");

          // 切換到 veinToggle IR
          m_nodeVarMap.clear();
          m_currentIR = m_config.veinToggleIR;
          m_currentIRType = IRType::VeinToggle;
          if (m_cache2dAnalysis)
          {
            m_noiseIndexOffset = m_cache2dAnalysis->getNoiseOffset(IRType::VeinToggle);
          }

          // 編譯 veinToggle IR
          uint32_t veinToggleRoot = m_config.veinToggleIR->rootIndex;
          std::string veinToggleVar = visitNode(veinToggleRoot);

          emit("    uOutput.density[channelStride + outIdx] = " + veinToggleVar + ";");
        }
        else
        {
          emit("    // veinToggle IR not set, output 0.0");
          emit("    uOutput.density[channelStride + outIdx] = 0.0;");
        }

        // === 計算 veinRidged ===
        if (m_config.veinRidgedIR)
        {
          emit("    ");
          emitComment("--- veinRidged (Channel 2) ---");

          // 切換到 veinRidged IR
          m_nodeVarMap.clear();
          m_currentIR = m_config.veinRidgedIR;
          m_currentIRType = IRType::VeinRidged;
          if (m_cache2dAnalysis)
          {
            m_noiseIndexOffset = m_cache2dAnalysis->getNoiseOffset(IRType::VeinRidged);
          }

          // 編譯 veinRidged IR
          uint32_t veinRidgedRoot = m_config.veinRidgedIR->rootIndex;
          std::string veinRidgedVar = visitNode(veinRidgedRoot);

          emit("    uOutput.density[channelStride * 2u + outIdx] = " + veinRidgedVar + ";");
        }
        else
        {
          emit("    // veinRidged IR not set, output 0.0");
          emit("    uOutput.density[channelStride * 2u + outIdx] = 0.0;");
        }

        // 恢復原始 IR 狀態
        m_currentIR = savedIR;
        m_currentIRType = savedIRType;
        m_noiseIndexOffset = savedNoiseOffset;
      }

      emit("}");
    }

    // ============================================================================
    // 3D 缓存代码生成辅助函数
    // ============================================================================

    std::string DensityIRCompiler::emitInterpTrilinearLookup(const InterpolatedNodeInfo &info)
    {
      // Per-block 三線性插值: 從 InterpCache 讀取 8 個角點並插值
      //
      // Phase 2 現在在每個方塊位置 (4096 per Section) 求值
      // Interpolated 節點需要從 InterpCache 做真正的三線性插值
      //
      // Point-First 内存布局:
      // interpData[cornerOutputOffset + pointInColumn * interpNodeCount + slotIndex]
      // - pointInColumn = sliceX * sliceSize + z * (activeCellCountY + 1) + relCellY

      std::string rv = newTempVar();

      emitComment("InterpCache 三線性插值 (node=" + std::to_string(info.nodeIndex) +
                  ", slot=" + std::to_string(info.slotIndex) + ")");

      uint32_t slot = info.slotIndex;

      // 計算方塊所在的 cell 角點索引和插值因子
      emit("    uint cellX_" + rv + " = localX / colInfo.cellWidth;");
      emit("    uint cellZ_" + rv + " = localZ / colInfo.cellWidth;");
      emit("    uint cellYInSection_" + rv + " = localY / colInfo.cellHeight;");
      emit("    uint cellY_" + rv + " = sectionIdx * (16u / colInfo.cellHeight) + cellYInSection_" + rv + ";");
      emit("    uint relCellY_" + rv + " = cellY_" + rv + " - colInfo.minCellY;");
      emit("    ");
      emit("    // 插值因子 (0.0 - 1.0)");
      emit("    float fracX_" + rv + " = float(localX % colInfo.cellWidth) / float(colInfo.cellWidth);");
      emit("    float fracY_" + rv + " = float(localY % colInfo.cellHeight) / float(colInfo.cellHeight);");
      emit("    float fracZ_" + rv + " = float(localZ % colInfo.cellWidth) / float(colInfo.cellWidth);");
      emit("    ");

      // Point-First 内存布局的步進值
      emit("    // Point-First 角點索引計算");
      emit("    uint yStride_" + rv + " = 1u;");
      emit("    uint zStride_" + rv + " = colInfo.activeCellCountY + 1u;");
      emit("    uint xStride_" + rv + " = colInfo.sliceSize;");
      emit("    uint base_" + rv + " = colInfo.cornerOutputOffset;");
      emit("    uint interpN_" + rv + " = colInfo.interpNodeCount;");
      emit("    ");

      // 計算 8 個角點的 pointInColumn
      emit("    // 8 個角點的 pointInColumn");
      emit("    uint p000_" + rv + " = cellX_" + rv + " * xStride_" + rv + " + cellZ_" + rv + " * zStride_" + rv + " + relCellY_" + rv + ";");
      emit("    uint p100_" + rv + " = (cellX_" + rv + " + 1u) * xStride_" + rv + " + cellZ_" + rv + " * zStride_" + rv + " + relCellY_" + rv + ";");
      emit("    uint p010_" + rv + " = cellX_" + rv + " * xStride_" + rv + " + cellZ_" + rv + " * zStride_" + rv + " + (relCellY_" + rv + " + 1u);");
      emit("    uint p110_" + rv + " = (cellX_" + rv + " + 1u) * xStride_" + rv + " + cellZ_" + rv + " * zStride_" + rv + " + (relCellY_" + rv + " + 1u);");
      emit("    uint p001_" + rv + " = cellX_" + rv + " * xStride_" + rv + " + (cellZ_" + rv + " + 1u) * zStride_" + rv + " + relCellY_" + rv + ";");
      emit("    uint p101_" + rv + " = (cellX_" + rv + " + 1u) * xStride_" + rv + " + (cellZ_" + rv + " + 1u) * zStride_" + rv + " + relCellY_" + rv + ";");
      emit("    uint p011_" + rv + " = cellX_" + rv + " * xStride_" + rv + " + (cellZ_" + rv + " + 1u) * zStride_" + rv + " + (relCellY_" + rv + " + 1u);");
      emit("    uint p111_" + rv + " = (cellX_" + rv + " + 1u) * xStride_" + rv + " + (cellZ_" + rv + " + 1u) * zStride_" + rv + " + (relCellY_" + rv + " + 1u);");
      emit("    ");

      // 讀取 8 個角點值
      emit("    // 讀取 InterpCache 角點值");
      emit("    float c000_" + rv + " = uInterpCache.interpData[base_" + rv + " + p000_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c100_" + rv + " = uInterpCache.interpData[base_" + rv + " + p100_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c010_" + rv + " = uInterpCache.interpData[base_" + rv + " + p010_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c110_" + rv + " = uInterpCache.interpData[base_" + rv + " + p110_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c001_" + rv + " = uInterpCache.interpData[base_" + rv + " + p001_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c101_" + rv + " = uInterpCache.interpData[base_" + rv + " + p101_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c011_" + rv + " = uInterpCache.interpData[base_" + rv + " + p011_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    float c111_" + rv + " = uInterpCache.interpData[base_" + rv + " + p111_" + rv + " * interpN_" + rv + " + " + std::to_string(slot) + "u];");
      emit("    ");

      // 三線性插值 (X → Y → Z, 與 Java Mth.lerp3 一致)
      emit("    // 三線性插值: X → Y → Z");
      emit("    float vX_y0z0_" + rv + " = mix(c000_" + rv + ", c100_" + rv + ", fracX_" + rv + ");");
      emit("    float vX_y1z0_" + rv + " = mix(c010_" + rv + ", c110_" + rv + ", fracX_" + rv + ");");
      emit("    float vX_y0z1_" + rv + " = mix(c001_" + rv + ", c101_" + rv + ", fracX_" + rv + ");");
      emit("    float vX_y1z1_" + rv + " = mix(c011_" + rv + ", c111_" + rv + ", fracX_" + rv + ");");
      emit("    float vXY_z0_" + rv + " = mix(vX_y0z0_" + rv + ", vX_y1z0_" + rv + ", fracY_" + rv + ");");
      emit("    float vXY_z1_" + rv + " = mix(vX_y0z1_" + rv + ", vX_y1z1_" + rv + ", fracY_" + rv + ");");
      emit("    float " + rv + " = mix(vXY_z0_" + rv + ", vXY_z1_" + rv + ", fracZ_" + rv + ");");

      return rv;
    }

    std::string DensityIRCompiler::emitCacheAllLookup(const CacheAllInCellNodeInfo &info)
    {
      // 生成 CacheAllInCell 查找代码 (与 Java 版 NoiseChunk.CacheAllInCell 一致)
      //
      // Java 版索引计算:
      // index = ((cellHeight - 1 - inCellY) * cellWidth + inCellX) * cellWidth + inCellZ
      //
      // 这是一个 [y_reversed][x][z] 布局:
      // - Y 是反向的 (从顶部向下: cellHeight-1-y)
      // - X 是第二维
      // - Z 是最内层维度

      std::string resultVar = newTempVar();

      emitComment("CacheAllInCell 查找 (node=" + std::to_string(info.nodeIndex) +
                  ", slot=" + std::to_string(info.slotIndex) + ")");

      uint32_t cellWidth = m_cacheAllLayout.cellWidth;
      uint32_t cellHeight = m_cacheAllLayout.cellHeight;
      uint32_t pointsPerCell = m_cacheAllLayout.pointsPerCell;
      uint32_t nodeOffset = info.slotIndex * pointsPerCell;

      // 计算 cell 内的局部坐标
      emit("    // 计算 cell 内索引 (与 Java 版一致: [y_reversed][x][z])");
      emit("    uint inCellX_" + resultVar + " = uint(localPos.x) % " + std::to_string(cellWidth) + "u;");
      emit("    uint inCellY_" + resultVar + " = uint(localPos.y) % " + std::to_string(cellHeight) + "u;");
      emit("    uint inCellZ_" + resultVar + " = uint(localPos.z) % " + std::to_string(cellWidth) + "u;");

      // Java 版索引计算: ((cellHeight - 1 - y) * cellWidth + x) * cellWidth + z
      emit("    uint cellIdx_" + resultVar + " = ((" + std::to_string(cellHeight - 1) +
           "u - inCellY_" + resultVar + ") * " + std::to_string(cellWidth) +
           "u + inCellX_" + resultVar + ") * " + std::to_string(cellWidth) +
           "u + inCellZ_" + resultVar + ";");

      // 从 SSBO 读取
      emit("    float " + resultVar + " = uCacheAllInCell.cacheAllData[" +
           std::to_string(nodeOffset) + "u + cellIdx_" + resultVar + "];");

      return resultVar;
    }

    // ============================================================================
    // 密度函数编译 (供 VE Shader 等外部使用)
    // ============================================================================

    IRCompileResult DensityIRCompiler::compileDensityFunction(const DensityIR &ir)
    {
      IRCompileResult result;

      // 重置状态
      m_code.str("");
      m_code.clear();
      m_tempVarCounter = 0;
      m_nodeVarMap.clear();
      m_inPhase2 = false;
      m_hasBeardifier = false;
      m_currentIR = &ir;

      if (ir.nodes.empty())
      {
        result.success = false;
        result.errorMessage = "Empty IR: no nodes to compile";
        return result;
      }

      try
      {
        // 生成噪声库 (不包含 binding 声明，由调用者提供)
        emitNoiseLibrary();

        // 生成密度计算函数
        emit("");
        emitComment("============================================");
        emitComment("computeDensity - IR 生成的密度计算函数");
        emitComment("============================================");
        emit("float computeDensity(float x, float y, float z) {");

        // 访问 IR 根节点生成计算代码
        m_inPhase2 = false; // 不使用 Cache2D 优化
        uint32_t rootIdx = ir.rootIndex;
        std::string resultVar = visitNode(rootIdx);

        emit("    return " + resultVar + ";");
        emit("}");

        result.success = true;
        result.glslCode = m_code.str();
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;

        GPU_LOG_INFO("[IRCompiler] Successfully compiled density function: {} nodes → {} temp vars",
                     result.nodeCount, result.tempVarCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      m_currentIR = nullptr;
      return result;
    }

    IRCompileResult DensityIRCompiler::compileDensityFunctionBody(const DensityIR &ir,
                                                                  uint32_t noiseIndexOffset)
    {
      IRCompileResult result;

      // 重置状态
      m_code.str("");
      m_code.clear();
      m_tempVarCounter = 0;
      m_nodeVarMap.clear();
      m_inPhase2 = false;
      m_hasBeardifier = false;
      m_currentIR = &ir;
      m_noiseIndexOffset = noiseIndexOffset; // 设置噪声索引偏移

      if (ir.nodes.empty())
      {
        result.success = false;
        result.errorMessage = "Empty IR: no nodes to compile";
        return result;
      }

      try
      {
        // 不生成噪声库 - 由调用者负责添加

        // 生成密度计算函数
        emitComment("============================================");
        emitComment("computeDensity - IR 生成的密度计算函数");
        emitComment("============================================");
        emit("float computeDensity(float x, float y, float z) {");

        // === 统一坐标系统: 构建 uCoord 和 localPos ===
        // 为了与 visitor 生成的代码兼容，需要定义 uCoord 结构和 localPos
        // 使用 perlinWrap 确保坐标在 float 精度范围内 (±16M)
        emitComment("构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)");
        emit("    // Perlin 坐标环绕: 将坐标映射到 [-ROUND_OFF/2, ROUND_OFF/2) 范围");
        emit("    // 这与 Java PerlinNoise.ROUND_OFF (33554432.0 = 2^25) 保持一致");
        emit("    const float ROUND_OFF = 33554432.0;");
        emit("    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("");
        emit("    // 高精度坐标分割: absInt = floor(wrapped), absFrac = fract(wrapped)");
        emit("    struct { ivec4 absInt; vec4 absFrac; } uCoord;");
        emit("    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);");
        emit("    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);");
        emit("    uvec3 localPos = uvec3(0u);  // 独立函数模式下 localPos 为 0");
        emit("");

        // 访问 IR 根节点生成计算代码
        m_inPhase2 = false; // 不使用 Cache2D 优化
        uint32_t rootIdx = ir.rootIndex;
        std::string resultVar = visitNode(rootIdx);

        emit("    return " + resultVar + ";");
        emit("}");

        result.success = true;
        result.glslCode = m_code.str();
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;

        GPU_LOG_INFO("[IRCompiler] Successfully compiled density function body: {} nodes → {} temp vars",
                     result.nodeCount, result.tempVarCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      m_currentIR = nullptr;
      return result;
    }

    IRCompileResult DensityIRCompiler::compileDensityFunctionBodyFromSubtree(
        const DensityIR &ir,
        uint32_t subtreeRootIndex,
        uint32_t noiseIndexOffset)
    {
      IRCompileResult result;

      // 验证子树根节点索引
      if (subtreeRootIndex >= ir.nodes.size())
      {
        result.success = false;
        result.errorMessage = "Invalid subtree root index: " + std::to_string(subtreeRootIndex);
        return result;
      }

      // 重置状态
      m_code.str("");
      m_code.clear();
      m_tempVarCounter = 0;
      m_nodeVarMap.clear();
      m_inPhase2 = false;
      m_hasBeardifier = false;
      m_currentIR = &ir;
      m_noiseIndexOffset = noiseIndexOffset;

      try
      {
        emitComment("============================================");
        emitComment("computeDensity - IR 子树生成的密度计算函数");
        emitComment("subtreeRootIndex: " + std::to_string(subtreeRootIndex));
        emitComment("============================================");
        emit("float computeDensity(float x, float y, float z) {");

        // 构建兼容坐标结构
        emitComment("构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)");
        emit("    const float ROUND_OFF = 33554432.0;");
        emit("    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("");
        emit("    struct { ivec4 absInt; vec4 absFrac; } uCoord;");
        emit("    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);");
        emit("    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);");
        emit("    uvec3 localPos = uvec3(0u);");
        emit("");

        // 从指定的子树根节点开始访问（而不是 ir.rootIndex）
        m_inPhase2 = false;
        std::string resultVar = visitNode(subtreeRootIndex);

        emit("    return " + resultVar + ";");
        emit("}");

        result.success = true;
        result.glslCode = m_code.str();
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;

        GPU_LOG_INFO("[IRCompiler] Successfully compiled subtree from node {}: {} temp vars",
                     subtreeRootIndex, result.tempVarCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Subtree compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      m_currentIR = nullptr;
      return result;
    }

    // ============================================================================
    // Biome Phase (Phase 1.5) Depth IR 编译
    // ============================================================================

    IRCompileResult DensityIRCompiler::compileDensityFunctionBodyForBiome(
        const DensityIR &ir,
        uint32_t noiseIndexOffset)
    {
      IRCompileResult result;

      // 重置状态
      m_code.str("");
      m_code.clear();
      m_tempVarCounter = 0;
      m_nodeVarMap.clear();
      m_inPhase2 = false;
      m_inPhase1Interp = false;
      m_inBiomePhase = true; // 启用 Biome Phase 模式，允许从 Cache2D 读取
      m_hasBeardifier = false;
      m_currentIR = &ir;
      m_noiseIndexOffset = noiseIndexOffset;

      if (ir.nodes.empty())
      {
        result.success = false;
        result.errorMessage = "Empty IR: no nodes to compile";
        return result;
      }

      try
      {
        emitComment("============================================");
        emitComment("Depth 计算函数 (Biome Phase / Phase 1.5)");
        emitComment("使用 quart 坐标 (qx, qy, qz)");
        emitComment("Cache2D 子树会使用 readCache2DFromPool()");
        emitComment("============================================");
        emit("float computeDepth(int qx, int qy, int qz) {");

        // 转换 quart 坐标到 block 坐标 (用于密度计算)
        emit("    // 转换 quart 坐标到 block 坐标");
        emit("    float x = float(qx * 4);");
        emit("    float y = float(qy * 4);");
        emit("    float z = float(qz * 4);");
        emit("");

        // 构建兼容坐标结构 (与 compileDensityFunctionBody 一致)
        emitComment("构建兼容 visitor 代码的坐标结构 (带 perlinWrap 精度处理)");
        emit("    const float ROUND_OFF = 33554432.0;");
        emit("    float wrapped_x = x - floor(x / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_y = y - floor(y / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("    float wrapped_z = z - floor(z / ROUND_OFF + 0.5) * ROUND_OFF;");
        emit("");
        emit("    struct { ivec4 absInt; vec4 absFrac; } uCoord;");
        emit("    uCoord.absInt = ivec4(int(floor(wrapped_x)), int(floor(wrapped_y)), int(floor(wrapped_z)), 0);");
        emit("    uCoord.absFrac = vec4(fract(wrapped_x), fract(wrapped_y), fract(wrapped_z), 0.0);");
        emit("    uvec3 localPos = uvec3(0u);");
        emit("");

        // 访问 IR 根节点生成计算代码
        uint32_t rootIdx = ir.rootIndex;
        std::string resultVar = visitNode(rootIdx);

        emit("    return " + resultVar + ";");
        emit("}");

        result.success = true;
        result.glslCode = m_code.str();
        result.nodeCount = static_cast<uint32_t>(ir.nodes.size());
        result.tempVarCount = m_tempVarCounter;

        GPU_LOG_INFO("[IRCompiler] Successfully compiled Depth IR for Biome Phase: {} nodes → {} temp vars",
                     result.nodeCount, result.tempVarCount);
      }
      catch (const std::exception &e)
      {
        result.success = false;
        result.errorMessage = std::string("Biome Depth compilation failed: ") + e.what();
        GPU_LOG_ERROR("[IRCompiler] {}", result.errorMessage.c_str());
      }

      m_currentIR = nullptr;
      m_inBiomePhase = false; // 重置 Biome Phase 标志
      return result;
    }

    // ============================================================================
    // Climate IR 设置
    // ============================================================================

    void DensityIRCompiler::setClimateIRs(const DensityIR *climateIRs[6])
    {
      for (int i = 0; i < 6; i++)
      {
        m_climateIRs[i] = climateIRs[i];
      }
    }

    // ============================================================================
    // 全局缓存分析设置
    // ============================================================================

    void DensityIRCompiler::setCacheAnalysis(const Cache2DAnalysisResult *cache2dAnalysis,
                                             const Cache3DAnalysisResult *cache3dAnalysis,
                                             const IRSet *irSet,
                                             IRType currentIRType)
    {
      m_cache2dAnalysis = cache2dAnalysis;
      m_cache3dAnalysis = cache3dAnalysis;
      m_irSet = irSet;
      m_currentIRType = currentIRType;
      GPU_LOG_DEBUG("[IRCompiler] Cache analysis set for IR type %d", static_cast<int>(currentIRType));
    }

    // ============================================================================
    // Aquifer/OreVein IR 设置
    // ============================================================================

    void DensityIRCompiler::setAquiferOreVeinIRs(const DensityIR *aquiferIRs[4],
                                                 const DensityIR *oreVeinIRs[3])
    {
      for (int i = 0; i < 4; i++)
      {
        m_aquiferNoiseIRs[i] = aquiferIRs ? aquiferIRs[i] : nullptr;
      }
      for (int i = 0; i < 3; i++)
      {
        m_oreVeinNoiseIRs[i] = oreVeinIRs ? oreVeinIRs[i] : nullptr;
      }
    }

    void DensityIRCompiler::setAquiferOreVeinNoiseOffsets(const uint32_t aquiferOffsets[4],
                                                          const uint32_t oreVeinOffsets[3])
    {
      for (int i = 0; i < 4; i++)
      {
        m_aquiferNoiseOffsets[i] = aquiferOffsets ? aquiferOffsets[i] : 0;
      }
      for (int i = 0; i < 3; i++)
      {
        m_oreVeinNoiseOffsets[i] = oreVeinOffsets ? oreVeinOffsets[i] : 0;
      }
    }

    void DensityIRCompiler::setClimateNoiseOffsets(const uint32_t climateOffsets[6])
    {
      for (int i = 0; i < 6; i++)
      {
        m_climateNoiseOffsets[i] = climateOffsets ? climateOffsets[i] : 0;
      }
    }

    uint32_t DensityIRCompiler::getPhase1InterpNoiseOffset(IRType irType) const
    {
      // ========================================================================
      // Phase 1 Interp 使用統一的 IRCacheAnalyzer 偏移量
      // 這確保了與 VE 階段使用相同的數據合併順序 (按 IRType 枚舉順序)
      // ========================================================================
      if (m_cache2dAnalysis)
      {
        return m_cache2dAnalysis->getNoiseOffset(irType);
      }

      // Fallback: 如果沒有緩存分析，返回 0 並警告
      GPU_LOG_WARN("[IRCompiler] getPhase1InterpNoiseOffset: no cache analysis set, returning 0 for IRType=%d",
                   static_cast<int>(irType));
      return 0;
    }

    // ============================================================================
    // IR 来源辅助函数
    // ============================================================================

    IRSource DensityIRCompiler::getCurrentIRSource() const
    {
      // 根据当前 m_currentIR 返回对应的 IRSource
      if (m_currentIR == nullptr)
      {
        return IRSource::Main;
      }

      // 检查是否是 Aquifer IR
      for (int i = 0; i < 4; i++)
      {
        if (m_currentIR == m_aquiferNoiseIRs[i])
        {
          return static_cast<IRSource>(static_cast<uint8_t>(IRSource::Aquifer0) + i);
        }
      }

      // 检查是否是 OreVein IR
      for (int i = 0; i < 3; i++)
      {
        if (m_currentIR == m_oreVeinNoiseIRs[i])
        {
          return static_cast<IRSource>(static_cast<uint8_t>(IRSource::OreVein0) + i);
        }
      }

      // 检查是否是 Climate IR
      for (int i = 0; i < 6; i++)
      {
        if (m_currentIR == m_climateIRs[i])
        {
          return static_cast<IRSource>(static_cast<uint8_t>(IRSource::Climate0) + i);
        }
      }

      // 默认为主 IR
      return IRSource::Main;
    }

    const DensityIR *DensityIRCompiler::getIRForSource(IRSource source) const
    {
      switch (source)
      {
      case IRSource::Main:
        return m_mainIR; // 使用保存的主 IR 引用
      case IRSource::Aquifer0:
      case IRSource::Aquifer1:
      case IRSource::Aquifer2:
      case IRSource::Aquifer3:
      {
        int idx = static_cast<int>(source) - static_cast<int>(IRSource::Aquifer0);
        return m_aquiferNoiseIRs[idx];
      }
      case IRSource::OreVein0:
      case IRSource::OreVein1:
      case IRSource::OreVein2:
      {
        int idx = static_cast<int>(source) - static_cast<int>(IRSource::OreVein0);
        return m_oreVeinNoiseIRs[idx];
      }
      case IRSource::Climate0:
      case IRSource::Climate1:
      case IRSource::Climate2:
      case IRSource::Climate3:
      case IRSource::Climate4:
      case IRSource::Climate5:
      {
        int idx = static_cast<int>(source) - static_cast<int>(IRSource::Climate0);
        return m_climateIRs[idx];
      }
      default:
        return nullptr;
      }
    }

    const DensityIR *DensityIRCompiler::getIRForIRType(IRType irType) const
    {
      // 优先使用 IRSet (如果有)
      if (m_irSet)
      {
        return m_irSet->get(irType);
      }

      // 回退：根据 IRType 映射到已设置的 IR
      // 注意：这是 SectionGpuExecutor 的回退逻辑，它使用不同的 IR 分类方式
      // VE 模式应该始终使用 IRSet
      switch (irType)
      {
      case IRType::FinalDensity:
        return m_mainIR;

      // Aquifer 相关
      case IRType::BarrierNoise:
        return m_aquiferNoiseIRs[0];
      case IRType::FluidSpread:
        return m_aquiferNoiseIRs[1];
      case IRType::LavaNoise:
        return m_aquiferNoiseIRs[2];
      case IRType::Floodedness:
        return m_aquiferNoiseIRs[3];

      // OreVein 相关
      case IRType::VeinToggle:
        return m_oreVeinNoiseIRs[0];
      case IRType::VeinRidged:
        return m_oreVeinNoiseIRs[1];
      case IRType::VeinGap:
        return m_oreVeinNoiseIRs[2];

      // Climate 相关 (SectionGpuExecutor 使用 m_climateIRs 数组)
      case IRType::Temperature:
        return m_climateIRs[0];
      case IRType::Vegetation:
        return m_climateIRs[1];
      case IRType::Continentalness:
        return m_climateIRs[2];
      case IRType::Erosion:
        return m_climateIRs[3];
      case IRType::Ridges:
        return m_climateIRs[4]; // Ridges 在 m_climateIRs[4]

      // Shift 相关 (通常在 IRSet 中)
      case IRType::ShiftX:
      case IRType::ShiftZ:
      case IRType::PreliminarySurfaceLevel:
        return nullptr; // 这些需要通过 IRSet 访问

      default:
        return nullptr;
      }
    }

    // ============================================================================
    // 注意: Climate 和 Biome 代碼生成已移至獨立的 Phase 1.5 BiomeGpuExecutor
    // 原有的 emitClimateCalculations(), emitBiomeBVHSearch(), emitBiomeOutput() 函數已廢棄

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
